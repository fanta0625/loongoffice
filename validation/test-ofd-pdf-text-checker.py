#!/usr/bin/env python3
"""Self test of validation/check-ofd-pdf-text.py.

    python3 validation/test-ofd-pdf-text-checker.py

Builds tiny hand written PDFs and OFD packages so no office build and no
libofd.so are needed.  The engine reference is replaced in-process, which lets
the test reproduce the cases the checker has to reject:

  * a known body-text page whose exported PDF and engine reference are both
    empty (the old double-empty pass), with --require-text and --expect-text,
  * an out-of-range or empty page selection (no zero-page acceptance),
  * "first,last" selecting the first and last pages,
  * a normal page with a valid space passing --require-text and --expect-text,
    while a dropped space and a space-only page fail,
  * a font without the six-letter subset prefix,
  * a legitimate image page and an outline-only page without text passing when
    no body-text check was requested.
"""
import contextlib
import importlib.util
import io
import os
import sys
import tempfile
import unittest.mock
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))


def load(name):
    path = os.path.join(HERE, name)
    spec = importlib.util.spec_from_file_location(name.replace('-', '_').replace('.py', ''),
                                                  path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def stream(dictionary, data):
    return (b'<< ' + dictionary + b' /Length ' + str(len(data)).encode() + b' >>\n'
            b'stream\n' + data + b'\nendstream')


def serialize(objects):
    data = bytearray(b'%PDF-1.5\n')
    offsets = []
    for number, body in enumerate(objects, start=1):
        offsets.append(len(data))
        data += b'%d 0 obj\n' % number + body + b'\nendobj\n'
    xref = len(data)
    data += b'xref\n0 %d\n' % (len(objects) + 1)
    data += b'0000000000 65535 f \n'
    for offset in offsets:
        data += b'%010d 00000 n \n' % offset
    data += (b'trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n'
             % (len(objects) + 1, xref))
    return bytes(data)


def build_pdf(pages, form=False, subset=True, embedded=True, kind=None):
    """Build a one or multi page PDF with the text of each page.

    form wraps every page text in a Form XObject like the PDF writer does.
    kind='image' writes an image XObject page, kind='outline' a path-only page;
    both have no text.  The font is embedded unless embedded is false and its
    BaseFont carries the six-letter subset prefix unless subset is false.
    """
    objects = []

    def add(body):
        objects.append(body)
        return len(objects)

    catalog = add(b'')
    pages_ref = add(b'')
    texts = list(pages)
    characters = []
    for text in texts:
        for char in text:
            if char not in characters:
                characters.append(char)
    codes = {char: index + 1 for index, char in enumerate(characters)}
    font_ref = None
    if characters:
        cmap = bytearray(b'/CIDInit /ProcSet findresource begin\n12 dict begin\n'
                         b'begincmap\n/CMapName /Test def\n/CMapType 2 def\n'
                         b'1 begincodespacerange\n<00> <FF>\nendcodespacerange\n')
        cmap += b'%d beginbfchar\n' % len(codes)
        for char, code in codes.items():
            cmap += b'<%02X> <%04X>\n' % (code, ord(char))
        cmap += (b'endbfchar\nendcmap\nCMapName currentdict /CMap defineresource pop\n'
                 b'end\nend\n')
        unicode_ref = add(stream(b'', bytes(cmap)))
        descriptor = (b'/Type /FontDescriptor /FontName /TestFont /Flags 32 '
                      b'/FontBBox [0 0 1000 1000] /ItalicAngle 0 /Ascent 800 '
                      b'/Descent -200 /CapHeight 800 /StemV 80')
        if embedded:
            font_file = add(stream(b'/Length1 16', b'\0' * 16))
            descriptor += b' /FontFile2 %d 0 R' % font_file
        descriptor_ref = add(b'<< ' + descriptor + b' >>')
        base_font = (b'ABCDEF+TestFont' if subset else b'TestFont')
        widths = b' '.join(b'500' for _ in characters)
        font_ref = add(b'<< /Type /Font /Subtype /TrueType /BaseFont /' + base_font
                       + b' /FirstChar 1 /LastChar ' + str(len(characters)).encode()
                       + b' /Widths [' + widths + b'] /FontDescriptor '
                       + str(descriptor_ref).encode() + b' 0 R /ToUnicode '
                       + str(unicode_ref).encode() + b' 0 R >>')
    page_refs = []
    for text in texts:
        if text:
            encoded = ''.join('%02X' % codes[char] for char in text).encode()
            content = b'BT /F1 12 Tf 72 720 Td <' + encoded + b'> Tj ET\n'
            if form:
                form_ref = add(stream(
                    b'/Type /XObject /Subtype /Form /BBox [0 0 595 842] '
                    b'/Resources << /Font << /F1 ' + str(font_ref).encode() + b' 0 R >> >>',
                    content))
                content_ref = add(stream(b'', b'q /Fx Do Q\n'))
                resources = (b'<< /XObject << /Fx ' + str(form_ref).encode() + b' 0 R >> >>')
            else:
                content_ref = add(stream(b'', content))
                resources = (b'<< /Font << /F1 ' + str(font_ref).encode() + b' 0 R >> >>')
        elif kind == 'image':
            image_ref = add(stream(
                b'/Type /XObject /Subtype /Image /Width 1 /Height 1 '
                b'/ColorSpace /DeviceGray /BitsPerComponent 8', b'\xff'))
            content_ref = add(stream(b'', b'q 10 0 0 10 10 10 cm /Im1 Do Q\n'))
            resources = (b'<< /XObject << /Im1 ' + str(image_ref).encode() + b' 0 R >> >>')
        else:
            content_ref = add(stream(b'', b'0 0 m 10 0 l 10 10 l 0 10 l h f\n'))
            resources = b'<< >>'
        page_refs.append(add(
            b'<< /Type /Page /Parent ' + str(pages_ref).encode()
            + b' 0 R /MediaBox [0 0 595 842] /Resources ' + resources
            + b' /Contents ' + str(content_ref).encode() + b' 0 R >>'))
    kids = b' '.join(str(ref).encode() + b' 0 R' for ref in page_refs)
    objects[pages_ref - 1] = (b'<< /Type /Pages /Kids [' + kids + b'] /Count '
                              + str(len(page_refs)).encode() + b' >>')
    objects[catalog - 1] = b'<< /Type /Catalog /Pages ' + str(pages_ref).encode() + b' 0 R >>'
    return serialize(objects)


def build_actual_pdf():
    """One page whose Form XObject draws D through a shared A glyph with
    /ActualText <feff0044>, as Cairo does for a shared glyph."""
    objects = []

    def add(body):
        objects.append(body)
        return len(objects)

    catalog = add(b'')
    pages_ref = add(b'')
    cmap = (b'/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n'
            b'/CMapName /Test def\n/CMapType 2 def\n1 begincodespacerange\n'
            b'<00> <FF>\nendcodespacerange\n4 beginbfchar\n'
            b'<01> <0041>\n<02> <0020>\n<03> <0031>\n<04> <0032>\n'
            b'endbfchar\nendcmap\nCMapName currentdict /CMap defineresource pop\n'
            b'end\nend\n')
    unicode_ref = add(stream(b'', cmap))
    font_file = add(stream(b'/Length1 16', b'\0' * 16))
    descriptor_ref = add(
        b'<< /Type /FontDescriptor /FontName /TestFont /Flags 32 /FontBBox [0 0 1000 1000] '
        b'/ItalicAngle 0 /Ascent 800 /Descent -200 /CapHeight 800 /StemV 80 '
        b'/FontFile2 ' + str(font_file).encode() + b' 0 R >>')
    font_ref = add(b'<< /Type /Font /Subtype /TrueType /BaseFont /ABCDEF+TestFont '
                   b'/FirstChar 1 /LastChar 4 /Widths [500 500 500 500] /FontDescriptor '
                   + str(descriptor_ref).encode() + b' 0 R /ToUnicode '
                   + str(unicode_ref).encode() + b' 0 R >>')
    content = (b'BT /F1 12 Tf 72 720 Td <01> Tj '
               b'/Span << /ActualText <feff0044> >> BDC <01> Tj EMC '
               b'<020304> Tj ET\n')
    form_ref = add(stream(
        b'/Type /XObject /Subtype /Form /BBox [0 0 595 842] '
        b'/Resources << /Font << /F1 ' + str(font_ref).encode() + b' 0 R >> >>', content))
    content_ref = add(stream(b'', b'q /Fx Do Q\n'))
    page_ref = add(
        b'<< /Type /Page /Parent ' + str(pages_ref).encode() + b' 0 R '
        b'/MediaBox [0 0 595 842] /Resources << /XObject << /Fx '
        + str(form_ref).encode() + b' 0 R >> >> /Contents '
        + str(content_ref).encode() + b' 0 R >>')
    objects[pages_ref - 1] = (b'<< /Type /Pages /Kids [' + str(page_ref).encode()
                              + b' 0 R] /Count 1 >>')
    objects[catalog - 1] = b'<< /Type /Catalog /Pages ' + str(pages_ref).encode() + b' 0 R >>'
    return serialize(objects)


def write_ofd(path, pages):
    entries = ''.join(f'<ofd:Page BaseLoc="Doc/Pages/Page_{index}.xml"/>'
                      for index in range(1, pages + 1))
    with zipfile.ZipFile(path, 'w') as archive:
        archive.writestr('Doc/Document.xml',
                         '<ofd:Document><ofd:Pages>' + entries + '</ofd:Pages></ofd:Document>')


def main():
    checker = load('check-ofd-pdf-text.py')
    work = tempfile.mkdtemp(prefix='ofd-pdf-text-checker-')
    failures = []

    def case(label, exported, references, ofd_pages, extra, expected_ok,
             expected_message=None):
        pdf_path = os.path.join(work, 'exported.pdf')
        ofd_path = os.path.join(work, 'source.ofd')
        with open(pdf_path, 'wb') as handle:
            handle.write(exported)
        write_ofd(ofd_path, ofd_pages)
        calls = []

        def fake_engine(library, source, index, dpi):
            calls.append(index)
            return references[index], len(references)

        argv = ['check-ofd-pdf-text.py', pdf_path, '--ofd', ofd_path,
                '--engine', '/nonexistent/libofd.so'] + extra
        output = io.StringIO()
        with unittest.mock.patch.object(checker, 'engine_pdf', fake_engine), \
                unittest.mock.patch.object(sys, 'argv', argv), \
                contextlib.redirect_stdout(output):
            status = checker.main()
        good = (status == 0) == expected_ok
        if expected_message and expected_message not in output.getvalue():
            good = False
        print(f'  {"ok" if good else "FAILED"} {label}')
        if not good:
            failures.append(f'{label}: exit {status}, output:\n{output.getvalue()}')

    try:
        print('check-ofd-pdf-text.py:')
        normal = build_pdf(['ABC 123'], form=True)
        reference = build_pdf(['ABC 123'])
        case('a page with a valid space passes --require-text and --expect-text',
             normal, [reference], 1,
             ['--require-text', '--expect-text', 'ABC 123'], True)
        case('a dropped space fails the expected source text',
             normal, [reference], 1,
             ['--expect-text', 'ABC123'], False, 'expected source text')
        case('a missing space differs from the engine page',
             normal, [build_pdf(['ABC123'])], 1, [], False, 'differs from the engine page')
        case('a space-only page is empty under --require-text',
             build_pdf(['   '], form=True), [build_pdf(['   '])], 1,
             ['--require-text'], False, 'empty text layer')
        case('a shared glyph with ActualText keeps D and the valid space',
             build_actual_pdf(), [build_pdf(['AD 12'])], 1,
             ['--require-text', '--expect-text', 'AD 12'], True)

        empty = build_pdf([''], form=True)
        empty_reference = build_pdf([''])
        case('the old double-empty page fails --require-text',
             empty, [empty_reference], 1,
             ['--require-text'], False, 'empty text layer')
        case('the old double-empty page fails an expected source text',
             empty, [empty_reference], 1,
             ['--expect-text', 'ABC'], False, 'empty text layer')
        case('an image page without text is accepted by default',
             build_pdf([''], kind='image'), [build_pdf([''])], 1, [], True)
        case('an outline page without text is accepted by default',
             build_pdf([''], kind='outline'), [build_pdf([''])], 1, [], True)

        case('an out-of-range page fails instead of checking zero pages',
             normal, [reference], 1, ['--pages', '2'], False, 'outside 1-1')
        case('page zero fails instead of checking zero pages',
             normal, [reference], 1, ['--pages', '0'], False, 'outside 1-1')
        zero_pdf = build_pdf([])
        case('a zero-page document is rejected',
             zero_pdf, [], 0, ['--pages', 'all'], False, 'the OFD has no pages')

        two = build_pdf(['ABC 123', 'ABC 123'], form=True)
        two_reference = build_pdf(['ABC 123', 'ABC 123'])
        case('first,last checks the first and the last page',
             two, [two_reference, two_reference], 2, ['--pages', 'first,last'], True)

        case('a font without a subset prefix fails',
             build_pdf(['ABC 123'], form=True, subset=False), [reference], 1,
             [], False, 'not a subset')

        assert checker.selected('first,last', 3) == [0, 2]
        assert checker.selected('first', 2) == [0]
        assert checker.selected('last', 2) == [1]
        assert checker.selected('1-3:2', 3) == [0, 2]
        invalid_ok = True
        for invalid in ('3', '0', '2-1', '', 'all'):
            try:
                checker.selected(invalid, 2 if invalid != 'all' else 0)
            except ValueError:
                continue
            invalid_ok = False
            failures.append(f'selected accepted invalid {invalid!r}')
            print(f'  FAILED selected accepted invalid {invalid!r}')
        if invalid_ok:
            print('  ok selected rejects out-of-range, reversed and empty specs')
    finally:
        import shutil
        shutil.rmtree(work, ignore_errors=True)

    print()
    if failures:
        print('FAILED:')
        for failure in failures:
            print(f'  - {failure}')
        return 1
    print('OK: PDF text checker rejects empty, out-of-range and mismatching pages '
          'and accepts valid ones')
    return 0


if __name__ == '__main__':
    sys.exit(main())
