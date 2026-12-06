#!/bin/bash
# Acceptance run of the native OFD export of Impress.
#
#   validation/run-impress-ofd-acceptance.sh <work-dir>
#
# One headless office instance of this build is used for
#   * the sample document (validation/make-impress-sample.py),
#   * the UNO entry points (storeToURL, the File > Export slot, the PDF
#     reference export) through validation/impress-ofd-acceptance.py,
# and then a second, short-lived instance for the command line entry point
# (--convert-to ofd:impress_ofd_export).
#
# Every OFD is compared with the native PDF of the same build and input:
# page count, page order, per page PhysicalBox, text/path/image objects and the
# rendered pages (validation/check-impress-ofd.py).  A second OFD is written
# with ExportHiddenSlides and compared the same way.
set -eu
WORK=${1:?usage: run-impress-ofd-acceptance.sh <work-dir>}
TREE=${TREE:-$HOME/projects/loongoffice-pdf-fast-linux}
PROGRAM="$TREE/instdir/program"
HERE=$(cd "$(dirname "$0")" && pwd)
PORT=${PORT:-$((2600 + RANDOM % 300))}
PROFILE="file:///tmp/loong-impress-ofd-$PORT"
SAMPLE="$WORK/sample.odp"

mkdir -p "$WORK/cli"
rm -rf "/tmp/loong-impress-ofd-$PORT"
rm -f "$WORK"/.~lock.*# || true

# Headless: the office uses the svp plugin.  Forcing "gen" here makes the
# presentation app abort, because it has no display to draw its windows on.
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

"$PROGRAM/soffice" -env:UserInstallation="$PROFILE" --headless --norestore \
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
python3 "$HERE/make-impress-sample.py" "$PORT" "$SAMPLE" || STATUS=1
if [ "$STATUS" -eq 0 ]; then
    python3 "$HERE/impress-ofd-acceptance.py" "$PORT" "$WORK" "$SAMPLE" || STATUS=1
fi
kill "$OFFICE" 2>/dev/null || true
wait "$OFFICE" 2>/dev/null || true
OFFICE=

# --- command line entry point ---------------------------------------------
"$PROGRAM/soffice" -env:UserInstallation="$PROFILE" --headless --norestore \
    --convert-to ofd:impress_ofd_export --outdir "$WORK/cli" "$SAMPLE" \
    >>"$WORK/cli.log" 2>&1 || STATUS=1
"$PROGRAM/soffice" -env:UserInstallation="$PROFILE" --headless --norestore \
    --convert-to pdf --outdir "$WORK/cli" "$SAMPLE" >>"$WORK/cli.log" 2>&1 || STATUS=1

CLI_OFD="$WORK/cli/sample.ofd"
CLI_PDF="$WORK/cli/sample.pdf"
if [ ! -f "$CLI_OFD" ]; then
    echo "FAILED: --convert-to ofd:impress_ofd_export produced no package"
    tail -20 "$WORK/cli.log"
    STATUS=1
fi

# --- comparisons ----------------------------------------------------------
if [ -f "$CLI_OFD" ] && [ -f "$CLI_PDF" ]; then
    echo
    echo "=== command line OFD against the native PDF ==="
    python3 "$HERE/check-impress-ofd.py" "$CLI_OFD" "$CLI_PDF" "$WORK/check-cli" \
        --manifest "$SAMPLE.json" || STATUS=1
fi

if [ -f "$WORK/impress-store.ofd" ] && [ -f "$WORK/impress-reference.pdf" ]; then
    echo
    echo "=== storeToURL OFD against the native PDF ==="
    python3 "$HERE/check-impress-ofd.py" "$WORK/impress-store.ofd" \
        "$WORK/impress-reference.pdf" "$WORK/check-store" --manifest "$SAMPLE.json" || STATUS=1
fi

if [ -f "$WORK/impress-store-hidden.ofd" ]; then
    echo
    echo "=== storeToURL OFD with ExportHiddenSlides against the native PDF ==="
    python3 "$HERE/check-impress-ofd.py" "$WORK/impress-store-hidden.ofd" \
        "$WORK/impress-reference.pdf" "$WORK/check-hidden" --expect-hidden \
        --manifest "$SAMPLE.json" || STATUS=1
fi

if [ -f "$WORK/impress-menu.ofd" ] && [ -f "$WORK/impress-reference.pdf" ]; then
    echo
    echo "=== File > Export slot OFD against the native PDF ==="
    python3 "$HERE/check-impress-ofd.py" "$WORK/impress-menu.ofd" \
        "$WORK/impress-reference.pdf" "$WORK/check-menu" --manifest "$SAMPLE.json" || STATUS=1
fi

# --- independent reader ---------------------------------------------------
if [ -f "$CLI_OFD" ]; then
    echo
    echo "=== independent reader (ofdrw) ==="
    "$HERE/ofdcheck/run.sh" inspect "$CLI_OFD" || STATUS=1
fi

echo
if [ "$STATUS" -eq 0 ]; then
    echo "Impress OFD export acceptance passed"
else
    echo "Impress OFD export acceptance FAILED"
fi
exit $STATUS
