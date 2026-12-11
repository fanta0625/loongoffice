#!/usr/bin/env python3
"""Checks the notes pages of an exported OFD presentation (I2).

    check-impress-notes-ofd.py <package.ofd> notes|only-notes

The sample is the ``impress-navigation`` presentation of
validation/make-navigation-samples.py, whose slides carry a presenter notes page
with the text ``NOTE-<slide name>``.

``notes``
    The export was asked for "Export notes pages": the three exported slides
    come first, then their three notes pages, in the order of the slides and
    each with the paper of its own page.  The hidden slide and its notes page are
    not part of the package.  The outline and the link annotations still address
    the slides (a reader jumps to the slide, not to its notes page).
``only-notes``
    The export was asked for "Export only notes pages": only the three notes
    pages are written, and a notes only export has no slide to jump to, so the
    package carries no outline and no link annotation.

The pages are found through their content: a marker that only a slide carries
(``MARK-``) and one that only a notes page carries (``NOTE-``) must not appear on
the other kind of page.  The paper of a page is its ``PhysicalBox``.

The exit status is 1 when an expectation does not hold.
"""
import re
import sys
import zipfile

FAILURES = []


def expect(condition, message):
    if not condition:
        FAILURES.append(message)


def read(archive, name, required=True):
    try:
        return archive.read(name).decode('utf-8')
    except KeyError:
        if required:
            expect(False, f'missing part {name}')
        return ''


def pages(archive):
    """(physical box, content) of every page, in page order."""
    result = []
    index = 0
    while True:
        name = f'Doc_0/Pages/Page_{index}/Content.xml'
        if name not in archive.namelist():
            return result
        content = read(archive, name)
        box = re.search(r'<ofd:PhysicalBox>([^<]+)</ofd:PhysicalBox>', content)
        expect(box is not None, f'page {index + 1} has no PhysicalBox')
        result.append((box.group(1) if box else '', content))
        index += 1


def box_size(box):
    values = [float(value) for value in box.split()]
    return values[2], values[3]


def page_ids(document):
    return re.findall(r'<ofd:Page ID="([^"]+)" BaseLoc="Pages/Page_\d+/Content\.xml"', document)


def outlines(document):
    block = re.search(r'<ofd:Outlines>(.*)</ofd:Outlines>', document, re.S)
    if not block:
        return []
    entries = []
    for title, body in re.findall(r'<ofd:OutlineElem Title="([^"]*)">(.*?)</ofd:OutlineElem>',
                                  block.group(1), re.S):
        dest = re.search(r'<ofd:Dest PageID="([^"]+)"/>', body)
        entries.append((title, dest.group(1) if dest else None))
    return entries


def check_notes(archive, document):
    written = pages(archive)
    expect(len(written) == 6, f'the package has {len(written)} pages, expected 6')
    if len(written) != 6:
        return
    ids = page_ids(document)
    expect(len(ids) == 6, f'Document.xml lists {len(ids)} pages, expected 6')
    if len(ids) != 6:
        return

    # A slide carries the text of its shapes, a notes page the NOTE- text of the
    # sample; neither kind of page may carry the text of the other one.
    slide_texts = [('external link', 'rotated internal link'),
                   ('target of the internal link',),
                   ('no hyperlink',)]
    notes_texts = ['NOTE-Overview', 'NOTE-Details', 'NOTE-Summary']
    for index, (box, content) in enumerate(written):
        if index < 3:
            # The slides keep the pages they had without the notes export.
            for text in slide_texts[index]:
                expect(text in content,
                       f'page {index + 1} does not carry the text of slide {index + 1} ({text})')
            expect('NOTE-' not in content,
                   f'page {index + 1} mixes a notes page into the slides')
            expect(box_size(box) == (280.0, 157.5),
                   f'page {index + 1} is the slide page {box}, expected 0 0 280 157.5')
        else:
            number = index - 2
            expect(notes_texts[number - 1] in content,
                   f'page {index + 1} does not carry the notes of slide {number}')
            for texts in slide_texts:
                for text in texts:
                    expect(text not in content,
                           f'page {index + 1} mixes slide content into the notes pages')
            width, height = box_size(box)
            expect(height > width,
                   f'page {index + 1} is the notes page {box}, expected a portrait page')
    for marker in ('hidden slide of a hidden page', 'NOTE-Hidden'):
        expect(not any(marker in content for _, content in written),
               f'the hidden slide is part of the package ({marker})')

    # The outline is the slide list, so every entry jumps to a slide page and
    # not to the notes page appended after it.
    entries = outlines(document)
    expect(entries == [('Overview', ids[0]), ('Details', ids[1]), ('Summary', ids[2])],
           f'the outline is {entries}, expected the three slides')
    expect('<ofd:Annotations>Annotations/Annotations.xml</ofd:Annotations>' in document,
           'Document.xml does not point at the annotation index')
    index_part = read(archive, 'Doc_0/Annotations/Annotations.xml')
    expect('PageID="' + ids[0] + '"' in index_part,
           'the link annotations do not belong to the first slide')
    # Only the slides carry links: the shape hyperlinks of slide 1 and the URL
    # fields of the text box of slide 2.  A notes page has none.
    listed = re.findall(r'<ofd:Page PageID="([^"]+)"', index_part)
    expect(listed and all(page in ids[:3] for page in listed),
           f'the annotation index lists {listed}, expected slide pages only')
    parts = [name for name in archive.namelist() if name.startswith('Doc_0/Annotations/')]
    expect(len(parts) == 1 + len(listed),
           f'the package carries {parts}, expected the index and one part per page with links')


def check_only_notes(archive, document):
    written = pages(archive)
    expect(len(written) == 3, f'the package has {len(written)} pages, expected 3')
    markers = ['NOTE-Overview', 'NOTE-Details', 'NOTE-Summary']
    slide_texts = ('external link', 'target of the internal link', 'no hyperlink')
    for index, (box, content) in enumerate(written):
        if index >= len(markers):
            break
        expect(markers[index] in content,
               f'page {index + 1} does not carry the notes of slide {index + 1}')
        for text in slide_texts:
            expect(text not in content,
                   f'page {index + 1} mixes slide content into the notes pages')
        width, height = box_size(box)
        expect(height > width, f'page {index + 1} is the notes page {box}, expected portrait')
    # Nothing to jump to: the slides are not part of the package.
    expect('<ofd:Outlines>' not in document, 'a notes only export writes an outline')
    expect('<ofd:Annotations>' not in document, 'a notes only export writes link annotations')
    expect(not any(name.startswith('Doc_0/Annotations/') for name in archive.namelist()),
           'a notes only export carries annotation parts')


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    path, case = sys.argv[1], sys.argv[2]
    with zipfile.ZipFile(path) as archive:
        document = read(archive, 'Doc_0/Document.xml')
        if case == 'notes':
            check_notes(archive, document)
        elif case == 'only-notes':
            check_only_notes(archive, document)
        else:
            print(f'unknown case {case}')
            return 2
    if FAILURES:
        for failure in FAILURES:
            print(f'FAILED: {failure}')
        return 1
    print(f'{case}: the notes pages and the navigation are as expected')
    return 0


if __name__ == '__main__':
    sys.exit(main())
