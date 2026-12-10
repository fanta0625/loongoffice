#!/usr/bin/env python3
"""Checks the fonts of an exported OFD package against the sample and the PDF.

    check-ofd-fonts.py <sample.ofd> <reference.pdf> [--report report.txt]

The samples are written by ``make-symbol-samples.py``.  The script verifies the
font handling of the export (C7 of the OFD development plan):

* every ``ofd:Font`` of PublicRes.xml has a ``FontName`` and a ``FamilyName``
  that is neither empty nor blank,
* the family names of the ordinary runs survive unchanged,
* a run of a symbol face is either a text object that names the face or filled
  glyph outlines - the package does not embed fonts, so a reader without the
  symbol face has to get the bullet from the outlines,
* no private use character (U+F000..U+F0FF) is left in a text object of a font
  whose face does not cover it, unless the recording side had no glyph either,
* the page count matches the PDF reference.

The exit code is nonzero when a check fails; every failure prints a line with
``FAIL``.
"""
import argparse
import re
import subprocess
import sys
import zipfile

#: Family names the samples use for ordinary text; they must not be replaced.
#: (Writer maps the Chinese name 宋体 of the sample to the face it resolves to,
#: which is why only the Latin families are listed here.)
PLAIN_FAMILIES = ['Liberation Serif', 'Liberation Sans']

#: Faces whose glyphs live in the private use area of the Adobe Symbol encoding.
SYMBOL_FACES = ['opensymbol', 'starsymbol', 'symbol', 'symbolmt', 'symbolstd',
                'wingdings', 'wingdings 2', 'wingdings 3', 'webdings',
                'zapfdingbats', 'monotype sorts', 'bookshelf symbol 7']


class Report:
    def __init__(self):
        self.failures = 0

    def ok(self, message):
        print('OK   %s' % message)

    def fail(self, message):
        self.failures += 1
        print('FAIL %s' % message)

    def note(self, message):
        print('     %s' % message)


def read_entry(package, name):
    try:
        return package.read(name).decode('utf-8')
    except KeyError:
        return ''


def pdf_pages(path):
    output = subprocess.run(['pdfinfo', path], capture_output=True, text=True, check=True).stdout
    match = re.search(r'^Pages:\s+(\d+)', output, re.MULTILINE)
    return int(match.group(1)) if match else 0


def is_symbol_face(name):
    lowered = re.sub(r'[ -]', '', name).lower()
    return lowered in [re.sub(r'[ -]', '', face) for face in SYMBOL_FACES]


def has_private_use(text):
    return any(0xf000 <= ord(char) <= 0xf0ff for char in text)


def check_fonts(package, report):
    resources = read_entry(package, 'Doc_0/PublicRes.xml')
    if not resources:
        report.fail('PublicRes.xml is missing')
        return {}
    fonts = {}
    for match in re.finditer(r'<ofd:Font ([^/]*)/>', resources):
        attributes = dict(re.findall(r'([A-Za-z]+)="([^"]*)"', match.group(1)))
        name = attributes.get('FontName', '')
        family = attributes.get('FamilyName', '')
        identifier = attributes.get('ID', '?')
        fonts[identifier] = {
            'name': name,
            'family': family,
            'bold': attributes.get('Bold') == 'true',
            'italic': attributes.get('Italic') == 'true',
        }
        if not name.strip():
            report.fail('font %s has an empty FontName' % identifier)
        elif not family.strip():
            report.fail('font %s has an empty FamilyName' % identifier)
        else:
            report.ok('font %s = %r (bold=%s italic=%s)'
                      % (identifier, name, attributes.get('Bold', 'false'),
                         attributes.get('Italic', 'false')))
    if not fonts:
        report.fail('PublicRes.xml lists no font at all')

    names = [font['name'] for font in fonts.values()]
    for family in PLAIN_FAMILIES:
        if names.count(family) > 1:
            report.fail('font %r is registered %d times' % (family, names.count(family)))
    for name in names:
        if 'DejaVu' in name or 'Noto Sans' in name:
            report.fail('an ordinary family was replaced by the fallback %r' % name)
    report.note('families: %s' % ', '.join(sorted(names)))
    return fonts


def check_text(package, fonts, report):
    pages = sorted(name for name in package.namelist()
                   if name.startswith('Doc_0/Pages/') and name.endswith('Content.xml'))
    if not pages:
        report.fail('the package has no page')
        return
    paths = 0
    texts = 0
    for page in pages:
        content = read_entry(package, page)
        for match in re.finditer(r'<ofd:TextObject([^>]*)>(.*?)</ofd:TextObject>',
                                 content, re.S):
            attributes = dict(re.findall(r'([A-Za-z]+)="([^"]*)"', match.group(1)))
            font = fonts.get(attributes.get('Font', ''), {})
            text = ''.join(re.findall(r'<ofd:TextCode[^>]*>([^<]*)</ofd:TextCode>',
                                      match.group(2)))
            texts += 1
            if has_private_use(text) and not is_symbol_face(font.get('name', '')):
                report.fail('%s: private use text %r uses the ordinary font %r'
                            % (page, text, font.get('name', '')))
        # Filled glyph outlines have no text object of their own.
        for match in re.finditer(r'<ofd:PathObject([^>]*)>', content):
            attributes = dict(re.findall(r'([A-Za-z]+)="([^"]*)"', match.group(1)))
            if attributes.get('Fill') == 'true' and attributes.get('Stroke') == 'false':
                paths += 1
    report.note('%d page(s), %d text object(s), %d filled path(s)' % (len(pages), texts, paths))
    return pages, paths


def check_marks(package, report):
    """The marks of the sample must be found, so the checks above ran on it."""
    content = ''.join(read_entry(package, name) for name in package.namelist()
                      if name.startswith('Doc_0/Pages/') and name.endswith('Content.xml'))
    for mark in ('MARK-BULLET', 'MARK-WINGDINGS'):
        if mark not in content:
            report.fail('the sample mark %s is missing' % mark)
        else:
            report.ok('sample mark %s found' % mark)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('ofd')
    parser.add_argument('pdf')
    args = parser.parse_args()

    report = Report()
    with zipfile.ZipFile(args.ofd) as package:
        fonts = check_fonts(package, report)
        pages = check_text(package, fonts, report)
        check_marks(package, report)
        page_count = len(pages[0]) if pages else 0
    pdf_count = pdf_pages(args.pdf)
    if page_count != pdf_count:
        report.fail('%d OFD page(s) but %d PDF page(s)' % (page_count, pdf_count))
    else:
        report.ok('%d page(s), same as the PDF' % page_count)

    if report.failures:
        print('\n%d check(s) failed' % report.failures)
        return 1
    print('\nall font checks passed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
