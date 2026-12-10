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
# rendered and compared page by page.
set -eu
WORK=${1:?usage: run-calc-ofd-acceptance.sh <work-dir>}
TREE=${TREE:-$HOME/projects/loongoffice-pdf-fast-linux}
PROGRAM="$TREE/instdir/program"
HERE=$(cd "$(dirname "$0")" && pwd)
PORT=${PORT:-$((2600 + RANDOM % 300))}
PROFILE="file:///tmp/loong-calc-ofd-$PORT"
SAMPLE="$WORK/sample.ods"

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
for _ in $(seq 1 90); do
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
python3 "$HERE/make-calc-sample.py" "$PORT" "$SAMPLE" || STATUS=1
if [ "$STATUS" -eq 0 ]; then
    python3 "$HERE/calc-ofd-acceptance.py" "$PORT" "$WORK" "$SAMPLE" || STATUS=1
fi
kill "$OFFICE" 2>/dev/null || true
wait "$OFFICE" 2>/dev/null || true
OFFICE=

# --- command line entry point, run twice ----------------------------------
"$PROGRAM/soffice" -env:UserInstallation="$PROFILE" --headless --norestore \
    --convert-to pdf:calc_pdf_Export --outdir "$WORK/cli" "$SAMPLE" \
    >>"$WORK/cli.log" 2>&1 || STATUS=1
"$PROGRAM/soffice" -env:UserInstallation="$PROFILE" --headless --norestore \
    --convert-to ofd:calc_ofd_export --outdir "$WORK/cli" "$SAMPLE" \
    >>"$WORK/cli.log" 2>&1 || STATUS=1
"$PROGRAM/soffice" -env:UserInstallation="$PROFILE" --headless --norestore \
    --convert-to ofd:calc_ofd_export --outdir "$WORK/cli-again" "$SAMPLE" \
    >>"$WORK/cli.log" 2>&1 || STATUS=1

CLI_OFD="$WORK/cli/sample.ofd"
CLI_PDF="$WORK/cli/sample.pdf"
CLI_AGAIN="$WORK/cli-again/sample.ofd"
if [ ! -f "$CLI_OFD" ]; then
    echo "FAILED: --convert-to ofd:calc_ofd_export produced no package"
    tail -20 "$WORK/cli.log"
    STATUS=1
fi
if [ ! -f "$CLI_PDF" ]; then
    echo "FAILED: --convert-to pdf:calc_pdf_Export produced no reference"
    tail -20 "$WORK/cli.log"
    STATUS=1
fi
if [ -f "$CLI_OFD" ] && [ -f "$CLI_AGAIN" ]; then
    echo
    echo "=== command line rerun ==="
    if cmp -s "$CLI_OFD" "$CLI_AGAIN"; then
        echo "the second --convert-to ofd:calc_ofd_export produced identical bytes"
    else
        echo "the second --convert-to ofd:calc_ofd_export differs in bytes, comparing pages"
        python3 "$HERE/check-calc-ofd.py" "$CLI_AGAIN" "$CLI_PDF" "$WORK/check-again" \
            || STATUS=1
    fi
fi

# --- comparisons ----------------------------------------------------------
if [ -f "$CLI_OFD" ] && [ -f "$CLI_PDF" ]; then
    echo
    echo "=== command line OFD against the native PDF ==="
    python3 "$HERE/check-calc-ofd.py" "$CLI_OFD" "$CLI_PDF" "$WORK/check-cli" \
        --render || STATUS=1
fi

if [ -f "$WORK/calc-store.ofd" ] && [ -f "$WORK/calc-reference.pdf" ]; then
    echo
    echo "=== storeToURL OFD against the native PDF ==="
    python3 "$HERE/check-calc-ofd.py" "$WORK/calc-store.ofd" \
        "$WORK/calc-reference.pdf" "$WORK/check-store" || STATUS=1
fi

if [ -f "$WORK/calc-store-filterdata.ofd" ] && [ -f "$WORK/calc-reference.pdf" ]; then
    echo
    echo "=== storeToURL OFD with FilterData against the native PDF ==="
    python3 "$HERE/check-calc-ofd.py" "$WORK/calc-store-filterdata.ofd" \
        "$WORK/calc-reference.pdf" "$WORK/check-filterdata" || STATUS=1
fi

if [ -f "$WORK/calc-hidden.ofd" ] && [ -f "$WORK/calc-reference.pdf" ]; then
    echo
    echo "=== storeToURL OFD of the hidden sheet selection ==="
    python3 "$HERE/check-calc-ofd.py" "$WORK/calc-hidden.ofd" \
        "$WORK/calc-reference.pdf" "$WORK/check-hidden" --selection-hidden \
        || STATUS=1
fi

if [ -f "$WORK/calc-hiddenarea.ofd" ] && [ -f "$WORK/calc-hiddenarea.pdf" ]; then
    echo
    echo "=== hidden sheet with a print area against the native PDF ==="
    python3 "$HERE/check-calc-ofd.py" "$WORK/calc-hiddenarea.ofd" \
        "$WORK/calc-hiddenarea.pdf" "$WORK/check-hiddenarea" --expect-hidden \
        || STATUS=1
fi

# --- print options of the Calc print dialog -------------------------------
# PageRange and SinglePageSheets are read by the PDF export as well, so both
# sides got the same FilterData and have to agree page by page.
if [ -f "$WORK/calc-pagerange.ofd" ] && [ -f "$WORK/calc-pagerange.pdf" ]; then
    echo
    echo "=== page range 2-3 against the native PDF with the same FilterData ==="
    python3 "$HERE/check-calc-ofd.py" "$WORK/calc-pagerange.ofd" \
        "$WORK/calc-pagerange.pdf" "$WORK/check-pagerange" \
        --subset --expect-pages 2 --render || STATUS=1
fi

if [ -f "$WORK/calc-singlepage.ofd" ] && [ -f "$WORK/calc-singlepage.pdf" ]; then
    echo
    echo "=== one page per sheet against the native PDF with the same FilterData ==="
    # "One page per sheet" prints every sheet of the workbook, a hidden sheet
    # included (Calc returns the sheet count as the page count), on both sides.
    python3 "$HERE/check-calc-ofd.py" "$WORK/calc-singlepage.ofd" \
        "$WORK/calc-singlepage.pdf" "$WORK/check-singlepage" \
        --subset --expect-pages 6 --expect-hidden || STATUS=1
fi

# EvenOdd and PrintContent are print dialog options the PDF export ignores; the
# pages of the OFD export are compared with the matching pages of the default
# PDF export.
if [ -f "$WORK/calc-evenodd.ofd" ] && [ -f "$WORK/calc-reference.pdf" ]; then
    echo
    echo "=== odd pages against pages 1,3,5,7,9,11 of the native PDF ==="
    python3 "$HERE/check-calc-ofd.py" "$WORK/calc-evenodd.ofd" \
        "$WORK/calc-reference.pdf" "$WORK/check-evenodd" \
        --pages 1,3,5,7,9,11 --expect-pages 6 || STATUS=1
fi

if [ -f "$WORK/calc-printcells.ofd" ] && [ -f "$WORK/calc-printcells.pdf" ]; then
    echo
    echo "=== selected cells (PrintContent=2) against the PDF of the selection ==="
    python3 "$HERE/check-calc-ofd.py" "$WORK/calc-printcells.ofd" \
        "$WORK/calc-printcells.pdf" "$WORK/check-printcells" \
        --subset --expect-pages 1 || STATUS=1
fi

if [ -f "$WORK/calc-printsheets.ofd" ] && [ -f "$WORK/calc-reference.pdf" ]; then
    echo
    echo "=== selected sheets (PrintContent=1, View=controller) against PDF pages 5-8 ==="
    # The exported sheets are numbered from 1 again, so the footer page number
    # of a selected-sheets export differs from the one of the whole document.
    python3 "$HERE/check-calc-ofd.py" "$WORK/calc-printsheets.ofd" \
        "$WORK/calc-reference.pdf" "$WORK/check-printsheets" \
        --pages 5-8 --expect-pages 4 --ignore-tokens footer || STATUS=1
fi

if [ -f "$WORK/calc-printarea.ofd" ] && [ -f "$WORK/calc-printarea.pdf" ]; then
    echo
    echo "=== print area on a visible sheet against the native PDF ==="
    python3 "$HERE/check-calc-ofd.py" "$WORK/calc-printarea.ofd" \
        "$WORK/calc-printarea.pdf" "$WORK/check-printarea" \
        --subset --expect-pages 9 || STATUS=1
fi

# --- independent reader ---------------------------------------------------
if [ -f "$CLI_OFD" ]; then
    echo
    echo "=== independent reader (ofdrw) ==="
    "$HERE/ofdcheck/run.sh" inspect "$CLI_OFD" || STATUS=1
    "$HERE/ofdcheck/run.sh" text "$CLI_OFD" 11 || STATUS=1
    "$HERE/ofdcheck/run.sh" render "$CLI_OFD" 0 96 "$WORK/ofd-page-1.png" \
        || STATUS=1
    ls -la "$WORK/ofd-page-1.png" || STATUS=1
fi

echo
if [ "$STATUS" -eq 0 ]; then
    echo "Calc OFD export acceptance passed"
else
    echo "Calc OFD export acceptance FAILED"
fi
exit $STATUS
