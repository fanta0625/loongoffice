#!/usr/bin/env python3
"""Checks the page structure of the Writer OFD export (W2).

    check-writer-pages-ofd.py <exported.ofd> <reference.pdf> [render-dir]

The reference is the native PDF export of the same document
(validation/make-writer-pages.py).  The checker compares the two exports page by
page and verifies the structure the sample asks for:

* page count and page order: the OFD has one page more than the default PDF
  export, because the PDF export drops the empty page that Writer inserts for a
  page style that only starts on right pages, while the OFD export keeps it
  (``IsSkipEmptyPages=false``).  A PDF exported with ``IsSkipEmptyPages=false``
  has the same pages as the OFD, so the checker accepts both: pages are compared
  one to one when the PDF has the empty page as well,
* the paper size and orientation of every page (``PhysicalBox`` against the PDF
  ``MediaBox``; a PDF page without a ``MediaBox`` fails) and the size of the
  empty page (Writer reports the size of the *next* page for an empty page,
  because that is what ``SwViewShell::GetPageSize()`` does),
* the header and the footer of every page: the page style's first page, left
  page and right page variants (including a plain right page that is neither
  the first page of the style run nor a right-only page style), their position
  against the PDF word boxes and the page number field of the footer,
* the left text edge of every page, which follows the margins of the page style
  and the mirrored left/right margins of the main page style,
* the page of every body marker (``MARKER_PAGES``): the marker is on its page
  and on no other page, and the reference PDF carries the same marker on the
  page the exports are mapped to,
* the two column section: the column break that starts the second column, the
  column pitch of the page, the vertical column separator and the order of the
  section paragraphs,
* that the empty page carries no object at all,
* the first/last page flags the export passes to the module's ``render()``.  The
  acceptance run exports with ``LO_OFD_DEBUG=1`` and passes the debug log with
  ``--export-log``; the checker then requires one ``render page`` line per page,
  the first page with ``first=true`` and ``last=false``, the last page with
  ``first=false`` and ``last=true`` and every other page with both false.  An
  export with a wrong flag (for example ``IsLastPage`` never set) fails.

When ``render-dir`` is given it must contain ``ofd/page-N.png`` and
``pdf/page-N.png`` (96 dpi renders of the same pages); the checker then reports
the pixels that are only in one of the two renders on the pages both exports
share.  The comparison ignores one pixel of movement (the two renderers round
the page box and the glyph positions differently), so a missing header, a
shifted column or a wrong paper size shows up while antialiasing differences do
not.
"""
import argparse
import re
import subprocess
import sys
import zipfile

# The pages of the sample, in the order Writer lays them out:
#   label, width mm, height mm, header token, footer token, left text edge mm,
#   empty page
EXPECTED_PAGES = [
    ('A4 portrait', 210.0, 297.0, 'HEADER-FIRST', 'FOOTER-FIRST', 25.0, False),
    ('A4 portrait', 210.0, 297.0, 'HEADER-L', 'FOOTER-L', 20.0, False),
    ('A4 landscape', 297.0, 210.0, 'HEADER-LAND', 'FOOTER-LAND', 25.0, False),
    ('A5 portrait', 148.0, 210.0, 'HEADER-A5', 'FOOTER-A5', 12.0, False),
    ('A3 landscape', 420.0, 297.0, 'HEADER-A3', 'FOOTER-A3', 30.0, False),
    ('A5 portrait', 148.0, 210.0, None, None, None, True),
    ('A5 portrait', 148.0, 210.0, 'HEADER-RIGHTONLY', 'FOOTER-RIGHTONLY', 12.0, False),
    ('A5 portrait', 148.0, 210.0, 'HEADER-LEFTONLY', 'FOOTER-LEFTONLY', 12.0, False),
    ('A4 portrait', 210.0, 297.0, 'HEADER-COL2', 'FOOTER-COL2', 25.0, False),
    ('A4 portrait', 210.0, 297.0, 'HEADER-FIRST', 'FOOTER-FIRST', 20.0, False),
    # A plain right page of the main mirrored page style: not the first page of
    # the style run and not a right-only page style, so the header/footer are
    # the right variants and the mirrored margins put the body at 2.5 cm.
    ('A4 portrait', 210.0, 297.0, 'HEADER-R', 'FOOTER-R', 25.0, False),
]

# The single word markers of the body, in the order they appear in the document.
BODY_MARKERS = ['MARK-P1', 'MARK-P2', 'MARK-LAND', 'LAND-FILLER', 'MARK-A5',
                'MARK-A3', 'MARK-RIGHTONLY', 'MARK-LEFTONLY', 'MARK-COLS', 'MARK-END',
                'MARK-RIGHT']

# The page every body marker belongs to (1 based, the page list above).  A
# marker that moves to another page fails, even when the page count is right.
MARKER_PAGES = {
    'MARK-P1': 1,
    'MARK-P2': 2,
    'MARK-LAND': 3,
    'LAND-FILLER': 3,
    'MARK-A5': 4,
    'MARK-A3': 5,
    'MARK-RIGHTONLY': 7,
    'MARK-LEFTONLY': 8,
    'MARK-COLS': 9,
    'MARK-END': 10,
    'MARK-RIGHT': 11,
}

# The two column pages: page index (1 based), paragraph marker, number of
# paragraphs, column gap in mm, left text edge in mm, text width in mm.  The
# section of the sample has two columns with a 1 cm gap, the page style at the
# end of the sample has its own two columns with an 0.8 cm gap.
COLUMN_PAGES = [
    (2, 'COL', 20, 10.0, 20.0, 165.0),
    (9, 'PCOL', 6, 8.0, 25.0, 165.0),
]

SIZE_TOLERANCE = 0.05     # mm, page box of the two exports (PDF boxes are exact
                          # to 0.004 mm, Writer rounds the twip page size to 1/100 mm)
POSITION_TOLERANCE = 0.8   # mm, header/footer/marker position against the PDF
MARGIN_TOLERANCE = 0.7    # mm, left text edge against the margins of the sample
RENDER_LIMIT = 0.2        # percent of the page pixels that may differ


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


def unescape(text):
    return (text.replace('&lt;', '<').replace('&gt;', '>').replace('&quot;', '"')
            .replace('&apos;', "'").replace('&amp;', '&'))


def text_objects(content):
    """All text objects of a page as (text, (x, y, width, height), centre y)."""
    result = []
    for obj in objects(content, 'TextObject'):
        boundary = numbers(attribute(obj, 'Boundary') or '')
        if len(boundary) < 4:
            continue
        text = unescape(''.join(
            re.findall(r'<ofd:TextCode[^>]*>([^<]*)</ofd:TextCode>', obj)))
        result.append((text, boundary))
    return result


def path_objects(content):
    result = []
    for obj in objects(content, 'PathObject'):
        boundary = numbers(attribute(obj, 'Boundary') or '')
        if len(boundary) >= 4:
            result.append(boundary)
    return result


def find_object(texts, token):
    """The text object whose run starts with the token."""
    for text, boundary in texts:
        if text.strip().startswith(token):
            return text, boundary
    return None


def find_footer_number(texts, height):
    """The page number of the footer: a digit-only run in the bottom fifth."""
    for text, boundary in reversed(texts):
        if text.strip().isdigit() and boundary[1] > height * 0.8:
            return text.strip(), boundary
    return None, None


def pdf_pages(path):
    """Word boxes of every page of the PDF in mm: [[(text, (x0, y0, x1, y1))]]."""
    info = subprocess.run(['pdfinfo', '-f', '1', '-l', '10000', '-box', path],
                          capture_output=True, text=True, check=True).stdout
    count = int(re.search(r'^Pages:\s+(\d+)', info, re.M).group(1))
    pages = []
    for page in range(1, count + 1):
        html = subprocess.run(['pdftotext', '-bbox', '-f', str(page), '-l', str(page),
                               path, '-'],
                              capture_output=True, text=True, check=True).stdout
        words = []
        for match in re.finditer(r'<word xMin="([-\d.]+)" yMin="([-\d.]+)" '
                                 r'xMax="([-\d.]+)" yMax="([-\d.]+)">(.*?)</word>',
                                 html, re.S):
            x0, y0, x1, y1 = (float(value) * 25.4 / 72 for value in match.groups()[:4])
            words.append((unescape(match.group(5)), (x0, y0, x1, y1)))
        pages.append(words)
    return pages


def pdf_word(words, token):
    for text, box in words:
        if text == token:
            return box
    return None


def check_export_flags(path, pages):
    """Checks the first/last page flags the export passed to render().

    The export writes one line per rendered page when ``LO_OFD_DEBUG`` is set:

        ofd-export: render page 1/11 (renderer 0), first=true, last=false

    The notes pass of a presentation appends `` (notes)`` and is ignored: the
    sample is a text document and has no notes pass.
    """
    failures = []
    try:
        with open(path, encoding='utf-8', errors='replace') as stream:
            lines = stream.readlines()
    except OSError as error:
        return [f'export log {path} is not readable ({error})']
    calls = []
    pattern = re.compile(r'^ofd-export: render page (\d+)/(\d+) '
                         r'\(renderer \d+\), first=(true|false), last=(true|false)')
    for line in lines:
        line = line.rstrip('\n')
        if '(notes)' in line:
            continue
        match = pattern.match(line)
        if match:
            calls.append((int(match.group(1)), int(match.group(2)),
                          match.group(3) == 'true', match.group(4) == 'true'))
    print(f'export render flags: {len(calls)} call(s) in {path}')
    if len(calls) != pages:
        failures.append(f'export log: {len(calls)} render call(s) for {pages} page(s)')
        return failures
    if calls[0][1] != pages:
        failures.append(f'export log: the render calls announce {calls[0][1]} page(s) '
                        f'instead of {pages}')
    for index, (page, count, first, last) in enumerate(calls, start=1):
        expected_first = page == 1
        expected_last = page == pages
        print(f'  render {page}/{count}: first={str(first).lower()} '
              f'last={str(last).lower()}')
        if page != index:
            failures.append(f'export log: render call {index} is for page {page}')
        if first != expected_first:
            failures.append(f'export log: page {page} has first={str(first).lower()}, '
                            f'expected {str(expected_first).lower()}')
        if last != expected_last:
            failures.append(f'export log: page {page} has last={str(last).lower()}, '
                            f'expected {str(expected_last).lower()}')
    return failures


def compare_render(directory, mapping):
    try:
        import numpy as np
        from PIL import Image, ImageFilter
    except ImportError as error:
        print(f'  render comparison skipped ({error})')
        return 0.0
    worst = 0.0
    for ofd_page, pdf_page in mapping:
        try:
            ofd = Image.open(f'{directory}/ofd/page-{ofd_page}.png').convert('L')
            pdf = Image.open(f'{directory}/pdf/page-{pdf_page}.png').convert('L')
        except OSError as error:
            print(f'  page {ofd_page}: render missing ({error})')
            worst = 100.0
            continue
        if ofd.size != pdf.size:
            print(f'  page {ofd_page}: render size {ofd.size} vs {pdf.size}')
            worst = 100.0
            continue
        a = np.asarray(ofd).astype(int) < 200
        b = np.asarray(pdf).astype(int) < 200
        # One device pixel of movement is the rounding of the two renderers.
        kernel = ImageFilter.MaxFilter(3)
        grown_a = np.asarray(Image.fromarray((a * 255).astype('uint8')).filter(kernel)) > 0
        grown_b = np.asarray(Image.fromarray((b * 255).astype('uint8')).filter(kernel)) > 0
        total = ofd.size[0] * ofd.size[1]
        missing = (a & ~grown_b).sum() / total * 100
        extra = (b & ~grown_a).sum() / total * 100
        print(f'  page {ofd_page} (PDF page {pdf_page}): {ofd.size[0]}x{ofd.size[1]} '
              f'only in OFD {missing:.3f} %, only in PDF {extra:.3f} %')
        worst = max(worst, missing, extra)
    return worst


def check_marker_pages(page_texts, ofd_to_pdf, reference_pages):
    """The page of every body marker, in the OFD and in the reference PDF.

    ``page_texts`` is the list of ``(text, boundary)`` lists of the OFD pages,
    ``ofd_to_pdf`` maps an OFD page to the PDF page (1 based) and
    ``reference_pages`` holds the PDF words per page.  Returns the failures, the
    markers in document order and the pages every marker was found on.
    """
    failures = []
    seen = []
    marker_pages = {}
    for page_index, texts in enumerate(page_texts, start=1):
        for text, _ in texts:
            for token in BODY_MARKERS:
                # A whole word match: MARK-RIGHT must not match MARK-RIGHTONLY.
                if re.search(r'(?<![\w-])' + re.escape(token) + r'(?![\w-])', text):
                    marker_pages.setdefault(token, []).append(page_index)
                    if token not in seen:
                        seen.append(token)
    if seen != BODY_MARKERS:
        failures.append(f'body marker order {seen} != {BODY_MARKERS}')
    for token, page in MARKER_PAGES.items():
        pages = marker_pages.get(token, [])
        if not pages:
            failures.append(f'body marker {token} missing')
        elif pages != [page]:
            failures.append(f'body marker {token} on page(s) {pages} instead of {page}')
    # The reference PDF has to carry the same marker on the mapped page, so a
    # marker that only exists in the OFD (or a lost paragraph in the PDF) fails.
    for token, page in MARKER_PAGES.items():
        if page not in ofd_to_pdf or ofd_to_pdf[page] > len(reference_pages):
            continue
        words = reference_pages[ofd_to_pdf[page] - 1]
        if not pdf_word(words, token):
            failures.append(f'the PDF page {ofd_to_pdf[page]} does not carry the '
                            f'marker {token}')
    return failures, seen, marker_pages


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('ofd')
    parser.add_argument('pdf')
    parser.add_argument('render', nargs='?',
                        help='directory with ofd/page-N.png and pdf/page-N.png')
    parser.add_argument('--export-log',
                        help='LO_OFD_DEBUG=1 log of the export, to check the '
                             'first/last page flags of the render calls')
    args = parser.parse_args()
    exported, reference, render = args.ofd, args.pdf, args.render
    contents = page_contents(exported)
    reference_pages = pdf_pages(reference)
    failures = []

    print(f'pages: OFD {len(contents)}, PDF {len(reference_pages)}, '
          f'expected {len(EXPECTED_PAGES)}')
    if len(contents) != len(EXPECTED_PAGES):
        failures.append(f'OFD page count {len(contents)} != {len(EXPECTED_PAGES)}')
    empty = sum(1 for page in EXPECTED_PAGES if page[6])
    # The default PDF export drops the empty pages (``IsSkipEmptyPages``), a PDF
    # exported with ``IsSkipEmptyPages=false`` keeps them, so it has the same
    # pages as the OFD and the pages are mapped one to one.
    keep_empty = len(reference_pages) == len(EXPECTED_PAGES)
    expected_pdf = len(EXPECTED_PAGES) if keep_empty else len(EXPECTED_PAGES) - empty
    if len(reference_pages) != expected_pdf:
        failures.append(f'PDF page count {len(reference_pages)} != {expected_pdf}')
    print(f'PDF export keeps the empty page: {"yes" if keep_empty else "no"}')

    mapping = []
    pdf_page = 0
    for index, page in enumerate(EXPECTED_PAGES, start=1):
        if not page[6] or keep_empty:
            pdf_page += 1
            if pdf_page <= len(reference_pages):
                mapping.append((index, pdf_page))
    ofd_to_pdf = dict(mapping)

    page_texts = []
    for index, content in enumerate(contents, start=1):
        label, width, height, header, footer, margin, is_empty = EXPECTED_PAGES[index - 1]
        box = numbers(re.search(r'PhysicalBox>([^<]+)', content).group(1))
        texts = text_objects(content)
        page_texts.append(texts)
        paths = path_objects(content)
        print(f'  page {index} ({label}): {box[2]:.2f} x {box[3]:.2f} mm, '
              f'{len(texts)} text object(s), {len(paths)} path object(s)')
        if abs(box[2] - width) > SIZE_TOLERANCE or abs(box[3] - height) > SIZE_TOLERANCE:
            failures.append(f'page {index}: size {box[2]:.2f} x {box[3]:.2f} mm '
                            f'instead of {width} x {height} mm')
        if index in ofd_to_pdf:
            pdf_box = subprocess.run(
                ['pdfinfo', '-f', str(ofd_to_pdf[index]), '-l', str(ofd_to_pdf[index]),
                 '-box', reference], capture_output=True, text=True,
                check=True).stdout
            media = re.search(r'MediaBox:\s*([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)',
                              pdf_box)
            if media:
                x0, y0, x1, y1 = (float(value) for value in media.groups())
                pdf_width = (x1 - x0) * 25.4 / 72
                pdf_height = (y1 - y0) * 25.4 / 72
                if (abs(box[2] - pdf_width) > SIZE_TOLERANCE
                        or abs(box[3] - pdf_height) > SIZE_TOLERANCE):
                    failures.append(f'page {index}: OFD {box[2]:.2f} x {box[3]:.2f} mm, '
                                    f'PDF {pdf_width:.2f} x {pdf_height:.2f} mm')
            else:
                failures.append(f'page {index}: the PDF page has no MediaBox')

        if is_empty:
            if texts or paths or objects(content, 'ImageObject'):
                failures.append(f'page {index}: the empty page is not empty '
                                f'({len(texts)} text, {len(paths)} path object(s))')
            if any(text.strip() for text, _ in texts):
                failures.append(f'page {index}: the empty page carries text')
            continue

        # Header and footer: the expected variant of the page style, at the
        # position the PDF draws it.
        words = reference_pages[ofd_to_pdf[index] - 1] if index in ofd_to_pdf else []
        for kind, token in (('header', header), ('footer', footer)):
            found = find_object(texts, token)
            prefix = 'HEADER-' if kind == 'header' else 'FOOTER-'
            other = [text for text, _ in texts
                     if text.strip().startswith(prefix) and text.strip() != token]
            if not found:
                failures.append(f'page {index}: no {kind} "{token}"')
                continue
            if other:
                failures.append(f'page {index}: unexpected header/footer '
                                f'{sorted(set(other))}')
            text, boundary = found
            expected_box = pdf_word(words, token)
            if expected_box:
                ofd_centre = boundary[1] + boundary[3] / 2
                pdf_centre = (expected_box[1] + expected_box[3]) / 2
                if (abs(boundary[0] - expected_box[0]) > POSITION_TOLERANCE
                        or abs(ofd_centre - pdf_centre) > POSITION_TOLERANCE):
                    failures.append(
                        f'page {index}: {kind} position {boundary[0]:.2f}/'
                        f'{ofd_centre:.2f} mm, PDF {expected_box[0]:.2f}/'
                        f'{pdf_centre:.2f} mm')
                print(f'      {kind}: "{token}" at {boundary[0]:.2f}/'
                      f'{ofd_centre:.2f} mm, PDF {expected_box[0]:.2f}/'
                      f'{pdf_centre:.2f} mm')
            elif index in ofd_to_pdf:
                # The reference PDF draws the same header/footer; a missing one
                # means the page style (or the sample) is wrong.
                failures.append(f'page {index}: the PDF page '
                                f'{ofd_to_pdf[index]} does not carry the {kind} '
                                f'"{token}"')

        # The page number field of the footer counts the physical pages, so it is
        # the page index of the OFD page.
        number, number_box = find_footer_number(texts, height)
        if number != str(index):
            failures.append(f'page {index}: footer page number "{number}"')
        numbers_pdf = [(text, box) for text, box in words
                       if text.isdigit() and box[1] > height * 0.8]
        if number_box and numbers_pdf:
            pdf_box = numbers_pdf[-1][1]
            ofd_centre = number_box[1] + number_box[3] / 2
            pdf_centre = (pdf_box[1] + pdf_box[3]) / 2
            if (abs(number_box[0] - pdf_box[0]) > POSITION_TOLERANCE
                    or abs(ofd_centre - pdf_centre) > POSITION_TOLERANCE):
                failures.append(f'page {index}: page number position '
                                f'{number_box[0]:.2f}/{ofd_centre:.2f} mm, PDF '
                                f'{pdf_box[0]:.2f}/{pdf_centre:.2f} mm')

        # The left text edge of the page follows the margins of its page style.
        marker = next(((text, boundary) for text, boundary in texts
                       if text.strip().startswith(('MARK-', 'LAND-'))), None)
        if not marker:
            failures.append(f'page {index}: no body marker')
        elif margin is not None:
            if abs(marker[1][0] - margin) > MARGIN_TOLERANCE:
                failures.append(f'page {index}: body starts at '
                                f'{marker[1][0]:.2f} mm instead of {margin} mm')
            else:
                print(f'      body left edge {marker[1][0]:.2f} mm '
                      f'(page style margin {margin} mm)')

    # The order of the body markers has to be the document order.
    marker_failures, seen, marker_pages = check_marker_pages(page_texts, ofd_to_pdf,
                                                             reference_pages)
    print('body markers:', ', '.join(f'{token} on page {marker_pages[token][0]}'
                                     for token in seen))
    failures.extend(marker_failures)

    # The first/last page flags the export passed to the module's render().
    if args.export_log:
        failures.extend(check_export_flags(args.export_log, len(contents)))

    # The two column pages: the column break starts the second column at the top,
    # the column pitch follows from the text width and the column gap, and the
    # column separator sits in the middle of the gap.
    for page, prefix, count, gap, margin, text_width in COLUMN_PAGES:
        texts = page_texts[page - 1]
        positions = {}
        for number in range(1, count + 1):
            token = f'{prefix}-{number:02d}'
            found = find_object(texts, token)
            if not found:
                failures.append(f'page {page}: {token} missing')
                continue
            positions[token] = found[1]
        print(f'columns on page {page}: {len(positions)} of {count} paragraphs '
              f'({prefix}, {gap:.1f} mm gap)')
        if len(positions) != count:
            continue
        half = count // 2
        left = [positions[f'{prefix}-{n:02d}'] for n in range(1, half + 1)]
        right = [positions[f'{prefix}-{n:02d}'] for n in range(half + 1, count + 1)]
        if max(box[0] for box in left) >= min(box[0] for box in right):
            failures.append(f'page {page}: the two columns are not separated')
        for box in left:
            if abs(box[0] - margin) > MARGIN_TOLERANCE:
                failures.append(f'page {page}: the first column starts at '
                                f'{box[0]:.2f} mm instead of {margin} mm')
                break
        pitch = right[0][0] - left[0][0]
        expected_pitch = (text_width + gap) / 2
        print(f'  column pitch {pitch:.2f} mm (expected {expected_pitch:.2f} mm for a '
              f'{text_width:.1f} mm text area and a {gap:.1f} mm gap)')
        if abs(pitch - expected_pitch) > POSITION_TOLERANCE:
            failures.append(f'page {page}: column pitch {pitch:.2f} mm != '
                            f'{expected_pitch:.2f} mm')
        # The column break moves the second half of the paragraphs to the top of
        # the second column, not below the last paragraph of the first one.
        print(f'  {prefix}-01 at y {left[0][1]:.2f} mm, {prefix}-{half:02d} at y '
              f'{left[-1][1]:.2f} mm, {prefix}-{half + 1:02d} at y {right[0][1]:.2f} mm')
        if right[0][1] > left[0][1] + 2.0 or right[0][1] >= left[-1][1]:
            failures.append(f'page {page}: the column break does not start the second '
                            f'column at its top')
        for column in (left, right):
            tops = [box[1] for box in column]
            if tops != sorted(tops):
                failures.append(f'page {page}: the paragraphs of a column are out of '
                                f'order')

        # Column separator: a vertical bar in the middle of the gap.
        separator = [box for box in path_objects(contents[page - 1])
                     if box[2] < 1.0 and box[3] > 10.0]
        if not separator:
            failures.append(f'page {page}: no column separator')
        else:
            centre = separator[0][0] + separator[0][2] / 2
            expected_centre = margin + (text_width - gap) / 2 + gap / 2
            print(f'  column separator at {centre:.2f} mm '
                  f'(expected {expected_centre:.2f} mm), height {separator[0][3]:.2f} mm')
            if abs(centre - expected_centre) > POSITION_TOLERANCE:
                failures.append(f'page {page}: column separator at {centre:.2f} mm != '
                                f'{expected_centre:.2f} mm')

        # The PDF draws the same columns.
        if page in ofd_to_pdf:
            words = reference_pages[ofd_to_pdf[page] - 1]
            for token in (f'{prefix}-01', f'{prefix}-{half + 1:02d}',
                          f'{prefix}-{count:02d}'):
                pdf_box = pdf_word(words, token)
                if not pdf_box:
                    failures.append(f'page {page}: {token} missing in the PDF')
                    continue
                centre = positions[token][1] + positions[token][3] / 2
                pdf_centre = (pdf_box[1] + pdf_box[3]) / 2
                if (abs(positions[token][0] - pdf_box[0]) > POSITION_TOLERANCE
                        or abs(centre - pdf_centre) > POSITION_TOLERANCE):
                    failures.append(f'page {page}: {token} at '
                                    f'{positions[token][0]:.2f}/{centre:.2f} mm, PDF '
                                    f'{pdf_box[0]:.2f}/{pdf_centre:.2f} mm')

    worst = 0.0
    if render:
        print('render comparison (ofd-engine against poppler):')
        worst = compare_render(render, mapping)
        if worst > RENDER_LIMIT:
            failures.append(f'render difference {worst:.3f} % > {RENDER_LIMIT} %')

    print()
    if failures:
        print('FAILED:')
        for failure in failures:
            print(f'  - {failure}')
        return 1
    print(f'OK: {len(contents)} page(s) ({empty} empty), {len(mapping)} compared with '
          f'the PDF, paper sizes, header/footer positions, page numbers, margins and '
          f'the two column page match'
          f'{"" if not render else f", render difference {worst:.3f} %"}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
