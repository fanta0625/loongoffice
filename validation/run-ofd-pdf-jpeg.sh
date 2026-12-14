#!/bin/bash
# JPEG passthrough acceptance of the PDF export from a native OFD reader page.
#
#   validation/run-ofd-pdf-jpeg.sh <source.ofd> <work-dir>
#
# The script exports the document with the native OFD reader through
# "convert-to pdf" (the draw_pdf_Export path) and checks the produced PDF with
# validation/check-ofd-pdf-jpeg.py:
#
#   1. every image XObject actually drawn by a checked page (following Form
#      XObjects and their resources recursively) equals the engine's own
#      single-page PDF image stream,
#   2. a /DCTDecode image is unwrapped to the JPEG bytes before DCT decoding
#      and must equal a source OFD MultiMedia resource by SHA-256, length and
#      coded dimensions,
#   3. REQUIRE_DCT=1 additionally requires every drawn image to be /DCTDecode
#      (controlled JPEG passthrough samples).
#
# Environment:
#   TREE=<build tree>        default: this repository
#   PROGRAM=<instdir>/program  soffice of the build to test, default $TREE/instdir/program
#   OFD_ENGINE=<dir>         directory with libofd.so (or a prefix), default
#                            /tmp/ofd-sdk/usr; use the SDK the build links to
#   PAGES=<spec>             pages to check, default 1; "1,250,500", "first,last",
#                            "1-500" or "all"
#   DPI=<dpi>                reference engine export DPI, default 300
#   REQUIRE_DCT=1            require every drawn image to be /DCTDecode
set -eu -o pipefail
SOURCE=${1:?usage: run-ofd-pdf-jpeg.sh <source.ofd> <work-dir>}
WORK=${2:?usage: run-ofd-pdf-jpeg.sh <source.ofd> <work-dir>}
HERE=$(cd "$(dirname "$0")" && pwd)
TREE=${TREE:-$(cd "$HERE/.." && pwd)}
PROGRAM=${PROGRAM:-$TREE/instdir/program}
ENGINE=${OFD_ENGINE:-/tmp/ofd-sdk/usr}
PAGES=${PAGES:-1}
DPI=${DPI:-300}

# shellcheck source=validation/ofd-acceptance.sh
. "$HERE/ofd-acceptance.sh"

LIBRARY=$(find "$ENGINE" -maxdepth 4 -name 'libofd.so*' -type f -print -quit 2>/dev/null || true)
[ -n "$LIBRARY" ] || accept_fail "ofd-engine was not found under OFD_ENGINE=$ENGINE"

mkdir -p "$WORK"
OUT=$(mktemp -d "$WORK/out.XXXXXX")
NAME=$(basename "$SOURCE")
PDF="$OUT/${NAME%.*}.pdf"
REPORT="$WORK/report.txt"
: > "$REPORT"

accept_note "LoongOffice OFD reader PDF JPEG passthrough acceptance"
accept_note "build tree: $TREE"
accept_note "engine library: $LIBRARY"
accept_note "output directory: $OUT"
accept_note "date: $(date -Iseconds)"

accept_expect "$PDF"
accept_soffice "the PDF export" "$PROGRAM/soffice" --headless --norestore \
    --convert-to pdf --outdir "$OUT" "$SOURCE"
[ -f "$PDF" ] || accept_fail "the PDF export wrote no PDF at $PDF"
accept_require "the PDF export" "$PDF"

CHECK=()
[ "${REQUIRE_DCT:-0}" = 1 ] && CHECK+=(--require-dct)
accept_note ""
accept_note "== PDF images"
accept_check "the PDF JPEG checker" python3 "$HERE/check-ofd-pdf-jpeg.py" "$PDF" \
    --ofd "$SOURCE" --engine "$LIBRARY" --pages "$PAGES" --dpi "$DPI" "${CHECK[@]}"

accept_note ""
accept_note "OK: PDF JPEG passthrough, pages $PAGES"
