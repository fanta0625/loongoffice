#!/bin/bash
# Acceptance run for the OFD font fallback and the symbol face glyphs (C7).
#
#   validation/run-ofd-symbol-fallback.sh <work-dir>
#
# For Writer and Impress the script
#
#   1. writes the sample documents (validation/make-symbol-samples.py): the list
#      bullets of current Writer/Impress (OpenSymbol with U+2022/U+25AA), a
#      legacy private use bullet list (OpenSymbol U+F0B7), Wingdings bullets and
#      runs, and ordinary runs of named fonts,
#   2. converts them to odt/odp and exports OFD plus PDF as layout reference,
#   3. checks PublicRes.xml and the text objects
#      (validation/check-ofd-fonts.py): no empty FontName/FamilyName, unchanged
#      family names, symbol runs either as text or as filled glyph outlines,
#   4. renders the pages with ofd-engine and compares them with poppler; with
#      READER_FONTCONFIG set the OFD is rendered a second time with that
#      fontconfig, which is how a reader without the symbol faces is emulated
#      (the Wingdings bullets must still be visible, because they are outlines).
#
# Environment:
#   TREE=<build tree>        default: this repository (for the validation scripts)
#   PROGRAM=<instdir>/program  soffice of the build to test, default $TREE/instdir
#   OFD_ENGINE=<dir>         directory with ofd-render and libofd.so (or a prefix)
#   READER_FONTCONFIG=file   fontconfig file of the reader without symbol faces
#   SKIP_RENDER=1            skip step 4
set -eu
WORK=${1:?usage: run-ofd-symbol-fallback.sh <work-dir>}
TREE=${TREE:-$(cd "$(dirname "$0")/.." && pwd)}
PROGRAM=${PROGRAM:-$TREE/instdir/program}
ENGINE=${OFD_ENGINE:-/tmp/ofd-sdk/usr}
RENDER=$(find "$ENGINE" -maxdepth 3 -name ofd-render -type f -print -quit 2>/dev/null || true)
LIBDIR=$(dirname "$(find "$ENGINE" -maxdepth 4 -name 'libofd.so*' -print -quit 2>/dev/null || true)")
[ -n "$LIBDIR" ] || LIBDIR="$ENGINE"

mkdir -p "$WORK"
REPORT="$WORK/report.txt"
: > "$REPORT"

note() { echo "$@" | tee -a "$REPORT"; }

engine_render() { # directory filter-config
    local directory=$1 config=$2
    [ -n "$RENDER" ] || return 1
    mkdir -p "$directory"
    if [ -n "$config" ]; then
        FONTCONFIG_FILE="$config" LD_LIBRARY_PATH="$LIBDIR" \
            "$RENDER" --all "$3" "$directory" 96 2 >/dev/null 2>&1
    else
        LD_LIBRARY_PATH="$LIBDIR" "$RENDER" --all "$3" "$directory" 96 2 >/dev/null 2>&1
    fi
}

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
box = ImageChops.difference(a, b).point(lambda v: 255 if v > 32 else 0).getbbox()
count = sum(1 for value in ImageChops.difference(a, b).point(lambda v: 255 if v > 32 else 0).getdata() if value)
total = a.size[0] * a.size[1]
print('differs in %d px (%.3f %%)%s' % (count, 100.0 * count / total,
      ', area %s' % (box,) if box else ''))
PY
}

run_case() { # kind filter native-extension
    local kind=$1 ofd_filter=$2 native=$3
    local sample="$WORK/symbol-$kind.$native"
    python3 "$TREE/validation/make-symbol-samples.py" "$WORK" >/dev/null
    "$PROGRAM/soffice" --headless --norestore --convert-to "$native" --outdir "$WORK" \
        "$WORK/symbol-$kind.fod$( [ "$kind" = writer ] && echo t || echo p )" 2>&1 | tail -1
    "$PROGRAM/soffice" --headless --norestore --convert-to "ofd:$ofd_filter" --outdir "$WORK" \
        "$sample" 2>&1 | tail -1
    "$PROGRAM/soffice" --headless --norestore --convert-to pdf --outdir "$WORK" "$sample" \
        2>&1 | tail -1

    local base=${sample%.*}
    note ""
    note "== $kind: fonts"
    python3 "$TREE/validation/check-ofd-fonts.py" "$base.ofd" "$base.pdf" 2>&1 | tee -a "$REPORT"

    [ -n "${SKIP_RENDER:-}" ] && return 0
    [ -n "$RENDER" ] || { note "no ofd-render, rendering skipped"; return 0; }
    engine_render "$WORK/render-$kind" "" "$base.ofd" || note "render failed"
    pdftoppm -r 96 -png "$base.pdf" "$WORK/render-$kind/pdf"
    for page in "$WORK/render-$kind"/page-*.png; do
        index=$(basename "$page" .png | sed 's/page-//')
        reference="$WORK/render-$kind/pdf-$index.png"
        [ -f "$reference" ] || continue
        note "   $kind page $index (reader with all fonts): $(difference "$reference" "$page")"
    done
    if [ -n "${READER_FONTCONFIG:-}" ]; then
        engine_render "$WORK/render-$kind-nosym" "$READER_FONTCONFIG" "$base.ofd" \
            || note "render without symbol faces failed"
        for page in "$WORK/render-$kind-nosym"/page-*.png; do
            index=$(basename "$page" .png | sed 's/page-//')
            reference="$WORK/render-$kind/pdf-$index.png"
            [ -f "$reference" ] || continue
            note "   $kind page $index (reader without OpenSymbol/Symbol/Wingdings):" \
                 "$(difference "$reference" "$page")"
        done
    fi
}

run_case writer writer_ofd_export odt
run_case impress impress_ofd_export odp

note ""
note "report: $REPORT"
