#!/usr/bin/env python3
"""Compares the native OFD export of a spreadsheet with charts, shape fills and
conditional formats with the native PDF export of the same build and input.

The PDF is the reference for

* the page count and the paper size (``PhysicalBox`` against ``MediaBox``),
* the text of every page: the sheet marker, the chart title, the axis titles, the
  legend entries, the category labels and the markers of the conditional format
  rows,
* the position of the text: the chart labels have to be inside the chart, on the
  page, and not in the page header band (a Calc chart records its labels with a
  relative map mode, and a wrong origin puts all of them at the page origin),
* the objects the vector mapped parts produce: the data bar gradients and the
  icon set images of the conditional format page, the Alpha of the 40 % shape,
  and the linear-gradient shading and hatched fallback bound to the rows of
  their labels on the FILLS page,
* that no image covers a large part of the page (the range of a gradient or
  hatch fallback is the geometry of its own action, never the whole clip),
* optionally the rendered pages (``--render``): ofd-engine and poppler.

    check-calc-charts-ofd.py <exported.ofd> <reference.pdf> <work-dir>
                             [--render] [--dpi 96] [--ofd-render <path>]
"""
import argparse
import os
import re
import subprocess
import sys
import zipfile

PAGE_RE = re.compile(r"Doc_0/Pages/Page_(\d+)/Content\.xml$")
BOX_RE = re.compile(r"<ofd:PhysicalBox>([^<]*)</ofd:PhysicalBox>")
TEXT_OBJECT_RE = re.compile(r"<ofd:TextObject[^>]*>(.*?)</ofd:TextObject>", re.S)
TEXT_CODE_RE = re.compile(r"<ofd:TextCode[^>]*>([^<]*)</ofd:TextCode>")
OBJECT_RE = re.compile(r"<ofd:(PathObject|ImageObject|TextObject)\b.*?</ofd:\1>", re.S)
BOUNDARY_RE = re.compile(r'Boundary="([^"]*)"')

# What every sheet has to show: its marker and the text of the feature it
# demonstrates (the strings are the ones make-calc-charts-sample.py writes).
EXPECTED = {
    'CHARTBAR-SHEET': ('CHARTBAR-SHEET', 'BAR: quarterly revenue', 'Quarter', 'Units'),
    'CHARTLINE-SHEET': ('CHARTLINE-SHEET', 'LINE: quarterly revenue', 'Quarter', 'Units'),
    'CHARTPIE-SHEET': ('CHARTPIE-SHEET', 'PIE: share per series'),
    'FILLS-SHEET': ('FILLS-SHEET', 'FILL-GRADIENT', 'FILL-HATCH', 'FILL-40PCT',
                    'FILL-GRADIENT-40PCT'),
    'CONDFMT-SHEET': ('CONDFMT-SHEET', 'COND-1', 'COND-10', 'ROT-1', 'ROT-10',
                      'SLANT-1', 'SLANT-10', 'Data bar', 'Colour scale', 'Icon set'),
}

# The chart of chart2/qa/extras/chart2dump/data/simple_chart.ods (--chart2-sample):
# the sample that reported the missing chart text.  Its chart is a stacked bar
# chart with a gradient chart area and a legend, at 2.5 cm from the top.
CHART2_TEXTS = ('Annual Revenue', 'Income (Ft)', 'Quarter', '1. quarter',
                '2. quarter', '3. quarter', '4. quarter', '35,000,000 Ft')
# Strings that only the chart of that sample draws (the tables of the same sample
# also contain "Income (Ft)" and the quarter names).
CHART2_ONLY = ('Annual Revenue', '35,000,000 Ft', ' - Ft ')
CHART2_TOP_MM = 88.0

# Strings that belong to the chart of a page: they must stay inside the chart
# frame and away from the page header band.
CHART_TEXTS = {
    'CHARTBAR-SHEET': ('BAR: quarterly revenue', 'Units'),
    'CHARTLINE-SHEET': ('LINE: quarterly revenue', 'Units'),
    'CHARTPIE-SHEET': ('PIE: share per series',),
}

LEGEND = ('Q1-WEST', 'Q2-NORTH', 'Q3-EAST')
MARKERS = ('CHARTBAR-SHEET', 'CHARTLINE-SHEET', 'CHARTPIE-SHEET', 'FILLS-SHEET',
           'CONDFMT-SHEET')

#: Size of the four fill shapes of the FILLS sheet (mm):
#: make-calc-charts-sample.py anchors a 7 x 3.6 cm shape to the cell right of
#: each label.
FILL_SHAPE = (70.0, 36.0)
FILL_LABELS = ('FILL-GRADIENT', 'FILL-HATCH', 'FILL-40PCT', 'FILL-GRADIENT-40PCT')


def ofd_pages(path):
    with zipfile.ZipFile(path) as archive:
        names = [name for name in archive.namelist() if PAGE_RE.search(name)]
        names.sort(key=lambda name: int(PAGE_RE.search(name).group(1)))
        pages = []
        for name in names:
            content = archive.read(name).decode('utf-8')
            box = BOX_RE.search(content)
            values = [float(value) for value in box.group(1).split()] if box else [0] * 4
            texts = []
            for match in TEXT_OBJECT_RE.finditer(content):
                attributes = match.group(0)[:match.group(0).find('>')]
                boundary = BOUNDARY_RE.search(attributes)
                texts.append({
                    'text': ''.join(TEXT_CODE_RE.findall(match.group(1))),
                    'boundary': [float(value) for value in boundary.group(1).split()]
                    if boundary else None,
                    'ctm': 'CTM="' in attributes,
                })
            objects = []
            for match in OBJECT_RE.finditer(content):
                boundary = BOUNDARY_RE.search(match.group(0))
                objects.append({
                    'kind': match.group(1),
                    'boundary': [float(value) for value in boundary.group(1).split()]
                    if boundary else None,
                    'xml': match.group(0),
                })
            pages.append({
                'width': values[2] - values[0],
                'height': values[3] - values[1],
                'content': content,
                'text': '\n'.join(entry['text'] for entry in texts),
                'texts': texts,
                'objects': objects,
                'images': sum(1 for item in objects if item['kind'] == 'ImageObject'),
                'paths': sum(1 for item in objects if item['kind'] == 'PathObject'),
            })
        return pages


def pdf_pages(path):
    count = int(re.search(r"^Pages:\s+(\d+)",
                          subprocess.run(["pdfinfo", path], capture_output=True, text=True,
                                         check=True).stdout,
                          re.MULTILINE).group(1))
    boxes = []
    output = subprocess.run(["pdfinfo", "-f", "1", "-l", str(count), "-box", path],
                            capture_output=True, text=True, check=True).stdout
    for line in output.splitlines():
        match = re.search(r"MediaBox:\s*([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)", line)
        if match:
            x0, y0, x1, y1 = (float(value) for value in match.groups())
            boxes.append((round((x1 - x0) * 25.4 / 72, 2), round((y1 - y0) * 25.4 / 72, 2)))
    pages = []
    for index in range(1, count + 1):
        text = subprocess.run(["pdftotext", "-f", str(index), "-l", str(index),
                               "-enc", "UTF-8", path, "-"],
                              capture_output=True, text=True, check=True).stdout
        width, height = boxes[index - 1]
        pages.append({'width': width, 'height': height, 'text': text})
    return pages


def normalize(text):
    return re.sub(r"\s+", " ", text)


def marker_of(page):
    """The sheet marker (``CHARTBAR-SHEET`` ...) of a page, from its PDF text."""
    for marker in MARKERS:
        if marker in page['text']:
            return marker
    return None


def overlaps_page(box, width, height):
    """True when any part of the object is on the page.  A cell wider than the
    page is clipped by the page on both sides, so an object may extend beyond the
    paper; it may however not be drawn completely outside it."""
    x, y, w, h = box
    return x + w > 0.0 and y + h > 0.0 and x < width and y < height


def fill_row(page, label):
    """Vertical band of the shape that belongs to a FILLS label.

    The shapes are anchored to the cell right of their label and each row is
    higher than the shape, so the label text locates the target row.  Binding
    the shading and hatch assertions to this band (instead of "somewhere on the
    page") makes an unrelated shading or image, or a target fill that became a
    bitmap, fail the check.
    """
    entry = next((item for item in page['texts']
                  if item['text'].strip() == label and item['boundary']), None)
    if entry is None:
        return None
    x, y, width, height = entry['boundary']
    # Calc's "Standard" vertical alignment is bottom (ScOutputData::DrawEdit())
    # and the sample's label cells keep it, so the text box ends at the bottom
    # of the 4.4 cm row.  The 3.6 cm shape is anchored 2 mm below the top of
    # that row, which gives exactly the band of its own row.
    bottom = y + height
    return (x + width + 1.0, bottom - 44.0, page['width'] - (x + width + 1.0), 44.0)


def objects_in_row(page, row, kind):
    """Objects of one kind whose box intersects the row band."""
    x, y, width, height = row
    result = []
    for item in page['objects']:
        box = item.get('boundary')
        if item['kind'] != kind or not box:
            continue
        if box[0] + box[2] <= x or box[0] >= x + width:
            continue
        if box[1] + box[3] <= y or box[1] >= y + height:
            continue
        result.append(item)
    return result


def check_fills_page(page, number):
    """Check the four target fills of the FILLS page in their own rows."""
    failures = []
    rows = {label: fill_row(page, label) for label in FILL_LABELS}
    for label, row in rows.items():
        if row is None:
            failures.append(f"page {number}: the label {label!r} of the target fill "
                            f"is missing")
    if failures:
        return failures

    # The continuous linear gradient fill is a shading of the target path.  The
    # setter is bound to the row of FILL-GRADIENT, so another shading elsewhere
    # on the page cannot satisfy the check.
    row = rows['FILL-GRADIENT']
    shadings = [item for item in objects_in_row(page, row, 'PathObject')
                if '<ofd:AxialShd ' in item.get('xml', '')]
    if not shadings:
        failures.append(f"page {number}: the linear gradient target is not a path "
                        f"filled with an AxialShd")
    else:
        shape = shadings[0]['boundary']
        if (abs(shape[2] - FILL_SHAPE[0]) > 0.6
                or abs(shape[3] - FILL_SHAPE[1]) > 0.6):
            failures.append(f"page {number}: the linear gradient target covers "
                            f"{shape[2]:.2f} x {shape[3]:.2f} mm, expected "
                            f"{FILL_SHAPE[0]:.2f} x {FILL_SHAPE[1]:.2f} mm")

    # Hatching keeps the rasterised fallback; the target is the image (or the
    # tiles) in the FILL-HATCH row, not an arbitrary image of the page.  A tiled
    # fill records its edge tiles whole and clips them with ofd:Clips, so the
    # union may extend by up to one tile; the target shape is 7 x 3.6 cm.
    row = rows['FILL-HATCH']
    tiles = objects_in_row(page, row, 'ImageObject')
    if not tiles:
        failures.append(f"page {number}: the hatched fill target produced no image")
    else:
        x0 = min(item['boundary'][0] for item in tiles)
        y0 = min(item['boundary'][1] for item in tiles)
        x1 = max(item['boundary'][0] + item['boundary'][2] for item in tiles)
        y1 = max(item['boundary'][1] + item['boundary'][3] for item in tiles)
        if (abs((x1 - x0) - FILL_SHAPE[0]) > 2.0
                or abs((y1 - y0) - FILL_SHAPE[1]) > 2.0):
            failures.append(f"page {number}: the hatched fill target covers "
                            f"{x1 - x0:.2f} x {y1 - y0:.2f} mm, expected "
                            f"{FILL_SHAPE[0]:.2f} x {FILL_SHAPE[1]:.2f} mm")

    # 40 % fill transparency, written as Alpha in 0..255, on the target shape.
    # Only the opening tag counts: an Alpha of a gradient stop inside another
    # path must not stand in for the shape's own object alpha.
    row = rows['FILL-40PCT']
    solids = []
    for item in objects_in_row(page, row, 'PathObject'):
        opening = item.get('xml', '').split('>', 1)[0]
        if 'Fill="true"' in opening and re.search(r'Alpha="10[0-4](\.\d+)?"', opening):
            solids.append(item)
    if not solids:
        failures.append(f"page {number}: the 40 % shape target has no Alpha")
    return failures


def render_all(ofd_render, path, work, dpi, count):
    """Renders every page with ofd-engine into <work>/page-<n>.png."""
    subprocess.run([ofd_render, "--all", path, work, str(dpi), "2"],
                   check=True, capture_output=True)
    names = []
    for index in range(1, count + 1):
        name = os.path.join(work, f"page-{index}.png")
        if not os.path.exists(name):
            raise SystemExit(f"ofd-render produced no image for page {index}")
        names.append(name)
    return names


def render_pdf_page(path, index, dpi, work):
    target = os.path.join(work, f"pdf-page-{index:02d}.png")
    subprocess.run(["pdftoppm", "-r", str(dpi), "-f", str(index), "-l", str(index),
                    "-singlefile", "-png", path, target[:-len(".png")]],
                   check=True, capture_output=True)
    return target


def difference(left, right):
    from PIL import Image, ImageChops

    first = Image.open(left).convert("RGB")
    second = Image.open(right).convert("RGB")
    if first.size != second.size:
        second = second.resize(first.size, Image.BILINEAR)
    histogram = ImageChops.difference(first, second).convert("L").histogram()
    pixels = sum(histogram)
    return sum(value * count for value, count in enumerate(histogram)) / pixels


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("ofd")
    parser.add_argument("pdf")
    parser.add_argument("work")
    parser.add_argument("--tolerance-mm", type=float, default=0.35)
    parser.add_argument("--render", action="store_true")
    parser.add_argument("--chart2-sample", action="store_true",
                        help="check chart2/qa/extras/chart2dump/data/simple_chart.ods")
    parser.add_argument("--dpi", type=int, default=96)
    parser.add_argument("--max-difference", type=float, default=5.0)
    parser.add_argument("--max-difference-hatch", type=float, default=12.0)
    parser.add_argument("--max-image-coverage", type=float, default=0.6)
    parser.add_argument("--ofd-render",
                        default=os.environ.get("OFD_RENDER",
                                               "/mnt/e/projects/ofd-engine/build/ofd-render"))
    args = parser.parse_args()

    # Both files are required: the PDF is the reference of every page check, so a
    # run that asks for the comparison with a file that an export did not write
    # has to fail here instead of skipping the comparison or failing in pdfinfo.
    if not os.path.isfile(args.ofd):
        print(f"FAILED: the exported OFD does not exist: {args.ofd}")
        return 1
    if not os.path.isfile(args.pdf):
        print(f"FAILED: the reference PDF does not exist: {args.pdf}")
        return 1

    os.makedirs(args.work, exist_ok=True)
    failures = []

    ofd = ofd_pages(args.ofd)
    pdf = pdf_pages(args.pdf)
    print(f"OFD pages: {len(ofd)}, PDF pages: {len(pdf)}, sizes: OFD "
          f"{os.path.getsize(args.ofd)} bytes, PDF {os.path.getsize(args.pdf)} bytes")
    if len(ofd) != len(pdf):
        failures.append(f"page count {len(ofd)} differs from the PDF {len(pdf)}")
    if os.path.getsize(args.ofd) > 8 * os.path.getsize(args.pdf):
        failures.append(f"the OFD is {os.path.getsize(args.ofd) / os.path.getsize(args.pdf):.1f}"
                        f" times the size of the PDF")

    for index, page in enumerate(ofd):
        number = index + 1
        marker = marker_of(pdf[index]) if index < len(pdf) else None
        if args.chart2_sample and index < len(pdf):
            # The chart of that sample starts below 8.8 cm; before the fix its
            # labels sat at the top of the page, on top of the cell tables.  The
            # second page prints a chart that the print area cuts off, so only
            # the text that the PDF still shows is required.
            ofd_text = normalize(page['text'])
            pdf_text = normalize(pdf[index]['text'])
            for expected in CHART2_TEXTS:
                if expected in pdf_text and expected not in ofd_text:
                    failures.append(f"page {number}: {expected!r} is missing in the OFD")
            for entry in page['texts']:
                box = entry['boundary']
                if not box or box[0] < 0.0 or box[1] < 0.0:
                    continue
                if entry['text'].strip() in CHART2_ONLY and box[1] < CHART2_TOP_MM:
                    failures.append(f"page {number}: chart text {entry['text']!r} at "
                                    f"{box[:2]} is above the chart")
        if index < len(pdf):
            reference = pdf[index]
            if (abs(page['width'] - reference['width']) > args.tolerance_mm
                    or abs(page['height'] - reference['height']) > args.tolerance_mm):
                failures.append(f"page {number}: paper size {page['width']:.2f} x "
                                f"{page['height']:.2f} mm differs from the PDF "
                                f"{reference['width']:.2f} x {reference['height']:.2f} mm")
            ofd_text = normalize(page['text'])
            pdf_text = normalize(reference['text'])
            expected_names = () if args.chart2_sample else EXPECTED.get(marker, ())
            if marker and marker.startswith("CHART") and not args.chart2_sample:
                expected_names += LEGEND
            for expected in expected_names:
                if expected not in pdf_text:
                    failures.append(f"page {number}: {expected!r} is not in the reference PDF "
                                    f"(the sample changed?)")
                if expected not in ofd_text:
                    failures.append(f"page {number}: {expected!r} is missing in the OFD")
        print(f"  page {number}: {page['width']:.2f} x {page['height']:.2f} mm, "
              f"{marker or 'unknown'}, text {len(page['texts'])}, "
              f"path {page['paths']}, image {page['images']}")

        # Every object of the generated sample has to be on the page.  (The
        # chart2 sample prints a chart that is cut by the print area, so parts of
        # it are outside the page there and the reference PDF clips them too.)
        if not args.chart2_sample:
            for item in page['objects']:
                if item['boundary'] and not overlaps_page(
                        item['boundary'], page['width'], page['height']):
                    failures.append(f"page {number}: {item['kind']} at {item['boundary']} is "
                                    f"outside the page")
        # No text in the header band: the page header is at 10 mm, and a chart
        # label with a lost map mode origin lands on top of the tables.
        for entry in page['texts']:
            if entry['boundary'] and entry['boundary'][1] < 9.0:
                failures.append(f"page {number}: text {entry['text']!r} at "
                                f"{entry['boundary'][:2]} is in the header band")

        # The chart labels belong to the chart frame (15 cm, 2.5 cm, 12 x 8 cm).
        for entry in page['texts']:
            if args.chart2_sample:
                break
            if entry['text'].strip() not in CHART_TEXTS.get(marker, ()):
                continue
            box = entry['boundary']
            if not box or box[0] < 140.0 or box[1] < 15.0 or box[1] > 110.0:
                failures.append(f"page {number}: chart text {entry['text']!r} is at {box}, "
                                f"outside the chart frame")

        # No fallback image may cover a large part of the page.
        page_area = page['width'] * page['height']
        for item in page['objects']:
            if item['kind'] != 'ImageObject' or not item['boundary']:
                continue
            area = item['boundary'][2] * item['boundary'][3]
            if page_area > 0 and area / page_area > args.max_image_coverage:
                failures.append(f"page {number}: an image covers "
                                f"{100.0 * area / page_area:.0f} % of the page")

        if marker == 'CONDFMT-SHEET' and not args.chart2_sample:
            # One data bar gradient and one icon per row.
            if page['images'] < 10:
                failures.append(f"page {number}: {page['images']} image object(s) for the "
                                f"data bar and icon set, expected the gradients and icons")
            rotated = [entry for entry in page['texts'] if entry['text'].startswith('ROT-')]
            if len(rotated) != 10:
                failures.append(f"page {number}: {len(rotated)} rotated label(s) instead of 10")
            elif not all(entry['ctm'] for entry in rotated):
                failures.append(f"page {number}: a rotated label has no CTM")
        if marker == 'FILLS-SHEET' and not args.chart2_sample:
            failures.extend(check_fills_page(page, number))

    if args.render and len(ofd) == len(pdf):
        if not os.path.exists(args.ofd_render):
            failures.append(f"ofd-render not found: {args.ofd_render}")
        else:
            print("rendered page comparison:")
            images = render_all(args.ofd_render, args.ofd, args.work, args.dpi, len(ofd))
            for index in range(1, len(ofd) + 1):
                pdf_image = render_pdf_page(args.pdf, index, args.dpi, args.work)
                diff = difference(images[index - 1], pdf_image)
                # A hatch fill is rasterised, so its fine lines do not survive
                # the downscaling of the fallback image as well as the vector
                # lines of the PDF; every other page is compared tightly.
                if args.chart2_sample:
                    limit = args.max_difference_hatch
                else:
                    limit = (args.max_difference_hatch
                             if marker_of(pdf[index - 1]) == 'FILLS-SHEET'
                             else args.max_difference)
                print(f"  page {index}: mean difference {diff:.2f} (limit {limit})")
                if diff > limit:
                    failures.append(f"page {index}: rendering differs by {diff:.2f} "
                                    f"(limit {limit})")

    print()
    for failure in failures:
        print("FAILED:", failure)
    if not failures:
        print("page count, paper sizes, chart/conditional format text and object "
              "geometry match the PDF:", len(ofd), "page(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
