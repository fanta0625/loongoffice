#!/usr/bin/env python3
"""Compares a native OFD export of a spreadsheet with the native PDF export.

The PDF of the same build and the same input is the reference for

* the page count and the page order,
* the paper size and orientation (``PhysicalBox`` against ``MediaBox``),
* the content of every page (page style marker, per sheet page number, table
  rows, repeated title row/column, merged cell, Chinese text, totals),
* optionally the rendered pages.

The OFD side is read as a package (zip); for the rendering comparison the
independent reader of ``ofdcheck`` is used.

    check-calc-ofd.py <exported.ofd> <reference.pdf> <work-dir>
                      [--tolerance-mm 0.35] [--render]
                      [--max-difference 30] [--max-ink-delta 0.04]
                      [--selection-hidden]

``--selection-hidden`` checks the OFD package of an explicit hidden sheet
selection: one page, no page style of the default pagination, and the hidden
sheet marker on that page.  No PDF reference exists for that case (the PDF
filter does not receive the selection through FilterData), so no PDF argument
comparison is done then; the reference PDF is only used to prove that the
default export of the same document does not contain the hidden sheet.
"""
import argparse
import os
import re
import subprocess
import sys
import zipfile

PAGE_RE = re.compile(r"Doc_0/Pages/Page_(\d+)/Content\.xml$")
BOX_RE = re.compile(r"<ofd:PhysicalBox>([^<]*)</ofd:PhysicalBox>")
TEXT_RE = re.compile(r"<ofd:TextCode[^>]*>([^<]*)</ofd:TextCode>")


def normalize(text):
    """Single spaces between the text runs of either side."""
    return re.sub(r"\s+", " ", text)


def page_tokens(text):
    """The page markers both sides have to agree on."""
    text = normalize(text)
    tokens = {}
    style = re.search(r"CALC-OFD\s+(PageStyle[A-Za-z]+)", text)
    tokens["style"] = style.group(1) if style else None
    footer = re.search(r"FOOTER\s+(\d+)\s+of\s+(\d+)", text)
    tokens["footer"] = footer.groups() if footer else None
    # "GRID-ROW", "WIDE-ROW" and "BOTTOM-ROW" are different markers.
    tokens["rows"] = sorted({int(value) for value in
                             re.findall(r"(?<![A-Za-z-])Row\s+(\d+)", text)})
    tokens["gridRows"] = sorted({int(value) for value in
                                 re.findall(r"GRID-ROW\s+(\d+)", text)})
    tokens["wideRows"] = sorted({int(value) for value in
                                 re.findall(r"WIDE-ROW\s+(\d+)", text)})
    tokens["bottomRows"] = sorted({int(value) for value in
                                   re.findall(r"BOTTOM-ROW\s+(\d+)", text)})
    tokens["blankTop"] = "BLANK-SHEET-TOP" in text
    tokens["repeatColumn"] = "REPEAT-COL-A" in text
    tokens["gridColumn"] = "GRID-COL-A" in text
    tokens["mergedCell"] = "MERGED-CELL" in text
    tokens["hiddenSheet"] = "HIDDEN-SHEET-CON" in text
    tokens["chinese"] = "数据表" in text or "中文" in text
    tokens["total"] = "合计" in text or "TOTAL-TAIL" in text
    return tokens


def ofd_pages(path):
    with zipfile.ZipFile(path) as archive:
        names = [name for name in archive.namelist() if PAGE_RE.search(name)]
        names.sort(key=lambda name: int(PAGE_RE.search(name).group(1)))
        pages = []
        for name in names:
            content = archive.read(name).decode("utf-8")
            box = BOX_RE.search(content)
            values = [float(value) for value in box.group(1).split()] if box else [0] * 4
            text = "\n".join(TEXT_RE.findall(content))
            pages.append({
                "width": values[2] - values[0],
                "height": values[3] - values[1],
                "text": text,
                "tokens": page_tokens(text),
                "textObjects": content.count("<ofd:TextObject "),
                "pathObjects": content.count("<ofd:PathObject "),
                "imageObjects": content.count("<ofd:ImageObject "),
            })
        return pages


def pdf_page_count(path):
    output = subprocess.run(["pdfinfo", path], capture_output=True, text=True,
                            check=True).stdout
    return int(re.search(r"^Pages:\s+(\d+)", output, re.MULTILINE).group(1))


def pdf_boxes(path, count):
    output = subprocess.run(["pdfinfo", "-f", "1", "-l", str(count), "-box", path],
                            capture_output=True, text=True, check=True).stdout
    boxes = []
    for line in output.splitlines():
        match = re.search(r"MediaBox:\s*([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)",
                          line)
        if match:
            x0, y0, x1, y1 = (float(value) for value in match.groups())
            boxes.append((round((x1 - x0) * 25.4 / 72, 2),
                          round((y1 - y0) * 25.4 / 72, 2)))
    return boxes


def pdf_pages(path):
    count = pdf_page_count(path)
    boxes = pdf_boxes(path, count)
    pages = []
    for index in range(1, count + 1):
        text = subprocess.run(["pdftotext", "-f", str(index), "-l", str(index),
                               "-enc", "UTF-8", path, "-"],
                              capture_output=True, text=True, check=True).stdout
        width, height = boxes[index - 1]
        pages.append({"width": width, "height": height, "text": text,
                      "tokens": page_tokens(text)})
    return pages


def render_ofd_page(path, index, dpi, work):
    target = os.path.join(work, f"ofd-page-{index:02d}.png")
    here = os.path.dirname(os.path.abspath(__file__))
    subprocess.run([os.path.join(here, "ofdcheck", "run.sh"), "render", path,
                    str(index - 1), str(dpi), target],
                   check=True, capture_output=True)
    return target


def render_pdf_page(path, index, dpi, work):
    target = os.path.join(work, f"pdf-page-{index:02d}.png")
    subprocess.run(["pdftoppm", "-r", str(dpi), "-f", str(index), "-l", str(index),
                    "-singlefile", "-png", path, target[:-len(".png")]],
                   check=True, capture_output=True)
    return target


def ink(path):
    """Fraction of non white pixels of a rendering."""
    from PIL import Image

    image = Image.open(path).convert("L")
    histogram = image.histogram()
    pixels = sum(histogram)
    return sum(histogram[32:]) / pixels


def difference(left, right):
    """Mean absolute difference of two renderings, in 0..255 per channel."""
    from PIL import Image, ImageChops

    first = Image.open(left).convert("RGB")
    second = Image.open(right).convert("RGB")
    if first.size != second.size:
        second = second.resize(first.size, Image.BILINEAR)
    histogram = ImageChops.difference(first, second).convert("L").histogram()
    pixels = sum(histogram)
    return sum(value * count for value, count in enumerate(histogram)) / pixels


def compare_tokens(index, ofd, pdf, failures, tolerance_mm, expect_hidden=False, ignore=()):
    if (abs(ofd["width"] - pdf["width"]) > tolerance_mm
            or abs(ofd["height"] - pdf["height"]) > tolerance_mm):
        failures.append(f"page {index}: paper size {ofd['width']:.2f} x {ofd['height']:.2f} mm "
                        f"differs from the PDF {pdf['width']:.2f} x {pdf['height']:.2f} mm")
    for key in ("style", "footer", "rows", "gridRows", "wideRows", "bottomRows",
                "blankTop", "repeatColumn", "gridColumn", "mergedCell", "chinese",
                "total"):
        if key in ignore:
            continue
        if ofd["tokens"][key] != pdf["tokens"][key]:
            failures.append(f"page {index}: {key} {ofd['tokens'][key]!r} differs from "
                            f"the PDF {pdf['tokens'][key]!r}")
    if "hiddenSheet" not in ignore and ofd["tokens"]["hiddenSheet"] and not expect_hidden:
        failures.append(f"page {index}: the hidden sheet content is in the default export")


def check_hidden_selection(ofd, pdf, failures):
    if len(ofd) != 1:
        failures.append(f"hidden sheet selection: {len(ofd)} page(s) instead of one")
    if len(pdf) and any(page["tokens"]["hiddenSheet"] for page in pdf):
        failures.append("the reference PDF contains the hidden sheet")
    if not ofd:
        failures.append("hidden sheet selection: no page")
        return
    tokens = ofd[0]["tokens"]
    if not tokens["hiddenSheet"]:
        failures.append("hidden sheet selection: HIDDEN-SHEET-CONTENT is missing")
    if tokens["style"] == "PageStyleData":
        failures.append("hidden sheet selection was exported as the default pagination")
    width, height = ofd[0]["width"], ofd[0]["height"]
    if abs(width - 210.0) > 0.35 or abs(height - 297.0) > 0.35:
        failures.append(f"hidden sheet selection: unexpected paper size {width:.2f} x "
                        f"{height:.2f} mm")


def parse_pages(spec):
    """Page numbers of a "1,3,5-7" list."""
    pages = []
    for part in spec.split(","):
        part = part.strip()
        if not part:
            continue
        if "-" in part:
            first, last = part.split("-", 1)
            pages.extend(range(int(first), int(last) + 1))
        else:
            pages.append(int(part))
    return pages


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("ofd")
    parser.add_argument("pdf")
    parser.add_argument("work")
    parser.add_argument("--tolerance-mm", type=float, default=0.35)
    parser.add_argument("--render", action="store_true")
    parser.add_argument("--dpi", type=int, default=40)
    parser.add_argument("--max-difference", type=float, default=30.0)
    parser.add_argument("--max-ink-delta", type=float, default=0.04)
    parser.add_argument("--selection-hidden", action="store_true")
    parser.add_argument("--expect-hidden", action="store_true")
    # Print options produce a page subset of the document.  Such an export is
    # compared page by page only: --subset against the same pages of the PDF
    # export (the reference gets the same FilterData), --pages against the pages
    # of the default PDF export that the subset consists of (an option the PDF
    # export ignores, an even/odd choice for example).
    parser.add_argument("--subset", action="store_true",
                        help="compare the pages one by one, without the "
                             "document-wide checks")
    parser.add_argument("--pages", help="PDF pages that correspond to the OFD pages, "
                                        "one by one, for example \"1,3,5\" or \"5-8\"")
    parser.add_argument("--expect-pages", type=int,
                        help="required number of pages of both sides'")
    parser.add_argument("--ignore-tokens", default="",
                        help="comma separated page token keys not compared")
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
    ignore_tokens = {name.strip() for name in args.ignore_tokens.split(",") if name.strip()}
    subset = args.subset or bool(args.pages)

    ofd = ofd_pages(args.ofd)
    pdf_all = pdf_pages(args.pdf)
    pdf_indices = []
    if args.pages:
        pdf_indices = parse_pages(args.pages)
        if any(index < 1 or index > len(pdf_all) for index in pdf_indices):
            failures.append(f"--pages names a page outside of the reference PDF "
                            f"({len(pdf_all)} page(s))")
        pdf = [pdf_all[index - 1] for index in pdf_indices
               if 1 <= index <= len(pdf_all)]
    else:
        pdf_indices = list(range(1, len(pdf_all) + 1))
        pdf = pdf_all
    print(f"OFD pages: {len(ofd)}, PDF pages: {len(pdf)}"
          + (f" (of {len(pdf_all)}, pages {args.pages})" if args.pages else ""))

    if args.selection_hidden:
        # The reference is the default export of the whole document; the
        # selection intentionally has its own, smaller page set.
        check_hidden_selection(ofd, pdf, failures)
        for index, page in enumerate(ofd, 1):
            print(f"  page {index}: {page['width']:.2f} x {page['height']:.2f} mm, "
                  f"hidden sheet {page['tokens']['hiddenSheet']}, "
                  f"text {page['textObjects']}, path {page['pathObjects']}, "
                  f"image {page['imageObjects']}")
    else:
        if len(ofd) != len(pdf):
            failures.append(f"page count {len(ofd)} differs from the PDF {len(pdf)}")
        for index in range(min(len(ofd), len(pdf))):
            compare_tokens(index + 1, ofd[index], pdf[index], failures,
                           args.tolerance_mm, args.expect_hidden, ignore_tokens)
            orientation = "landscape" if ofd[index]["width"] > ofd[index]["height"] \
                else "portrait"
            pdf_page = pdf_indices[index] if subset else index + 1
            print(f"  page {index + 1}" + (f" (PDF page {pdf_page})" if subset else "")
                  + f": {ofd[index]['width']:.2f} x "
                  f"{ofd[index]['height']:.2f} mm ({orientation}), "
                  f"PDF {pdf[index]['width']:.2f} x {pdf[index]['height']:.2f} mm, "
                  f"style {ofd[index]['tokens']['style']}, "
                  f"footer {ofd[index]['tokens']['footer']}, "
                  f"text {ofd[index]['textObjects']}, path {ofd[index]['pathObjects']}, "
                  f"image {ofd[index]['imageObjects']}")

    if not subset and not args.selection_hidden:
        # complete row coverage of every printed block
        data_pages = [page for page in ofd if page["tokens"]["style"] == "PageStyleData"]
        rows = [value for page in data_pages for value in page["tokens"]["rows"]]
        print(f"Data sheet: {len(data_pages)} page(s), rows {min(rows) if rows else '-'}"
              f"..{max(rows) if rows else '-'} ({len(rows)})")
        expected = list(range(1, 71))
        if sorted(rows) != expected:
            failures.append(f"Data sheet rows {sorted(rows)[:3]}.. are not 1..70 exactly once")
        repeats = [page["tokens"]["repeatColumn"] for page in data_pages]
        if not all(repeats):
            failures.append("the repeated title column is missing on a Data page")
        blank_pages = [page for page in data_pages if not page["tokens"]["rows"]]
        print(f"  repeated title column on every page: {all(repeats)}, "
              f"pages without data rows: {len(blank_pages)}")
        if not blank_pages:
            failures.append("the expected blank page (repeated title row only) is missing")

        grid_pages = [page for page in ofd if page["tokens"]["style"] == "PageStyleGrid"]
        grid_rows = [value for page in grid_pages for value in page["tokens"]["gridRows"]]
        print(f"Grid sheet: {len(grid_pages)} page(s), rows "
              f"{min(grid_rows) if grid_rows else '-'}..{max(grid_rows) if grid_rows else '-'}"
              f" ({len(grid_rows)})")
        if len(grid_pages) != 4:
            failures.append(f"Grid sheet has {len(grid_pages)} pages instead of 4 (2x2)")
        # A 2 x 2 page layout prints every row once per column band.
        if sorted(grid_rows) != sorted(list(range(1, 61)) * 2):
            failures.append("Grid sheet rows are not 1..60 once per column band")
        if not all(page["tokens"]["gridColumn"] for page in grid_pages):
            failures.append("the repeated title column is missing on a Grid page")

        wide_pages = [page for page in ofd if page["tokens"]["style"] == "PageStyleWide"]
        wide_rows = [value for page in wide_pages for value in page["tokens"]["wideRows"]]
        print(f"Wide sheet: {len(wide_pages)} page(s), rows "
              f"{min(wide_rows) if wide_rows else '-'}..{max(wide_rows) if wide_rows else '-'}"
              f" ({len(wide_rows)})")
        if len(wide_pages) != 1:
            failures.append(f"Wide sheet has {len(wide_pages)} pages instead of one")
        if sorted(wide_rows) != list(range(1, 31)):
            failures.append("Wide sheet rows are not 1..30 exactly once")

        # The hidden sheet uses the same page style; its page is not a page of
        # the Blank sheet.
        blank_pages = [page for page in ofd
                       if page["tokens"]["style"] == "PageStyleBlank"
                       and not page["tokens"]["hiddenSheet"]]
        top = any(page["tokens"]["blankTop"] for page in blank_pages)
        bottom = sorted(value for page in blank_pages for value in page["tokens"]["bottomRows"])
        print(f"Blank sheet: {len(blank_pages)} page(s), top block {top}, "
              f"bottom rows {bottom[0] if bottom else '-'}..{bottom[-1] if bottom else '-'}"
              f" ({len(bottom)})")
        if not top:
            failures.append("the top block of the Blank sheet is missing")
        if bottom != list(range(11, 21)):
            failures.append("the bottom block of the Blank sheet is incomplete")
        for index, page in enumerate(blank_pages, 1):
            tokens = page["tokens"]
            if not tokens["blankTop"] and not tokens["bottomRows"]:
                failures.append(f"Blank sheet page {index} is an empty page the PDF "
                                f"export suppresses")

        merged = any(page["tokens"]["mergedCell"] for page in ofd)
        images = sum(page["imageObjects"] for page in ofd)
        chinese = sum(1 for page in ofd if page["tokens"]["chinese"])
        totals = any(page["tokens"]["total"] for page in ofd)
        print(f"merged cell: {merged}, image objects: {images}, "
              f"pages with Chinese text: {chinese}, totals: {totals}")
        if not merged:
            failures.append("the merged cell text is missing")
        if images < 1:
            failures.append("the image object is missing")
        if chinese < 1:
            failures.append("the Chinese cell text is missing")
        if not totals:
            failures.append("the totals row is missing")

    if args.expect_pages is not None:
        if len(ofd) != args.expect_pages:
            failures.append(f"the export has {len(ofd)} page(s) instead of "
                            f"{args.expect_pages}")
        else:
            print(f"page count as expected: {args.expect_pages}")

    if args.render and len(ofd) == len(pdf):
        print("rendered page comparison:")
        for index in range(1, len(ofd) + 1):
            pdf_page = pdf_indices[index - 1] if subset else index
            ofd_image = render_ofd_page(args.ofd, index, args.dpi, args.work)
            pdf_image = render_pdf_page(args.pdf, pdf_page, args.dpi, args.work)
            diff = difference(ofd_image, pdf_image)
            ink_delta = abs(ink(ofd_image) - ink(pdf_image))
            print(f"  page {index}" + (f" (PDF page {pdf_page})" if subset else "")
                  + f": mean difference {diff:.2f} "
                  f"(limit {args.max_difference}), ink coverage difference "
                  f"{ink_delta:.3f} (limit {args.max_ink_delta})")
            if diff > args.max_difference:
                failures.append(f"page {index}: rendering differs by {diff:.2f} "
                                f"(limit {args.max_difference})")
            if ink_delta > args.max_ink_delta:
                failures.append(f"page {index}: ink coverage differs by {ink_delta:.3f} "
                                f"(limit {args.max_ink_delta})")

    print()
    for failure in failures:
        print("FAILED:", failure)
    if not failures:
        if args.selection_hidden:
            print("the explicit hidden sheet selection is exported as one page "
                  "with the hidden sheet content")
        elif subset:
            print("page count, paper sizes and page contents of the page subset "
                  "match the PDF:", len(ofd), "page(s)")
        else:
            print("page count, page order, paper sizes and page contents match the PDF:",
                  len(ofd), "page(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
