#!/usr/bin/env python3
"""Checks the images of an exported OFD.

    python3 check-ofd-images.py <exported.ofd>

For every page the script lists the <ofd:ImageObject> elements with their
boundary, CTM and resource, and verifies that

  * every referenced resource exists, is a PNG and has pixels,
  * the boundary has a positive size and stays inside the page area,
  * the CTM only carries a scale (the export draws rotated pictures as rotated
    pixels, never as a rotated object).

Whether the pixels have the right orientation is checked by the image tests
(fix/test/filter/qa/ofd/image.cxx) and by comparing the render with the PDF.
"""
import re
import struct
import sys
import zipfile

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
    path = sys.argv[1]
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
            if len(ctm) == 6 and (abs(ctm[1]) > 1e-6 or abs(ctm[2]) > 1e-6):
                failures.append(f"{page} object {number}: rotated CTM {ctm}")
            entry = resource_files.get(resource, "")
            data = archive.read(entry) if entry in names else None
            size = png_size(data) if data else None
            if not size:
                failures.append(f"{page} object {number}: resource {entry} is not a PNG")
                continue
            resources.append(size)
            print(f"  {number}: boundary {' '.join(f'{v:.2f}' for v in boundary)}"
                  f" ctm {' '.join(f'{v:.2f}' for v in ctm) if ctm else 'identity'}"
                  f" resource {size[0]}x{size[1]}")

    if failures:
        print("FAILED")
        for failure in failures:
            print(f"  {failure}")
        return 1
    print(f"OK ({len(pages)} pages, {len(resources)} image resources)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
