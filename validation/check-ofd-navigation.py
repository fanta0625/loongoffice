#!/usr/bin/env python3
"""Checks the outline and link structure of an exported OFD package (C11).

    check-ofd-navigation.py <package.ofd> <case>

``case`` is one of the samples of validation/make-navigation-samples.py:

``impress-navigation``
    The slide list of the presentation is the outline of the package: one entry
    per exported slide, jumping to the ID of its page.  The hidden slide is not
    exported and must not shift the page a later entry jumps to.  The two shape
    hyperlinks of slide 1 are annotations of type Link in their own parts: an
    external URI and an internal Goto to the page of the ``Details`` slide.  The
    area of the rotated shape is its axis aligned bounding box, not the
    untransformed rectangle.
``writer-navigation``
    Writer needs its layout to know where a heading, a bookmark or a hyperlink
    ends up, which the pagination of the export does not expose.  The export
    therefore writes no outline and no link annotation (the limitation is
    documented in the development plan); the pages themselves are complete.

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


def page_ids(document):
    """IDs of the <ofd:Page> elements of Document.xml, in page order."""
    return re.findall(r'<ofd:Page ID="([^"]+)" BaseLoc="Pages/Page_\d+/Content\.xml"', document)


def outline_entries(document):
    """(title, page id) of the outline nodes, in pre-order."""
    block = re.search(r'<ofd:Outlines>(.*)</ofd:Outlines>', document, re.S)
    if not block:
        return None
    nodes = re.findall(r'<ofd:OutlineElem Title="([^"]*)">(.*?)</ofd:OutlineElem>', block.group(1), re.S)
    entries = []
    for title, body in nodes:
        dest = re.search(r'<ofd:Dest PageID="([^"]+)"/>', body)
        entries.append((title, dest.group(1) if dest else None))
    return entries


def annotations_of(archive, document, page_index, ids):
    """(boundary, action) of the annotations of one page."""
    index = read(archive, 'Doc_0/Annotations/Annotations.xml')
    expect('<ofd:Annotations' in index, 'the annotation index is not an <ofd:Annotations> part')
    page = re.search(r'<ofd:Page PageID="([^"]+)"><ofd:FileLoc>([^<]+)</ofd:FileLoc></ofd:Page>',
                     index)
    expect(page is not None, 'the annotation index lists no page')
    if page is None:
        return []
    expect(page.group(1) == ids[page_index],
           f'the annotation index names page {page.group(1)}, expected {ids[page_index]}')
    annots = read(archive, 'Doc_0/Annotations/' + page.group(2))
    expect('<ofd:PageAnnot' in annots, 'the page annotation part is not a <ofd:PageAnnot>')
    result = []
    for match in re.finditer(r'<ofd:Annot ID="(\d+)" Type="Link" Visible="true">'
                             r'<ofd:Appearance Boundary="([^"]+)"/>'
                             r'<ofd:Actions><ofd:Action Event="CLICK">(.*?)</ofd:Action></ofd:Actions>'
                             r'</ofd:Annot>', annots, re.S):
        result.append((match.group(2), match.group(3)))
    expect(len(result) == annots.count('<ofd:Annot '),
           'a link annotation is not a Link annotation with an appearance area')
    return result


def check_impress(archive, document):
    ids = page_ids(document)
    expect(len(ids) == 3, f'the package has {len(ids)} pages, expected 3')
    if len(ids) < 3:
        return
    entries = outline_entries(document)
    expect(entries is not None, 'the package has no <ofd:Outlines>')
    if entries is not None:
        expect(entries == [('Overview', ids[0]), ('Details', ids[1]), ('Summary', ids[2])],
               f'the outline is {entries}, expected the three exported slide names')
    # The hidden slide is skipped without renumbering the pages of the outline.
    for number in range(3):
        content = read(archive, f'Doc_0/Pages/Page_{number}/Content.xml')
        expect('MARK-HIDDEN' not in content,
               f'the hidden slide is part of page {number + 1}')
    expect('<ofd:Annotations>Annotations/Annotations.xml</ofd:Annotations>' in document,
           'Document.xml does not point at the annotation index')

    annots = annotations_of(archive, document, 0, ids)
    expect(len(annots) == 2, f'page 1 carries {len(annots)} link annotations, expected 2')
    if len(annots) != 2:
        return
    boundaries = [boundary for boundary, _ in annots]
    actions = [action for _, action in annots]
    expect('20 40 100 30' in boundaries,
           f'the area of the external link is {boundaries}, expected 20 40 100 30')
    expect('<ofd:URI URI="https://example.org/ofd?a=1&amp;b=2"/>' in actions,
           f'the external link is {actions}, expected the escaped URL')
    expect(f'<ofd:Goto><ofd:Dest PageID="{ids[1]}"/></ofd:Goto>' in actions,
           f'the internal link is {actions}, expected a jump to page 2')
    # The rotated frame (8 cm x 2 cm, 15 degrees about its centre) is wider and
    # higher than its untransformed rectangle: the written area is the axis
    # aligned bounding box.
    rotated = [boundary for boundary in boundaries if boundary != '20 40 100 30']
    expect(len(rotated) == 1, 'the area of the rotated link is not unique')
    if rotated:
        x, y, width, height = (float(value) for value in rotated[0].split())
        expect(abs(width - (80 * 0.9659258262890683 + 20 * 0.2588190451025207)) < 0.05
               and abs(height - (80 * 0.2588190451025207 + 20 * 0.9659258262890683)) < 0.05,
               f'the area of the rotated link is {rotated[0]}, expected its bounding box')


def check_writer(archive, document):
    ids = page_ids(document)
    expect(len(ids) == 1, f'the package has {len(ids)} pages, expected 1')
    # The limitation of the module: no layout, so no outline and no links.
    expect('<ofd:Outlines>' not in document, 'Writer writes an outline although it has no layout')
    expect('<ofd:Annotations>' not in document, 'Writer writes link annotations')
    expect(not any('Annotations' in name for name in archive.namelist()),
           'the package of Writer carries annotation parts')


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    path, case = sys.argv[1], sys.argv[2]
    with zipfile.ZipFile(path) as archive:
        document = read(archive, 'Doc_0/Document.xml')
        doc_id = re.search(r'<ofd:DocID>([^<]+)</ofd:DocID>', read(archive, 'OFD.xml'))
        expect(doc_id is not None and re.fullmatch(r'[0-9a-f]{32}', doc_id.group(1)) is not None
               and set(doc_id.group(1)) != {'0'},
               'the package carries no content derived DocID')
        if case == 'impress-navigation':
            check_impress(archive, document)
        elif case == 'writer-navigation':
            check_writer(archive, document)
        else:
            print(f'unknown case {case}')
            return 2
    if FAILURES:
        for failure in FAILURES:
            print(f'FAILED: {failure}')
        return 1
    print(f'{case}: outline, annotations and pages as expected')
    return 0


if __name__ == '__main__':
    sys.exit(main())
