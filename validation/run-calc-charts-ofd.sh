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
# poppler.  A comparison whose OFD or reference PDF was not written fails the run
# instead of being skipped; every step and every log ends up in the report of the
# work directory (<work-dir>/report.txt).
#
# Environment:
#   TREE=<build tree>          default: this repository (the source tree with
#                              validation/ and the chart2 sample)
#   PROGRAM=<instdir>/program  soffice of the build to test, default
#                              $TREE/instdir/program.  An explicitly given
#                              PROGRAM is the program the run starts; a
#                              directory without soffice/soffice.bin fails the
#                              run instead of falling back to a default.
#   OFD_ENGINE=<dir>           directory (or prefix) with ofd-render and
#                              libofd.so, the same variable the other entry
#                              points use; OFD_RENDER=<path> names the renderer
#                              itself (default: the path
#                              check-calc-charts-ofd.py knows)
#   SKIP_RENDER=1              skip the rendered page comparison and check the
#                              package structure only
#   READY_ATTEMPTS=<n>         seconds to wait for the UNO socket, default 90
#   SETTLE_SECONDS=<n>         wait after the socket before the first script,
#                              default 10
set -eu -o pipefail
WORK=${1:?usage: run-calc-charts-ofd.sh <work-dir>}
HERE=$(cd "$(dirname "$0")" && pwd)
TREE=${TREE:-$(cd "$HERE/.." && pwd)}
PROGRAM=${PROGRAM:-$TREE/instdir/program}
# shellcheck source=validation/ofd-acceptance.sh
. "$HERE/ofd-acceptance.sh"
PORT=${PORT:-$((2900 + RANDOM % 300))}
PROFILE="file:///tmp/lo-calc-charts-$PORT"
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

# ofd-engine renders the OFD pages of the comparison.  OFD_ENGINE is the
# convention of the other entry points (a directory or an install prefix with
# ofd-render and libofd.so); OFD_RENDER names the executable directly and
# check-calc-charts-ofd.py falls back to its own default when neither is set.
RENDER=${OFD_RENDER:-}
LIBDIR=
if [ -n "${OFD_ENGINE:-}" ]; then
    RENDER=$(find "$OFD_ENGINE" -maxdepth 3 -name ofd-render -type f -print -quit 2>/dev/null || true)
    LIBDIR=$(dirname "$(find "$OFD_ENGINE" -maxdepth 4 -name 'libofd.so*' -print -quit 2>/dev/null || true)")
    [ -n "$LIBDIR" ] || LIBDIR=$OFD_ENGINE
    [ -n "$RENDER" ] || accept_fail "OFD_ENGINE=$OFD_ENGINE contains no ofd-render"
    export LD_LIBRARY_PATH="$LIBDIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi
# The rendered page comparison is part of the acceptance; an explicit skip keeps
# the structural check and says so in the report.
RENDER_ARGS=(--render)
if [ "${SKIP_RENDER:-0}" = 1 ]; then
    RENDER_ARGS=()
    accept_note "rendering skipped (SKIP_RENDER=1), comparing the package structure only"
elif [ -n "$RENDER" ]; then
    RENDER_ARGS+=(--ofd-render "$RENDER")
fi
accept_note "renderer: ${RENDER:-check-calc-charts-ofd.py default}"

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
sleep "${SETTLE_SECONDS:-10}"

STATUS=0
accept_check "the sample document" python3 "$HERE/make-calc-charts-sample.py" "$PORT" \
    "$SAMPLE"
kill "$OFFICE" 2>/dev/null || true
wait "$OFFICE" 2>/dev/null || true
OFFICE=

# --- command line entry point, run twice ----------------------------------
CLI_OFD="$WORK/cli/sample.ofd"
CLI_PDF="$WORK/cli/sample.pdf"
CLI_AGAIN="$WORK/cli-again/sample.ofd"
# The packages of this run; an earlier run in the same work directory must not
# satisfy the comparisons below.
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
    accept_note "the second --convert-to ofd:calc_ofd_export differs in bytes"
    STATUS=1
fi

# --- the sample that reported the missing chart text ----------------------
# chart2/qa/extras/chart2dump/data/simple_chart.ods: a stacked bar chart with a
# gradient chart area, reported as "large green gradient, no title/legend/axis".
CHART2="$TREE/chart2/qa/extras/chart2dump/data/simple_chart.ods"
mkdir -p "$WORK/chart2"
CHART2_OFD="$WORK/chart2/simple_chart.ofd"
CHART2_PDF="$WORK/chart2/simple_chart.pdf"
accept_expect "$CHART2_OFD" "$CHART2_PDF"
if [ -f "$CHART2" ]; then
    accept_soffice "--convert-to pdf:calc_pdf_Export (chart2 sample)" \
        "$PROGRAM/soffice" -env:UserInstallation="$PROFILE" --headless --norestore \
        --convert-to pdf:calc_pdf_Export --outdir "$WORK/chart2" "$CHART2"
    accept_soffice "--convert-to ofd:calc_ofd_export (chart2 sample)" \
        "$PROGRAM/soffice" -env:UserInstallation="$PROFILE" --headless --norestore \
        --convert-to ofd:calc_ofd_export --outdir "$WORK/chart2" "$CHART2"
else
    accept_fail "the chart2 sample of the comparison is missing: $CHART2 (set TREE to the source tree)"
fi

# --- comparisons ----------------------------------------------------------
# A comparison needs both of its files: a missing reference PDF is a failure of
# the acceptance, not a reason to skip the page by page comparison.
run_check() { # name label ofd pdf [checker options...]
    local name=$1
    local label=$2
    local ofd=$3
    local pdf=$4
    shift 4
    accept_require "$label" "$ofd" "$pdf"
    accept_note ""
    accept_note "=== $label ==="
    accept_check "$label" python3 "$HERE/check-calc-charts-ofd.py" "$ofd" "$pdf" \
        "$WORK/check-$name" ${RENDER_ARGS[@]+"${RENDER_ARGS[@]}"} "$@"
}

run_check cli "charts and conditional formats against the native PDF" "$CLI_OFD" \
    "$CLI_PDF"
run_check chart2 "chart2 simple_chart.ods against the native PDF" "$CHART2_OFD" \
    "$CHART2_PDF" --chart2-sample

if [ "$STATUS" -eq 0 ]; then
    accept_note ""
    accept_note "Calc chart and conditional format OFD acceptance passed"
else
    accept_note ""
    accept_note "Calc chart and conditional format OFD acceptance FAILED"
fi
exit $STATUS
