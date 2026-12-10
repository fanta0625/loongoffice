#!/bin/bash
# Acceptance run for the Draw OFD export (D1: common primitive regression).
#
#   validation/run-draw-ofd.sh <work-dir>
#
# Draw and Impress share the sd painter and the OFD mapper, so every common
# mapping has to work on a Draw page as well.  This script exports three Draw
# documents through the native OFD filter, writes the same documents to PDF as
# the layout reference and checks the result:
#
#   1. decorations  validation/make-decoration-samples.py draw: underline,
#                   strikeout, overline, emphasis marks, shadow, relief and
#                   outlined text, which EditEngine records as font state
#                   (validation/check-ofd-decorations.py),
#   2. elements     validation/make-draw-samples.py: character scaling and the
#                   character background, every line style, gradient/hatch/
#                   bitmap/transparency fills, vertical and RTL text
#                   (validation/check-draw-ofd.py and check-ofd-vertical.py),
#   3. images       validation/make-image-samples.py: mirrored, cropped and
#                   rotated pictures (validation/check-ofd-images.py).
#
# Finally every page is rendered with ofd-engine and with poppler at 96 and
# 144 dpi and the pixel difference is reported and limited.
#
# Environment:
#   TREE=<build tree>          default: this repository (for the validation scripts)
#   PROGRAM=<instdir>/program  soffice of the build to test, default $TREE/instdir
#   OFD_ENGINE=<dir>           directory with ofd-render and libofd.so
#   DIFF_LIMIT=<percent>       tolerated differing pixels per page, default 3.0
#                              (the gradient, hatch and bitmap fills of the
#                              elements sample are rasterised, the bitmap fill as
#                              one image per recorded tile)
#   SKIP_RENDER=1              skip the rendering comparison
# pipefail: a failing check must not be hidden by the tee that reports it.
set -eu -o pipefail
WORK=${1:?usage: run-draw-ofd.sh <work-dir>}
TREE=${TREE:-$(cd "$(dirname "$0")/.." && pwd)}
PROGRAM=${PROGRAM:-$TREE/instdir/program}
ENGINE=${OFD_ENGINE:-/tmp/ofd-sdk/usr}
# The engine may live in an install prefix (bin/ + lib/<triplet>/) or in a
# build directory (ofd-render and libofd.so side by side).
RENDER=$(find "$ENGINE" -maxdepth 3 -name ofd-render -type f -print -quit 2>/dev/null || true)
LIBDIR=$(dirname "$(find "$ENGINE" -maxdepth 4 -name 'libofd.so*' -print -quit 2>/dev/null || true)")
[ -n "$LIBDIR" ] || LIBDIR="$ENGINE"
LIMIT=${DIFF_LIMIT:-3.0}

mkdir -p "$WORK"
REPORT="$WORK/report.txt"
: > "$REPORT"

note() { echo "$@" | tee -a "$REPORT"; }

export_pairs() { # sample-base-name
    local base=$1
    "$PROGRAM/soffice" --headless --norestore --convert-to odg --outdir "$WORK" \
        "$base.fodg" 2>&1 | tail -1
    "$PROGRAM/soffice" --headless --norestore --convert-to "ofd:draw_ofd_export" \
        --outdir "$WORK" "$base.odg" 2>&1 | tail -1
    "$PROGRAM/soffice" --headless --norestore --convert-to pdf --outdir "$WORK" \
        "$base.odg" 2>&1 | tail -1
}

compare() { # kind base dpi
    local kind=$1 base=$2 dpi=$3
    [ "${SKIP_RENDER:-0}" = 1 ] && return 0
    [ -n "$RENDER" ] || { note "no ofd-render, rendering skipped"; return 0; }
    local out="$WORK/render-$kind-$dpi"
    mkdir -p "$out"
    LD_LIBRARY_PATH="$LIBDIR" "$RENDER" --all "$base.ofd" "$out" "$dpi" 2 >/dev/null 2>&1
    pdftoppm -r "$dpi" -png "$base.pdf" "$out/pdf" >/dev/null 2>&1
    note ""
    note "== $kind: ofd-engine against the PDF reference ($dpi dpi)"
    python3 - "$out" "$LIMIT" "$kind" "$dpi" <<'PY' 2>&1 | tee -a "$REPORT" || exit 1
import glob
import os
import sys

import numpy as np
from PIL import Image

directory, limit, kind, dpi = sys.argv[1], float(sys.argv[2]), sys.argv[3], sys.argv[4]
failed = []
pages = sorted(glob.glob(os.path.join(directory, 'page-*.png')))
if not pages:
    print('   no rendered page')
    sys.exit(1)
for page in pages:
    index = os.path.basename(page)[len('page-'):-len('.png')]
    reference = os.path.join(directory, 'pdf-%s.png' % index)
    if not os.path.exists(reference):
        print('   page %s: no PDF render' % index)
        continue
    a = np.asarray(Image.open(page).convert('RGB')).astype(int)
    b = np.asarray(Image.open(reference).convert('RGB')).astype(int)
    # ofd-render rounds the page box up to whole pixels, poppler rounds down, so
    # the two images may differ by one row or column: compare the common area.
    height = min(a.shape[0], b.shape[0])
    width = min(a.shape[1], b.shape[1])
    note = ''
    if a.shape[:2] != b.shape[:2]:
        note = ' (cropped OFD %dx%d / PDF %dx%d)' % (a.shape[1], a.shape[0],
                                                     b.shape[1], b.shape[0])
    a, b = a[:height, :width], b[:height, :width]
    difference = np.abs(a - b).max(axis=2)
    value = (difference > 64).mean() * 100
    print('   page %s: %.2f %% of the pixels differ%s' % (index, value, note))
    if value > limit:
        failed.append('%s page %s differs in %.2f %% of the pixels (limit %.2f %%)'
                      % (kind, index, value, limit))
for problem in failed:
    print('   FAILED: ' + problem)
if failed:
    sys.exit(1)
PY
}

echo "LoongOffice OFD Draw acceptance (D1: common primitives)" >> "$REPORT"
echo "build tree: $TREE" >> "$REPORT"
echo "date: $(date -Iseconds)" >> "$REPORT"

# 1. Text decorations.
python3 "$TREE/validation/make-decoration-samples.py" draw "$WORK/draw-decor.fodg" >/dev/null
export_pairs "$WORK/draw-decor"
note ""
note "== decorations: decoration geometry against the sample"
python3 "$TREE/validation/check-ofd-decorations.py" "$WORK/draw-decor.ofd" \
    "$WORK/draw-decor.pdf" 2>&1 | tee -a "$REPORT"
compare decorations "$WORK/draw-decor" 96
compare decorations "$WORK/draw-decor" 144

# 2. Common primitives.
python3 "$TREE/validation/make-draw-samples.py" "$WORK" >/dev/null
export_pairs "$WORK/draw-elements"
note ""
note "== elements: scaling, character background, line styles, fills"
python3 "$TREE/validation/check-draw-ofd.py" "$WORK/draw-elements.ofd" \
    "$WORK/draw-elements.pdf" 2>&1 | tee -a "$REPORT"
note ""
note "== elements: vertical and RTL text (page 4)"
python3 "$TREE/validation/check-ofd-vertical.py" "$WORK/draw-elements.ofd" \
    draw-vertical 3 2>&1 | tee -a "$REPORT"
python3 "$TREE/validation/check-ofd-vertical.py" "$WORK/draw-elements.ofd" \
    draw-rtl 3 2>&1 | tee -a "$REPORT"
compare elements "$WORK/draw-elements" 96
compare elements "$WORK/draw-elements" 144

# 3. Pictures.
python3 "$TREE/validation/make-image-samples.py" "$WORK" >/dev/null
export_pairs "$WORK/images-draw"
note ""
note "== images: boundaries, CTM and resources"
python3 "$TREE/validation/check-ofd-images.py" "$WORK/images-draw.ofd" 2>&1 | tee -a "$REPORT"
compare images "$WORK/images-draw" 96

note ""
note "report: $REPORT"
