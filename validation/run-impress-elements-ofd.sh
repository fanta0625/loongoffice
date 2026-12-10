#!/bin/bash
# Acceptance run for the Impress elements of the OFD export (I1).
#
#   validation/run-impress-elements-ofd.sh <work-dir>
#
# The script
#
#   1. writes the sample (validation/make-impress-elements.py): a deck with a
#      master and a page level background, vertical text boxes (CJK, mixed
#      CJK/Latin, a vertical list), the four bullet sources of a presentation
#      (outline numbering, legacy Symbol private use characters, Wingdings and
#      a private use bullet without a glyph), plain / mirrored / rotated /
#      clipped pictures, a table and an embedded bar chart,
#   2. exports OFD twice and the native PDF as the layout reference; the two
#      OFD files have to be byte identical,
#   3. checks the objects of the package against the manifest of the sample
#      (validation/check-impress-ofd.py --elements): background fills and the
#      background objects of the master page, ReadDirection/CharDirection/
#      DeltaY of the vertical runs and their reading order, which bullet
#      sources become text and which become glyph outlines, the boundary and
#      CTM of every picture, the cells and borders of the table and the texts
#      of the chart,
#   4. renders every page with ofd-engine and compares it with the PDF render
#      (96 dpi), and every picture region of the pictures slide separately.
#
# Environment:
#   TREE=<build tree>          default: this repository (for the validation scripts)
#   PROGRAM=<instdir>/program  soffice of the build to test, default $TREE/instdir
#   OFD_ENGINE=<dir>           directory with ofd-render and libofd.so (or a prefix)
#   PAGE_LIMITS=<list>         per page rendering limits, default the limits of
#                              check-impress-ofd.py (1=1.0,2=2.5,3=3.0,4=4.0,
#                              5=1.5,6=1.5 percent)
#   PICTURE_LIMIT=<percent>    tolerated difference of one picture, default 3.0
#   DPI=<dpi>                  rendering resolution, default 96
#   SKIP_RENDER=1              skip step 4
set -eu
WORK=${1:?usage: run-impress-elements-ofd.sh <work-dir>}
TREE=${TREE:-$(cd "$(dirname "$0")/.." && pwd)}
PROGRAM=${PROGRAM:-$TREE/instdir/program}
ENGINE=${OFD_ENGINE:-/tmp/ofd-sdk/usr}
RENDER=$(find "$ENGINE" -maxdepth 3 -name ofd-render -type f -print -quit 2>/dev/null || true)
DPI=${DPI:-96}

mkdir -p "$WORK"
REPORT="$WORK/report.txt"
: > "$REPORT"

note() { echo "$@" | tee -a "$REPORT"; }

python3 "$TREE/validation/make-impress-elements.py" "$WORK" >/dev/null
SAMPLE="$WORK/impress-elements.odp"

note "== sample: $SAMPLE"
"$PROGRAM/soffice" --headless --norestore --convert-to pdf --outdir "$WORK" "$SAMPLE" \
    2>&1 | grep -v "prox\|localhost" | tail -1 | tee -a "$REPORT"
"$PROGRAM/soffice" --headless --norestore --convert-to 'ofd:impress_ofd_export' \
    --outdir "$WORK" "$SAMPLE" 2>&1 | grep -v "prox\|localhost" | tail -1 | tee -a "$REPORT"

# Repeatability: the same document exports to the same bytes.
mkdir -p "$WORK/repeat"
"$PROGRAM/soffice" --headless --norestore --convert-to 'ofd:impress_ofd_export' \
    --outdir "$WORK/repeat" "$SAMPLE" >/dev/null 2>&1
if cmp -s "$WORK/impress-elements.ofd" "$WORK/repeat/impress-elements.ofd"; then
    note "repeat export: byte identical"
else
    note "FAILED: the second export differs"
    exit 1
fi

ARGS=(--elements "$WORK/impress-elements.ofd" "$WORK/impress-elements.pdf" "$WORK/check"
      --manifest "$WORK/impress-elements.odp.json" --dpi "$DPI")
[ -n "${PAGE_LIMITS:-}" ] && ARGS+=(--page-limits "$PAGE_LIMITS")
[ -n "${PICTURE_LIMIT:-}" ] && ARGS+=(--picture-limit "$PICTURE_LIMIT")

if [ -n "${SKIP_RENDER:-}" ]; then
    note "SKIP_RENDER is set, only the objects of the package are checked"
    ARGS+=(--structure-only)
elif [ -n "$RENDER" ]; then
    ARGS+=(--engine "$(dirname "$RENDER")")
else
    note "no ofd-render in $ENGINE, the ofdrw reader of ofdcheck is used"
fi

note ""
python3 "$TREE/validation/check-impress-ofd.py" "${ARGS[@]}" 2>&1 | tee -a "$REPORT"
STATUS=${PIPESTATUS[0]}

note ""
note "report: $REPORT"
exit "$STATUS"
