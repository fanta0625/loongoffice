#!/usr/bin/env python3
"""Checks JPEG passthrough in a PDF exported from OFD reader pages.

    python3 check-ofd-pdf-jpeg.py <exported.pdf> --ofd <source.ofd>
                                   --engine <libofd.so> [--pages 1,250,500]

A native OFD reader page is embedded as a Form XObject that wraps the engine's
own single-page PDF.  This checker follows Form XObjects and their resources
recursively and inspects every Image XObject that is actually drawn:

  * the drawn image streams of the exported page must equal the engine page's
    image streams (filter chain, raw stream bytes and dimensions), proving that
    the embedding step neither re-encoded nor dropped an image;
  * an image using /DCTDecode is unwrapped through any outer PDF filters to the
    JPEG bytes before DCT decoding; its SHA-256, length and coded dimensions
    must equal a MultiMedia resource of the OFD package (no re-saved JPEG is
    accepted as evidence);
  * with --require-dct every drawn image must be /DCTDecode, which is used for
    controlled passthrough samples.

Legitimate non-JPEG or fallback images keep the engine's decoded image stream.
"""
import argparse
import hashlib
import importlib.util
import posixpath
import re
import struct
import sys
import zipfile
import zlib
from pathlib import Path


def load_textcheck():
    path = Path(__file__).with_name("check-ofd-pdf-text.py")
    spec = importlib.util.spec_from_file_location("check_ofd_pdf_text", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


T = load_textcheck()


def filters_of(document, stream):
    value = document.resolve(stream.dictionary.get("Filter"))
    if value is None:
        return []
    if isinstance(value, str):
        return [str(value)]
    return [str(document.resolve(item)) for item in document.resolve(value)]


def unwrap_to_jpeg(filters, raw):
    """Remove outer wrappers in PDF filter order before /DCTDecode."""
    if not filters or filters[-1] != "DCTDecode":
        return None
    data = raw
    for name in filters[:-1]:
        if name == "FlateDecode":
            data = zlib.decompress(data)
        elif name == "ASCIIHexDecode":
            hexdata = re.sub(rb"\s+", b"", data)
            if hexdata.endswith(b">"):
                hexdata = hexdata[:-1]
            if len(hexdata) % 2:
                hexdata += b"0"
            data = bytes.fromhex(hexdata.decode("ascii"))
        elif name == "ASCII85Decode":
            data = base64_a85(data)
        else:
            raise ValueError(f"unsupported outer filter {name}")
    return data


def base64_a85(data):
    import base64
    if data.endswith(b"~>"):
        data = data[:-2]
    return base64.a85decode(data, adobe=False, ignorechars=b" \t\r\n")


def jpeg_dimensions(data):
    if len(data) < 4 or data[:2] != b"\xff\xd8":
        raise ValueError("not a JPEG stream")
    pos = 2
    while pos + 4 <= len(data):
        if data[pos] != 0xFF:
            pos += 1
            continue
        while pos < len(data) and data[pos] == 0xFF:
            pos += 1
        if pos >= len(data):
            break
        marker = data[pos]
        pos += 1
        if marker in (0xD8, 0xD9) or 0xD0 <= marker <= 0xD7:
            continue
        if marker == 0x01:
            continue
        if pos + 2 > len(data):
            break
        length = int.from_bytes(data[pos:pos + 2], "big")
        if length < 2 or pos + length > len(data):
            break
        if marker in (0xC0, 0xC1, 0xC2, 0xC3, 0xC5, 0xC6, 0xC7,
                      0xC9, 0xCA, 0xCB, 0xCD, 0xCE, 0xCF):
            payload = data[pos + 2:pos + length]
            if len(payload) < 5:
                break
            height = int.from_bytes(payload[1:3], "big")
            width = int.from_bytes(payload[3:5], "big")
            precision = payload[0]
            components = payload[5] if len(payload) >= 6 else 0
            return width, height, precision, components, marker
        pos += length
    raise ValueError("JPEG has no SOF marker")


def drawn_images(document, owner, resources, depth=0):
    """Collect drawn Image XObjects in content-stream order, following Forms."""
    uses = []
    if depth > 32:
        return uses
    if isinstance(owner, T.Stream):
        body = owner.data()
    else:
        contents = document.resolve(owner.get("Contents"))
        streams = contents if isinstance(contents, list) else [contents]
        body = b""
        for item in streams:
            stream = document.resolve(item)
            if isinstance(stream, T.Stream):
                body += stream.data() + b"\n"
    lexer = T.Lexer(body)
    operands = []
    while True:
        token = lexer.token()
        if token is None:
            return uses
        if isinstance(token, (T.EndArray, T.EndDict)):
            continue
        if isinstance(token, T.Operator):
            current, operands = operands, []
            if token != "Do" or not current:
                continue
            entries = document.resolve(resources.get("XObject")) or {}
            if not isinstance(entries, dict):
                continue
            value = entries.get(str(current[-1]))
            number = value.number if isinstance(value, T.Reference) else 0
            stream = document.resolve(value)
            if not isinstance(stream, T.Stream):
                continue
            subtype = stream.dictionary.get("Subtype")
            if subtype == "Image":
                filters = filters_of(document, stream)
                width = document.resolve(stream.dictionary.get("Width"))
                height = document.resolve(stream.dictionary.get("Height"))
                uses.append({
                    "number": number,
                    "name": str(current[-1]),
                    "filters": filters,
                    "width": width,
                    "height": height,
                    "raw": stream.raw,
                    "colorspace": document.resolve(stream.dictionary.get("ColorSpace")),
                })
            elif subtype == "Form":
                nested = document.resolve(stream.dictionary.get("Resources")) or resources
                uses.extend(drawn_images(document, stream, nested, depth + 1))
            continue
        operands.append(T.parse_object(lexer, token))
    return uses


def page_images(document, page_index):
    page = document.pages[page_index]
    resources = document.resolve(page.get("Resources")) or {}
    return drawn_images(document, page, resources)


def ofd_resources(ofd_path):
    result = []
    with zipfile.ZipFile(ofd_path) as archive:
        names = set(archive.namelist())
        for entry in archive.namelist():
            if not entry.lower().endswith(".xml"):
                continue
            try:
                text = archive.read(entry).decode("utf-8", "replace")
            except OSError:
                continue
            if "MultiMedia" not in text:
                continue
            folder = posixpath.dirname(entry)
            match = re.search(r"<(?:[\w.-]+:)?Res\b([^>]*)>", text)
            if match:
                base = re.search(r'\bBaseLoc="([^"]*)"', match.group(1))
                if base:
                    folder = posixpath.join(folder, base.group(1).strip("/"))
            for media in re.finditer(
                    r"<(?:[\w.-]+:)?MultiMedia\b([^>]*)>(.*?)</(?:[\w.-]+:)?MultiMedia>",
                    text, re.S):
                attrs, body = media.group(1), media.group(2)
                identifier = re.search(r'\bID="([^"]+)"', attrs)
                filename = re.search(
                    r"<(?:[\w.-]+:)?MediaFile>\s*([^<]+?)\s*</(?:[\w.-]+:)?MediaFile>",
                    body)
                if not identifier or not filename:
                    continue
                relative = filename.group(1).strip()
                candidates = [
                    posixpath.join(folder, relative),
                    relative,
                    posixpath.normpath(posixpath.join(folder, relative)),
                    posixpath.normpath(relative),
                ]
                resolved = next((item for item in candidates if item in names), None)
                if not resolved:
                    continue
                data = archive.read(resolved)
                kind = "JPEG"
                try:
                    jpeg_dimensions(data)
                except ValueError:
                    kind = "other"
                result.append({
                    "id": identifier.group(1),
                    "path": resolved,
                    "size": len(data),
                    "sha256": hashlib.sha256(data).hexdigest(),
                    "kind": kind,
                    "data": data,
                })
    return result


def describe_source(use, resources):
    filters = use["filters"]
    if filters and filters[-1] == "DCTDecode":
        try:
            jpeg = unwrap_to_jpeg(filters, use["raw"])
        except Exception as error:  # noqa: BLE001 - report malformed stream
            return None, f"invalid DCT stream: {error}"
        if jpeg is None:
            return None, "DCTDecode without extractable JPEG"
        digest = hashlib.sha256(jpeg).hexdigest()
        source = next((item for item in resources
                       if item["size"] == len(jpeg) and item["sha256"] == digest), None)
        if source is None:
            return None, "JPEG bytes do not match any OFD resource"
        try:
            width, height, precision, components, marker = jpeg_dimensions(jpeg)
        except ValueError as error:
            return source, f"invalid source JPEG: {error}"
        if (width, height) != (use["width"], use["height"]):
            return source, (f"JPEG dimensions {width}x{height} differ from PDF "
                            f"{use['width']}x{use['height']}")
        if precision != 8 or components != 3 or marker != 0xC0:
            return source, (f"source JPEG is not 8-bit RGB baseline "
                            f"(precision {precision}, components {components}, "
                            f"SOF 0x{marker:02x})")
        return source, None
    return None, None


def signature(use):
    return (tuple(use["filters"]), use["raw"], use["width"], use["height"])


def resource_dimensions(item):
    data = item["data"]
    if item["kind"] == "JPEG":
        try:
            return jpeg_dimensions(data)[:2]
        except ValueError:
            return None
    if len(data) >= 24 and data[:8] == b"\x89PNG\r\n\x1a\n":
        return (int.from_bytes(data[16:20], "big"),
                int.from_bytes(data[20:24], "big"))
    return None


def jpeg_fallback_reason(data):
    if len(data) < 4 or data[:2] != b"\xff\xd8":
        return "non-JPEG source"
    pos = 2
    while pos + 4 <= len(data):
        if data[pos] != 0xFF:
            pos += 1
            continue
        while pos < len(data) and data[pos] == 0xFF:
            pos += 1
        if pos >= len(data):
            break
        marker = data[pos]
        pos += 1
        if marker in (0xD8, 0xD9) or 0xD0 <= marker <= 0xD7 or marker == 0x01:
            continue
        if pos + 2 > len(data):
            break
        length = int.from_bytes(data[pos:pos + 2], "big")
        if length < 2 or pos + length > len(data):
            break
        payload = data[pos + 2:pos + length]
        if marker in (0xC0, 0xC1, 0xC2, 0xC3, 0xC5, 0xC6, 0xC7,
                      0xC9, 0xCA, 0xCB, 0xCD, 0xCE, 0xCF):
            if marker != 0xC0:
                return "progressive/non-baseline JPEG"
            components = payload[5] if len(payload) >= 6 else 0
            if components == 1:
                return "grayscale JPEG"
            if components == 4:
                return "CMYK JPEG"
            return "valid JPEG (mask/transparency or flattened)"
        if marker == 0xE1 and payload.startswith(b"Exif\x00\x00"):
            return "EXIF orientation"
        if marker == 0xE2 and payload.startswith(b"ICC_PROFILE\x00"):
            return "ICC profile"
        pos += length
    return "JPEG"


def failure_for_fallback(use, resources):
    """A short description of why a decoded image is not DCT."""
    width, height = use["width"], use["height"]
    candidates = [item for item in resources
                  if resource_dimensions(item) == (width, height)]
    if candidates:
        reasons = []
        for item in candidates:
            if item["kind"] == "other":
                reason = "non-JPEG source (PNG/bitmap)"
            else:
                reason = jpeg_fallback_reason(item["data"])
            if reason not in reasons:
                reasons.append(reason)
        return "/".join(reasons)
    return f"decoded image ({'/'.join(use['filters']) or 'no filter'})"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("pdf")
    parser.add_argument("--ofd", required=True)
    parser.add_argument("--engine", required=True, help="libofd.so of the build under test")
    parser.add_argument("--pages", default="1",
                        help="1,250,500 or 'first,last' or 'all' or '1-500:50'")
    parser.add_argument("--dpi", type=int, default=300)
    parser.add_argument("--require-dct", action="store_true",
                        help="every drawn image on every checked page must be /DCTDecode")
    arguments = parser.parse_args()

    exported = T.Pdf(Path(arguments.pdf).read_bytes())
    print(f"exported PDF: {arguments.pdf}, {len(exported.pages)} page(s)")
    try:
        indices = T.selected(arguments.pages, len(exported.pages))
    except ValueError as error:
        print(f"FAILED: {error}", file=sys.stderr)
        return 1

    sources = ofd_resources(arguments.ofd)
    print(f"source OFD: {arguments.ofd}, {len(sources)} image resource(s)")

    failures = []
    total_images = 0
    total_dct = 0
    total_jpeg_bytes = 0
    for index in indices:
        label = f"page {index + 1}"
        uses = page_images(exported, index)
        reference_pdf, _ = T.engine_pdf(arguments.engine, arguments.ofd, index,
                                        arguments.dpi)
        reference = T.Pdf(reference_pdf)
        reference_uses = page_images(reference, 0)
        if [signature(use) for use in uses] != [signature(use) for use in reference_uses]:
            failures.append(f"{label}: exported images differ from the engine page "
                            f"({len(uses)} vs {len(reference_uses)} image(s))")
        if arguments.require_dct and not uses:
            failures.append(f"{label}: no drawn Image XObject")
        total_images += len(uses)
        for use in uses:
            filters = use["filters"]
            source, problem = describe_source(use, sources)
            dct = bool(filters and filters[-1] == "DCTDecode")
            if dct:
                total_dct += 1
                jpeg = unwrap_to_jpeg(filters, use["raw"])
                total_jpeg_bytes += len(jpeg) if jpeg is not None else len(use["raw"])
            if dct and problem:
                failures.append(f"{label}: image {use['number']} {problem}")
            if arguments.require_dct and not dct:
                failures.append(f"{label}: image {use['number']} is not /DCTDecode "
                                f"({use['filters']})")
            if dct and source:
                print(f"  {label}: image {use['number']} {use['width']}x{use['height']} "
                      f"/DCTDecode {len(unwrap_to_jpeg(filters, use['raw']))} bytes "
                      f"sha256={source['sha256']} source={source['path']} match=yes")
            elif dct:
                print(f"  {label}: image {use['number']} {use['width']}x{use['height']} "
                      f"/DCTDecode ({'/'.join(filters)}) match=no")
            else:
                print(f"  {label}: image {use['number']} {use['width']}x{use['height']} "
                      f"{'/'.join(filters) or 'no filter'} fallback="
                      f"{failure_for_fallback(use, sources)}")

    print(f"checked {len(indices)} page(s), {total_images} drawn image(s), "
          f"{total_dct} /DCTDecode, {total_jpeg_bytes} JPEG stream bytes")
    if failures:
        print("FAILED")
        for failure in failures:
            print(f"  {failure}")
        return 1
    print("OK (images match the engine page and /DCTDecode streams match OFD resources)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
