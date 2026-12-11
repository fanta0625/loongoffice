#!/usr/bin/env python3
"""Compares the navigation of an exported OFD package with the PDF export.

    compare-ofd-navigation-pdf.py <package.ofd> <reference.pdf>

The PDF export of the same document is the reference for the navigation the OFD
package carries: it writes the same outline as its bookmark pane and the same
link areas as its link annotations.

Outline
    Both trees are walked in their own structure (OFD: nested <ofd:OutlineElem>
    with the page ID of the <ofd:Dest>; PDF: /Outlines with /First//Next and a
    /Dest of a page object) and compared by title, depth and 1-based page
    number.

Links
    Every link annotation of the PDF must have a counterpart in the package: the
    same page, the same target (the same URI, or another link into the document)
    and an area that covers the area of the PDF.  The OFD area may be larger
    than the PDF area: the hyperlink of a rotated shape is its axis aligned
    bounding box in the package, while the PDF uses the rectangle of the shape.
    The tolerance is 2 pixels of a 72 dpi rendering (0.7 mm); a link of the
    package that the PDF does not carry is reported as well, because the OFD
    export also writes links the PDF export has no data channel for (the shape
    hyperlinks of a presentation).

The exit status is 1 when an expectation does not hold.
"""
import re
import sys
import zipfile

#: 2 pixels at 72 dpi.
TOLERANCE_MM = 2 * 25.4 / 72

FAILURES = []


def expect(condition, message):
    if not condition:
        FAILURES.append(message)


def read_part(archive, name):
    try:
        return archive.read(name).decode('utf-8')
    except KeyError:
        return ''


def ofd_pages(document):
    """Page IDs of the document part, in page order."""
    return re.findall(r'<ofd:Page ID="([^"]+)" BaseLoc="Pages/Page_\d+/Content\.xml"', document)


def ofd_outline(document):
    """(title, depth, 1-based page number) of the outline, in pre-order."""
    block = re.search(r'<ofd:Outlines>(.*)</ofd:Outlines>', document, re.S)
    if not block:
        return []
    ids = ofd_pages(document)
    entries = []
    stack = []
    for match in re.finditer(r'<ofd:OutlineElem Title="([^"]*)"|<ofd:Dest PageID="([^"]+)"/>'
                             r'|</ofd:OutlineElem>', block.group(1)):
        if match.group(1) is not None:
            # An entry is written before its children, so the pre-order is the
            # order of the opening tags.
            entries.append([match.group(1), len(stack), 0])
            stack.append(entries[-1])
            continue
        if match.group(2) is not None:
            # The first destination of an element is its own one; the
            # destinations of its children follow it.
            if stack and not stack[-1][2]:
                stack[-1][2] = ids.index(match.group(2)) + 1 if match.group(2) in ids else 0
            continue
        if stack:
            stack.pop()
    return [(title, depth, page) for title, depth, page in entries]


def ofd_links(archive, document):
    """(1-based page, x, y, width, height, target) of every link annotation."""
    index = read_part(archive, 'Doc_0/Annotations/Annotations.xml')
    ids = ofd_pages(document)
    links = []
    for page in re.finditer(r'<ofd:Page PageID="([^"]+)"><ofd:FileLoc>([^<]+)</ofd:FileLoc>',
                            index):
        number = ids.index(page.group(1)) + 1 if page.group(1) in ids else 0
        part = read_part(archive, 'Doc_0/Annotations/' + page.group(2))
        for match in re.finditer(r'<ofd:Annot ID="\d+" Type="Link" Visible="true">'
                                 r'<ofd:Appearance Boundary="([^"]+)"/>'
                                 r'<ofd:Actions><ofd:Action Event="CLICK">(.*?)</ofd:Action>',
                                 part, re.S):
            x, y, width, height = (float(value) for value in match.group(1).split())
            body = match.group(2)
            uri = re.search(r'<ofd:URI URI="([^"]*)"/>', body)
            goto = re.search(r'<ofd:Dest PageID="([^"]+)"/>', body)
            if uri:
                target = ('uri', uri.group(1).replace('&amp;', '&').replace('&lt;', '<')
                          .replace('&gt;', '>').replace('&quot;', '"'))
            elif goto and goto.group(1) in ids:
                target = ('page', ids.index(goto.group(1)) + 1)
            else:
                target = ('none', 0)
            links.append((number, x, y, width, height, target))
    return links


def pdf_objects(data):
    """The objects of a PDF file by number, for the objects that hold no stream."""
    objects = {}
    for match in re.finditer(rb'(\d+) 0 obj\s*(.*?)endobj', data, re.S):
        body = match.group(2)
        if b'stream' in body:
            continue
        objects[int(match.group(1))] = body
    return objects


def pdf_string(raw):
    """Decode a PDF string: UTF-16 when it carries the byte order mark."""
    if raw.startswith(b'\xfe\xff'):
        return raw[2:].decode('utf-16-be', 'replace')
    return raw.decode('latin-1', 'replace')


def pdf_pages(objects, data):
    """(page object number, page height in points) of every page, in page order."""
    root = None
    for number, body in objects.items():
        if b'/Type/Catalog' in body:
            match = re.search(rb'/Pages (\d+) 0 R', body)
            if match:
                root = int(match.group(1))
    pages = []

    def walk(number):
        body = objects.get(number, b'')
        if b'/Type/Page' in body and b'/Type/Pages' not in body:
            height = 841.89
            # /MediaBox may be inherited from the parent node; the search below
            # falls back to the size the pages of the file use.
            box = re.search(rb'/MediaBox\s*\[([^\]]*)\]', body)
            if box:
                values = [float(value) for value in box.group(1).split()]
                height = values[3] - values[1]
            pages.append((number, height))
            return
        kids = re.search(rb'/Kids\s*\[([^\]]*)\]', body)
        if kids:
            for kid in re.finditer(rb'(\d+) 0 R', kids.group(1)):
                walk(int(kid.group(1)))

    if root is not None:
        walk(root)
    if not pages:
        # Every page of the reference uses the same paper: take any MediaBox.
        box = re.search(rb'/MediaBox\s*\[([^\]]*)\]', data)
        if box:
            values = [float(value) for value in box.group(1).split()]
            pages.append((0, values[3] - values[1]))
    return pages


def pdf_outline(objects, pages):
    """(title, depth, 1-based page number) of the /Outlines tree, in pre-order."""
    root = None
    for body in objects.values():
        if b'/Type/Catalog' in body:
            reference = re.search(rb'/Outlines (\d+) 0 R', body)
            if reference:
                root = objects.get(int(reference.group(1)))
    if root is None:
        return []
    numbers = page_numbers(objects, pages)
    entries = []

    def walk(body, depth):
        while body is not None:
            title = re.search(rb'/Title\s*(<[0-9A-Fa-f\s]*>|\([^)]*\))', body)
            if title and title.group(1).startswith(b'<'):
                text = pdf_string(bytes.fromhex(title.group(1)[1:-1].decode('ascii')))
            elif title:
                text = pdf_string(title.group(1)[1:-1])
            else:
                text = ''
            page = 0
            destination = re.search(rb'/Dest\s*\[\s*(\d+) 0 R', body)
            if destination:
                page = numbers.get(int(destination.group(1)), 0)
            entries.append((text, depth, page))
            first = re.search(rb'/First (\d+) 0 R', body)
            if first:
                walk(objects.get(int(first.group(1))), depth + 1)
            following = re.search(rb'/Next (\d+) 0 R', body)
            body = objects.get(int(following.group(1))) if following else None

    first = re.search(rb'/First (\d+) 0 R', root)
    if first:
        walk(objects.get(int(first.group(1))), 0)
    return entries


def page_numbers(objects, pages):
    """Page object number to 1-based page number."""
    return {number: index + 1 for index, (number, _) in enumerate(pages)}


def pdf_links(objects, pages):
    """(1-based page, x, y, width, height, target) of every link annotation."""
    heights = dict(pages)
    numbers = page_numbers(objects, pages)
    links = []
    for page_number, page_body in ((number, objects[number]) for number in heights):
        annots = re.search(rb'/Annots\s*\[([^\]]*)\]', page_body)
        if not annots:
            continue
        for reference in re.finditer(rb'(\d+) 0 R', annots.group(1)):
            body = objects.get(int(reference.group(1)), b'')
            if b'/Subtype/Link' not in body:
                continue
            rect = re.search(rb'/Rect\s*\[([^\]]*)\]', body)
            if not rect:
                continue
            x0, y0, x1, y1 = (float(value) for value in rect.group(1).split())
            height = heights[page_number]
            uri = re.search(rb'/URI\s*(\([^)]*\)|<[0-9A-Fa-f\s]*>)', body)
            if uri:
                raw = uri.group(1)
                text = pdf_string(raw[1:-1] if raw.startswith(b'(') else
                                  bytes.fromhex(raw[1:-1].decode('ascii')))
                # The PDF export of an internal text link writes the action
                # without an address; the package resolves the page itself.
                target = ('uri', text) if text else ('page', 0)
            elif b'/Dest' in body:
                target = ('page', 0)
            else:
                target = ('none', 0)
            links.append((numbers.get(page_number, 0), x0 * 25.4 / 72, (height - y1) * 25.4 / 72,
                          (x1 - x0) * 25.4 / 72, (y1 - y0) * 25.4 / 72, target))
    return links


def same_target(first, second):
    if first[0] != second[0]:
        return False
    # The page of an internal link is resolved in the OFD package; the PDF
    # reference is only compared by the kind of the link.
    return first[0] != 'uri' or first[1] == second[1]


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    package, reference = sys.argv[1:3]

    with zipfile.ZipFile(package) as archive:
        document = read_part(archive, 'Doc_0/Document.xml')
        outline = ofd_outline(document)
        links = ofd_links(archive, document)

    data = open(reference, 'rb').read()
    objects = pdf_objects(data)
    pages = pdf_pages(objects, data)
    reference_outline = pdf_outline(objects, pages)
    reference_links = pdf_links(objects, pages)

    print(f'outline: ofd {len(outline)} entries, pdf {len(reference_outline)} entries')
    for index in range(max(len(outline), len(reference_outline))):
        ofd_entry = outline[index] if index < len(outline) else None
        pdf_entry = reference_outline[index] if index < len(reference_outline) else None
        print(f'  [{index}] ofd {ofd_entry} | pdf {pdf_entry}')
        expect(ofd_entry is not None and pdf_entry is not None
               and ofd_entry[0] == pdf_entry[0] and ofd_entry[1] == pdf_entry[1]
               and ofd_entry[2] == pdf_entry[2],
               f'outline entry {index} differs: ofd {ofd_entry}, pdf {pdf_entry}')

    print(f'links: ofd {len(links)}, pdf {len(reference_links)}')
    unmatched = list(links)
    for reference_link in reference_links:
        match = None
        for ofd_link in unmatched:
            if ofd_link[0] == reference_link[0] and same_target(ofd_link[5], reference_link[5]) \
                    and ofd_link[1] <= reference_link[1] + TOLERANCE_MM \
                    and ofd_link[2] <= reference_link[2] + TOLERANCE_MM \
                    and ofd_link[1] + ofd_link[3] + TOLERANCE_MM \
                    >= reference_link[1] + reference_link[3] \
                    and ofd_link[2] + ofd_link[4] + TOLERANCE_MM \
                    >= reference_link[2] + reference_link[4]:
                match = ofd_link
                break
        if match is None:
            expect(False, f'the package has no link area for the PDF link {reference_link}')
            print(f'  MISSING ofd area for pdf {reference_link}')
            continue
        unmatched.remove(match)
        delta = max(abs(match[1] - reference_link[1]), abs(match[2] - reference_link[2]),
                    abs((match[1] + match[3]) - (reference_link[1] + reference_link[3])),
                    abs((match[2] + match[4]) - (reference_link[2] + reference_link[4])))
        print(f'  page {match[0]} {match[5][0]} ofd {match[1]:.2f} {match[2]:.2f} '
              f'{match[3]:.2f} {match[4]:.2f} | pdf {reference_link[1]:.2f} '
              f'{reference_link[2]:.2f} {reference_link[3]:.2f} {reference_link[4]:.2f} '
              f'| delta {delta:.2f} mm')
    for ofd_link in unmatched:
        print(f'  only in the package: page {ofd_link[0]} {ofd_link[5]} '
              f'{ofd_link[1]:.2f} {ofd_link[2]:.2f} {ofd_link[3]:.2f} {ofd_link[4]:.2f}')

    if FAILURES:
        for failure in FAILURES:
            print(f'FAILED: {failure}')
        return 1
    print('navigation of the package and of the PDF export agree')
    return 0


if __name__ == '__main__':
    sys.exit(main())
