#!/usr/bin/env python3
"""Checks the images of an exported OFD.

    python3 check-ofd-images.py <exported.ofd> [--kind draw|impress|writer|calc]

For every page the script lists the <ofd:ImageObject> elements with their
boundary, CTM and resource, and verifies that

  * every referenced resource exists, is a PNG and has pixels,
  * the boundary has a positive size and stays inside the page area,
  * the CTM only carries a scale (the export draws rotated pictures as rotated
    pixels, never as a rotated object).

Whether the pixels have the right orientation is checked by the image tests
(filter/qa/ofd/image.cxx), by the pixel checks of check-impress-ofd.py (I1) and
by comparing the render with the PDF.

``--kind`` names the sample document and adds the expectations of that sample:
the number of pages, the total number of pictures and, where the layout is
fixed, the number of pictures per page.  A missing or an extra picture and a
picture on a page that should have none fail.  The CTM of every picture has to
be the scale of its boundary (``width 0 0 height 0 0``): a CTM that also
translates or rotates the picture draws it at the wrong place.
"""
import argparse
import re
import struct
import sys
import zipfile

# Pages and pictures the sample documents of make-image-samples.py contain.
#   pages: page count, total: pictures in the package, per_page: fixed count of
#   a page (None: at least one, the total check covers the rest).
EXPECTED = {
    "draw": {"pages": 1, "total": 16, "per_page": {1: 16}},
    "impress": {"pages": 1, "total": 12, "per_page": {1: 12}},
    # Writer places the seven inline pictures over two pages; the page break
    # depends on the line height, so only the total and a picture per page are
    # required.
    "writer": {"pages": 2, "total": 7, "per_page": {1: None, 2: None}},
    "calc": {"pages": 1, "total": 4, "per_page": {1: 4}},
}

ATTRIBUTE = re.compile(r'([A-Za-z:]+)="([^"]*)"')


def attributes(tag):
    return dict(ATTRIBUTE.findall(tag))


def numbers(text):
    return [float(value) for value in text.split()] if text else []


def png_size(data):
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        return None
    width, height = struct.unpack(">II", data[16:24])
    return width, height


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ofd")
    parser.add_argument("--kind", choices=sorted(EXPECTED),
                        help="sample document, adds its expected pages and pictures")
    args = parser.parse_args()
    path = args.ofd
    expected = EXPECTED.get(args.kind)
    archive = zipfile.ZipFile(path)
    names = archive.namelist()
    document = archive.read("Doc_0/Document.xml").decode("utf-8")
    page_area = numbers(
        re.search(r"<ofd:PhysicalBox>([^<]*)</ofd:PhysicalBox>", document).group(1))
    page_width, page_height = page_area[2], page_area[3]
    print(f"page area {page_width} x {page_height} mm")

    # Resource IDs are unit IDs; the file name of an image resource is
    # independent of them (DocumentRes.xml maps one to the other).
    resource_files = {}
    resources_xml = archive.read("Doc_0/DocumentRes.xml").decode("utf-8")
    for multimedia in re.finditer(r"<ofd:MultiMedia ([^>]*)>(.*?)</ofd:MultiMedia>",
                                  resources_xml, re.S):
        attributes_of_resource = attributes(multimedia.group(1))
        media = re.search(r"<ofd:MediaFile>([^<]*)</ofd:MediaFile>", multimedia.group(2))
        if media:
            resource_files[attributes_of_resource.get("ID")] = "Doc_0/" + media.group(1)

    pages = sorted(name for name in names
                   if re.fullmatch(r"Doc_0/Pages/Page_\d+/Content\.xml", name))
    failures = []
    resources = []
    if expected and len(pages) != expected["pages"]:
        failures.append(f"page count {len(pages)} != {expected['pages']}")
    resource_ids = []
    for page in pages:
        content = archive.read(page).decode("utf-8")
        objects = []
        for match in re.finditer(r"<ofd:ImageObject ([^>]*)>", content):
            attributes_of_object = attributes(match.group(1))
            boundary = numbers(attributes_of_object.get("Boundary", ""))
            ctm = numbers(attributes_of_object.get("CTM", ""))
            objects.append((boundary, ctm, attributes_of_object.get("ResourceID")))
        index = re.search(r"Page_(\d+)", page).group(1)
        print(f"page {index}: {len(objects)} image objects")
        if expected:
            wanted = expected["per_page"].get(int(index))
            if wanted is None and not objects:
                failures.append(f"page {index}: no image object although the "
                                f"sample puts pictures on it")
            elif wanted is not None and len(objects) != wanted:
                failures.append(f"page {index}: {len(objects)} image object(s) "
                                f"instead of {wanted}")
        for number, (boundary, ctm, resource) in enumerate(objects):
            if len(boundary) != 4:
                failures.append(f"{page} object {number}: no boundary")
                continue
            x, y, width, height = boundary
            if width <= 0 or height <= 0:
                failures.append(f"{page} object {number}: empty boundary {boundary}")
            if x < -0.05 or y < -0.05 or x + width > page_width + 0.05 \
                    or y + height > page_height + 0.05:
                failures.append(f"{page} object {number}: boundary outside the page {boundary}")
            if len(ctm) != 6:
                failures.append(f"{page} object {number}: no CTM {ctm}")
            elif abs(ctm[1]) > 1e-6 or abs(ctm[2]) > 1e-6:
                failures.append(f"{page} object {number}: rotated CTM {ctm}")
            elif (abs(ctm[0] - width) > 0.1 or abs(ctm[3] - height) > 0.1
                  or abs(ctm[4]) > 1e-6 or abs(ctm[5]) > 1e-6):
                # A reader maps the resource onto the unit square, so the CTM
                # is the scale (and position) of the picture.
                failures.append(f"{page} object {number}: CTM {ctm} is not the "
                                f"scale {width:.2f} 0 0 {height:.2f} 0 0 of the boundary")
            entry = resource_files.get(resource, "")
            data = archive.read(entry) if entry in names else None
            size = png_size(data) if data else None
            if not size:
                failures.append(f"{page} object {number}: resource {entry} is not a PNG")
                continue
            resources.append(size)
            resource_ids.append(resource)
            print(f"  {number}: boundary {' '.join(f'{v:.2f}' for v in boundary)}"
                  f" ctm {' '.join(f'{v:.2f}' for v in ctm) if ctm else 'identity'}"
                  f" resource {size[0]}x{size[1]}")

    if expected and len(resource_ids) != expected["total"]:
        failures.append(f"{len(resource_ids)} image object(s) instead of "
                        f"{expected['total']}")
    print(f"image resources: {len(resource_ids)} object(s), "
          f"{len(set(resource_ids))} distinct resource(s)")

    if failures:
        print("FAILED")
        for failure in failures:
            print(f"  {failure}")
        return 1
    print(f"OK ({len(pages)} pages, {len(resources)} image resources)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
