#!/usr/bin/env python3
"""Checks the text layer of a PDF exported from OFD reader pages.

    python3 check-ofd-pdf-text.py <exported.pdf> --ofd <source.ofd>
                                  --engine <libofd.so> [--pages 1,250,500]

A native OFD reader page is embedded as a single Form XObject that wraps the
engine's own single-page PDF, so the page text lives in the XObject's content
stream and in the resources the XObject references, not in the page content.
The engine writes that PDF with cairo_show_text_glyphs: every character is one
glyph of an embedded, subsetted font with a ToUnicode map.

For every checked page the script

  * follows /XObject ... /Subtype /Form recursively and collects the Tj/TJ text
    of every content stream it reaches, decoded through each font's ToUnicode,
  * requires the page to reference a Form XObject that carries a font resource
    and text, which proves that the page was embedded as vector content and not
    as a raster preview,
  * requires an embedded subset font file and a ToUnicode map for every font it
    draws with, and no unmapped glyph,
  * exports the same page directly through libofd.so and compares the text with
    the text of the exported page: the embedding step must not change, drop,
    duplicate or reorder characters,
  * checks whitespace as a real character of the text (spaces are compared
    as they are, so a missing or extra space differs), and rejects an empty
    selection or an out-of-range page.

Legitimate image or outline pages may have no text at all.  For known body-text
samples --require-text asserts independently of the engine that every checked
page has non-space characters, and --expect-text/--expect-file compares it with
the expected source text.

The comparison with the engine's own per-page PDF is the integration invariant
of the PDF export; the text of that PDF is checked character for character
against the OFD package by tests/pdf_text.py in ofd-engine.
"""
import argparse
import ctypes as C
import re
import sys
import zipfile
import zlib
from pathlib import Path

WHITESPACE = b" \t\r\n\f\x00"
DELIMITERS = b"()<>[]{}/%"


class Name(str):
    pass


class String(bytes):
    pass


class Array(list):
    pass


class Dict(dict):
    pass


class EndArray:
    pass


class EndDict:
    pass


class Operator(str):
    pass


class Reference:
    def __init__(self, number, generation=0):
        self.number = number
        self.generation = generation

    def __repr__(self):
        return f"{self.number} {self.generation} R"


class Stream:
    def __init__(self, dictionary, raw):
        self.dictionary = dictionary
        self.raw = raw

    def data(self):
        filters = self.dictionary.get("Filter")
        if filters is None:
            return self.raw
        if isinstance(filters, Name):
            filters = [filters]
        data = self.raw
        for name in filters:
            if name != "FlateDecode":
                raise ValueError(f"unsupported stream filter {name}")
        value = zlib.decompress(data)
        predictor = 1
        parameters = self.dictionary.get("DecodeParms")
        if isinstance(parameters, dict):
            predictor = parameters.get("Predictor", 1)
        if predictor <= 1:
            return value
        # PNG predictors: one filter byte per row.
        columns = parameters.get("Columns", 1)
        colors = parameters.get("Colors", 1)
        bits = parameters.get("BitsPerComponent", 8)
        stride = (columns * colors * bits + 7) // 8
        rows = []
        previous = bytearray(stride)
        for start in range(0, len(value), stride + 1):
            kind = value[start]
            row = bytearray(value[start + 1:start + 1 + stride])
            for index in range(stride):
                left = row[index - 1] if index else 0
                up = previous[index]
                if kind == 0:
                    continue
                if kind == 1:
                    row[index] = (row[index] + left) & 0xFF
                elif kind == 2:
                    row[index] = (row[index] + up) & 0xFF
                elif kind == 3:
                    row[index] = (row[index] + ((left + up) >> 1)) & 0xFF
                elif kind == 4:
                    corner = previous[index - 1] if index else 0
                    estimate = left + up - corner
                    distance = (abs(estimate - left), abs(estimate - up), abs(estimate - corner))
                    nearest = (left, up, corner)[distance.index(min(distance))]
                    row[index] = (row[index] + nearest) & 0xFF
                else:
                    raise ValueError(f"unsupported PNG predictor {kind}")
            rows.append(bytes(row))
            previous = row
        return b"".join(rows)


class Lexer:
    def __init__(self, data, position=0):
        self.data = data
        self.position = position

    def skip(self):
        while self.position < len(self.data):
            byte = self.data[self.position]
            if byte in WHITESPACE:
                self.position += 1
            elif byte == 0x25:
                while self.position < len(self.data) and self.data[self.position] not in b"\r\n":
                    self.position += 1
            else:
                return

    def token(self):
        self.skip()
        data, position = self.data, self.position
        if position >= len(data):
            return None
        byte = data[position]
        if byte == 0x2F:
            end = position + 1
            while end < len(data) and data[end] not in WHITESPACE and data[end] not in DELIMITERS:
                end += 1
            self.position = end
            return Name(data[position + 1:end].decode("latin-1"))
        if byte == 0x28:
            depth, end, out = 1, position + 1, bytearray()
            while end < len(data) and depth:
                if data[end] == 0x5C:  # escaped byte
                    end += 1
                    if end >= len(data):
                        break
                    escape = data[end]
                    simple = {0x6E: 10, 0x72: 13, 0x74: 9, 0x62: 8, 0x66: 12,
                              0x28: 0x28, 0x29: 0x29, 0x5C: 0x5C}
                    if escape in simple:
                        out.append(simple[escape])
                        end += 1
                    elif 0x30 <= escape <= 0x37:
                        value = 0
                        for _ in range(3):
                            if end >= len(data) or not 0x30 <= data[end] <= 0x37:
                                break
                            value = value * 8 + data[end] - 0x30
                            end += 1
                        out.append(value & 0xFF)
                    elif escape in (0x0A, 0x0D):
                        end += 1
                        if escape == 0x0D and end < len(data) and data[end] == 0x0A:
                            end += 1
                    else:
                        out.append(escape)
                        end += 1
                    continue
                if data[end] == 0x28:
                    depth += 1
                elif data[end] == 0x29:
                    depth -= 1
                    if not depth:
                        break
                out.append(data[end])
                end += 1
            self.position = end + 1
            return String(bytes(out))
        if byte == 0x3C:
            if data[position:position + 2] == b"<<":
                self.position = position + 2
                return Dict()
            end = data.find(b">", position + 1)
            if end < 0:
                raise ValueError("unterminated hex string")
            digits = re.sub(rb"[^0-9A-Fa-f]", b"", data[position + 1:end])
            if len(digits) % 2:
                digits += b"0"
            self.position = end + 1
            return String(bytes.fromhex(digits.decode()))
        if byte == 0x5B:
            self.position = position + 1
            return Array()
        if byte == 0x5D:
            self.position += 1
            return EndArray()
        if byte == 0x3E:
            if data[position:position + 2] == b">>":
                self.position = position + 2
                return EndDict()
            self.position += 1
            return Operator(">")
        if byte in b"+-.0123456789":
            end = position
            while end < len(data) and data[end] in b"+-.0123456789":
                end += 1
            text = data[position:end]
            self.position = end
            try:
                return int(text) if b"." not in text else float(text)
            except ValueError:
                return Operator(text.decode("latin-1"))
        end = position
        while end < len(data) and data[end] not in WHITESPACE and data[end] not in DELIMITERS:
            end += 1
        if end == position:
            self.position += 1
            return Operator(data[position:position + 1].decode("latin-1"))
        self.position = end
        word = data[position:end].decode("latin-1")
        if word == "true":
            return True
        if word == "false":
            return False
        if word == "null":
            return None
        return Operator(word)


def parse_object(lexer, token=None):
    if token is None:
        token = lexer.token()
    if isinstance(token, Array):
        while True:
            item = lexer.token()
            if item is None:
                raise ValueError("unterminated array")
            if isinstance(item, EndArray):
                return token
            token.append(parse_object(lexer, item))
    if isinstance(token, Dict):
        while True:
            key = lexer.token()
            if isinstance(key, EndDict) or key is None:
                return token
            token[str(key)] = parse_object(lexer)
    if isinstance(token, int):
        saved = lexer.position
        generation, keyword = lexer.token(), lexer.token()
        if isinstance(generation, int) and keyword == "R":
            lexer.position = saved
            return Reference(token, generation)
        lexer.position = saved
    return token


def utf16(data):
    if len(data) % 2:
        data = b"\0" + data
    return data.decode("utf-16-be", "replace").lstrip("\ufeff")


def parse_cmap(data):
    mapping = {}
    text = data.decode("latin-1")
    for body in re.findall(r"beginbfchar(.*?)endbfchar", text, re.S):
        for match in re.finditer(r"<([0-9A-Fa-f]+)>\s*<([0-9A-Fa-f]*)>", body):
            mapping[int(match.group(1), 16)] = utf16(bytes.fromhex(match.group(2)))
    for body in re.findall(r"beginbfrange(.*?)endbfrange", text, re.S):
        for match in re.finditer(r"<([0-9A-Fa-f]+)>\s*<([0-9A-Fa-f]+)>\s*"
                                 r"(<[0-9A-Fa-f]*>|\[[^\]]*\])", body):
            low, high, target = int(match.group(1), 16), int(match.group(2), 16), match.group(3)
            if target.startswith("["):
                for offset, value in enumerate(re.findall(r"<([0-9A-Fa-f]*)>", target)):
                    mapping[low + offset] = utf16(bytes.fromhex(value))
            else:
                start = bytes.fromhex(target[1:-1])
                if not start:
                    continue
                base = int.from_bytes(start, "big")
                for offset in range(high - low + 1):
                    value = base + offset
                    mapping[low + offset] = utf16(value.to_bytes(len(start), "big"))
    return mapping


class Pdf:
    """Objects, page tree and text extraction of a PDF written by cairo or by
    the PDF writer (which copies the engine's streams into Form XObjects)."""

    def __init__(self, data):
        self.data = data
        self.objects = {}
        self._read_objects()
        self.fonts = {}
        self.font_cache = {}
        self.pages = self._page_list()
        self._last_position = None

    def _read_objects(self):
        data = self.data
        for match in re.finditer(rb"(\d+)\s+(\d+)\s+obj\b", data):
            number = int(match.group(1))
            lexer = Lexer(data, match.end())
            value = parse_object(lexer)
            if isinstance(value, Dict):
                saved = lexer.position
                word = lexer.token()
                if isinstance(word, Operator) and word == "stream":
                    start = lexer.position
                    if data[start:start + 2] == b"\r\n":
                        start += 2
                    elif data[start:start + 1] in (b"\n", b"\r"):
                        start += 1
                    length = value.get("Length")
                    end = start + length if isinstance(length, int) else -1
                    if end < 0 or data[end:end + 9] != b"endstream":
                        end = data.find(b"endstream", start)
                        if end < 0:
                            raise ValueError("unterminated stream")
                        if data[start:end].endswith(b"\r\n"):
                            end -= 2
                        elif data[start:end].endswith((b"\n", b"\r")):
                            end -= 1
                    value = Stream(value, data[start:end])
                else:
                    lexer.position = saved
            self.objects[number] = value
        for value in list(self.objects.values()):
            if not isinstance(value, Stream) or value.dictionary.get("Type") != "ObjStm":
                continue
            body = value.data()
            count, first = value.dictionary.get("N", 0), value.dictionary.get("First", 0)
            header = Lexer(body)
            for _ in range(count):
                number, offset = parse_object(header), parse_object(header)
                if number not in self.objects:
                    self.objects[number] = parse_object(Lexer(body, first + offset))

    def resolve(self, value):
        for _ in range(8):
            if not isinstance(value, Reference):
                return value
            value = self.objects.get(value.number)
        raise ValueError("reference loop")

    def _page_list(self):
        catalog = next((value for value in self.objects.values()
                        if isinstance(value, Dict) and value.get("Type") == "Catalog"), None)
        if catalog is None:
            raise ValueError("no document catalog")
        pages = []

        def walk(node, depth):
            node = self.resolve(node)
            if not isinstance(node, Dict) or depth > 32:
                return
            if node.get("Type") == "Pages":
                for kid in self.resolve(node.get("Kids")) or []:
                    walk(kid, depth + 1)
            else:
                pages.append(node)

        walk(catalog.get("Pages"), 0)
        if not pages:
            pages = [value for value in self.objects.values()
                     if isinstance(value, Dict) and value.get("Type") == "Page"]
        return pages

    def font(self, resources, name):
        entries = self.resolve((resources or {}).get("Font")) or {}
        reference = entries.get(name)
        key = reference.number if isinstance(reference, Reference) else (id(resources), name)
        if key in self.font_cache:
            return self.font_cache[key]
        dictionary = self.resolve(reference)
        if not isinstance(dictionary, Dict):
            return None
        descriptor = self.resolve(dictionary.get("FontDescriptor")) or {}
        if not isinstance(descriptor, Dict):
            descriptor = {}
        for item in self.resolve(dictionary.get("DescendantFonts")) or []:
            item = self.resolve(item)
            if isinstance(item, Dict):
                nested = self.resolve(item.get("FontDescriptor"))
                if isinstance(nested, Dict):
                    descriptor = nested
        embedded = any(isinstance(self.resolve(descriptor.get(key)), Stream)
                       for key in ("FontFile", "FontFile2", "FontFile3"))
        cmap = self.resolve(dictionary.get("ToUnicode"))
        mapping = parse_cmap(cmap.data()) if isinstance(cmap, Stream) else {}
        base_font = str(dictionary.get("BaseFont") or "")
        info = {"name": name, "subtype": dictionary.get("Subtype"), "identity":
                dictionary.get("Subtype") == "Type0", "embedded": embedded,
                "subset": bool(re.match(r"^[A-Z]{6}\+", base_font)),
                "base_font": base_font, "codes": len(mapping), "to_unicode": mapping}
        self.font_cache[key] = info
        return info

    def text(self, index):
        """Extract page text, following Form XObjects with their own resources."""
        page = self.pages[index]
        chunks = []
        self._last_position = None
        self.glyph_paths = 0
        self.forms = 0
        self.images = 0
        self.text_forms = 0
        self.fonts = {}
        self._content(page, self.resolve(page.get("Resources")) or {}, chunks, 0)
        return "".join(chunk for _, chunk in chunks), chunks

    def _content(self, owner, resources, chunks, depth):
        if depth > 32:
            return
        contents = self.resolve(owner.get("Contents")) if isinstance(owner, Dict) else None
        if contents is None and isinstance(owner, Stream):
            contents = owner
        streams = contents if isinstance(contents, list) else [contents]
        data = b""
        for item in streams:
            stream = self.resolve(item)
            if isinstance(stream, Stream):
                data += stream.data() + b"\n"
        if not data:
            return
        before = len(chunks)
        self._interpret(data, resources, chunks, depth)
        if isinstance(owner, Stream) and owner.dictionary.get("Subtype") == "Form":
            self.forms += 1
            if len(chunks) > before:
                self.text_forms += 1

    def _interpret(self, data, resources, chunks, depth):
        lexer = Lexer(data)
        operands = []
        font = None
        actual = []
        while True:
            token = lexer.token()
            if token is None:
                return
            if isinstance(token, (EndArray, EndDict)):
                continue
            if isinstance(token, Operator):
                current, operands = operands, []
                if token in ("m", "l", "c", "v", "y"):
                    self.glyph_paths += 1
                elif token == "Tf" and len(current) == 2:
                    font = str(current[0])
                elif token == "Tj" and current:
                    self._show(font, resources, [current[-1]], actual, chunks)
                elif token == "TJ" and current and isinstance(current[-1], list):
                    self._show(font, resources, current[-1], actual, chunks)
                elif token in ("'", '"') and current:
                    self._show(font, resources, [current[-1]], actual, chunks)
                elif token in ("Tm", "Td", "TD", "T*"):
                    self._last_position = current
                elif token == "Do" and current:
                    self._xobject(resources, current[-1], chunks, depth)
                elif token == "BDC" and len(current) >= 2:
                    span = current[-1]
                    text = None
                    if isinstance(span, Dict) and isinstance(span.get("ActualText"), bytes):
                        text = span["ActualText"]
                    actual.append(text)
                elif token == "BMC":
                    actual.append(None)
                elif token == "EMC" and actual:
                    actual.pop()
                continue
            operands.append(parse_object(lexer, token))

    def _xobject(self, resources, name, chunks, depth):
        entries = self.resolve((resources or {}).get("XObject")) or {}
        stream = self.resolve(entries.get(str(name)))
        if not isinstance(stream, Stream):
            return
        subtype = stream.dictionary.get("Subtype")
        if subtype == "Image":
            self.images += 1
        elif subtype == "Form":
            nested = self.resolve(stream.dictionary.get("Resources")) or resources
            self._content(stream, nested, chunks, depth + 1)

    def _show(self, font, resources, items, actual, chunks):
        info = self.font(resources, font) if font else None
        overrides = [text for text in actual if text is not None]
        if overrides:
            text = "".join(utf16(text) for text in overrides)
            chunks.append((font, text))
            return
        if info:
            self.fonts[font] = info
        width = 2 if info and info["identity"] else 1
        mapping = info["to_unicode"] if info else {}
        for item in items:
            if not isinstance(item, bytes):
                continue
            out = []
            for index in range(0, len(item) - width + 1, width):
                code = int.from_bytes(item[index:index + width], "big")
                out.append(mapping.get(code, "\ufffd"))
            text = "".join(out)
            if text:
                chunks.append((font, text))


PDF_WRITE = C.CFUNCTYPE(C.c_int32, C.c_void_p, C.POINTER(C.c_ubyte), C.c_size_t)


def engine_pdf(library_path, ofd, index, dpi):
    """Export one page through the engine's C ABI, like printGraphic() does."""
    lib = C.CDLL(library_path)
    lib.ofd_open_file.argtypes = [C.c_char_p, C.POINTER(C.c_void_p)]
    lib.ofd_load_page.argtypes = [C.c_void_p, C.c_int32, C.POINTER(C.c_void_p)]
    lib.ofd_write_pdf_page.argtypes = [C.c_void_p, C.c_int32, C.c_int32, PDF_WRITE,
                                       C.c_void_p, C.POINTER(C.c_uint32), C.c_void_p,
                                       C.c_void_p, C.c_void_p]
    lib.ofd_page_count.argtypes = [C.c_void_p]
    lib.ofd_page_count.restype = C.c_int32
    document, page = C.c_void_p(), C.c_void_p()
    if lib.ofd_open_file(ofd.encode(), C.byref(document)) != 0:
        raise ValueError(f"unable to open {ofd}")
    count = lib.ofd_page_count(document)
    try:
        if lib.ofd_load_page(document, index, C.byref(page)) != 0:
            raise ValueError(f"unable to load page {index + 1}")
        chunks = []

        def write(user, data, length):
            chunks.append(C.string_at(data, length))
            return 0

        callback = PDF_WRITE(write)
        warnings = C.c_uint32(0)
        status = lib.ofd_write_pdf_page(page, dpi, dpi, callback, None, C.byref(warnings),
                                        None, None, None)
        if status != 0:
            raise ValueError(f"ofd_write_pdf_page(page {index + 1}) failed with {status}")
        return b"".join(chunks), count
    finally:
        if page:
            lib.ofd_close_page(page)
        lib.ofd_close_document(document)


def strip(text):
    return re.sub(r"\s+", "", text)


def expected_body(text):
    """Expected source text: normalize line endings and drop a trailing newline."""
    return text.replace("\r\n", "\n").replace("\r", "\n").rstrip("\n")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("pdf")
    parser.add_argument("--ofd", required=True)
    parser.add_argument("--engine", required=True, help="libofd.so of the build under test")
    parser.add_argument("--pages", default="1",
                        help="1,250,500 or 'first,last' or 'all' or '1-500:50'")
    parser.add_argument("--dpi", type=int, default=300)
    parser.add_argument("--require-text", action="store_true",
                        help="fail when a checked body-text page has no text")
    expected = parser.add_mutually_exclusive_group()
    expected.add_argument("--expect-text",
                          help="expected original text of the one checked page")
    expected.add_argument("--expect-file",
                          help="file with the expected original text of the one checked page")
    arguments = parser.parse_args()

    exported = Pdf(open(arguments.pdf, "rb").read())
    print(f"exported PDF: {arguments.pdf}, {len(exported.data)} bytes, "
          f"{len(exported.pages)} page(s)")

    with zipfile.ZipFile(arguments.ofd) as archive:
        names = archive.namelist()
        document = next(n for n in names if n.endswith("Document.xml") and n.count("/") == 1)
        pages = len(re.findall(r"<ofd:Page\b[^>]*BaseLoc=", archive.read(document).decode()))
    print(f"source OFD: {arguments.ofd}, {pages} page(s)")

    expected_text = None
    if arguments.expect_text is not None:
        expected_text = arguments.expect_text
    elif arguments.expect_file is not None:
        expected_text = Path(arguments.expect_file).read_text(encoding="utf-8")

    failures = []
    indices = []
    if pages <= 0:
        failures.append("the OFD has no pages")
    elif len(exported.pages) != pages:
        failures.append(f"the PDF has {len(exported.pages)} page(s), the OFD {pages}")
    else:
        try:
            indices = selected(arguments.pages, pages)
        except ValueError as error:
            failures.append(str(error))
        else:
            if not indices:
                failures.append("no pages were selected")
    if expected_text is not None:
        if len(indices) != 1:
            failures.append("--expect-text/--expect-file needs exactly one selected page")
        elif not strip(expected_text):
            failures.append("the expected text is empty")

    require_text = arguments.require_text or expected_text is not None
    total = 0
    for index in indices:
        text, runs = exported.text(index)
        reference, _ = engine_pdf(arguments.engine, arguments.ofd, index, arguments.dpi)
        expected_page = Pdf(reference).text(0)[0]
        fonts = exported.fonts
        total += len(strip(text))
        label = f"page {index + 1}"
        print(f"  {label}: {len(strip(text))} chars, {len(runs)} run(s), "
              f"{exported.forms} Form XObject(s), {exported.text_forms} with text, "
              f"{exported.images} image object(s), {len(fonts)} font(s), "
              f"{exported.glyph_paths} outline segment(s)")
        if text != expected_page:
            failures.append(f"{label}: text differs from the engine page "
                            f"({len(strip(text))} vs {len(strip(expected_page))} characters)")
        if expected_page and not exported.text_forms:
            failures.append(f"{label}: the page text is not inside a Form XObject "
                            f"(raster preview?)")
        if require_text and not strip(text):
            failures.append(f"{label}: no text in the page (empty text layer)")
        if expected_text is not None and text != expected_body(expected_text):
            failures.append(f"{label}: text differs from the expected source text")
        if "\ufffd" in text:
            failures.append(f"{label}: a drawn glyph has no ToUnicode entry")
        for name, info in fonts.items():
            if not info["to_unicode"]:
                failures.append(f"{label}: font {name} has no ToUnicode map")
            if not info["embedded"]:
                failures.append(f"{label}: font {name} is not embedded")
            if not info["subset"]:
                failures.append(f"{label}: font {name} is not a subset")

    print(f"checked {len(indices)} page(s), {total} non-space characters")
    if failures:
        print("FAILED")
        for failure in failures:
            print(f"  {failure}")
        return 1
    print(f"OK ({len(indices)} page(s), text matches the engine page by page)")
    return 0


def page_index(token, pages):
    token = token.strip().lower()
    if token == "first":
        return 0
    if token == "last":
        return pages - 1
    try:
        number = int(token)
    except ValueError:
        raise ValueError(f"invalid page number {token!r}")
    if number < 1 or number > pages:
        raise ValueError(f"page {number} is outside 1-{pages}")
    return number - 1


def selected(specification, pages):
    if pages <= 0:
        raise ValueError("the document has no pages")
    if specification.strip().lower() == "all":
        return list(range(pages))
    result = []
    for part in specification.split(","):
        part = part.strip()
        if not part:
            continue
        step = 1
        if ":" in part:
            part, text = part.split(":", 1)
            try:
                step = int(text)
            except ValueError:
                raise ValueError(f"invalid page step {text!r}")
            if step < 1:
                raise ValueError("the page step must be positive")
        if "-" in part:
            start, end = (piece.strip() for piece in part.split("-", 1))
            low, high = page_index(start, pages), page_index(end, pages)
            if low > high:
                raise ValueError(f"page range {part!r} is reversed")
            result.extend(range(low, high + 1, step))
        else:
            result.append(page_index(part, pages))
    result = sorted(set(result))
    if not result:
        raise ValueError("no pages were selected")
    return result

if __name__ == "__main__":
    sys.exit(main())
