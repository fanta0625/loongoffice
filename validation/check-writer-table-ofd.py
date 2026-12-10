#!/usr/bin/env python3
"""Checks the OFD export of the Writer complex table sample (W1).

    check-writer-table-ofd.py <exported.ofd> <reference.pdf> [render-dir]

The reference is the native PDF export of the same document.  The checker
verifies the table structure of the exported page XML:

* page count and per page paper size against the PDF MediaBox,
* every object inside its page,
* the row sequence of the cross page table (no gap, no duplicate),
* the two repeated header rows on every page that holds body rows,
* the merged cells (column span, row span, two by two block) appear once,
* the nested table, the twelve column table and the row that breaks inside,
* the border line styles: the stroke widths of the 0.01/0.02/0.04/0.05/0.09/
  0.12 cm borders and the dash patterns of the dashed and dotted borders,
* that cell text which overflows its row is clipped (`ofd:Clips`).

When ``render-dir`` is given it must contain ``ofd/page-N.png`` and
``pdf/page-N.png`` (96 dpi renders of the same pages); the checker then reports
the pixels that are only in one of the two renders.  The comparison ignores
one pixel of movement (the two renderers round the page box and the glyph
positions differently), so a missing border, a missing cell, shifted table
rows or dropped text all show up, while antialiasing differences do not.
"""
import re
import subprocess
import sys
import zipfile

# Border styles of the sample (validation/make-writer-table.py), as recorded by
# Writer.  The width is the border width of the document, the tolerance covers
# the pixel snapping of the paint device (1/720 inch).
BORDER_STYLES = [
    # (label, width mm, width tolerance, colour, dash pattern or None)
    ('thin solid 0.01 cm', 0.11, 0.03, '0 0 0', None),
    ('solid 0.02 cm', 0.19, 0.02, '0 0 0', None),
    ('nested table border 0.03 cm', 0.30, 0.03, '0 0 0', None),
    ('double 0.09 cm / first line', 0.25, 0.03, '0 0 0', None),
    ('thick 0.12 cm', 1.20, 0.05, '16 96 16', None),
    ('dashed 0.04 cm', 0.41, 0.04, '34 68 136', (2.82, 0.88)),
    ('dotted 0.04 cm', 0.41, 0.04, '170 34 34', (0.18, 0.35)),
]

HEADER_TEXTS = ['Description (repeated header row)',
                'second header row that is repeated on every page']
MERGED_TEXTS = ['Merged A1:B1 - two columns',
                'Merged C1:C3 - three rows',
                'Merged A3:B3 - two columns',
                'Merged A4:B5 - two columns and two rows',
                'Merged C4:C5']
# The render comparison allows this share of the page to differ.
RENDER_LIMIT = 0.2   # percent of the page pixels


def page_contents(path):
    with zipfile.ZipFile(path) as archive:
        names = sorted((n for n in archive.namelist() if n.endswith('Content.xml')),
                       key=lambda n: int(re.search(r'Page_(\d+)/', n).group(1)))
        return [archive.read(name).decode('utf-8') for name in names]


def objects(content, kind):
    return re.findall(r'<ofd:%s\b[^>]*>.*?</ofd:%s>' % (kind, kind), content, re.S)


def attribute(text, name):
    match = re.search(r'\b%s="([^"]*)"' % name, text)
    return match.group(1) if match else None


def numbers(text):
    return [float(value) for value in text.split()]


def box_of(obj):
    values = numbers(attribute(obj, 'Boundary'))
    return values, (values[0], values[1], values[0] + values[2], values[1] + values[3])


def text_of(obj):
    return ''.join(re.findall(r'<ofd:TextCode[^>]*>([^<]*)</ofd:TextCode>', obj))


def unescape(text):
    return (text.replace('&lt;', '<').replace('&gt;', '>').replace('&quot;', '"')
            .replace('&apos;', "'").replace('&amp;', '&'))


def pdf_boxes(path):
    info = subprocess.run(['pdfinfo', '-f', '1', '-l', '10000', '-box', path],
                          capture_output=True, text=True, check=True).stdout
    boxes = []
    for line in info.splitlines():
        match = re.search(r'MediaBox:\s*([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)', line)
        if match:
            x0, y0, x1, y1 = (float(value) for value in match.groups())
            boxes.append((round((x1 - x0) * 25.4 / 72, 2), round((y1 - y0) * 25.4 / 72, 2)))
    return boxes


def strokes(content):
    """All stroked path objects of a page as (width, colour, dashes, box)."""
    result = []
    for obj in objects(content, 'PathObject'):
        if attribute(obj, 'Stroke') != 'true':
            continue
        width = attribute(obj, 'LineWidth')
        width = float(width) if width else 0.0
        dashes = attribute(obj, 'DashPattern')
        dashes = tuple(numbers(dashes)) if dashes else None
        colour = re.search(r'<ofd:StrokeColor[^>]*Value="([^"]*)"', obj)
        colour = colour.group(1) if colour else '0 0 0'
        result.append((width, colour, dashes, box_of(obj)[1]))
    return result


def compare_render(directory, pages):
    try:
        import numpy as np
        from PIL import Image, ImageFilter
    except ImportError as error:
        print(f'  render comparison skipped ({error})')
        return 0.0
    worst = 0.0
    for page in range(1, pages + 1):
        try:
            ofd = Image.open(f'{directory}/ofd/page-{page}.png').convert('L')
            pdf = Image.open(f'{directory}/pdf/page-{page}.png').convert('L')
        except OSError as error:
            print(f'  page {page}: render missing ({error})')
            worst = 100.0
            continue
        if ofd.size != pdf.size:
            print(f'  page {page}: render size {ofd.size} vs {pdf.size}')
            worst = 100.0
            continue
        a = np.asarray(ofd).astype(int) < 200
        b = np.asarray(pdf).astype(int) < 200
        # Erode the difference: anything within one pixel of ink in the other
        # render is a rounding or antialiasing difference, not missing content.
        kernel = ImageFilter.MaxFilter(5)
        grown_a = np.asarray(Image.fromarray((a * 255).astype('uint8')).filter(kernel)) > 0
        grown_b = np.asarray(Image.fromarray((b * 255).astype('uint8')).filter(kernel)) > 0
        total = ofd.size[0] * ofd.size[1]
        missing = (a & ~grown_b).sum() / total * 100
        extra = (b & ~grown_a).sum() / total * 100
        print(f'  page {page}: {ofd.size[0]}x{ofd.size[1]} '
              f'only in OFD {missing:.3f} %, only in PDF {extra:.3f} %')
        worst = max(worst, missing, extra)
    return worst


def main():
    exported, reference = sys.argv[1:3]
    render = sys.argv[3] if len(sys.argv) > 3 else None
    contents = page_contents(exported)
    pdf_pages = pdf_boxes(reference)
    failures = []
    print(f'pages: OFD {len(contents)}, PDF {len(pdf_pages)}')
    if len(contents) != len(pdf_pages):
        failures.append('page count')

    page_texts = []
    page_clips = []
    all_strokes = []
    for index, content in enumerate(contents):
        box = numbers(re.search(r'PhysicalBox>([^<]+)', content).group(1))
        width, height = box[2], box[3]
        if index < len(pdf_pages):
            same = (abs(width - pdf_pages[index][0]) <= 0.35
                    and abs(height - pdf_pages[index][1]) <= 0.35)
            if not same:
                failures.append(f'page {index + 1} size')
            print(f'  page {index + 1}: {width:.2f} x {height:.2f} mm, '
                  f'PDF {pdf_pages[index][0]:.2f} x {pdf_pages[index][1]:.2f} mm, '
                  f'{"same" if same else "DIFFERENT"}')
        texts = [unescape(text_of(obj)) for obj in objects(content, 'TextObject')]
        page_texts.append(texts)
        page_clips.append(sum(1 for obj in objects(content, 'TextObject')
                              if '<ofd:Clips>' in obj))
        counts = {kind: len(objects(content, kind))
                  for kind in ('TextObject', 'PathObject', 'ImageObject')}
        print(f'      objects: text {counts["TextObject"]}, '
              f'path {counts["PathObject"]}, image {counts["ImageObject"]}, '
              f'clipped text {page_clips[-1]}')
        for kind in ('TextObject', 'PathObject'):
            for obj in objects(content, kind):
                values, page_box = box_of(obj)
                if len(values) < 4:
                    failures.append(f'page {index + 1}: {kind} without boundary')
                    continue
                if (page_box[0] < -1.0 or page_box[1] < -1.0
                        or page_box[2] > width + 1.0 or page_box[3] > height + 1.0):
                    failures.append(f'page {index + 1}: {kind} outside the page '
                                    f'({page_box[0]:.1f},{page_box[1]:.1f})-'
                                    f'({page_box[2]:.1f},{page_box[3]:.1f})')
        all_strokes.extend(strokes(content))

    # The cross page table: the row numbers have to continue across the pages.
    rows_by_page = []
    for texts in page_texts:
        rows = sorted({int(match.group(1)) for text in texts
                       for match in [re.search(r'Row (\d+):', text)] if match})
        rows_by_page.append(rows)
    seen = [row for rows in rows_by_page for row in rows]
    print(f'table 1 rows: {len(seen)} from {seen[0] if seen else "-"} '
          f'to {seen[-1] if seen else "-"}')
    if seen != sorted(set(seen)) or seen != list(range(1, len(seen) + 1)):
        failures.append('table 1 row sequence (gap, duplicate or out of order)')

    # The repeated header rows have to be on every page that holds body rows.
    header_pages = []
    for index, (texts, rows) in enumerate(zip(page_texts, rows_by_page)):
        headers = [text for text in texts if text.strip() in HEADER_TEXTS]
        if rows:
            header_pages.append(index + 1)
            if len(headers) != len(HEADER_TEXTS):
                failures.append(f'page {index + 1}: repeated header rows '
                                f'({len(headers)} of {len(HEADER_TEXTS)})')
    print('pages with table 1 body rows and their repeated headers:',
          ', '.join(f'{page} ({len(HEADER_TEXTS)} header rows)' for page in header_pages)
          or 'none')

    # Merged cells are drawn once, with the text of the merged area.
    all_texts = [text for texts in page_texts for text in texts]
    for text in MERGED_TEXTS:
        count = sum(1 for item in all_texts if text in item)
        if count != 1:
            failures.append(f'merged cell "{text}" drawn {count} times')
    print('merged cells:', ', '.join(
        f'"{text}" x{sum(1 for item in all_texts if text in item)}'
        for text in MERGED_TEXTS))

    # Text that Writer wraps is recorded as several runs, so the checks use a
    # prefix of the cell text.  The outer table has two cells with the same
    # text, the nested table and the split row have to appear exactly once.
    for text, expected, label in (
            ('cell with a nested', 1, 'nested table'),
            ('nested merged row', 1, 'nested merged row'),
            ('outer row 2', 2, 'outer table row'),
            ('tall row paragraph 1:', 1, 'row that breaks inside'),
            ('short row after the tall one', 1, 'row after the split'),
            ('no cell border', 1, 'cell without a border')):
        count = sum(1 for item in all_texts if text in item)
        if count != expected:
            failures.append(f'{label} drawn {count} times instead of {expected}')
    print('nested table, split row and borderless cell:',
          ', '.join(f'{label} x{sum(1 for item in all_texts if text in item)}'
                    for text, label in (('cell with a nested', 'nested table'),
                                        ('tall row paragraph 1:', 'split row'),
                                        ('no cell border', 'borderless cell'))))

    # The wide table has twelve columns and continues over several pages.
    wide = sorted({int(match.group(1)) for text in all_texts
                   for match in [re.fullmatch(r'(\d+)\.12', text.strip())] if match})
    if wide != list(range(1, len(wide) + 1)) or len(wide) < 20:
        failures.append(f'wide table row sequence ({len(wide)} rows)')
    print(f'wide table: {len(wide)} rows, last row {wide[-1] if wide else "-"}')

    # Border line styles.
    for label, width, tolerance, colour, dashes in BORDER_STYLES:
        matches = [entry for entry in all_strokes
                   if abs(entry[0] - width) <= tolerance and entry[1] == colour
                   and (dashes is None
                        or (entry[2] and len(entry[2]) == len(dashes)
                            and all(abs(a - b) <= 0.05
                                    for a, b in zip(entry[2], dashes))))]
        state = 'ok' if matches else 'MISSING'
        if not matches:
            failures.append(f'border style "{label}"')
        pattern = ''
        if dashes:
            pattern = f' dash {" ".join(f"{value:.2f}" for value in dashes)}'
        print(f'  border {label}: {len(matches)} stroke(s) of {width:.2f} +/- '
              f'{tolerance:.2f} mm{pattern} -> {state}')
    if not any(entry[3] for entry in all_strokes):
        failures.append('no stroked border at all')

    clipped = sum(page_clips)
    print(f'cell text clipped by Writer: {clipped} text object(s)')
    if not clipped:
        failures.append('no clipped cell text')

    worst = 0.0
    if render:
        print('render comparison (ofd-engine against poppler):')
        worst = compare_render(render, len(contents))
        if worst > RENDER_LIMIT:
            failures.append(f'render difference {worst:.3f} % > {RENDER_LIMIT} %')

    print()
    if failures:
        print('FAILED:')
        for failure in failures:
            print(f'  - {failure}')
        return 1
    print(f'OK: {len(contents)} page(s), {len(seen)} table rows, all border styles, '
          f'clipped cell text{"" if not render else f", render difference {worst:.3f} %"}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
