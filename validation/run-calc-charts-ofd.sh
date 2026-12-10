#!/bin/bash
# Acceptance run of the native OFD export of Calc charts, shape fills and
# conditional formats.
#
#   validation/run-calc-charts-ofd.sh <work-dir>
#
# One headless office instance of this build creates the sample document
# (validation/make-calc-charts-sample.py: three charts with title, legend, axis
# titles and grid lines, four shapes with gradient/hatch/transparency fills and
# a sheet with a data bar, a colour scale, an icon set, rotated and italic text).
# Two short-lived instances then export it through the command line
# (--convert-to ofd:calc_ofd_export, run twice) and as the native PDF that is the
# reference.
#
# The OFD is compared with the PDF page by page (validation/check-calc-charts-ofd.py):
# page count, paper size, chart/conditional format text, the position of the
# chart labels, the objects of the gradient/hatch/transparency fills and of the
# conditional format rules, then the rendering at 96 dpi with ofd-engine against
# poppler.
set -eu
WORK=${1:?usage: run-calc-charts-ofd.sh <work-dir>}
TREE=${TREE:-$HOME/projects/loongoffice-pdf-fast-linux}
PROGRAM="$TREE/instdir/program"
HERE=$(cd "$(dirname "$0")" && pwd)
PORT=${PORT:-$((2900 + RANDOM % 300))}
PROFILE="file:///tmp/lo-calc-charts-$PORT"
SAMPLE="$WORK/sample.ods"

mkdir -p "$WORK/cli" "$WORK/cli-again"
rm -rf "/tmp/lo-calc-charts-$PORT"
rm -f "$WORK"/.~lock.*# || true

unset SAL_USE_VCLPLUGIN
export LO_OFD_DEBUG=${LO_OFD_DEBUG:-1}

cleanup() {
    [ -n "${OFFICE:-}" ] && kill "$OFFICE" 2>/dev/null || true
    [ -n "${OFFICE:-}" ] && wait "$OFFICE" 2>/dev/null || true
}
trap cleanup EXIT

# The profile has to exist before the bridge is offered: the first start
# restarts the office and would invalidate the socket.
for _ in 1 2; do
    "$PROGRAM/soffice" -env:UserInstallation="$PROFILE" --headless --norestore \
        --terminate_after_init >>"$WORK/office.log" 2>&1 || true
done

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
sleep "${SETTLE_SECONDS:-10}"

STATUS=0
python3 "$HERE/make-calc-charts-sample.py" "$PORT" "$SAMPLE" || STATUS=1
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
        echo "the second --convert-to ofd:calc_ofd_export differs in bytes"
        STATUS=1
    fi
fi

# --- the sample that reported the missing chart text ----------------------
# chart2/qa/extras/chart2dump/data/simple_chart.ods: a stacked bar chart with a
# gradient chart area, reported as "large green gradient, no title/legend/axis".
CHART2="$TREE/chart2/qa/extras/chart2dump/data/simple_chart.ods"
mkdir -p "$WORK/chart2"
if [ -f "$CHART2" ]; then
    "$PROGRAM/soffice" -env:UserInstallation="$PROFILE" --headless --norestore \
        --convert-to pdf:calc_pdf_Export --outdir "$WORK/chart2" "$CHART2" \
        >>"$WORK/cli.log" 2>&1 || STATUS=1
    "$PROGRAM/soffice" -env:UserInstallation="$PROFILE" --headless --norestore \
        --convert-to ofd:calc_ofd_export --outdir "$WORK/chart2" "$CHART2" \
        >>"$WORK/cli.log" 2>&1 || STATUS=1
fi

# --- comparisons ----------------------------------------------------------
if [ -f "$CLI_OFD" ] && [ -f "$CLI_PDF" ]; then
    echo
    echo "=== charts and conditional formats against the native PDF ==="
    python3 "$HERE/check-calc-charts-ofd.py" "$CLI_OFD" "$CLI_PDF" \
        "$WORK/check" --render || STATUS=1
fi

if [ -f "$WORK/chart2/simple_chart.ofd" ] && [ -f "$WORK/chart2/simple_chart.pdf" ]; then
    echo
    echo "=== chart2 simple_chart.ods against the native PDF ==="
    python3 "$HERE/check-calc-charts-ofd.py" "$WORK/chart2/simple_chart.ofd" \
        "$WORK/chart2/simple_chart.pdf" "$WORK/check-chart2" --chart2-sample \
        --render || STATUS=1
fi

echo
if [ "$STATUS" -eq 0 ]; then
    echo "Calc chart and conditional format OFD acceptance passed"
else
    echo "Calc chart and conditional format OFD acceptance FAILED"
fi
exit $STATUS
