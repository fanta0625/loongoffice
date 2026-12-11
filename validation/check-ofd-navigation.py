#!/usr/bin/env python3
"""Checks the outline and link structure of an exported OFD package (C11, N3).

    check-ofd-navigation.py <package.ofd> <case>

``case`` is one of the samples of validation/make-navigation-samples.py:

``impress-navigation``
    The slide list of the presentation is the outline of the package: one entry
    per exported slide, jumping to the ID of its page.  The hidden slide is not
    exported and must not shift the page a later entry jumps to.  The link
    annotations of slide 1 are annotations of type Link in their own parts: an
    external URI, an internal Goto to the page of the ``Details`` slide, the two
    links of the group (the hyperlink of the group itself, which makes its whole
    area clickable, and the hyperlink of its linked child) and the larger of the
    two areas that share the ``NESTED-URL`` address.  The area of the rotated
    shape is its axis aligned bounding box, not the untransformed rectangle.  The
    text box of slide 2 carries two URL fields, which the drawinglayer records
    while the text is painted: an external address and a jump to the ``Summary``
    slide.
``writer-navigation``
    The heading tree of the document is the outline of the package (three levels
    and a second top level entry on the second page; the table of contents is
    body text and must not appear in it), and the hyperlinks of its layout are
    link annotations: an external text link, a link to the bookmark, a cross
    reference and, on the second page, the two links of a text frame.  The
    rectangles are compared with the PDF export by
    validation/compare-ofd-navigation-pdf.py.
``writer-plain``, ``calc-plain``
    Documents without a heading, a bookmark or a link: the package must not
    carry the optional navigation parts at all.
``writer-pagerange``
    The page range sample exported with ``PageRange=2``: the package has the
    second page of the document alone, its heading points at that page, its link
    is an annotation of it and the text of the first page is not part of the
    package.  The recorded page numbers of a text document are the positions in
    the page set of the output, so a mapping that uses them as renderer indices
    writes the navigation on another page or drops it.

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
    """(title, depth, page id) of the outline nodes, in pre-order.

    An OFD outline node is written before its children, so the order of the
    opening tags is the pre-order of the tree and the nesting of the tags gives
    the depth of an entry.
    """
    block = re.search(r'<ofd:Outlines>(.*)</ofd:Outlines>', document, re.S)
    if not block:
        return None
    entries = []
    stack = []
    for match in re.finditer(r'<ofd:OutlineElem Title="([^"]*)"|<ofd:Dest PageID="([^"]+)"/>'
                             r'|</ofd:OutlineElem>', block.group(1)):
        if match.group(1) is not None:
            entries.append([match.group(1), len(stack), None])
            stack.append(entries[-1])
            continue
        if match.group(2) is not None:
            # The first destination of an element is its own one.
            if stack and stack[-1][2] is None:
                stack[-1][2] = match.group(2)
            continue
        if stack:
            stack.pop()
    return [(title, depth, page) for title, depth, page in entries]


def annotations_of(archive, document, page_index, ids):
    """(boundary, action) of the annotations of one page."""
    index = read(archive, 'Doc_0/Annotations/Annotations.xml')
    expect('<ofd:Annotations' in index, 'the annotation index is not an <ofd:Annotations> part')
    pages = re.findall(r'<ofd:Page PageID="([^"]+)"><ofd:FileLoc>([^<]+)</ofd:FileLoc>'
                       r'</ofd:Page>', index)
    expect(len(pages) > 0, 'the annotation index lists no page')
    if not pages:
        return []
    # The index lists the pages that carry annotations, in page order.
    listed = [page_id for page_id, _ in pages]
    expect(listed == [page_id for page_id in ids if page_id in listed],
           f'the annotation index lists {listed}, expected page order')
    location = next((file for page_id, file in pages if page_id == ids[page_index]), None)
    if location is None:
        expect(False, f'page {page_index + 1} carries no annotation part')
        return []
    annots = read(archive, 'Doc_0/Annotations/' + location)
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
        expect(entries == [('Overview', 0, ids[0]), ('Details', 0, ids[1]),
                           ('Summary', 0, ids[2])],
               f'the outline is {entries}, expected the three exported slide names')
    # The hidden slide is skipped without renumbering the pages of the outline.
    for number in range(3):
        content = read(archive, f'Doc_0/Pages/Page_{number}/Content.xml')
        expect('MARK-HIDDEN' not in content,
               f'the hidden slide is part of page {number + 1}')
    expect('<ofd:Annotations>Annotations/Annotations.xml</ofd:Annotations>' in document,
           'Document.xml does not point at the annotation index')

    annots = annotations_of(archive, document, 0, ids)
    # The external link, the rotated link, the group link, the child link of the
    # group and the larger of the two areas of NESTED-URL.
    expect(len(annots) == 5, f'page 1 carries {len(annots)} link annotations, expected 5')
    if len(annots) != 5:
        return

    def areas_of(fragment):
        """Areas of the annotations whose action contains a fragment."""
        return [boundary for boundary, action in annots if fragment in action]

    def box(boundary):
        return tuple(float(value) for value in boundary.split())

    external = areas_of('<ofd:URI URI="https://example.org/ofd?a=1&amp;b=2"/>')
    expect(external == ['20 40 100 30'],
           f'the area of the external link is {external}, expected 20 40 100 30')
    rotated = areas_of(f'<ofd:Goto><ofd:Dest PageID="{ids[1]}"/></ofd:Goto>')
    expect(len(rotated) == 1, f'the internal link is {rotated}, expected a jump to page 2')
    if len(rotated) == 1:
        # The rotated frame (8 cm x 2 cm, 15 degrees) is wider and higher than its
        # untransformed rectangle: the written area is the axis aligned bounding
        # box.
        _, _, width, height = box(rotated[0])
        expect(abs(width - (80 * 0.9659258262890683 + 20 * 0.2588190451025207)) < 0.05
               and abs(height - (80 * 0.2588190451025207 + 20 * 0.9659258262890683)) < 0.05,
               f'the area of the rotated link is {rotated[0]}, expected its bounding box')

    # The group carries a hyperlink of its own, so its whole area is clickable,
    # and its linked child is a link of its own with another address.
    group = areas_of('<ofd:URI URI="https://example.org/group?a=1&amp;b=2"/>')
    expect(len(group) == 1, f'the group link is {group}, expected one area')
    child = areas_of('<ofd:URI URI="https://example.org/group/child"/>')
    expect(len(child) == 1, f'the child link is {child}, expected one area')
    if len(group) == 1 and len(child) == 1:
        group_box, child_box = box(group[0]), box(child[0])
        expect(group_box[2] >= 85 and group_box[3] >= 35,
               f'the area of the group link is {group[0]}, expected the area of the group')
        expect(child_box[2] <= 50 and child_box[3] <= 50,
               f'the area of the child link is {child[0]}, expected the area of the child')
        expect(group_box[0] <= child_box[0] + 0.1 and group_box[1] <= child_box[1] + 0.1
               and child_box[0] + child_box[2] <= group_box[0] + group_box[2] + 0.1
               and child_box[1] + child_box[3] <= group_box[1] + group_box[3] + 0.1,
               f'the child link {child[0]} is not inside the group link {group[0]}')

    # A small link shape sits inside a larger linked text frame with the same
    # address: both areas describe the same part of the page, so only the larger
    # one is written, and the part around the shape stays clickable.
    nested = areas_of('<ofd:URI URI="https://example.org/nested?a=1&amp;b=2"/>')
    expect(len(nested) == 1, f'the nested links are {nested}, expected one area')
    if len(nested) == 1:
        _, _, width, height = box(nested[0])
        expect(width >= 100 and height >= 35,
               f'the area of the nested link is {nested[0]}, expected the larger text link')


def check_impress_text_links(archive, document):
    """The URL fields of the text box of slide 2 became link annotations."""
    ids = page_ids(document)
    annots = annotations_of(archive, document, 1, ids)
    expect(len(annots) == 2, f'page 2 carries {len(annots)} link annotations, expected 2')
    if len(annots) != 2:
        return
    actions = [action for _, action in annots]
    expect('<ofd:URI URI="https://example.org/text?x=1&amp;y=2"/>' in actions,
           f'the URL field of the text box is {actions}, expected its escaped address')
    expect(f'<ofd:Goto><ofd:Dest PageID="{ids[2]}"/></ofd:Goto>' in actions,
           f'the second URL field is {actions}, expected a jump to page 3')
    # Two different targets on two different areas of the text box: neither the
    # text range links nor the shape hyperlinks of slide 1 are written twice.
    boundaries = [boundary for boundary, _ in annots]
    expect(len(set(boundaries)) == 2, f'the link areas of page 2 are {boundaries}')
    expect(len(set(actions)) == 2, f'the actions of page 2 are {actions}')


def check_writer(archive, document):
    ids = page_ids(document)
    expect(len(ids) == 2, f'the package has {len(ids)} pages, expected 2')
    if len(ids) < 2:
        return
    entries = outline_entries(document)
    expect(entries is not None, 'the package has no <ofd:Outlines>')
    if entries is not None:
        # Three levels of headings, and the second top level entry starts on the
        # second page: the target of a heading is the page it is laid out on.
        expected = [('Chapter One', 0, ids[0]), ('Section 1.1', 1, ids[0]),
                    ('Subsection 1.1.1', 2, ids[0]), ('Chapter Two', 0, ids[1])]
        expect(entries == expected, f'the outline is {entries}, expected {expected}')
        expect(all('Table of Contents' != title for title, _, _ in entries),
               'the table of contents is part of the outline')

    expect('<ofd:Annotations>Annotations/Annotations.xml</ofd:Annotations>' in document,
           'Document.xml does not point at the annotation index')

    # Page 1: the external text link, the link to the bookmark and the cross
    # reference to it (which the PDF export writes as a link as well).
    annots = annotations_of(archive, document, 0, ids)
    expect(len(annots) == 3, f'page 1 carries {len(annots)} link annotations, expected 3')
    actions = [action for _, action in annots]
    expect('<ofd:URI URI="https://example.org/writer?a=1&amp;b=2"/>' in actions,
           f'the external text link is {actions}, expected its escaped address')
    expect(actions.count(f'<ofd:Goto><ofd:Dest PageID="{ids[0]}"/></ofd:Goto>') == 2,
           f'the internal links are {actions}, expected two jumps to page 1')

    # Page 2: the text frame carries an external URL field and a link to the
    # bookmark of the first page; the link of the wrapped text is written once
    # per line.
    annots = annotations_of(archive, document, 1, ids)
    expect(len(annots) == 3, f'page 2 carries {len(annots)} link annotations, expected 3')
    boundaries = [boundary for boundary, _ in annots]
    actions = [action for _, action in annots]
    expect('<ofd:URI URI="https://example.org/shape?a=1&amp;b=2"/>' in actions,
           f'the URL field of the text frame is {actions}, expected its escaped address')
    expect(actions.count(f'<ofd:Goto><ofd:Dest PageID="{ids[0]}"/></ofd:Goto>') == 2,
           f'the internal links of the text frame are {actions}')
    expect(len(set(boundaries)) == 3, f'the link areas of page 2 are {boundaries} repeated')
    # The link areas of the text frame are next to each other, on the lines the
    # text box has: the exporter must not write the whole frame as one area.
    for boundary in boundaries:
        x, y, width, height = (float(value) for value in boundary.split())
        expect(width < 60 and height < 10, f'the link area {boundary} is not a text range')


def check_without_navigation(archive, document, case):
    """A document without navigation content keeps the package without the
    optional parts, exactly like before the navigation data was exported."""
    expect('<ofd:Outlines>' not in document,
           f'{case} writes an outline although it has no heading')
    expect('<ofd:Annotations>' not in document,
           f'{case} writes link annotations although it has no link')
    expect(not any('Annotations' in name for name in archive.namelist()),
           f'the package of {case} carries annotation parts')


def check_writer_page_range(archive, document):
    """The page range sample: one page with its heading and its link."""
    ids = page_ids(document)
    expect(len(ids) == 1, f'the package has {len(ids)} pages, expected 1 (PageRange=2)')
    if not ids:
        return
    # The range selects the second page of the document, so the first one and its
    # text must not be part of the package at all.
    contents = [read(archive, f'Doc_0/Pages/Page_{index}/Content.xml', required=False)
                for index in range(len(ids))]
    expect(all('FIRST-PAGE' not in content for content in contents),
           'the page outside the page range is part of the package')
    expect(any('SECOND-PAGE' in content for content in contents),
           'the page of the page range is not part of the package')

    entries = outline_entries(document)
    expect(entries is not None, 'the package has no <ofd:Outlines>')
    if entries is not None:
        expected = [('Second Page', 0, ids[0])]
        expect(entries == expected,
               f'the outline is {entries}, expected {expected} (the heading of page 2 '
               f'on the only page of the package)')

    annots = annotations_of(archive, document, 0, ids)
    expect(len(annots) == 1, f'page 1 carries {len(annots)} link annotations, expected 1')
    actions = [action for _, action in annots]
    expect('<ofd:URI URI="https://example.org/range?a=1&amp;b=2"/>' in actions,
           f'the external link is {actions}, expected its escaped address')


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
            check_impress_text_links(archive, document)
        elif case == 'writer-navigation':
            check_writer(archive, document)
        elif case == 'writer-pagerange':
            check_writer_page_range(archive, document)
        elif case in ('writer-plain', 'calc-plain'):
            check_without_navigation(archive, document, case)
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
