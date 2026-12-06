#!/bin/bash
# Acceptance run for the native OFD export of Writer.
#
#   validation/run-writer-ofd-export.sh <source.odt> <work-dir>
#
# Exports the document through ``soffice --convert-to ofd:writer_ofd_export``,
# exports the same document to PDF as the layout reference and writes
# ``report.txt`` with
#
#   * the page count and the per page PhysicalBox of both exports,
#   * the OFD objects of every page (text, path, image),
#   * the header/footer text of every page and the row sequence of the table
#     that breaks across pages,
#   * a rendering comparison of the OFD pages against the PDF pages.
set -eu
SOURCE=${1:?usage: run-writer-ofd-export.sh <source.odt> <work-dir>}
WORK=${2:?usage: run-writer-ofd-export.sh <source.odt> <work-dir>}
TREE=${TREE:-$HOME/projects/loongoffice-pdf-fast-linux}
PROGRAM="$TREE/instdir/program"
ENGINE=${OFD_ENGINE:-/mnt/e/projects/ofd-engine/build-linux}

mkdir -p "$WORK/ofd" "$WORK/pdf" "$WORK/render"
REPORT="$WORK/report.txt"
: > "$REPORT"

{
    echo "== command line export"
    "$PROGRAM/soffice" --headless --norestore --convert-to "ofd:writer_ofd_export" \
        --outdir "$WORK/ofd" "$SOURCE" 2>&1 | tail -1
    echo
    echo "== layout reference (native PDF export)"
    "$PROGRAM/soffice" --headless --norestore --convert-to pdf \
        --outdir "$WORK/pdf" "$SOURCE" 2>&1 | tail -1
} >> "$REPORT"

EXPORTED=$(ls "$WORK"/ofd/*.ofd | head -1)
REFERENCE=$(ls "$WORK"/pdf/*.pdf | head -1)
export EXPORTED REFERENCE
export REPORT

{
    echo
    echo "== pages, boxes and objects"
    python3 - <<'PY'
import os
import re
import subprocess
import zipfile

exported = os.environ['EXPORTED']
reference = os.environ['REFERENCE']

with zipfile.ZipFile(exported) as archive:
    pages = sorted((n for n in archive.namelist() if n.endswith('Content.xml')),
                   key=lambda n: int(re.search(r'Page_(\d+)/', n).group(1)))
    ofd_boxes = []
    ofd_counts = []
    ofd_texts = []
    for name in pages:
        content = archive.read(name).decode('utf-8')
        box = [float(v) for v in
               re.search(r'PhysicalBox>([^<]+)', content).group(1).split()]
        ofd_boxes.append(box)
        ofd_counts.append({kind: content.count('<ofd:%s ' % kind)
                           for kind in ('TextObject', 'PathObject', 'ImageObject')})
        ofd_texts.append(re.findall(r'<ofd:TextCode[^>]*>([^<]*)</ofd:TextCode>', content))
    resources = [n for n in archive.namelist() if '/Res/' in n]

info = subprocess.run(['pdfinfo', '-f', '1', '-l', str(len(ofd_boxes)), '-box', reference],
                      capture_output=True, text=True, check=True).stdout
pdf_boxes = [[float(v) for v in
              re.search(r'MediaBox:\s*([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)', line).groups()]
             for line in info.splitlines() if 'MediaBox:' in line]
pdf_boxes = [[x0, y0, round((x2 - x0) * 25.4 / 72, 2), round((y2 - y0) * 25.4 / 72, 2)]
             for x0, y0, x2, y2 in pdf_boxes]

print(f'pages: OFD {len(ofd_boxes)}, PDF {len(pdf_boxes)}')
ok = len(ofd_boxes) == len(pdf_boxes)
for index, (box, reference_box) in enumerate(zip(ofd_boxes, pdf_boxes)):
    counts = ofd_counts[index]
    match = all(abs(a - b) <= 0.35 for a, b in zip(box[2:], reference_box[2:]))
    ok = ok and match
    print(f'  page {index + 1}: OFD {box[2]:.2f} x {box[3]:.2f} mm, '
          f'PDF {reference_box[2]:.2f} x {reference_box[3]:.2f} mm, '
          f'{"same" if match else "DIFFERENT"}; text {counts["TextObject"]}, '
          f'path {counts["PathObject"]}, image {counts["ImageObject"]}')
print('page count and per page size match:', ok)
print('image resources in the package:', len(resources))

print()
print('headers, footers and table rows per page:')
seen_rows = []
footer_ok = True
header_ok = True
for index, texts in enumerate(ofd_texts):
    header = [t for t in texts if t.startswith('Writer OFD export acceptance - header')]
    header_ok = header_ok and len(header) == 1
    # The footer is "Page <n> of <count>", recorded as several text objects and
    # drawn after the body, so the last two numbers are the footer.
    numbers = [t.strip() for t in texts if t.strip().isdigit()]
    page_number = numbers[-2] if len(numbers) > 1 else None
    footer_ok = footer_ok and page_number == str(index + 1)
    rows = sorted({int(m.group(1)) for t in texts for m in [re.search(r'Row (\d+):', t)] if m})
    seen_rows.extend(rows)
    print(f'  page {index + 1}: header {len(header)}, '
          f'footer page number {page_number} of {numbers[-1] if numbers else "-"}, '
          f'table rows {rows[0] if rows else "-"}..{rows[-1] if rows else "-"} ({len(rows)})')
print('header on every page:', header_ok)
print('footer page number on every page:', footer_ok)
print('table rows without gaps:', seen_rows == list(range(1, len(seen_rows) + 1)),
      f'({len(seen_rows)} rows)')
PY
} >> "$REPORT" 2>&1

{
    echo
    echo "== rendering comparison (ofd-engine against poppler)"
    pages=$(python3 -c "
import zipfile
with zipfile.ZipFile('$EXPORTED') as archive:
    print(len([n for n in archive.namelist() if n.endswith('Content.xml')]))")
    for ((page = 0; page < pages; page++)); do
        LD_LIBRARY_PATH="$ENGINE" "$ENGINE/ofd-render" "$EXPORTED" \
            "$WORK/render/ofd-$page.png" "$page" 72 >/dev/null 2>&1 || true
    done
    pdftoppm -r 72 -png "$REFERENCE" "$WORK/render/pdf" >/dev/null 2>&1 || true
    python3 - "$WORK/render" "$pages" <<'PY'
import glob
import sys

import numpy as np
from PIL import Image

directory, count = sys.argv[1], int(sys.argv[2])
for page in range(count):
    try:
        a = np.asarray(Image.open(f'{directory}/ofd-{page}.png').convert('RGB')).astype(int)
    except OSError:
        print(f'page {page + 1}: OFD render missing')
        continue
    matches = sorted(glob.glob(f'{directory}/pdf-*.png'))
    if page >= len(matches):
        print(f'page {page + 1}: PDF render missing')
        continue
    b = np.asarray(Image.open(matches[page]).convert('RGB')).astype(int)
    if a.shape != b.shape:
        print(f'page {page + 1}: size mismatch OFD {a.shape} PDF {b.shape}')
        continue
    difference = np.abs(a - b).max(axis=2)
    print(f'page {page + 1}: {a.shape[1]}x{a.shape[0]} '
          f'diff>64 {(difference > 64).mean() * 100:.2f}% '
          f'diff>128 {(difference > 128).mean() * 100:.2f}%')
PY
} >> "$REPORT" 2>&1

echo "report written to $REPORT"
sed -n '1,80p' "$REPORT"
