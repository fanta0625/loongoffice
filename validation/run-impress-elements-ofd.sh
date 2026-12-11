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
# The run only passes when both exports, the repeat comparison and the checker
# succeed and when the checked files were written by this run: the OFD, the
# repeated OFD and the PDF are removed before the exports, so a converter that
# returns zero without writing anything cannot pass on the files of an earlier
# run.  Every failing step prints "FAILED: ..." and exits with status 1, the
# complete converter output stays in the report.
#
# The renderer is chosen explicitly and the checker reports the one it uses;
# when no ofd-render is found the run uses the ofdrw reader of
# validation/ofdcheck/run.sh as fallback and fails when the checker renders with
# another renderer than the one the run announced.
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
#   SKIP_RENDER=1              skip step 4; the object check still runs and its
#                              result is reported
set -eu -o pipefail
WORK=${1:?usage: run-impress-elements-ofd.sh <work-dir>}
HERE=$(cd "$(dirname "$0")" && pwd)
TREE=${TREE:-$(cd "$HERE/.." && pwd)}
PROGRAM=${PROGRAM:-$TREE/instdir/program}
ENGINE=${OFD_ENGINE:-/tmp/ofd-sdk/usr}
RENDER=$(find "$ENGINE" -maxdepth 3 -name ofd-render -type f -print -quit 2>/dev/null || true)
DPI=${DPI:-96}

# shellcheck source=validation/ofd-acceptance.sh
. "$HERE/ofd-acceptance.sh"

mkdir -p "$WORK"
REPORT="$WORK/report.txt"
: > "$REPORT"

accept_note "LoongOffice OFD Impress element acceptance"
accept_note "build tree: $TREE"
accept_note "date: $(date -Iseconds)"
SAMPLE="$WORK/impress-elements.odp"
accept_expect "$SAMPLE" "$WORK/impress-elements.odp.json"
accept_run "the sample deck" python3 "$TREE/validation/make-impress-elements.py" "$WORK"
accept_require "the sample deck" "$SAMPLE"
accept_note "== sample: $SAMPLE"
accept_expect "$WORK/impress-elements.ofd" "$WORK/impress-elements.pdf" \
    "$WORK/repeat/impress-elements.ofd"
mkdir -p "$WORK/repeat"
accept_soffice "the PDF reference export" "$PROGRAM/soffice" --headless --norestore \
    --convert-to pdf --outdir "$WORK" "$SAMPLE"
accept_require "the PDF reference export" "$WORK/impress-elements.pdf"
accept_soffice "the OFD export" "$PROGRAM/soffice" --headless --norestore \
    --convert-to 'ofd:impress_ofd_export' --outdir "$WORK" "$SAMPLE"
accept_require "the OFD export" "$WORK/impress-elements.ofd"

# Repeatability: the same document exports to the same bytes.
accept_soffice "the repeated OFD export" "$PROGRAM/soffice" --headless --norestore \
    --convert-to 'ofd:impress_ofd_export' --outdir "$WORK/repeat" "$SAMPLE"
accept_require "the repeated OFD export" "$WORK/repeat/impress-elements.ofd"
if cmp -s "$WORK/impress-elements.ofd" "$WORK/repeat/impress-elements.ofd"; then
    accept_note "repeat export: byte identical"
else
    accept_fail "the second export differs from the first (not byte identical)"
fi

ARGS=(--elements "$WORK/impress-elements.ofd" "$WORK/impress-elements.pdf" "$WORK/check"
      --manifest "$WORK/impress-elements.odp.json" --dpi "$DPI")
[ -n "${PAGE_LIMITS:-}" ] && ARGS+=(--page-limits "$PAGE_LIMITS")
[ -n "${PICTURE_LIMIT:-}" ] && ARGS+=(--picture-limit "$PICTURE_LIMIT")

DECLARED=""
if [ "${SKIP_RENDER:-0}" = 1 ]; then
    accept_note ""
    accept_note "SKIP_RENDER=1: only the objects of the package are checked, the rendering comparison is skipped"
    ARGS+=(--structure-only)
elif [ -n "$RENDER" ]; then
    # The PDF renders and the comparison need poppler and the Python modules.
    accept_require_program pdftoppm pdfinfo pdftotext
    accept_require_python PIL
    ARGS+=(--engine "$(dirname "$RENDER")" --renderer engine)
    DECLARED="ofd-engine"
else
    accept_note ""
    accept_note "no ofd-render in $ENGINE: the ofdrw reader of validation/ofdcheck/run.sh renders the OFD"
    accept_require_program java
    # Force the fallback: without --renderer the checker would use $OFD_ENGINE
    # from the environment, which may name a directory without ofd-render.
    ARGS+=(--renderer ofdrw)
    DECLARED="ofdrw"
fi

accept_note ""
accept_check "the element and render checker" python3 \
    "$TREE/validation/check-impress-ofd.py" "${ARGS[@]}"

if [ -n "$DECLARED" ]; then
    declared=$(grep -m1 '^ofd renderer: ' "$REPORT" || true)
    [ -n "$declared" ] || accept_fail "the checker did not report the renderer it used"
    case $DECLARED in
        ofd-engine)
            case $declared in
                'ofd renderer: ofd-engine ('*) ;;
                *) accept_fail "the checker rendered with \"$declared\" although the run announced ofd-engine" ;;
            esac
            ;;
        ofdrw)
            case $declared in
                'ofd renderer: ofdrw fallback ('*) ;;
                *) accept_fail "the checker rendered with \"$declared\" although the run announced the ofdrw fallback" ;;
            esac
            ;;
    esac
    accept_note "rendering: $declared"
fi

accept_note ""
accept_note "report: $REPORT"
if [ -z "$DECLARED" ]; then
    accept_note "PASSED: Impress element objects of the package (rendering skipped, SKIP_RENDER=1)"
else
    accept_note "PASSED: Impress element objects and the $DPI dpi render comparison ($DECLARED)"
fi
