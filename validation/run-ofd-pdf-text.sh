#!/bin/bash
# Text layer acceptance of the PDF export from a native OFD reader page.
#
#   validation/run-ofd-pdf-text.sh <source.ofd> <work-dir>
#
# The script exports the document with the native OFD reader through
# "convert-to pdf" (the draw_pdf_Export path) and checks the produced PDF with
# validation/check-ofd-pdf-text.py:
#
#   1. every checked page references a Form XObject with a font resource and
#      text, so the page was embedded as vector content and not as a raster
#      preview,
#   2. every font the page draws with is an embedded subset with a ToUnicode
#      map and every drawn glyph has a mapping,
#   3. the text of the page equals the text of the engine's own single-page PDF
#      for the same page: the embedding step must not change, drop, duplicate or
#      reorder characters.  The engine check (ofd-engine tests/pdf_text.py)
#      compares that PDF with the OFD source character for character.
#
# Environment:
#   TREE=<build tree>        default: this repository
#   PROGRAM=<instdir>/program  soffice of the build to test, default $TREE/instdir/program
#   OFD_ENGINE=<dir>         directory with libofd.so (or a prefix), default
#                            /tmp/ofd-sdk/usr; use the SDK the build links to
#   PAGES=<spec>             pages to check, default 1; "1,250,500", "first,last",
#                            "1-500" or "all"
#   REQUIRE_TEXT=1           known body-text sample: require non-empty text
#   EXPECT_TEXT_FILE=<file>  expected original text of the one checked page
set -eu -o pipefail
SOURCE=${1:?usage: run-ofd-pdf-text.sh <source.ofd> <work-dir>}
WORK=${2:?usage: run-ofd-pdf-text.sh <source.ofd> <work-dir>}
HERE=$(cd "$(dirname "$0")" && pwd)
TREE=${TREE:-$(cd "$HERE/.." && pwd)}
PROGRAM=${PROGRAM:-$TREE/instdir/program}
ENGINE=${OFD_ENGINE:-/tmp/ofd-sdk/usr}
PAGES=${PAGES:-1}

# shellcheck source=validation/ofd-acceptance.sh
. "$HERE/ofd-acceptance.sh"

LIBRARY=$(find "$ENGINE" -maxdepth 4 -name 'libofd.so*' -type f -print -quit 2>/dev/null || true)
[ -n "$LIBRARY" ] || accept_fail "ofd-engine was not found under OFD_ENGINE=$ENGINE"

mkdir -p "$WORK"
# A fresh output directory keeps PDFs already in $WORK from being touched and
# makes the one PDF this export has to write unambiguous.
OUT=$(mktemp -d "$WORK/out.XXXXXX")
NAME=$(basename "$SOURCE")
PDF="$OUT/${NAME%.*}.pdf"
REPORT="$WORK/report.txt"
: > "$REPORT"

accept_note "LoongOffice OFD reader PDF text acceptance"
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
[ "${REQUIRE_TEXT:-0}" = 1 ] && CHECK+=(--require-text)
[ -z "${EXPECT_TEXT_FILE:-}" ] || CHECK+=(--expect-file "$EXPECT_TEXT_FILE")
accept_note ""
accept_note "== PDF text layer"
accept_check "the PDF text checker" python3 "$HERE/check-ofd-pdf-text.py" "$PDF" \
    --ofd "$SOURCE" --engine "$LIBRARY" --pages "$PAGES" "${CHECK[@]}"

accept_note ""
accept_note "OK: PDF text layer, pages $PAGES"
