#!/bin/bash
# Acceptance run for the Writer OFD export of complex tables (W1).
#
#   validation/run-writer-table-ofd.sh <work-dir> [--rows N] [--wide-rows N]
#
# The script
#
#   1. writes the sample document (validation/make-writer-table.py): a table
#      longer than one page with a repeated two row header, merged cells
#      (column spans, row spans, a two by two block), table and cell borders
#      with solid/dashed/dotted/double line styles, cells with a fixed row
#      height whose text is clipped, an unbreakable word, a nested table, a
#      twelve column table and a row that breaks inside,
#   2. exports it through the native OFD filter and to PDF as layout reference,
#   3. renders every page with ofd-engine and with poppler at 96 dpi,
#   4. checks the page count, the paper size, the table row sequence, the
#      repeated headers, the merged cells, the border line styles and the
#      clipped cell text in the OFD pages and compares the two renders
#      (validation/check-writer-table-ofd.py).
#
# Environment:
#   TREE=<build tree>     default: this repository (provides the validation
#                         scripts and, unless PROGRAM is set, the soffice)
#   PROGRAM=<instdir/program>  soffice of the build that should be tested
#   OFD_ENGINE=<dir>      directory (or prefix) with ofd-render and libofd.so
#   SKIP_RENDER=1         skip step 3 and the render comparison
set -eu
WORK=${1:?usage: run-writer-table-ofd.sh <work-dir> [--rows N] [--wide-rows N]}
shift
TREE=${TREE:-$(cd "$(dirname "$0")/.." && pwd)}
PROGRAM=${PROGRAM:-$TREE/instdir/program}
ENGINE=${OFD_ENGINE:-/tmp/ofd-sdk/usr}
RENDER=$(find "$ENGINE" -maxdepth 3 -name ofd-render -type f -print -quit 2>/dev/null || true)
LIBDIR=$(dirname "$(find "$ENGINE" -maxdepth 4 -name 'libofd.so*' -print -quit 2>/dev/null || true)")
[ -n "$LIBDIR" ] || LIBDIR="$ENGINE"

mkdir -p "$WORK/ofd" "$WORK/pdf" "$WORK/render/ofd" "$WORK/render/pdf"
REPORT="$WORK/report.txt"
: > "$REPORT"

{
    echo "LoongOffice OFD Writer complex table acceptance"
    echo "build tree: $TREE"
    echo "date: $(date -Iseconds)"
    echo
    echo "== sample"
    python3 "$TREE/validation/make-writer-table.py" "$WORK/writer-table.fodt" "$@"
    rm -f "$WORK/writer-table.odt"
    "$PROGRAM/soffice" --headless --norestore --convert-to odt \
        --outdir "$WORK" "$WORK/writer-table.fodt" 2>&1 | tail -1
    echo
    echo "== exports"
    "$PROGRAM/soffice" --headless --norestore --convert-to "ofd:writer_ofd_export" \
        --outdir "$WORK/ofd" "$WORK/writer-table.odt" 2>&1 | tail -1
    "$PROGRAM/soffice" --headless --norestore --convert-to pdf \
        --outdir "$WORK/pdf" "$WORK/writer-table.odt" 2>&1 | tail -1
} >> "$REPORT" 2>&1

EXPORTED="$WORK/ofd/writer-table.ofd"
REFERENCE="$WORK/pdf/writer-table.pdf"

RENDER_DIR=""
if [ "${SKIP_RENDER:-0}" != 1 ] && [ -n "$RENDER" ]; then
    pages=$(python3 - "$EXPORTED" <<'PY'
import sys
import zipfile
with zipfile.ZipFile(sys.argv[1]) as archive:
    print(len([n for n in archive.namelist() if n.endswith('Content.xml')]))
PY
)
    {
        echo
        echo "== render: $pages page(s) at 96 dpi"
    } >> "$REPORT"
    rm -f "$WORK/render/ofd/page-"*.png "$WORK/render/pdf/page-"*.png
    LD_LIBRARY_PATH="$LIBDIR" "$RENDER" --all "$EXPORTED" "$WORK/render/ofd" 96 2 \
        >> "$REPORT" 2>&1 || true
    # pdftoppm pads the page number to as many digits as the page count needs.
    pdftoppm -r 96 -png "$REFERENCE" "$WORK/render/pdf/page" >> "$REPORT" 2>&1 || true
    python3 - "$WORK/render/pdf" <<'PY'
import glob
import os
import re
import sys
# Give the PDF renders the same page-N.png names the OFD renders use.
for name in glob.glob(os.path.join(sys.argv[1], 'page-*.png')):
    number = int(re.search(r'page-(\d+)\.png$', name).group(1))
    target = os.path.join(sys.argv[1], f'page-{number}.png')
    if name != target:
        os.replace(name, target)
PY
    RENDER_DIR="$WORK/render"
fi

{
    echo
    echo "== structure, geometry and render comparison"
    python3 "$TREE/validation/check-writer-table-ofd.py" \
        "$EXPORTED" "$REFERENCE" $RENDER_DIR
} >> "$REPORT" 2>&1

echo "report written to $REPORT"
sed -n '/== structure, geometry and render comparison$/,$p' "$REPORT"
if grep -q '^FAILED:' "$REPORT"; then
    exit 1
fi
