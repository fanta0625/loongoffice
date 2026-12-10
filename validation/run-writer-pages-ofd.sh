#!/bin/bash
# Acceptance run for the Writer OFD export of the page structure (W2).
#
#   validation/run-writer-pages-ofd.sh <work-dir> [--column-paragraphs N]
#
# The script
#
#   1. writes the sample document (validation/make-writer-pages.py): page styles
#      with a first/left/right header and footer, a two column section with a
#      column break, page style changes that switch paper size, orientation and
#      margins (A4 portrait, A4 landscape, A5 portrait, A3 landscape) and a page
#      style that only starts on right pages, for which Writer inserts an empty
#      page,
#   2. exports it through the native OFD filter and to PDF as layout reference,
#   3. renders every page with ofd-engine and with poppler at 96 dpi,
#   4. checks the page count, the page order, the paper size of every page, the
#      header/footer variant and position, the footer page numbers, the left
#      text edge of every page, the two column section and the empty page, and
#      compares the two renders (validation/check-writer-pages-ofd.py).
#
# Environment:
#   TREE=<build tree>     default: this repository (provides the validation
#                         scripts and, unless PROGRAM is set, the soffice)
#   PROGRAM=<instdir/program>  soffice of the build that should be tested
#   OFD_ENGINE=<dir>      directory (or prefix) with ofd-render and libofd.so
#   SKIP_RENDER=1         skip step 3 and the render comparison
set -eu
WORK=${1:?usage: run-writer-pages-ofd.sh <work-dir> [--column-paragraphs N]}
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
    echo "LoongOffice OFD Writer page structure acceptance"
    echo "build tree: $TREE"
    echo "date: $(date -Iseconds)"
    echo
    echo "== sample"
    python3 "$TREE/validation/make-writer-pages.py" "$WORK/writer-pages.fodt" "$@"
    rm -f "$WORK/writer-pages.odt"
    "$PROGRAM/soffice" --headless --norestore --convert-to odt \
        --outdir "$WORK" "$WORK/writer-pages.fodt" 2>&1 | tail -1
    echo
    echo "== exports"
    "$PROGRAM/soffice" --headless --norestore --convert-to "ofd:writer_ofd_export" \
        --outdir "$WORK/ofd" "$WORK/writer-pages.odt" 2>&1 | tail -1
    "$PROGRAM/soffice" --headless --norestore --convert-to pdf \
        --outdir "$WORK/pdf" "$WORK/writer-pages.odt" 2>&1 | tail -1
} >> "$REPORT" 2>&1

EXPORTED="$WORK/ofd/writer-pages.ofd"
REFERENCE="$WORK/pdf/writer-pages.pdf"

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
    python3 "$TREE/validation/check-writer-pages-ofd.py" \
        "$EXPORTED" "$REFERENCE" $RENDER_DIR
} >> "$REPORT" 2>&1

echo "report written to $REPORT"
sed -n '/== structure, geometry and render comparison$/,$p' "$REPORT"
if grep -q '^FAILED:' "$REPORT"; then
    exit 1
fi
