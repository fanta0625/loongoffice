#!/bin/bash
# Acceptance run for the OFD text decorations (underline, overline, strikeout,
# emphasis marks, shadow and relief).
#
#   validation/run-ofd-decorations.sh <work-dir>
#
# For Writer, Calc and Impress the script
#
#   1. writes the sample document (validation/make-decoration-samples.py),
#   2. exports it through the native OFD filter and to PDF as layout reference,
#   3. checks the decoration geometry in the OFD page XML and the page count
#      against the PDF (validation/check-ofd-decorations.py); the Writer sample
#      requires the 90 degree run (ROT-CHAR-90) and the 6 pt double underline
#      (UNDERLINE-DOUBLE-SMALL) and verifies their decoration counts,
#   4. renders the first page with ofd-engine and with poppler at 96 and 144 dpi
#      and reports the pixel difference; the comparison allows the one row or
#      column of page box rounding and fails when the difference exceeds the
#      tolerance of the component (Writer 6.0/3.0 %, Calc 3.0/2.0 %, Impress
#      4.0/2.5 % for diff>64 / diff>128).
#
# The same sample exists for Draw (``make-decoration-samples.py draw``); it runs
# in validation/run-draw-ofd.sh together with the other Draw cases, because Draw
# and Impress carry the same EditEngine text.
#
# The run only passes when every conversion, every checker and every renderer
# succeeds and when the checked files were written by this run: the native
# document, the OFD and the PDF are removed before the conversions and the
# renders before the rendering, so a command that returns zero without writing
# anything cannot pass on the files of an earlier run.  Every failing step
# prints "FAILED: ..." and exits with status 1, the complete converter output
# stays in the report.
#
# Environment:
#   TREE=<build tree>        default: this repository
#   OFD_ENGINE=<dir>         directory with ofd-render and libofd.so
#   SKIP_RENDER=1            skip step 4; the decoration geometry check still
#                            runs and its result is reported
set -eu -o pipefail
WORK=${1:?usage: run-ofd-decorations.sh <work-dir>}
HERE=$(cd "$(dirname "$0")" && pwd)
TREE=${TREE:-$(cd "$HERE/.." && pwd)}
# PROGRAM may point at a separate build tree whose instdir holds the soffice of
# this checkout (TREE only has to provide the validation scripts then).
PROGRAM=${PROGRAM:-$TREE/instdir/program}
ENGINE=${OFD_ENGINE:-/tmp/ofd-sdk/usr}
# The engine may live in an install prefix (bin/ + lib/<triplet>/) or in a
# build directory (ofd-render and libofd.so side by side).
RENDER=$(find "$ENGINE" -maxdepth 3 -name ofd-render -type f -print -quit 2>/dev/null || true)
LIBDIR=$(dirname "$(find "$ENGINE" -maxdepth 4 -name 'libofd.so*' -print -quit 2>/dev/null || true)")
[ -n "$LIBDIR" ] || LIBDIR="$ENGINE"

# shellcheck source=validation/ofd-acceptance.sh
. "$HERE/ofd-acceptance.sh"

mkdir -p "$WORK"
REPORT="$WORK/report.txt"
: > "$REPORT"

accept_note "LoongOffice OFD text decoration acceptance"
accept_note "build tree: $TREE"
accept_note "date: $(date -Iseconds)"
if [ "${SKIP_RENDER:-0}" = 1 ]; then
    accept_note "SKIP_RENDER=1: only the decoration geometry of the page XML is checked, the rendering comparison is skipped"
else
    accept_require_rendering numpy PIL
fi

run_export() { # kind sample ofd-filter [required-decoration-cases]
    local kind=$1 sample=$2 ofd_filter=$3 required=${4:-}
    local native base dpi page=0

    accept_expect "$sample"
    accept_run "the $kind decoration sample" python3 \
        "$TREE/validation/make-decoration-samples.py" "$kind" "$sample"
    rm -f "${sample%.*}.odt" "${sample%.*}.ods" "${sample%.*}.odp"
    native=${sample%.*}.$([ "$kind" = writer ] && echo odt || { [ "$kind" = calc ] && echo ods || echo odp; })
    base=${native%.*}
    accept_expect "$native" "$base.ofd" "$base.pdf"
    accept_soffice "the $kind native conversion" "$PROGRAM/soffice" --headless --norestore \
        --convert-to "$(basename "$native" | sed 's/.*\.//')" --outdir "$WORK" "$sample"
    accept_require "the $kind native conversion" "$native"
    accept_soffice "the $kind OFD export" "$PROGRAM/soffice" --headless --norestore \
        --convert-to "ofd:$ofd_filter" --outdir "$WORK" "$native"
    accept_require "the $kind OFD export" "$base.ofd"
    accept_soffice "the $kind PDF reference export" "$PROGRAM/soffice" --headless --norestore \
        --convert-to pdf --outdir "$WORK" "$native"
    accept_require "the $kind PDF reference export" "$base.pdf"

    accept_note ""
    accept_note "== $kind: decoration objects"
    accept_check "the $kind decoration checker" python3 \
        "$TREE/validation/check-ofd-decorations.py" "$base.ofd" "$base.pdf" \
        ${required:+"--required" "$required"}

    if [ "${SKIP_RENDER:-0}" = 1 ]; then
        return 0
    fi

    accept_note "== $kind: rendering comparison"
    for dpi in 96 144; do
        accept_expect "$WORK/ofd-$kind-$dpi.png" "$WORK/pdf-$kind-$dpi-1.png"
        accept_run "the $kind ofd-engine rendering at $dpi dpi" env \
            LD_LIBRARY_PATH="$LIBDIR" "$RENDER" "$base.ofd" \
            "$WORK/ofd-$kind-$dpi.png" "$page" "$dpi"
        accept_require "the $kind ofd-engine rendering at $dpi dpi" \
            "$WORK/ofd-$kind-$dpi.png"
        accept_run "the $kind PDF rendering at $dpi dpi" pdftoppm -r "$dpi" -png \
            -f 1 -l 1 "$base.pdf" "$WORK/pdf-$kind-$dpi"
        accept_require "the $kind PDF rendering at $dpi dpi" \
            "$WORK/pdf-$kind-$dpi-1.png"
    done
    accept_check "the $kind render comparison" python3 - "$WORK" "$kind" <<'PY'
import sys
import numpy as np
from PIL import Image

directory, kind = sys.argv[1], sys.argv[2]
# Tolerated difference of the render comparison, in percent of the page pixels.
# The numbers of the N2 acceptance (96/144 dpi) were Writer 4.38/3.46 (diff>64)
# and 1.48/1.43 (diff>128), Calc 1.50/1.04 and 0.60/0.36, Impress 2.54/1.96 and
# 1.04/0.66; the limits leave room for a different build/font substitution but
# still fail when a decoration disappears or a whole line shifts.
LIMITS = {
    'writer': {64: 6.0, 128: 3.0},
    'calc': {64: 3.0, 128: 2.0},
    'impress': {64: 4.0, 128: 2.5},
}
limits = LIMITS[kind]
failed = []
for dpi in (96, 144):
    try:
        a = np.asarray(Image.open(f'{directory}/ofd-{kind}-{dpi}.png').convert('RGB')).astype(int)
        b = np.asarray(Image.open(f'{directory}/pdf-{kind}-{dpi}-1.png').convert('RGB')).astype(int)
    except OSError as error:
        print(f'  {dpi} dpi: render missing ({error})')
        failed.append(dpi)
        continue
    # ofd-render rounds the page box up to whole pixels, poppler rounds down, so
    # the two images may differ by one row or column: compare the common area.
    # A larger difference means the page box (paper size or origin) is wrong.
    rows = abs(a.shape[0] - b.shape[0])
    cols = abs(a.shape[1] - b.shape[1])
    note = ''
    if (rows, cols) != (0, 0):
        note = f' (cropped OFD {a.shape[1]}x{a.shape[0]} / PDF {b.shape[1]}x{b.shape[0]})'
    if rows > 1 or cols > 1:
        print(f'  {dpi} dpi: FAILED page box differs by {cols} column(s) and '
              f'{rows} row(s), more than the one pixel of rounding{note}')
        failed.append(dpi)
        continue
    h, w = min(a.shape[0], b.shape[0]), min(a.shape[1], b.shape[1])
    a, b = a[:h, :w], b[:h, :w]
    difference = np.abs(a - b).max(axis=2)
    over64 = (difference > 64).mean() * 100
    over128 = (difference > 128).mean() * 100
    print(f'  {dpi} dpi: {w}x{h} '
          f'diff>64 {over64:.2f}% (limit {limits[64]:.1f}%) '
          f'diff>128 {over128:.2f}% (limit {limits[128]:.1f}%){note}')
    if over64 > limits[64] or over128 > limits[128]:
        print(f'  {dpi} dpi: FAILED the render difference exceeds the tolerance')
        failed.append(dpi)
if failed:
    print(f'  FAILED: the rendering comparison of {kind} failed at '
          f'{', '.join(str(value) for value in failed)} dpi')
    sys.exit(1)
PY
}

run_export writer "$WORK/writer.fodt" writer_ofd_export \
    ROT-CHAR-90,UNDERLINE-DOUBLE-SMALL
run_export calc "$WORK/calc.fods" calc_ofd_export
run_export impress "$WORK/impress.fodp" impress_ofd_export

accept_note ""
accept_note "report written to $REPORT"
if [ "${SKIP_RENDER:-0}" = 1 ]; then
    accept_note "PASSED: decoration geometry of Writer, Calc and Impress (rendering skipped, SKIP_RENDER=1)"
else
    accept_note "PASSED: decoration geometry and the 96/144 dpi render comparison of Writer, Calc and Impress"
fi
