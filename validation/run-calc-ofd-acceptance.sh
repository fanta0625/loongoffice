#!/bin/bash
# Acceptance run of the native OFD export of Calc.
#
#   validation/run-calc-ofd-acceptance.sh <work-dir>
#
# One headless office instance of this build is used for
#   * the sample document (validation/make-calc-sample.py),
#   * the UNO entry points (storeToURL, FilterData, an explicit hidden sheet
#     selection, the PDF reference) through validation/calc-ofd-acceptance.py,
# and then two short-lived instances for the command line entry point
# (--convert-to ofd:calc_ofd_export, run twice).
#
# Every OFD is compared with the native PDF of the same build and input: page
# count, page order, per page PhysicalBox, page style, footer page number,
# table rows, repeated title rows/columns, merged cell, image, Chinese text and
# totals (validation/check-calc-ofd.py).  The command line package is also
# rendered and compared page by page.  A comparison without its OFD or without
# its reference PDF fails the run: an export can return 0 without writing its
# target, and skipping the comparison would hide that.  Every step and every log
# ends up in the report of the work directory (<work-dir>/report.txt).
#
# Environment:
#   TREE=<build tree>          default: this repository (the source tree with
#                              validation/)
#   PROGRAM=<instdir>/program  soffice of the build to test, default
#                              $TREE/instdir/program; an explicitly given
#                              directory is used as it is
#   READY_ATTEMPTS=<n>         seconds to wait for the UNO socket, default 90
#   SETTLE_SECONDS=<n>         wait after the socket before the first script,
#                              default 10
set -eu -o pipefail
WORK=${1:?usage: run-calc-ofd-acceptance.sh <work-dir>}
HERE=$(cd "$(dirname "$0")" && pwd)
TREE=${TREE:-$(cd "$HERE/.." && pwd)}
PROGRAM=${PROGRAM:-$TREE/instdir/program}
# shellcheck source=validation/ofd-acceptance.sh
. "$HERE/ofd-acceptance.sh"
PORT=${PORT:-$((2600 + RANDOM % 300))}
PROFILE="file:///tmp/loong-calc-ofd-$PORT"
SAMPLE="$WORK/sample.ods"
mkdir -p "$WORK"
REPORT="$WORK/report.txt"
: > "$REPORT"

# The build under test.  Everything below starts this program, so it has to be
# there: a run that silently used another build would accept the wrong one.
for binary in soffice soffice.bin; do
    [ -x "$PROGRAM/$binary" ] || accept_fail \
        "the program under test has no $binary: $PROGRAM/$binary (set PROGRAM or TREE)"
done
accept_note "program: $PROGRAM"

mkdir -p "$WORK/cli" "$WORK/cli-again"
rm -rf "/tmp/loong-calc-ofd-$PORT"
rm -f "$WORK"/.~lock.*# || true

unset SAL_USE_VCLPLUGIN
export LO_OFD_DEBUG=${LO_OFD_DEBUG:-1}

cleanup() {
    [ -n "${OFFICE:-}" ] && kill "$OFFICE" 2>/dev/null || true
    [ -n "${OFFICE:-}" ] && wait "$OFFICE" 2>/dev/null || true
}
trap cleanup EXIT

# The profile has to exist before the bridge is offered: the first start
# restarts the office and would invalidate the socket.  Two runs make sure the
# profile is complete even when the first start only created it.
for _ in 1 2; do
    "$PROGRAM/soffice" -env:UserInstallation="$PROFILE" --headless --norestore \
        --terminate_after_init >>"$WORK/office.log" 2>&1 || true
done

# soffice.bin is started directly so that the OFD debug log stays in the file.
"$PROGRAM/soffice.bin" -env:UserInstallation="$PROFILE" --headless --norestore \
    --nologo --nofirststartwizard \
    "--accept=socket,host=127.0.0.1,port=$PORT;urp;StarOffice.ServiceManager" \
    >>"$WORK/office.log" 2>&1 &
OFFICE=$!

ready=0
for _ in $(seq 1 "${READY_ATTEMPTS:-90}"); do
    if python3 - "$PORT" <<'PY' 2>/dev/null
import sys
import uno
local = uno.getComponentContext()
resolver = local.ServiceManager.createInstanceWithContext(
    "com.sun.star.bridge.UnoUrlResolver", local)
resolver.resolve(f"uno:socket,host=127.0.0.1,port={sys.argv[1]};urp;StarOffice.ComponentContext")
PY
    then
        ready=1
        break
    fi
    sleep 1
done
if [ "$ready" -ne 1 ]; then
    echo "FAILED: the office did not offer a UNO socket"
    tail -20 "$WORK/office.log"
    exit 1
fi

# The office finishes its startup after the socket is offered.
sleep "${SETTLE_SECONDS:-10}"

STATUS=0
accept_check "the sample document" python3 "$HERE/make-calc-sample.py" "$PORT" "$SAMPLE"
accept_check "the UNO entry points" python3 "$HERE/calc-ofd-acceptance.py" "$PORT" \
    "$WORK" "$SAMPLE"kill "$OFFICE" 2>/dev/null || true
wait "$OFFICE" 2>/dev/null || true
OFFICE=

# --- command line entry point, run twice ----------------------------------
CLI_OFD="$WORK/cli/sample.ofd"
CLI_PDF="$WORK/cli/sample.pdf"
CLI_AGAIN="$WORK/cli-again/sample.ofd"
# The files of this run; a package of an earlier run in the same work directory
# must not satisfy the comparisons below.
accept_expect "$CLI_OFD" "$CLI_PDF" "$CLI_AGAIN"

accept_soffice "--convert-to pdf:calc_pdf_Export" \
    "$PROGRAM/soffice" -env:UserInstallation="$PROFILE" --headless --norestore \
    --convert-to pdf:calc_pdf_Export --outdir "$WORK/cli" "$SAMPLE"
accept_soffice "--convert-to ofd:calc_ofd_export" \
    "$PROGRAM/soffice" -env:UserInstallation="$PROFILE" --headless --norestore \
    --convert-to ofd:calc_ofd_export --outdir "$WORK/cli" "$SAMPLE"
accept_soffice "the second --convert-to ofd:calc_ofd_export" \
    "$PROGRAM/soffice" -env:UserInstallation="$PROFILE" --headless --norestore \
    --convert-to ofd:calc_ofd_export --outdir "$WORK/cli-again" "$SAMPLE"

# An export may return 0 without writing its target, so both sides of every
# comparison are required explicitly (accept_require fails the run otherwise).
accept_require "--convert-to ofd:calc_ofd_export" "$CLI_OFD"
accept_require "--convert-to pdf:calc_pdf_Export" "$CLI_PDF"
accept_require "the second --convert-to" "$CLI_AGAIN"
accept_note ""
accept_note "=== command line rerun ==="
if cmp -s "$CLI_OFD" "$CLI_AGAIN"; then
    accept_note "the second --convert-to ofd:calc_ofd_export produced identical bytes"
else
    accept_note "the second --convert-to ofd:calc_ofd_export differs in bytes, comparing pages"
    accept_check "the second export" python3 "$HERE/check-calc-ofd.py" "$CLI_AGAIN" \
        "$CLI_PDF" "$WORK/check-again"
fi

# --- comparisons ----------------------------------------------------------
# Every comparison requires both of its files: a missing reference PDF fails the
# acceptance instead of skipping the page by page comparison.
run_check() { # name label ofd pdf [checker options...]
    local name=$1
    local label=$2
    local ofd=$3
    local pdf=$4
    shift 4
    accept_require "$label" "$ofd" "$pdf"
    accept_note ""
    accept_note "=== $label ==="
    accept_check "$label" python3 "$HERE/check-calc-ofd.py" "$ofd" "$pdf" \
        "$WORK/check-$name" "$@"
}

run_check cli "command line OFD against the native PDF" "$CLI_OFD" "$CLI_PDF" \
    --render
run_check store "storeToURL OFD against the native PDF" "$WORK/calc-store.ofd" \
    "$WORK/calc-reference.pdf"
run_check filterdata "storeToURL OFD with FilterData against the native PDF" \
    "$WORK/calc-store-filterdata.ofd" "$WORK/calc-reference.pdf"
run_check hidden "storeToURL OFD of the hidden sheet selection" "$WORK/calc-hidden.ofd" \
    "$WORK/calc-reference.pdf" --selection-hidden
run_check hiddenarea "hidden sheet with a print area against the native PDF" \
    "$WORK/calc-hiddenarea.ofd" "$WORK/calc-hiddenarea.pdf" --expect-hidden

# --- print options of the Calc print dialog -------------------------------
# PageRange and SinglePageSheets are read by the PDF export as well, so both
# sides got the same FilterData and have to agree page by page.
run_check pagerange "page range 2-3 against the native PDF with the same FilterData" \
    "$WORK/calc-pagerange.ofd" "$WORK/calc-pagerange.pdf" \
    --subset --expect-pages 2 --render

# "One page per sheet" prints every sheet of the workbook, a hidden sheet
# included (Calc returns the sheet count as the page count), on both sides.
run_check singlepage "one page per sheet against the native PDF with the same FilterData" \
    "$WORK/calc-singlepage.ofd" "$WORK/calc-singlepage.pdf" \
    --subset --expect-pages 6 --expect-hidden

# EvenOdd and PrintContent are print dialog options the PDF export ignores; the
# pages of the OFD export are compared with the matching pages of the default
# PDF export.
run_check evenodd "odd pages against pages 1,3,5,7,9,11 of the native PDF" \
    "$WORK/calc-evenodd.ofd" "$WORK/calc-reference.pdf" \
    --pages 1,3,5,7,9,11 --expect-pages 6

run_check printcells "selected cells (PrintContent=2) against the PDF of the selection" \
    "$WORK/calc-printcells.ofd" "$WORK/calc-printcells.pdf" \
    --subset --expect-pages 1

# The exported sheets are numbered from 1 again, so the footer page number of a
# selected-sheets export differs from the one of the whole document.
run_check printsheets "selected sheets (PrintContent=1, View=controller) against PDF pages 5-8" \
    "$WORK/calc-printsheets.ofd" "$WORK/calc-reference.pdf" \
    --pages 5-8 --expect-pages 4 --ignore-tokens footer

run_check printarea "print area on a visible sheet against the native PDF" \
    "$WORK/calc-printarea.ofd" "$WORK/calc-printarea.pdf" \
    --subset --expect-pages 9

# --- independent reader ---------------------------------------------------
accept_require "the independent reader (ofdrw)" "$CLI_OFD"
accept_note ""
accept_note "=== independent reader (ofdrw) ==="
accept_run "ofdrw inspect" "$HERE/ofdcheck/run.sh" inspect "$CLI_OFD"
accept_run "ofdrw text" "$HERE/ofdcheck/run.sh" text "$CLI_OFD" 11
accept_run "ofdrw render" "$HERE/ofdcheck/run.sh" render "$CLI_OFD" 0 96 \
    "$WORK/ofd-page-1.png"

accept_note ""
accept_note "Calc OFD export acceptance passed"
exit 0