#!/usr/bin/env python3
"""Proves that the FILLS page check of check-calc-charts-ofd.py is bound to the
target rows instead of "somewhere on the page".

    python3 validation/test-calc-charts-fills.py

The checker used to accept a page when any ``ofd:AxialShd`` and any
``ofd:ImageObject`` existed, so a target gradient that fell back to a bitmap, a
missing hatched fill or a lost 40 % alpha could hide behind another object of
the same page.  This test builds a small synthetic OFD package (no build, no
office instance, no PDF) and mutates it the way such a regression would look:

  * the correct page passes,
  * the target gradient replaced by an image while an unrelated AxialShd stays
    on the page fails (the old predicate still passes that page),
  * the hatched fill removed while another image stays on the page fails (the
    old predicate still passes that page),
  * the 40 % alpha removed from the target while another path carries it fails,
  * a shading in the target row with the wrong size fails.

The row layout is the one of make-calc-charts-sample.py: four 4.4 cm rows, each
with a 7 x 3.6 cm shape in the cell right of its label.  Calc's "Standard"
vertical alignment is bottom, so the label text box ends at the row bottom.
"""
import importlib.util
import os
import sys
import tempfile
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))


def load(name):
    path = os.path.join(HERE, name)
    spec = importlib.util.spec_from_file_location(name.replace('-', '_').replace('.py', ''),
                                                  path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


CHECKER = load('check-calc-charts-ofd.py')

PAGE_WIDTH = 297.0
PAGE_HEIGHT = 210.0
ROW_TOPS = (20.0, 64.0, 108.0, 152.0)
ROW_HEIGHT = 44.0
LABEL_LEFT = 10.0
LABEL_WIDTH = 30.0
LABEL_HEIGHT = 5.0
SHAPE_LEFT = 58.0
SHAPE_SIZE = (70.0, 36.0)

SHADING = ('<ofd:FillColor><ofd:AxialShd StartPoint="0 0" EndPoint="0 36" '
           'MapType="Direct" Extend="3"><ofd:Segment Position="0">'
           '<ofd:Color Value="255 255 255"/></ofd:Segment><ofd:Segment '
           'Position="1"><ofd:Color Value="26 79 156"/></ofd:Segment>'
           '</ofd:AxialShd></ofd:FillColor>')


def boundary(values):
    return ' '.join(str(value) for value in values)


def path(box, fill='', content=''):
    return '<ofd:PathObject Boundary="%s" Fill="true"%s>%s<ofd:AbbreviatedData>' \
           'M 0 0 L 1 0 L 1 1 C</ofd:AbbreviatedData></ofd:PathObject>' % (
               boundary(box), fill, content)


def shading_path(box):
    return path(box, content=SHADING)


def image(box):
    return '<ofd:ImageObject Boundary="%s" ResourceID="1"><ofd:Clips>' \
           '</ofd:Clips></ofd:ImageObject>' % boundary(box)


def page_content(gradient=None, hatch=None, solid=None, extra=''):
    texts = []
    for index, label in enumerate(CHECKER.FILL_LABELS):
        texts.append('<ofd:TextObject Boundary="%s"><ofd:TextCode>%s</ofd:TextCode>'
                     '</ofd:TextObject>' % (
                         boundary([LABEL_LEFT, ROW_TOPS[index] + ROW_HEIGHT - LABEL_HEIGHT,
                                   LABEL_WIDTH, LABEL_HEIGHT]), label))
    width, height = SHAPE_SIZE
    objects = [
        path((0.0, 0.0, PAGE_WIDTH, PAGE_HEIGHT)),
        gradient if gradient is not None
        else shading_path((SHAPE_LEFT, ROW_TOPS[0] + 2.0, width, height)),
        hatch if hatch is not None
        else image((SHAPE_LEFT, ROW_TOPS[1] + 2.0, width, height)),
        solid if solid is not None
        else path((SHAPE_LEFT, ROW_TOPS[2] + 2.0, width + 0.6, height + 0.6),
                  ' Alpha="102"'),
        image((SHAPE_LEFT, ROW_TOPS[3] + 2.0, width, height)),
    ]
    return ('<?xml version="1.0" encoding="UTF-8"?><ofd:Page xmlns:ofd="urn:ofd">'
            '<ofd:PhysicalBox>0 0 %s %s</ofd:PhysicalBox>%s%s</ofd:Page>' % (
                PAGE_WIDTH, PAGE_HEIGHT, ''.join(texts), ''.join(objects) + extra))


def load_page(content):
    handle, path = tempfile.mkstemp(suffix='.ofd')
    os.close(handle)
    try:
        with zipfile.ZipFile(path, 'w') as archive:
            archive.writestr('Doc_0/Pages/Page_0/Content.xml', content)
        return CHECKER.ofd_pages(path)[0]
    finally:
        os.unlink(path)


def old_page_passes(page):
    """The two predicates of the previous inline FILLS assertions."""
    return ('<ofd:AxialShd ' in page['content']
            or any('<ofd:AxialShd ' in item.get('xml', '') for item in page['objects'])) \
        and any(item['kind'] == 'ImageObject' for item in page['objects'])


def expect(passed, failures, what):
    if passed != (not failures):
        print('FAILED: %s: expected %s, got %s' % (
            what, 'pass' if passed else 'failure', failures or 'pass'))
        return 1
    print('%s: %s%s' % (what, 'pass' if passed else 'failure',
                        '' if passed else ' (%s)' % failures[0]))
    return 0


def main():
    status = 0
    width, height = SHAPE_SIZE

    good = load_page(page_content())
    status |= expect(True, CHECKER.check_fills_page(good, 4), 'target fills')

    # The target gradient becomes a bitmap; another shading stays elsewhere on
    # the same page.  The old "any AxialShd" predicate passes this page.
    broken = load_page(page_content(
        gradient=image((SHAPE_LEFT, ROW_TOPS[0] + 2.0, width, height)),
        extra=shading_path((SHAPE_LEFT, 4.0, 20.0, 10.0))))
    if not old_page_passes(broken):
        print('FAILED: the old predicate was expected to accept the bitmap target')
        status = 1
    status |= expect(False, CHECKER.check_fills_page(broken, 4),
                     'target gradient is a bitmap with another shading')

    # The hatched target image is gone, another image stays on the page (the
    # radial fallback and the extra one).
    broken = load_page(page_content(
        hatch='', extra=image((SHAPE_LEFT, 4.0, 10.0, 10.0))))
    if not old_page_passes(broken):
        print('FAILED: the old predicate was expected to accept the missing hatch')
        status = 1
    status |= expect(False, CHECKER.check_fills_page(broken, 4),
                     'hatched target missing with another image')

    # The alpha of the 40 % target is lost, another path carries Alpha 102.
    broken = load_page(page_content(
        solid=path((SHAPE_LEFT, ROW_TOPS[2] + 2.0, width + 0.6, height + 0.6)),
        extra=path((SHAPE_LEFT, 4.0, 10.0, 10.0), ' Alpha="102"')))
    status |= expect(False, CHECKER.check_fills_page(broken, 4),
                     '40 % target lost its Alpha')

    # The same, but the only Alpha="102" left is a gradient stop of another
    # path in that row; it is not the object alpha of the target shape.
    stop_alpha = ('<ofd:FillColor><ofd:AxialShd StartPoint="0 0" EndPoint="0 36">'
                  '<ofd:Segment Position="0"><ofd:Color Value="1 2 3" Alpha="102"/>'
                  '</ofd:Segment><ofd:Segment Position="1">'
                  '<ofd:Color Value="4 5 6"/></ofd:Segment></ofd:AxialShd></ofd:FillColor>')
    broken = load_page(page_content(
        solid=path((SHAPE_LEFT, ROW_TOPS[2] + 2.0, width + 0.6, height + 0.6)),
        extra=path((SHAPE_LEFT, ROW_TOPS[2] + 2.0, width, height), content=stop_alpha)))
    if not old_page_passes(broken):
        print('FAILED: the old predicate was expected to accept the stop alpha')
        status = 1
    status |= expect(False, CHECKER.check_fills_page(broken, 4),
                     '40 % target borrowed a gradient stop Alpha')

    # A shading in the target row, but of the wrong size (for example a page
    # wide background shading instead of the 7 x 3.6 cm shape).
    broken = load_page(page_content(
        gradient=shading_path((SHAPE_LEFT, ROW_TOPS[0] + 2.0,
                               PAGE_WIDTH - SHAPE_LEFT, 8.0))))
    status |= expect(False, CHECKER.check_fills_page(broken, 4),
                     'target shading has the wrong size')

    print('FILLS target binding: %s' % ('ok' if status == 0 else 'failed'))
    return status


if __name__ == '__main__':
    sys.exit(main())
