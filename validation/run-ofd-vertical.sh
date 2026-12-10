#!/bin/bash
# Acceptance run for the OFD vertical and RTL text mapping (C10).
#
#   validation/run-ofd-vertical.sh <work-dir>
#
# For Writer, Impress and Calc vertical text and for a right to left document the
# script
#
#   1. writes the samples (validation/make-vertical-samples.py): a vertical page
#      (style:writing-mode="tb-rl") of Writer with CJK and Latin columns, an
#      Impress text box with a vertical graphic style, Calc cells with stacked
#      and rotated text, and RTL paragraphs with Arabic text,
#   2. exports OFD and a PDF as layout reference,
#   3. checks the text objects of the OFD (validation/check-ofd-vertical.py):
#      ReadDirection/CharDirection/DeltaY for the vertical runs, logical order
#      and non negative advances for the RTL runs, and the recorded per character
#      text objects of Calc, whose stacked cells carry no layout information,
#   4. renders the OFD with ofd-engine and compares every page with the PDF
#      render, which shows the glyph orientation, the reading order and the
#      position of every column.
#
# Environment:
#   TREE=<build tree>          default: this repository (for the validation scripts)
#   PROGRAM=<instdir>/program  soffice of the build to test, default $TREE/instdir
#   OFD_ENGINE=<dir>           directory with ofd-render and libofd.so (or a prefix)
#   DIFF_LIMIT=<percent>       tolerated differing pixels per page, default 3.0
#                              (font substitution and anti aliasing)
#   SKIP_RENDER=1              skip step 4
set -eu
WORK=${1:?usage: run-ofd-vertical.sh <work-dir>}
TREE=${TREE:-$(cd "$(dirname "$0")/.." && pwd)}
PROGRAM=${PROGRAM:-$TREE/instdir/program}
ENGINE=${OFD_ENGINE:-/tmp/ofd-sdk/usr}
RENDER=$(find "$ENGINE" -maxdepth 3 -name ofd-render -type f -print -quit 2>/dev/null || true)
LIBDIR=$(dirname "$(find "$ENGINE" -maxdepth 4 -name 'libofd.so*' -print -quit 2>/dev/null || true)")
[ -n "$LIBDIR" ] || LIBDIR="$ENGINE"
LIMIT=${DIFF_LIMIT:-3.0}

mkdir -p "$WORK"
REPORT="$WORK/report.txt"
: > "$REPORT"

note() { echo "$@" | tee -a "$REPORT"; }

difference() { # pdf-png ofd-png
    python3 - "$1" "$2" <<'PY' 2>&1 | tail -1
import sys
from PIL import Image, ImageChops
a = Image.open(sys.argv[1]).convert('L')
b = Image.open(sys.argv[2]).convert('L')
if a.size != b.size:
    width = min(a.size[0], b.size[0])
    height = min(a.size[1], b.size[1])
    a = a.crop((0, 0, width, height))
    b = b.crop((0, 0, width, height))
mask = ImageChops.difference(a, b).point(lambda v: 255 if v > 48 else 0)
count = sum(1 for value in mask.getdata() if value)
total = a.size[0] * a.size[1]
print('%.3f' % (100.0 * count / total))
PY
}

run_case() { # case native-extension ofd-filter
    local case=$1 native=$2 ofd_filter=$3
    local flat
    case $native in
        odp) flat=fodp ;;
        ods) flat=fods ;;
        odt) flat=fodt ;;
    esac
    local source="$WORK/$case.$flat"
    local sample="$WORK/$case.$native"
    "$PROGRAM/soffice" --headless --norestore --convert-to "$native" --outdir "$WORK" \
        "$source" 2>&1 | tail -1
    "$PROGRAM/soffice" --headless --norestore --convert-to "ofd:$ofd_filter" --outdir "$WORK" \
        "$sample" 2>&1 | tail -1
    "$PROGRAM/soffice" --headless --norestore --convert-to pdf --outdir "$WORK" "$sample" \
        2>&1 | tail -1

    local base=${sample%.*}
    note ""
    note "== $case: text objects"
    python3 "$TREE/validation/check-ofd-vertical.py" "$base.ofd" "$case" 2>&1 | tee -a "$REPORT"

    [ -n "${SKIP_RENDER:-}" ] && return 0
    [ -n "$RENDER" ] || { note "no ofd-render, rendering skipped"; return 0; }
    mkdir -p "$WORK/render-$case"
    LD_LIBRARY_PATH="$LIBDIR" "$RENDER" --all "$base.ofd" "$WORK/render-$case" 96 2 >/dev/null 2>&1
    pdftoppm -r 96 -png "$base.pdf" "$WORK/render-$case/pdf"
    note ""
    note "== $case: ofd-engine against the PDF reference (96 dpi)"
    local page index reference value
    for page in "$WORK/render-$case"/page-*.png; do
        index=$(basename "$page" .png | sed 's/page-//')
        reference="$WORK/render-$case/pdf-$index.png"
        [ -f "$reference" ] || continue
        value=$(difference "$reference" "$page")
        note "   page $index: $value % of the pixels differ"
        python3 - "$value" "$LIMIT" "$case page $index" <<'PY' || exit 1
import sys
value, limit, what = float(sys.argv[1]), float(sys.argv[2]), sys.argv[3]
if value > limit:
    print(f'   FAILED: {what} differs in {value} % of the pixels (limit {limit} %)')
    sys.exit(1)
PY
    done
}

python3 "$TREE/validation/make-vertical-samples.py" "$WORK" >/dev/null
run_case writer-vertical odt writer_ofd_export
run_case impress-vertical odp impress_ofd_export
run_case calc-vertical ods calc_ofd_export
run_case rtl odt writer_ofd_export

note ""
note "report: $REPORT"
