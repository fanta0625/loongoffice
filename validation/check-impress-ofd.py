#!/usr/bin/env python3
"""Compares the native OFD export of a presentation with the native PDF export.

The PDF of the same build and the same input is the reference: page count, page
order (the ``SLIDE-<n>`` markers), page geometry and the rendered pages.  The
OFD side is read as a package (zip) and, for the rendering comparison, through
the independent ofdrw reader of ``ofdcheck``.

Two properties of the reference limit what it can prove:

* the PDF export uses the print area of the document as the page size, so a
  deck whose slides use different master page sizes comes out at one size.  The
  ``--manifest`` written by ``make-impress-sample.py`` therefore carries the
  expected PhysicalBox of every exported page, and the PDF size is only
  compared where it matches the slide size.
* hidden slides are not exported by the default PDF export either, so a
  manifest that lists a hidden slide only matches an OFD export made with
  ``ExportHiddenSlides`` when the hidden page is skipped on both sides.

    check-impress-ofd.py <file.ofd> <reference.pdf> <work-dir>
                         [--manifest sample.odp.json]
                         [--expect-hidden] [--dpi 40] [--tolerance-mm 1.0]
                         [--max-difference 8.0]
"""
import argparse
import json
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

    count = 0
    with subprocess.Popen(["pdfinfo", path], stdout=subprocess.PIPE,
                          text=True) as process:
        for line in process.stdout:
            if line.startswith("Pages:"):
                count = int(line.split()[1])
    pages = []
    for index in range(1, count + 1):
        rendered = os.path.join(work_dir, f"pdf-page-{index:02d}.png")
        points = os.path.join(work_dir, f"pdf-points-{index:02d}.png")
        # The PDF points of a page are its pixels at 72 dpi.
        for dpi_value, target in ((dpi, rendered), (72, points)):
            subprocess.run(["pdftoppm", "-r", str(dpi_value), "-f", str(index),
                            "-l", str(index), "-singlefile", "-png", path,
                            target[:-len(".png")]],
                           check=True, capture_output=True)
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
    parser.add_argument("--manifest")
    parser.add_argument("--expect-hidden", action="store_true")
    parser.add_argument("--dpi", type=int, default=40)
    parser.add_argument("--tolerance-mm", type=float, default=1.0)
    parser.add_argument("--max-difference", type=float, default=8.0)
    args = parser.parse_args()

    os.makedirs(args.work, exist_ok=True)
    failures = []

    manifest = None
    if args.manifest:
        with open(args.manifest, encoding="utf-8") as handle:
            manifest = json.load(handle)

    ofd = objects_ofd(args.ofd)
    pdf = pdf_pages(args.pdf, args.work, args.dpi)

    # The reference PDF never contains hidden slides; the OFD only does when the
    # export asked for them.
    reference = pdf
    referenced = ofd
    hidden = []
    if args.expect_hidden:
        hidden = list(manifest["hiddenSlides"]) if manifest else []
        referenced = [page for page in ofd
                      if not (page["markers"] and page["markers"][0] in hidden)]

    print(f"ofd: {args.ofd}")
    print(f"reference pdf: {args.pdf}")
    print(f"pages: ofd {len(ofd)} ({len(referenced)} compared), pdf {len(pdf)}")
    if len(referenced) != len(reference):
        failures.append(f"page count: ofd {len(referenced)} != pdf {len(reference)}")

    print(f"{'page':>4} {'ofd mm':>16} {'pdf mm':>16} {'texts':>5} {'paths':>5} "
          f"{'images':>6} {'markers':>14} {'difference':>10}")
    for index in range(min(len(referenced), len(reference))):
        page, pdf_page = referenced[index], reference[index]
        expected_width = page["width"]
        expected_height = page["height"]
        size_note = ""
        if manifest and index < len(manifest["pages"]):
            entry = manifest["pages"][index]
            expected_width = entry["width"]
            expected_height = entry["height"]
        size_error = max(abs(page["width"] - expected_width),
                         abs(page["height"] - expected_height))
        pdf_matches = max(abs(pdf_page["width"] - expected_width),
                          abs(pdf_page["height"] - expected_height)) <= args.tolerance_mm
        diff = None
        if pdf_matches:
            rendered_ofd = render_ofd_page(args.ofd, index + 1, args.dpi, args.work)
            diff = difference(rendered_ofd, pdf_page["image"])
        else:
            size_note = " (the pdf uses the document print area)"
        print(f"{index + 1:>4} "
              f"{page['width']:7.2f} x {page['height']:6.2f} "
              f"{pdf_page['width']:7.2f} x {pdf_page['height']:6.2f} "
              f"{page['textObjects']:>5} {page['pathObjects']:>5} "
              f"{page['imageObjects']:>6} "
              f"{','.join(str(m) for m in page['markers']):>14} "
              f"{(f'{diff:10.2f}' if diff is not None else '        --')}{size_note}")
        if size_error > args.tolerance_mm:
            failures.append(f"page {index + 1}: ofd {page['width']:.2f}x{page['height']:.2f} mm "
                            f"but {expected_width:.2f}x{expected_height:.2f} mm expected")
        if not pdf_matches:
            print(f"     reference size {pdf_page['width']:.2f}x{pdf_page['height']:.2f} mm "
                  f"differs from the slide, no rendering comparison")
        if page["markers"] != pdf_page["markers"]:
            failures.append(f"page {index + 1}: markers {page['markers']} "
                            f"!= pdf {pdf_page['markers']}")
        if page["textObjects"] == 0 and pdf_page["markers"]:
            failures.append(f"page {index + 1}: the reference has text, the OFD has none")
        if diff is not None and diff > args.max_difference:
            failures.append(f"page {index + 1}: rendering differs by {diff:.2f} "
                            f"(limit {args.max_difference})")

    order = [marker for page in ofd for marker in page["markers"]]
    if manifest:
        expected = [entry["marker"] for entry in manifest["pages"]]
        if args.expect_hidden:
            expected = sorted(expected + manifest["hiddenSlides"])
    else:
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
