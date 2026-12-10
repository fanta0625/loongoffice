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
#      against the PDF (validation/check-ofd-decorations.py),
#   4. renders the first page with ofd-engine and with poppler at 96 and 144 dpi
#      and reports the pixel difference.
#
# The same sample exists for Draw (``make-decoration-samples.py draw``); it runs
# in validation/run-draw-ofd.sh together with the other Draw cases, because Draw
# and Impress carry the same EditEngine text.
#
# Environment:
#   TREE=<build tree>        default: this repository
#   OFD_ENGINE=<dir>         directory with ofd-render and libofd.so
#   SKIP_RENDER=1            skip step 4
set -eu
WORK=${1:?usage: run-ofd-decorations.sh <work-dir>}
TREE=${TREE:-$(cd "$(dirname "$0")/.." && pwd)}
# PROGRAM may point at a separate build tree whose instdir holds the soffice of
# this checkout (TREE only has to provide the validation scripts then).
PROGRAM=${PROGRAM:-$TREE/instdir/program}
ENGINE=${OFD_ENGINE:-/tmp/ofd-sdk/usr}
# The engine may live in an install prefix (bin/ + lib/<triplet>/) or in a
# build directory (ofd-render and libofd.so side by side).
RENDER=$(find "$ENGINE" -maxdepth 3 -name ofd-render -type f -print -quit 2>/dev/null || true)
LIBDIR=$(dirname "$(find "$ENGINE" -maxdepth 4 -name 'libofd.so*' -print -quit 2>/dev/null || true)")
[ -n "$LIBDIR" ] || LIBDIR="$ENGINE"

mkdir -p "$WORK"
REPORT="$WORK/report.txt"
: > "$REPORT"

engine_render() { # file png page dpi
    [ -n "$RENDER" ] || return 1
    LD_LIBRARY_PATH="$LIBDIR" "$RENDER" "$1" "$2" "$3" "$4" >/dev/null 2>&1
}

run_export() { # kind sample native-filter pdf-filter
    kind=$1
    sample=$2
    ofd_filter=$3
    pdf_filter=$4
    "python3" "$TREE/validation/make-decoration-samples.py" "$kind" "$sample" \
        2>&1 | tail -1
    rm -f "${sample%.*}.odt" "${sample%.*}.ods" "${sample%.*}.odp"
    native=${sample%.*}.$([ "$kind" = writer ] && echo odt || { [ "$kind" = calc ] && echo ods || echo odp; })
    "$PROGRAM/soffice" --headless --norestore --convert-to "$(basename "$native" | sed 's/.*\.//')" \
        --outdir "$WORK" "$sample" 2>&1 | tail -1
    "$PROGRAM/soffice" --headless --norestore --convert-to "ofd:$ofd_filter" \
        --outdir "$WORK" "$native" 2>&1 | tail -1
    "$PROGRAM/soffice" --headless --norestore --convert-to pdf --outdir "$WORK" \
        "$native" 2>&1 | tail -1
    base=${native%.*}
    echo
    echo "== $kind: decoration objects"
    "python3" "$TREE/validation/check-ofd-decorations.py" "$base.ofd" "$base.pdf" 2>&1 | tee -a "$REPORT"
    if [ "${SKIP_RENDER:-0}" != 1 ] && [ -n "$RENDER" ]; then
        echo "== $kind: rendering comparison"
        page=0
        for dpi in 96 144; do
            engine_render "$base.ofd" "$WORK/ofd-$kind-$dpi.png" $page $dpi
            pdftoppm -r $dpi -png -f 1 -l 1 "$base.pdf" "$WORK/pdf-$kind-$dpi" >/dev/null 2>&1
        done
        "python3" - "$WORK" "$kind" <<'PY' 2>&1 | tee -a "$REPORT"
import sys
import numpy as np
from PIL import Image

directory, kind = sys.argv[1], sys.argv[2]
for dpi in (96, 144):
    try:
        a = np.asarray(Image.open(f'{directory}/ofd-{kind}-{dpi}.png').convert('RGB')).astype(int)
        b = np.asarray(Image.open(f'{directory}/pdf-{kind}-{dpi}-1.png').convert('RGB')).astype(int)
    except OSError as error:
        print(f'  {dpi} dpi: render missing ({error})')
        continue
    # ofd-render rounds the page box up to whole pixels, poppler rounds down, so
    # the two images may differ by one row or column: compare the common area.
    h, w = min(a.shape[0], b.shape[0]), min(a.shape[1], b.shape[1])
    note = ''
    if a.shape[:2] != b.shape[:2]:
        note = f' (cropped OFD {a.shape[1]}x{a.shape[0]} / PDF {b.shape[1]}x{b.shape[0]})'
    a, b = a[:h, :w], b[:h, :w]
    difference = np.abs(a - b).max(axis=2)
    print(f'  {dpi} dpi: {w}x{h} '
          f'diff>64 {(difference > 64).mean() * 100:.2f}% '
          f'diff>128 {(difference > 128).mean() * 100:.2f}%{note}')
PY
    fi
}

echo "LoongOffice OFD text decoration acceptance" >> "$REPORT"
echo "build tree: $TREE" >> "$REPORT"
echo "date: $(date -Iseconds)" >> "$REPORT"

run_export writer "$WORK/writer.fodt" writer_ofd_export writer_pdf_Export
run_export calc "$WORK/calc.fods" calc_ofd_export calc_pdf_Export
run_export impress "$WORK/impress.fodp" impress_ofd_export impress_pdf_Export

echo
echo "report written to $REPORT"
