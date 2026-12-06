#!/usr/bin/env python3
"""Compares the native OFD export of a presentation with the native PDF export.

The PDF of the same build and the same input is the reference: page count, page
order (the ``SLIDE-<n>`` markers), page geometry per page and the rendered
pages.  The OFD side is read as a package (zip) and, for the rendering
comparison, through the independent ofdrw reader of ``ofdcheck``.

    check-impress-ofd.py <file.ofd> <reference.pdf> <work-dir>
                         [--expect-hidden] [--dpi 40] [--tolerance-mm 1.0]
                         [--max-difference 8.0]

``--expect-hidden`` says that the export was made with ``ExportHiddenSlides``;
the hidden slide then has to appear at its own position in the page order.
"""
import argparse
import os
import re
import subprocess
import sys
import zipfile

PAGE_RE = re.compile(r"Doc_0/Pages/Page_(\d+)/Content\.xml$")
MARKER_RE = re.compile(r"SLIDE-(\d+)")
TEXT_RE = re.compile(r"<ofd:TextCode[^>]*>([^<]*)</ofd:TextCode>")
BOX_RE = re.compile(r"<ofd:PhysicalBox>([^<]*)</ofd:PhysicalBox>")


def objects_ofd(path):
    """Reads the pages of an OFD package: size in mm, text and object counts."""
    with zipfile.ZipFile(path) as archive:
        names = [name for name in archive.namelist() if PAGE_RE.search(name)]
        names.sort(key=lambda name: int(PAGE_RE.search(name).group(1)))
        pages = []
        for name in names:
            content = archive.read(name).decode("utf-8")
            box = BOX_RE.search(content)
            values = [float(value) for value in box.group(1).split()] if box else [0] * 4
            text = "".join(TEXT_RE.findall(content))
            pages.append({
                "name": name,
                "width": values[2] - values[0],
                "height": values[3] - values[1],
                "text": text,
                "markers": [int(value) for value in MARKER_RE.findall(text)],
                "textObjects": content.count("<ofd:TextObject "),
                "pathObjects": content.count("<ofd:PathObject "),
                "imageObjects": content.count("<ofd:ImageObject "),
            })
        return pages


def pdf_pages(path, work_dir, dpi):
    """Renders and reads the pages of the reference PDF."""
    from PIL import Image

    prefix = os.path.join(work_dir, "pdf-page")
    subprocess.run(["pdftoppm", "-r", str(dpi), "-png", path, prefix],
                   check=True, capture_output=True)
    # The PDF points of a page are its pixels at 72 dpi.
    point_prefix = os.path.join(work_dir, "pdf-points")
    subprocess.run(["pdftoppm", "-r", "72", "-png", path, point_prefix],
                   check=True, capture_output=True)
    count = 0
    with subprocess.Popen(["pdfinfo", path], stdout=subprocess.PIPE,
                          text=True) as process:
        for line in process.stdout:
            if line.startswith("Pages:"):
                count = int(line.split()[1])
    pages = []
    for index in range(1, count + 1):
        rendered = f"{prefix}-{index:02d}.png"
        points = f"{point_prefix}-{index:02d}.png"
        if not os.path.exists(rendered) or not os.path.exists(points):
            raise SystemExit(f"missing rendering of PDF page {index}")
        width, height = Image.open(points).size
        text = subprocess.run(["pdftotext", "-f", str(index), "-l", str(index),
                               "-enc", "UTF-8", path, "-"],
                              check=True, capture_output=True, text=True).stdout
        pages.append({
            "image": rendered,
            "width": width * 25.4 / 72.0,
            "height": height * 25.4 / 72.0,
            "markers": [int(value) for value in MARKER_RE.findall(text)],
            "notes": "NOTES-MARKER" in text,
        })
    return pages


def render_ofd_page(path, index, dpi, work_dir):
    target = os.path.join(work_dir, f"ofd-page-{index:02d}.png")
    here = os.path.dirname(os.path.abspath(__file__))
    subprocess.run([os.path.join(here, "ofdcheck", "run.sh"), "render", path,
                    str(index - 1), str(dpi), target],
                   check=True, capture_output=True)
    return target


def difference(left, right):
    """Mean absolute difference of two renderings, in 0..255 per channel."""
    from PIL import Image, ImageChops

    first = Image.open(left).convert("RGB")
    second = Image.open(right).convert("RGB")
    if first.size != second.size:
        second = second.resize(first.size, Image.BILINEAR)
    diff = ImageChops.difference(first, second)
    histogram = diff.convert("L").histogram()
    pixels = sum(histogram)
    return sum(value * count for value, count in enumerate(histogram)) / pixels


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("ofd")
    parser.add_argument("pdf")
    parser.add_argument("work")
    parser.add_argument("--expect-hidden", action="store_true")
    parser.add_argument("--dpi", type=int, default=40)
    parser.add_argument("--tolerance-mm", type=float, default=1.0)
    parser.add_argument("--max-difference", type=float, default=8.0)
    args = parser.parse_args()

    os.makedirs(args.work, exist_ok=True)
    failures = []

    ofd = objects_ofd(args.ofd)
    pdf = pdf_pages(args.pdf, args.work, args.dpi)

    print(f"ofd: {args.ofd}")
    print(f"reference pdf: {args.pdf}")
    print(f"pages: ofd {len(ofd)}, pdf {len(pdf)}")
    if len(ofd) != len(pdf):
        failures.append(f"page count: ofd {len(ofd)} != pdf {len(pdf)}")

    print(f"{'page':>4} {'ofd mm':>16} {'pdf mm':>16} {'texts':>5} {'paths':>5} "
          f"{'images':>6} {'markers':>14} {'difference':>10}")
    for index in range(min(len(ofd), len(pdf))):
        page, reference = ofd[index], pdf[index]
        difference_mm = max(abs(page["width"] - reference["width"]),
                            abs(page["height"] - reference["height"]))
        rendered_ofd = render_ofd_page(args.ofd, index + 1, args.dpi, args.work)
        diff = difference(rendered_ofd, reference["image"])
        print(f"{index + 1:>4} "
              f"{page['width']:7.2f} x {page['height']:6.2f} "
              f"{reference['width']:7.2f} x {reference['height']:6.2f} "
              f"{page['textObjects']:>5} {page['pathObjects']:>5} "
              f"{page['imageObjects']:>6} "
              f"{','.join(str(m) for m in page['markers']):>14} {diff:10.2f}")
        if difference_mm > args.tolerance_mm:
            failures.append(f"page {index + 1}: ofd {page['width']:.2f}x{page['height']:.2f} mm "
                            f"but pdf {reference['width']:.2f}x{reference['height']:.2f} mm")
        if page["markers"] != reference["markers"]:
            failures.append(f"page {index + 1}: markers {page['markers']} "
                            f"!= pdf {reference['markers']}")
        if page["textObjects"] == 0 and reference["markers"]:
            failures.append(f"page {index + 1}: the reference has text, the OFD has none")
        if diff > args.max_difference:
            failures.append(f"page {index + 1}: rendering differs by {diff:.2f} "
                            f"(limit {args.max_difference})")

    order = [marker for page in ofd for marker in page["markers"]]
    expected = list(range(1, 9))
    if not args.expect_hidden:
        expected.remove(7)
    print(f"slide order in the OFD: {order}")
    print(f"expected slide order:   {expected}")
    if order != expected:
        failures.append(f"slide order {order} != {expected}")

    print("notes text in the OFD:", any("NOTES-MARKER" in page["text"] for page in ofd))
    print("notes text in the PDF:", any(page["notes"] for page in pdf))
    if any("NOTES-MARKER" in page["text"] for page in ofd):
        failures.append("the speaker notes reached the OFD output")
    if any(page["notes"] for page in pdf):
        failures.append("the speaker notes reached the reference PDF")

    print()
    if failures:
        for failure in failures:
            print("FAILED:", failure)
        return 1
    print("the OFD export matches the reference PDF")
    return 0


if __name__ == "__main__":
    sys.exit(main())
