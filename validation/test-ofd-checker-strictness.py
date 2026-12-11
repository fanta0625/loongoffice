#!/usr/bin/env python3
"""Proves that the strict acceptance checks fail on hand modified exports.

    python3 validation/test-ofd-checker-strictness.py

The acceptance runners are only as useful as their checks: a check that cannot
fail on a damaged export proves nothing.  This test builds small, hand written
OFD packages that satisfy the checks of the R11 acceptance work and then mutates
them the way a broken export would look:

  * check-writer-table-ofd.py (W1): a missing row, a duplicated row, a missing
    repeated header row, a lost stroke of the double border and missing
    ``ofd:Clips`` each have to make the checker fail, while the unmodified
    package passes.  The references are a one page A4 PDF (the checker only
    reads its page count and ``MediaBox``).
  * check-writer-pages-ofd.py (W2): the first/last page flags the export writes
    to the ``LO_OFD_DEBUG`` log; a missing last-page flag and a flag on a middle
    page fail.
  * check-ofd-images.py (C9): a missing picture, an extra picture and a CTM
    that is not the scale of the boundary fail, the sample counts pass.
  * check-ofd-decorations.py (C5/N2): the required Writer cases (90 degree run,
    6 pt double underline) pass, a missing second line of the double underline,
    a duplicated marker and a marker that is only a prefix of another one fail.
  * check-impress-ofd.py (I1): the pixel mirror signature of a mirrored picture
    matches the flipped plain picture and not the unflipped one.

No build or office instance is needed: the packages are written with zipfile and
the PDF is a minimal one page document.  ``pdfinfo`` is required (the W1
checker reads the reference page size with it).
"""
import base64
import importlib.util
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))


def load(name):
    path = os.path.join(HERE, name)
    spec = importlib.util.spec_from_file_location(name.replace('-', '_').replace('.py', ''),
                                                  path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def write_pdf(path):
    """A minimal one page A4 PDF (pdfinfo reads it, no text)."""
    objects = [
        b'<< /Type /Catalog /Pages 2 0 R >>',
        b'<< /Type /Pages /Kids [3 0 R] /Count 1 >>',
        b'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595.275591 841.889764] '
        b'/Resources << >> >>',
    ]
    data = bytearray(b'%PDF-1.4\n')
    offsets = []
    for number, body in enumerate(objects, start=1):
        offsets.append(len(data))
        data += b'%d 0 obj\n' % number + body + b'\nendobj\n'
    xref = len(data)
    data += b'xref\n0 %d\n' % (len(objects) + 1)
    data += b'0000000000 65535 f \n'
    for offset in offsets:
        data += b'%010d 00000 n \n' % offset
    data += b'trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n' % (
        len(objects) + 1, xref)
    with open(path, 'wb') as stream:
        stream.write(data)


#: A valid 1 x 1 PNG (the resource checks only read the IHDR size).
PNG_1PX = base64.b64decode(
    'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmM'
    'IQAAAABJRU5ErkJggg==')


def text_object(identifier, boundary, text, clips=False):
    clip = '<ofd:Clips><ofd:Area Boundary="0 0 1 1"/></ofd:Clips>' if clips else ''
    return (f'<ofd:TextObject ID="{identifier}" Boundary="{boundary}">'
            f'<ofd:TextCode X="0" Y="0">{text}</ofd:TextCode>{clip}</ofd:TextObject>')


def path_object(identifier, boundary, width, colour='0 0 0', dashes=None):
    dash = f' DashPattern="{dashes}"' if dashes else ''
    return (f'<ofd:PathObject ID="{identifier}" Boundary="{boundary}" LineWidth="{width}" '
            f'Stroke="true" Fill="false"{dash}>'
            f'<ofd:StrokeColor Value="{colour}"/>'
            f'<ofd:AbbreviatedData>M 0 0 L 10 0</ofd:AbbreviatedData></ofd:PathObject>')


def table_page():
    """A page that satisfies every check of check-writer-table-ofd.py."""
    objects = []
    identifier = 0

    def add_text(text, clips=False):
        nonlocal identifier
        identifier += 1
        objects.append(text_object(identifier, '10 10 100 4', text, clips))

    add_text('Description (repeated header row)')
    add_text('second header row that is repeated on every page')
    for row in (1, 2, 3):
        add_text(f'Row {row}: a table cell with enough text to wrap inside the column')
    for text in ('Merged A1:B1 - two columns', 'Merged C1:C3 - three rows',
                 'Merged A3:B3 - two columns',
                 'Merged A4:B5 - two columns and two rows', 'Merged C4:C5',
                 'cell with a nested table:', 'nested merged row', 'outer row 2',
                 'short row after the tall one', 'no cell border'):
        add_text(text)
    add_text('outer row 2')
    for number in range(1, 37):
        add_text(f'tall row paragraph {number}: a row that breaks inside')
    for number in range(1, 21):
        add_text(f'{number}.12')
    add_text('fixed height row with text that is clipped by Writer', clips=True)

    # The stroke of every border style of the sample, two double line pairs and
    # a vertical border.
    objects.append(path_object(100, '20 40 40 0.11', 0.11))
    objects.append(path_object(101, '20 45 40 0.19', 0.19))
    objects.append(path_object(102, '20 50 40 0.30', 0.30))
    objects.append(path_object(103, '20 55 40 1.20', 1.20, '16 96 16'))
    objects.append(path_object(104, '20 60 40 0.41', 0.41, '34 68 136',
                               '2.82 0.88'))
    objects.append(path_object(105, '20 65 40 0.41', 0.41, '170 34 34',
                               '0.18 0.35'))
    # Two strokes of the double border, 0.4 mm apart, two pairs.
    objects.append(path_object(106, '20 100 40 0.25', 0.25))
    objects.append(path_object(107, '20 100.4 40 0.25', 0.25))
    objects.append(path_object(108, '20 120 40 0.25', 0.25))
    objects.append(path_object(109, '20 120.4 40 0.25', 0.25))
    objects.append(path_object(110, '150 40 0.25 40', 0.25))
    return ('<ofd:Page><ofd:PhysicalBox>0 0 210 297</ofd:PhysicalBox>'
            + ''.join(objects) + '</ofd:Page>')


def write_table_package(path, pages):
    with zipfile.ZipFile(path, 'w') as archive:
        archive.writestr('Doc_0/Document.xml',
                         '<ofd:Document><ofd:CommonData><ofd:PhysicalBox>0 0 210 297'
                         '</ofd:PhysicalBox></ofd:CommonData></ofd:Document>')
        for number, content in enumerate(pages, start=1):
            archive.writestr(f'Doc_0/Pages/Page_{number}/Content.xml', content)


def write_image_package(path, images, kind='calc'):
    """images: (boundary, ctm, resource) triplets on one page."""
    with zipfile.ZipFile(path, 'w') as archive:
        archive.writestr('Doc_0/Document.xml',
                         '<ofd:Document><ofd:CommonData><ofd:PhysicalBox>0 0 297 210'
                         '</ofd:PhysicalBox></ofd:CommonData></ofd:Document>')
        resources = ''.join(
            f'<ofd:MultiMedia ID="{resource}"><ofd:MediaFile>Res/image_{resource}.png'
            f'</ofd:MediaFile></ofd:MultiMedia>' for resource in sorted({item[2] for item in images}))
        archive.writestr('Doc_0/DocumentRes.xml',
                         f'<ofd:DocumentRes>{resources}</ofd:DocumentRes>')
        for resource in sorted({item[2] for item in images}):
            archive.writestr(f'Doc_0/Res/image_{resource}.png', PNG_1PX)
        objects = ''.join(
            f'<ofd:ImageObject ID="{number}" Boundary="{boundary}" '
            f'CTM="{ctm}" ResourceID="{resource}"/>'
            for number, (boundary, ctm, resource) in enumerate(images, start=1))
        archive.writestr('Doc_0/Pages/Page_1/Content.xml',
                         '<ofd:Page><ofd:PhysicalBox>0 0 297 210</ofd:PhysicalBox>'
                         + objects + '</ofd:Page>')


def run_checker(command, expected_ok):
    result = subprocess.run([sys.executable] + command, capture_output=True, text=True)
    ok = result.returncode == 0
    return ok == expected_ok, result


def main():
    if shutil.which('pdfinfo') is None:
        print('pdfinfo is required (poppler-utils)', file=sys.stderr)
        return 1
    work = tempfile.mkdtemp(prefix='ofd-checker-strictness-')
    failures = []
    table_checker = os.path.join(HERE, 'check-writer-table-ofd.py')
    pages_checker = os.path.join(HERE, 'check-writer-pages-ofd.py')
    images_checker = os.path.join(HERE, 'check-ofd-images.py')

    try:
        pdf = os.path.join(work, 'reference.pdf')
        write_pdf(pdf)
        base_page = table_page()

        def table_case(label, page, expected_ok):
            ofd = os.path.join(work, 'table.ofd')
            write_table_package(ofd, [page])
            good, result = run_checker([table_checker, ofd, pdf], expected_ok)
            status = 'ok' if good else 'FAILED'
            print(f'  W1 {label}: {status}')
            if not good:
                failures.append(f'W1 {label}: exit {result.returncode}\n'
                                f'{result.stdout}{result.stderr}')
            return good

        print('W1 check-writer-table-ofd.py:')
        table_case('unmodified page passes', base_page, True)
        table_case('a missing row fails',
                   base_page.replace('Row 2: a table cell', 'Row two: a table cell'), False)
        table_case('a duplicated row fails',
                   base_page.replace('Row 3: a table cell', 'Row 2: a table cell'), False)
        table_case('a missing repeated header fails',
                   base_page.replace('second header row that is repeated on every page', ''),
                   False)
        table_case('a missing double border stroke fails',
                   base_page.replace('Boundary="20 120.4 40 0.25"', 'Boundary="20 130.4 40 0.25"'),
                   False)
        table_case('a lost Clips fails',
                   base_page.replace('<ofd:Clips><ofd:Area Boundary="0 0 1 1"/></ofd:Clips>', ''),
                   False)
        table_case('a gap in the split row fails',
                   base_page.replace('tall row paragraph 7:', 'tall row paragraph seven:'),
                   False)

        print('W2 check-writer-pages-ofd.py (render flags):')
        writer_pages = load('check-writer-pages-ofd.py')
        log = os.path.join(work, 'export.log')

        def flags(text, expected):
            with open(log, 'w', encoding='utf-8') as stream:
                stream.write(text)
            problems = writer_pages.check_export_flags(log, 3)
            good = bool(problems) == expected
            print(f'  {"ok" if good else "FAILED"} (expected failing={expected}, '
                  f'{len(problems)} problem(s))')
            if not good:
                failures.append(f'W2 render flags: expected failing={expected}, '
                                f'got {problems}')
            return good

        good_log = ('ofd-export: render page 1/3 (renderer 0), first=true, last=false\n'
                    'ofd-export: render page 2/3 (renderer 1), first=false, last=false\n'
                    'ofd-export: render page 3/3 (renderer 2), first=false, last=true\n')
        flags(good_log, False)
        flags(good_log.replace('page 3/3 (renderer 2), first=false, last=true',
                               'page 3/3 (renderer 2), first=false, last=false'), True)
        flags(good_log.replace('page 2/3 (renderer 1), first=false, last=false',
                               'page 2/3 (renderer 1), first=true, last=false'), True)
        flags(good_log.replace('render page 2/3', 'render page 3/3'), True)

        print('W2 check-writer-pages-ofd.py (marker pages):')
        expected = writer_pages.EXPECTED_PAGES
        ofd_to_pdf = {}
        pdf_page = 0
        for index, page in enumerate(expected, start=1):
            if not page[6]:
                pdf_page += 1
                ofd_to_pdf[index] = pdf_page
        page_texts = []
        for index in range(1, len(expected) + 1):
            tokens = [token for token, page in writer_pages.MARKER_PAGES.items()
                      if page == index]
            page_texts.append([(token + ' text', (10, 10, 20, 4)) for token in tokens])
        reference = [[(token, (10, 10, 30, 20)) for token in writer_pages.BODY_MARKERS]
                     for _ in range(pdf_page)]

        def marker_case(label, mutated_texts, mutated_mapping, mutated_reference,
                        expected_ok):
            problems, seen, _ = writer_pages.check_marker_pages(
                mutated_texts, mutated_mapping, mutated_reference)
            good = (not problems) == expected_ok
            print(f'  {"ok" if good else "FAILED"} {label}'
                  f'{"" if good else " -> " + "; ".join(problems)}')
            if not good:
                failures.append(f'W2 marker pages {label}: {problems}')
            return good

        marker_case('every marker on its page passes', page_texts, ofd_to_pdf,
                    reference, True)
        moved = [list(entries) for entries in page_texts]
        moved[9].extend(moved[10])
        moved[10] = []
        marker_case('MARK-RIGHT on the previous page fails', moved, ofd_to_pdf,
                    reference, False)
        duplicated = [list(entries) for entries in page_texts]
        duplicated[0].append(('MARK-P1 again', (10, 30, 20, 4)))
        marker_case('a duplicated marker fails', duplicated, ofd_to_pdf,
                    reference, False)
        lost = [[(text, box) for text, box in entries if not text.startswith('MARK-P1')]
                for entries in page_texts]
        marker_case('a missing marker fails', lost, ofd_to_pdf, reference, False)
        no_pdf = [list(entries) for entries in reference]
        no_pdf[ofd_to_pdf[11] - 1] = [(text, box) for text, box in no_pdf[ofd_to_pdf[11] - 1]
                                      if text != 'MARK-RIGHT']
        marker_case('a marker missing in the PDF fails', page_texts, ofd_to_pdf,
                    no_pdf, False)

        print('C9 check-ofd-images.py:')
        four = [('10 10 50 40', '50 0 0 40 0 0', 12),
                ('70 10 50 40', '50 0 0 40 0 0', 12),
                ('130 10 50 40', '50 0 0 40 0 0', 12),
                ('190 10 50 40', '50 0 0 40 0 0', 12)]

        def image_case(label, images, expected_ok):
            ofd = os.path.join(work, 'images.ofd')
            write_image_package(ofd, images)
            good, result = run_checker(
                [images_checker, ofd, '--kind', 'calc'], expected_ok)
            print(f'  {"ok" if good else "FAILED"} {label}')
            if not good:
                failures.append(f'C9 {label}: exit {result.returncode}\n'
                                f'{result.stdout}{result.stderr}')
            return good

        image_case('the four picture sample passes', four, True)
        image_case('a missing picture fails', four[:3], False)
        image_case('an extra picture fails', four + [('250 10 50 40', '50 0 0 40 0 0', 12)],
                   False)
        image_case('a CTM that is not the boundary scale fails',
                   [(four[0][0], '40 0 0 40 5 0', 12)] + four[1:], False)
        image_case('a CTM with a rotation fails',
                   [('10 10 50 40', '50 0 0 40 0 0', 12),
                    ('70 10 50 40', '0 40 -50 0 0 0', 12),
                    ('130 10 50 40', '50 0 0 40 0 0', 12),
                    ('190 10 50 40', '50 0 0 40 0 0', 12)], False)

        print('C5/N2 check-ofd-decorations.py:')
        decorations = load('check-ofd-decorations.py')
        # The synthetic page only carries the two required Writer cases; the
        # other cases of the real sample are covered by the acceptance run.
        decorations.CASES = {name: decorations.CASES[name]
                             for name in ('ROT-CHAR-90', 'UNDERLINE-DOUBLE-SMALL')}
        rotated = text_object(1, '100 100 6 40', 'DECOR-ROT-CHAR-90 rotated run')
        underline = text_object(2, '20 200 80 5',
                                'DECOR-UNDERLINE-DOUBLE-SMALL small double underline')
        line1 = path_object(3, '100 100 0.8 40', 0.07)
        line2 = path_object(4, '20 204 80 0.07', 0.07)
        line3 = path_object(5, '20 204.3 80 0.07', 0.07)
        required = {'ROT-CHAR-90', 'UNDERLINE-DOUBLE-SMALL'}
        content = ('<ofd:Page><ofd:PhysicalBox>0 0 210 297</ofd:PhysicalBox>'
                   + rotated + underline + line1 + line2 + line3 + '</ofd:Page>')

        def decoration_case(label, page, expected_ok):
            problems, checked = decorations.check_page(page, required)
            good = (not problems) == expected_ok
            print(f'  {"ok" if good else "FAILED"} {label}'
                  f'{"" if good else " -> " + "; ".join(problems)}')
            if not good:
                failures.append(f'decorations {label}: {problems}')
            return good

        decoration_case('the required Writer cases pass', content, True)
        decoration_case('a missing second double underline line fails',
                        content.replace('Boundary="20 204.3 80 0.07"',
                                        'Boundary="20 204 80 0.07"'), False)
        decoration_case('a duplicated marker fails',
                        content + text_object(6, '20 220 80 5', 'DECOR-ROT-CHAR-90 again'),
                        False)
        decoration_case('a missing required case fails',
                        content.replace('DECOR-ROT-CHAR-90', 'DECOR-ROT-OTHER'), False)
        exact = decorations.has_marker('DECOR-UNDERLINE-DASHDOT the quick brown fox',
                                       'DECOR-UNDERLINE-DASH')
        prefix_ok = decorations.has_marker('DECOR-UNDERLINE-DASH the quick brown fox',
                                           'DECOR-UNDERLINE-DASH')
        good = (not exact) and prefix_ok
        print(f'  {"ok" if good else "FAILED"} markers match as whole tokens only')
        if not good:
            failures.append('decorations: the marker match is not a whole token match')

        print('I1 check-impress-ofd.py (mirror pixels):')
        try:
            from PIL import Image, ImageDraw
        except ImportError as error:
            print(f'  skipped ({error})')
        else:
            impress = load('check-impress-ofd.py')
            plain = Image.new('L', (32, 24), 255)
            draw = ImageDraw.Draw(plain)
            draw.rectangle([0, 0, 15, 11], fill=60)
            draw.rectangle([16, 12, 31, 23], fill=180)
            horizontal = plain.transpose(Image.FLIP_LEFT_RIGHT)
            vertical = plain.transpose(Image.FLIP_TOP_BOTTOM)
            for label, image, mirror in (('horizontal', horizontal, 'horizontal'),
                                         ('vertical', vertical, 'vertical')):
                flipped = impress.mirror_signature(plain, mirror)
                actual = impress.mirror_signature(image, None)
                unflipped = impress.mirror_signature(plain, None)
                difference = impress.signature_difference(flipped, actual)
                wrong = impress.signature_difference(unflipped, actual)
                good = difference <= 1.0 and difference < wrong
                print(f'  {"ok" if good else "FAILED"} {label} mirror: '
                      f'flipped {difference:.1f}, unflipped {wrong:.1f}')
                if not good:
                    failures.append(f'I1 {label} mirror signature: '
                                    f'flipped {difference}, unflipped {wrong}')
            # The same picture without the flip must not pass as mirrored.
            good = (impress.signature_difference(impress.mirror_signature(plain, 'horizontal'),
                                                 impress.mirror_signature(plain, None))
                    > 24.0)
            print(f'  {"ok" if good else "FAILED"} an unflipped picture is no mirror')
            if not good:
                failures.append('I1: an unflipped picture passes the mirror check')
    finally:
        shutil.rmtree(work, ignore_errors=True)

    print()
    if failures:
        print('FAILED:')
        for failure in failures:
            print(f'  - {failure}')
        return 1
    print('OK: every strict check passes the unmodified package and fails on the '
          'mutation it is meant to catch')
    return 0


if __name__ == '__main__':
    sys.exit(main())
