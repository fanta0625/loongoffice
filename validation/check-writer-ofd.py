#!/usr/bin/env python3
"""Checks an OFD package of the Writer acceptance document against a reference.

    check-writer-ofd.py <exported.ofd> <reference.pdf> [--rows N]

Prints the page count, the paper size of every page, the objects of every page,
the header and footer of every page and the row sequence of the table that
breaks across pages.  The reference is the native PDF export of the same
document: its MediaBox gives the expected size and orientation of every page.
"""
import re
import subprocess
import sys
import zipfile


def ofd_pages(path):
    with zipfile.ZipFile(path) as archive:
        names = sorted((n for n in archive.namelist() if n.endswith('Content.xml')),
                       key=lambda n: int(re.search(r'Page_(\d+)/', n).group(1)))
        return [archive.read(name).decode('utf-8') for name in names]


def pdf_boxes(path, count):
    info = subprocess.run(['pdfinfo', '-f', '1', '-l', str(count), '-box', path],
                          capture_output=True, text=True, check=True).stdout
    boxes = []
    for line in info.splitlines():
        match = re.search(r'MediaBox:\s*([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)', line)
        if match:
            x0, y0, x1, y1 = (float(value) for value in match.groups())
            boxes.append((round((x1 - x0) * 25.4 / 72, 2), round((y1 - y0) * 25.4 / 72, 2)))
    return boxes


def main():
    exported, reference = sys.argv[1:3]
    expected_rows = int(sys.argv[3]) if len(sys.argv) > 3 else 0
    contents = ofd_pages(exported)
    print(f'pages: {len(contents)}')
    boxes = pdf_boxes(reference, len(contents))
    print(f'PDF pages: {len(boxes)}')
    sizes_match = len(contents) == len(boxes)
    texts_by_page = []
    for index, content in enumerate(contents):
        box = [float(value) for value in
               re.search(r'PhysicalBox>([^<]+)', content).group(1).split()]
        counts = {kind: content.count(f'<ofd:{kind} ')
                  for kind in ('TextObject', 'PathObject', 'ImageObject')}
        texts = re.findall(r'<ofd:TextCode[^>]*>([^<]*)</ofd:TextCode>', content)
        texts_by_page.append(texts)
        if index < len(boxes):
            same = (abs(box[2] - boxes[index][0]) <= 0.35
                    and abs(box[3] - boxes[index][1]) <= 0.35)
            sizes_match = sizes_match and same
            orientation = 'portrait' if box[3] > box[2] else 'landscape'
            print(f'  page {index + 1}: {box[2]:.2f} x {box[3]:.2f} mm ({orientation}), '
                  f'PDF {boxes[index][0]:.2f} x {boxes[index][1]:.2f} mm, '
                  f'{"same" if same else "DIFFERENT"}; text {counts["TextObject"]}, '
                  f'path {counts["PathObject"]}, image {counts["ImageObject"]}')
    print('page count and per page size match the PDF:', sizes_match)

    page_count = len(contents)
    header_ok = True
    footer_ok = True
    seen_rows = []
    for index, texts in enumerate(texts_by_page):
        headers = [t for t in texts if t.startswith('Writer OFD export acceptance - header')]
        header_ok = header_ok and len(headers) == 1
        numbers = [t.strip() for t in texts if t.strip().isdigit()]
        page_number = numbers[-2] if len(numbers) > 1 else None
        footer_ok = footer_ok and page_number == str(index + 1)
        rows = sorted({int(m.group(1)) for t in texts for m in [re.search(r'Row (\d+):', t)] if m})
        seen_rows.extend(rows)
        print(f'  page {index + 1}: header {len(headers)}, '
              f'footer page number {page_number} of {numbers[-1] if numbers else "-"}, '
              f'table rows {rows[0] if rows else "-"}..{rows[-1] if rows else "-"} ({len(rows)})')
    print('header on every page:', header_ok)
    print('footer page number on every page:', footer_ok)
    print('table rows:', len(seen_rows), 'from', min(seen_rows) if seen_rows else '-',
          'to', max(seen_rows) if seen_rows else '-',
          'without gaps:', seen_rows == list(range(1, len(seen_rows) + 1)))
    if expected_rows:
        print(f'expected rows: {expected_rows}, complete: {seen_rows == list(range(1, expected_rows + 1))}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
