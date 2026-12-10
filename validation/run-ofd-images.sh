#!/bin/bash
# Acceptance run for the OFD image mapping (C9: rotation, crop, flip).
#
#   validation/run-ofd-images.sh <work-dir>
#
# For Draw, Impress and Writer the script
#
#   1. writes the samples (validation/make-image-samples.py): a marker picture
#      with four coloured quadrants and an asymmetric "F", and documents that
#      place it plain, mirrored horizontally/vertically, cropped, cropped and
#      mirrored, rotated by 90/180/270 degrees, rotated by an arbitrary angle
#      and rotated+mirrored+clipped, plus a picture with an alpha channel,
#   2. exports OFD and a PDF as layout reference,
#   3. checks the image objects of the OFD (validation/check-ofd-images.py):
#      boundaries inside the page, axis aligned CTM, readable PNG resources,
#   4. renders the OFD with ofd-engine and compares every page with the PDF
#      render, which shows the direction and the crop edges of the pictures.
#
# Environment:
#   TREE=<build tree>        default: this repository (for the validation scripts)
#   PROGRAM=<instdir>/program  soffice of the build to test, default $TREE/instdir
#   OFD_ENGINE=<dir>         directory with ofd-render and libofd.so (or a prefix)
#   DIFF_LIMIT=<percent>     tolerated differing pixels per page, default 3.0
#                            (the anti aliased edges of the pictures differ)
#   SKIP_RENDER=1            skip step 4
set -eu
WORK=${1:?usage: run-ofd-images.sh <work-dir>}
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

run_case() { # kind native-extension ofd-filter
    local kind=$1 native=$2 ofd_filter=$3
    local flat
    case $native in
        odg) flat=fodg ;;
        odp) flat=fodp ;;
        odt) flat=fodt ;;
    esac
    local source="$WORK/images-$kind.$flat"
    local sample="$WORK/images-$kind.$native"
    "$PROGRAM/soffice" --headless --norestore --convert-to "$native" --outdir "$WORK" \
        "$source" 2>&1 | tail -1
    "$PROGRAM/soffice" --headless --norestore --convert-to "ofd:$ofd_filter" --outdir "$WORK" \
        "$sample" 2>&1 | tail -1
    "$PROGRAM/soffice" --headless --norestore --convert-to pdf --outdir "$WORK" "$sample" \
        2>&1 | tail -1

    local base=${sample%.*}
    note ""
    note "== $kind: image objects"
    python3 "$TREE/validation/check-ofd-images.py" "$base.ofd" 2>&1 | tee -a "$REPORT"

    [ -n "${SKIP_RENDER:-}" ] && return 0
    [ -n "$RENDER" ] || { note "no ofd-render, rendering skipped"; return 0; }
    mkdir -p "$WORK/render-$kind"
    LD_LIBRARY_PATH="$LIBDIR" "$RENDER" --all "$base.ofd" "$WORK/render-$kind" 96 2 >/dev/null 2>&1
    pdftoppm -r 96 -png "$base.pdf" "$WORK/render-$kind/pdf"
    note ""
    note "== $kind: ofd-engine against the PDF reference (96 dpi)"
    local page index reference value
    for page in "$WORK/render-$kind"/page-*.png; do
        index=$(basename "$page" .png | sed 's/page-//')
        reference="$WORK/render-$kind/pdf-$index.png"
        [ -f "$reference" ] || continue
        value=$(difference "$reference" "$page")
        note "   page $index: $value % of the pixels differ"
        python3 - "$value" "$LIMIT" "$kind page $index" <<'PY' || exit 1
import sys
value, limit, what = float(sys.argv[1]), float(sys.argv[2]), sys.argv[3]
if value > limit:
    print(f'   FAILED: {what} differs in {value} % of the pixels (limit {limit} %)')
    sys.exit(1)
PY
    done
}

python3 "$TREE/validation/make-image-samples.py" "$WORK" >/dev/null
run_case draw odg draw_ofd_export
run_case impress odp impress_ofd_export
run_case writer odt writer_ofd_export

note ""
note "report: $REPORT"
