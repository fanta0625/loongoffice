#!/usr/bin/env python3
"""Checks the vertical and RTL text of an OFD package.

    check-ofd-vertical.py <package.ofd> <case>

``case`` is one of the samples of validation/make-vertical-samples.py:

``writer-vertical``
    Writer's vertical page: the columns must be written with the OFD vertical
    form (``ReadDirection="90"`` and one ``DeltaY`` per character), the CJK
    glyphs stay upright (no ``CharDirection``) and Latin/digits are turned
    (``CharDirection="90"``).
``impress-vertical``
    A vertical text box of Impress records the same way.
``calc-vertical``
    Calc's stacked and rotated cell text is recorded as one text action per
    character without any layout information; the export can only keep the
    recorded positions (one text object per character), and the check makes
    sure that is what happens instead of an invented vertical run.
``rtl``
    RTL paragraphs: ``ReadDirection="180"``, the characters in logical order and
    no negative advance.

The exit status is 1 when an expectation does not hold.
"""
import re
import sys
import zipfile

VERTICAL_TEXT = '\u7ad6\u6392\u6587\u672c\u6d4b\u8bd5'  # 竖排文本测试
ARABIC = '\u0645\u0631\u062d\u0628\u0627 \u0628\u0627\u0644\u0639\u0627\u0644\u0645'


class Failure(Exception):
    pass


def expect(condition, message):
    if not condition:
        raise Failure(message)


def page_content(package, index=0):
    with zipfile.ZipFile(package) as archive:
        name = 'Doc_0/Pages/Page_%d/Content.xml' % index
        return archive.read(name).decode('utf-8')


def objects(content, kind):
    return re.findall(r'<ofd:%s\b[^>]*>.*?</ofd:%s>' % (kind, kind), content, re.S)


def codes(obj):
    return re.findall(r'<ofd:TextCode\b([^>]*)>([^<]*)</ofd:TextCode>', obj)


def attribute(obj, name):
    match = re.search(r'\b%s="([^"]*)"' % name, obj)
    return match.group(1) if match else None


def numbers(value):
    return [float(token) for token in (value or '').split()]


def check_vertical(content, case):
    vertical = [obj for obj in objects(content, 'TextObject')
                if attribute(obj, 'ReadDirection') == '90']
    expect(vertical, '%s: no TextObject uses ReadDirection="90"' % case)
    upright = [obj for obj in vertical if attribute(obj, 'CharDirection') is None]
    turned = [obj for obj in vertical if attribute(obj, 'CharDirection') == '90']
    expect(upright, '%s: no upright vertical run (missing CharDirection 0)' % case)
    expect(turned, '%s: no turned vertical run (Latin or digits)' % case)
    for obj in vertical:
        expect('DeltaX=' not in obj, '%s: a vertical run still writes DeltaX' % case)
        expect('CTM=' not in obj, '%s: a vertical run is rotated instead of vertical' % case)
        advances = [value for _, values in [(None, attribute(obj, 'DeltaY'))] for value in numbers(values)]
        expect(advances, '%s: a vertical run has no DeltaY' % case)
        expect(all(value >= 0 for value in advances),
               '%s: a vertical run has a negative advance' % case)
    text = ''.join(text for obj in upright for _, text in codes(obj))
    expect(VERTICAL_TEXT in text, '%s: the vertical CJK text is not in the upright run' % case)


def check_calc(content):
    # Calc records no vertical layout: every character is its own text action.
    # The export keeps those positions, one text object per character.
    singles = {}
    for obj in objects(content, 'TextObject'):
        for _, text in codes(obj):
            if text in VERTICAL_TEXT and len(text) == 1:
                singles[text] = numbers(attribute(obj, 'Boundary'))
    expect(len(singles) == len(set(VERTICAL_TEXT)),
           'calc: the stacked cell text is not one text object per character')
    expect(all(attribute(obj, 'ReadDirection') is None for obj in objects(content, 'TextObject')),
           'calc: a vertical run was invented for a stacked cell')
    tops = sorted(box[1] for box in singles.values())
    expect(len(set(round(top, 2) for top in tops)) == len(tops),
           'calc: the stacked characters do not have distinct positions')


def check_rtl(content):
    rtl = [obj for obj in objects(content, 'TextObject')
           if attribute(obj, 'ReadDirection') == '180']
    expect(rtl, 'rtl: no TextObject uses ReadDirection="180"')
    logical = ''.join(text for obj in rtl for _, text in codes(obj))
    expect(ARABIC in logical, 'rtl: the Arabic text is not in logical order')
    for obj in rtl:
        starts = [numbers(attribute(entry, 'X'))[:1] for entry, _ in codes(obj)]
        starts = [value[0] for value in starts if value]
        expect(starts == sorted(starts, reverse=True),
               'rtl: the characters of an RTL run do not run right to left')
        for entry, _ in codes(obj):
            for name in ('DeltaX', 'DeltaY'):
                expect(all(value >= 0 for value in numbers(attribute(entry, name))),
                       'rtl: negative advance in %s' % name)


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    package, case = sys.argv[1], sys.argv[2]
    try:
        content = page_content(package)
        if case in ('writer-vertical', 'impress-vertical'):
            check_vertical(content, case)
        elif case == 'calc-vertical':
            check_calc(content)
        elif case == 'rtl':
            check_rtl(content)
        else:
            raise Failure('unknown case %s' % case)
    except Failure as failure:
        print('FAILED: %s' % failure)
        return 1
    print('ok: %s' % case)
    return 0


if __name__ == '__main__':
    sys.exit(main())
