#!/bin/bash
# Acceptance run for the OFD image mapping (C9: rotation, crop, flip).
#
#   validation/run-ofd-images.sh <work-dir>
#
# For Draw, Impress, Writer and Calc the script
#
#   1. writes the samples (validation/make-image-samples.py): a marker picture
#      with four coloured quadrants and an asymmetric "F", and documents that
#      place it plain, mirrored horizontally/vertically, cropped, cropped and
#      mirrored, rotated by 90/180/270 degrees, rotated by an arbitrary angle
#      and rotated+mirrored+clipped, plus a picture with an alpha channel; the
#      Calc sample places it plain and rotated by 90, 30 and 180 degrees,
#   2. exports OFD and a PDF as layout reference,
#   3. checks the image objects of the OFD (validation/check-ofd-images.py):
#      the page count and the number of pictures every sample expects, boundaries
#      inside the page, a CTM that is the scale of the boundary, axis aligned (no
#      rotation) and readable PNG resources,
#   4. renders the OFD with ofd-engine and compares every page with the PDF
#      render, which shows the direction and the crop edges of the pictures.
#
# The run only passes when every conversion and checker succeeds and when the
# checked files were written by this run: the OFD and the PDF of every case are
# removed before the export, so a converter that returns zero without writing
# anything cannot pass on the files of an earlier run.  Every failing step
# prints "FAILED: ..." and exits with status 1, the complete converter output
# stays in the report.
#
# Environment:
#   TREE=<build tree>        default: this repository (for the validation scripts)
#   PROGRAM=<instdir>/program  soffice of the build to test, default $TREE/instdir
#   OFD_ENGINE=<dir>         directory with ofd-render and libofd.so (or a prefix)
#   DIFF_LIMIT=<percent>     tolerated differing pixels per page, default 3.0
#                            (the anti aliased edges of the pictures differ)
#   SKIP_RENDER=1            skip step 4; the image object check still runs and
#                            its result is reported
set -eu -o pipefail
WORK=${1:?usage: run-ofd-images.sh <work-dir>}
HERE=$(cd "$(dirname "$0")" && pwd)
TREE=${TREE:-$(cd "$HERE/.." && pwd)}
PROGRAM=${PROGRAM:-$TREE/instdir/program}
ENGINE=${OFD_ENGINE:-/tmp/ofd-sdk/usr}
RENDER=$(find "$ENGINE" -maxdepth 3 -name ofd-render -type f -print -quit 2>/dev/null || true)
LIBDIR=$(dirname "$(find "$ENGINE" -maxdepth 4 -name 'libofd.so*' -print -quit 2>/dev/null || true)")
[ -n "$LIBDIR" ] || LIBDIR="$ENGINE"
LIMIT=${DIFF_LIMIT:-3.0}

# shellcheck source=validation/ofd-acceptance.sh
. "$HERE/ofd-acceptance.sh"

mkdir -p "$WORK"
REPORT="$WORK/report.txt"
: > "$REPORT"

accept_note "LoongOffice OFD image acceptance"
accept_note "build tree: $TREE"
accept_note "date: $(date -Iseconds)"
if [ "${SKIP_RENDER:-0}" = 1 ]; then
    accept_note "SKIP_RENDER=1: only the image objects of the package are checked, the rendering comparison is skipped"
else
    accept_require_rendering PIL
fi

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

run_case() { # kind native-extension ofd-filter
    local kind=$1 native=$2 ofd_filter=$3
    local flat
    case $native in
        odg) flat=fodg ;;
        odp) flat=fodp ;;
        odt) flat=fodt ;;
        ods) flat=fods ;;
    esac
    local source="$WORK/images-$kind.$flat"
    local sample="$WORK/images-$kind.$native"
    local base=${sample%.*}

    accept_expect "$sample"
    accept_soffice "the $kind $native conversion" "$PROGRAM/soffice" --headless --norestore \
        --convert-to "$native" --outdir "$WORK" "$source"
    accept_require "the $kind $native conversion" "$sample"
    accept_expect "$base.ofd" "$base.pdf"
    accept_soffice "the $kind OFD export" "$PROGRAM/soffice" --headless --norestore \
        --convert-to "ofd:$ofd_filter" --outdir "$WORK" "$sample"
    accept_require "the $kind OFD export" "$base.ofd"
    accept_soffice "the $kind PDF export" "$PROGRAM/soffice" --headless --norestore \
        --convert-to pdf --outdir "$WORK" "$sample"
    accept_require "the $kind PDF export" "$base.pdf"

    accept_note ""
    accept_note "== $kind: image objects"
    accept_check "the $kind image checker" python3 \
        "$TREE/validation/check-ofd-images.py" "$base.ofd" --kind "$kind"

    if [ "${SKIP_RENDER:-0}" = 1 ]; then
        return 0
    fi

    local out="$WORK/render-$kind"
    mkdir -p "$out"
    rm -f "$out/page-"*.png "$out/pdf-"*.png
    accept_note ""
    accept_note "== $kind: ofd-engine against the PDF reference (96 dpi)"
    accept_run "the $kind ofd-engine rendering" env LD_LIBRARY_PATH="$LIBDIR" \
        "$RENDER" --all "$base.ofd" "$out" 96 2
    accept_require_pages "the $kind ofd-engine rendering" "$out"
    accept_run "the $kind PDF rendering" pdftoppm -r 96 -png "$base.pdf" "$out/pdf"

    local page index reference value compared=0
    for page in "$out"/page-*.png; do
        index=$(basename "$page" .png | sed 's/page-//')
        reference="$out/pdf-$index.png"
        [ -f "$reference" ] || accept_fail \
            "the $kind PDF rendering has no page $index ($reference)"
        value=$(difference "$reference" "$page") || accept_fail \
            "the $kind render comparison of page $index failed"
        [ -n "$value" ] || accept_fail "the $kind render comparison of page $index printed no value"
        accept_note "   page $index: $value % of the pixels differ"
        accept_check "the $kind render limit of page $index" python3 - "$value" "$LIMIT" \
            "$kind page $index" <<'PY'
import sys
value, limit, what = float(sys.argv[1]), float(sys.argv[2]), sys.argv[3]
if value > limit:
    print(f'   FAILED: {what} differs in {value} % of the pixels (limit {limit} %)')
    sys.exit(1)
PY
        compared=$((compared + 1))
    done
    [ "$compared" -gt 0 ] || accept_fail "no page of $kind was compared with the PDF"
}

accept_run "the image samples" python3 "$TREE/validation/make-image-samples.py" "$WORK"
run_case draw odg draw_ofd_export
run_case impress odp impress_ofd_export
run_case writer odt writer_ofd_export
run_case calc ods calc_ofd_export

accept_note ""
accept_note "report: $REPORT"
if [ "${SKIP_RENDER:-0}" = 1 ]; then
    accept_note "PASSED: image objects of Draw, Impress, Writer and Calc (rendering skipped, SKIP_RENDER=1)"
else
    accept_note "PASSED: image objects of Draw, Impress, Writer and Calc and the 96 dpi render comparison"
fi
