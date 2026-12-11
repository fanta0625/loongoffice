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
# The run only passes when the sample, both exports and the checker succeed and
# when the checked OFD and PDF were written by this run: the outputs are removed
# before the export, so a converter that returns zero without writing anything
# cannot pass on the files of an earlier run.  Every failing step prints
# "FAILED: ..." and exits with status 1, the complete converter output stays in
# the report.
#
# Environment:
#   TREE=<build tree>     default: this repository (provides the validation
#                         scripts and, unless PROGRAM is set, the soffice)
#   PROGRAM=<instdir/program>  soffice of the build that should be tested
#   OFD_ENGINE=<dir>      directory (or prefix) with ofd-render and libofd.so
#   SKIP_RENDER=1         skip step 3 and the render comparison; the structure
#                         check still runs and its result is reported
set -eu -o pipefail
WORK=${1:?usage: run-writer-table-ofd.sh <work-dir> [--rows N] [--wide-rows N]}
shift
HERE=$(cd "$(dirname "$0")" && pwd)
TREE=${TREE:-$(cd "$HERE/.." && pwd)}
PROGRAM=${PROGRAM:-$TREE/instdir/program}
ENGINE=${OFD_ENGINE:-/tmp/ofd-sdk/usr}
RENDER=$(find "$ENGINE" -maxdepth 3 -name ofd-render -type f -print -quit 2>/dev/null || true)
LIBDIR=$(dirname "$(find "$ENGINE" -maxdepth 4 -name 'libofd.so*' -print -quit 2>/dev/null || true)")
[ -n "$LIBDIR" ] || LIBDIR="$ENGINE"

# shellcheck source=validation/ofd-acceptance.sh
. "$HERE/ofd-acceptance.sh"

mkdir -p "$WORK/ofd" "$WORK/pdf" "$WORK/render/ofd" "$WORK/render/pdf"
REPORT="$WORK/report.txt"
: > "$REPORT"

EXPORTED="$WORK/ofd/writer-table.ofd"
REFERENCE="$WORK/pdf/writer-table.pdf"

accept_note "LoongOffice OFD Writer complex table acceptance"
accept_note "build tree: $TREE"
accept_note "date: $(date -Iseconds)"
accept_note ""
accept_note "== sample"
accept_expect "$WORK/writer-table.fodt"
accept_run "the sample document" python3 "$TREE/validation/make-writer-table.py" \
    "$WORK/writer-table.fodt" "$@"
accept_expect "$WORK/writer-table.odt" "$EXPORTED" "$REFERENCE"
accept_soffice "the ODT conversion" "$PROGRAM/soffice" --headless --norestore \
    --convert-to odt --outdir "$WORK" "$WORK/writer-table.fodt"
accept_require "the ODT conversion" "$WORK/writer-table.odt"
accept_note ""
accept_note "== exports"
accept_soffice "the OFD export" "$PROGRAM/soffice" --headless --norestore \
    --convert-to "ofd:writer_ofd_export" --outdir "$WORK/ofd" "$WORK/writer-table.odt"
accept_require "the OFD export" "$EXPORTED"
accept_soffice "the PDF reference export" "$PROGRAM/soffice" --headless --norestore \
    --convert-to pdf --outdir "$WORK/pdf" "$WORK/writer-table.odt"
accept_require "the PDF reference export" "$REFERENCE"

RENDER_DIR=""
if [ "${SKIP_RENDER:-0}" = 1 ]; then
    accept_note ""
    accept_note "== rendering skipped (SKIP_RENDER=1): only the package structure is checked"
else
    accept_require_rendering numpy PIL
    pages=$(python3 - "$EXPORTED" <<'PY'
import sys
import zipfile
with zipfile.ZipFile(sys.argv[1]) as archive:
    print(len([n for n in archive.namelist() if n.endswith('Content.xml')]))
PY
) || accept_fail "the page count of $EXPORTED could not be read"
    accept_note ""
    accept_note "== render: $pages page(s) at 96 dpi"
    rm -f "$WORK/render/ofd/page-"*.png "$WORK/render/pdf/page-"*.png
    accept_run "the ofd-engine rendering" env LD_LIBRARY_PATH="$LIBDIR" \
        "$RENDER" --all "$EXPORTED" "$WORK/render/ofd" 96 2
    accept_require_pages "the ofd-engine rendering" "$WORK/render/ofd"
    # pdftoppm pads the page number to as many digits as the page count needs.
    accept_run "the PDF rendering" pdftoppm -r 96 -png "$REFERENCE" "$WORK/render/pdf/page"
    accept_require_pages "the PDF rendering" "$WORK/render/pdf"
    accept_run "the PDF page naming" python3 - "$WORK/render/pdf" <<'PY'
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

accept_note ""
accept_note "== structure, geometry and render comparison"
accept_check_log "the structure and render checker" \
    python3 "$TREE/validation/check-writer-table-ofd.py" \
    "$EXPORTED" "$REFERENCE" ${RENDER_DIR:+"$RENDER_DIR"}

echo "report written to $REPORT"
sed -n '/== structure, geometry and render comparison$/,$p' "$REPORT"
accept_note ""
if [ -n "$RENDER_DIR" ]; then
    accept_note "PASSED: complex table structure, border styles and the 96 dpi render comparison match"
else
    accept_note "PASSED: complex table structure and border styles match (rendering skipped, SKIP_RENDER=1)"
fi
