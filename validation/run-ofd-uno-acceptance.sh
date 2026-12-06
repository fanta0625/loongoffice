#!/bin/bash
# UNO acceptance run for the native OFD export of Draw and Writer.
#
#   validation/run-ofd-uno-acceptance.sh <work-dir> <10页.ofd> <writer.odt> [--headless]
#
# Two office instances are used, one for the Writer entry points
# (storeToURL and the File > Export slot) and one for the Draw on-demand edit
# session.  The File > Export slot needs a frame with a user interface, so the
# run uses a display (WSLg provides one); with --headless the same instance is
# started without one and the menu slot is reported as blocked.
set -eu
WORK=${1:?usage: run-ofd-uno-acceptance.sh <work-dir> <10.ofd> <writer.odt> [--headless]}
DRAW=${2:?missing Draw document}
WRITER=${3:?missing Writer document}
MODE=${4:-}
TREE=${TREE:-$HOME/projects/loongoffice-pdf-fast-linux}
PROGRAM="$TREE/instdir/program"
HERE=$(cd "$(dirname "$0")" && pwd)

mkdir -p "$WORK"

# Every run uses its own copies: a stale lock file of an earlier session makes
# the office open them read-only, which disables the export slot.
STAMP=$(date +%s)
DRAW_COPY="$WORK/draw-$STAMP.ofd"
WRITER_COPY="$WORK/writer-$STAMP.odt"
cp "$DRAW" "$DRAW_COPY"
cp "$WRITER" "$WRITER_COPY"
rm -f "$WORK"/.~lock.*# || true

export DISPLAY=${DISPLAY:-:0}
export WAYLAND_DISPLAY=${WAYLAND_DISPLAY:-wayland-0}
export SAL_USE_VCLPLUGIN=${SAL_USE_VCLPLUGIN:-gen}
export LOONGOFFICE_NATIVE_OFD=1

HEADLESS=
if [ "$MODE" = "--headless" ] || [ -z "${DISPLAY:-}" ]; then
    HEADLESS=1
    echo "office runs headless: the File > Export slot is not available"
else
    echo "office runs with a display: $DISPLAY (plugin $SAL_USE_VCLPLUGIN)"
fi

STATUS=0
run_phase() {
    local phase=$1
    local document=${2:-$WRITER_COPY}
    local port=$((2500 + RANDOM % 400))
    local profile="file:///tmp/loong-ofd-uno-$phase"
    local log="$WORK/office-$phase.log"
    rm -rf "/tmp/loong-ofd-uno-$phase"
    # The profile is created once: the very first start restarts the office,
    # which would invalidate the UNO bridge it offered before.
    "$PROGRAM/soffice" -env:UserInstallation="$profile" --headless --norestore \
        --terminate_after_init >>"$log" 2>&1 || true

    local args=(--norestore --nologo --nofirststartwizard
                "--accept=socket,host=127.0.0.1,port=$port;urp;StarOffice.ServiceManager")
    if [ -n "$HEADLESS" ]; then
        args=(--headless "${args[@]}")
    fi
    "$PROGRAM/soffice" -env:UserInstallation="$profile" "${args[@]}" \
        "$document" >>"$log" 2>&1 &
    local office=$!
    trap 'kill '"$office"' 2>/dev/null || true' EXIT

    local ready=0
    for _ in $(seq 1 90); do
        if python3 - "$port" <<'PY' 2>/dev/null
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
        echo "$phase: office did not offer a UNO socket"
        kill "$office" 2>/dev/null || true
        return 1
    fi
    # The office finishes its startup after the socket is offered; the frame
    # needs a moment before its slots are available.
    sleep "${SETTLE_SECONDS:-15}"

    local mode=$phase
    case "$phase" in
        draw-edit) mode=draw ;;
    esac
    python3 "$HERE/ofd-uno-acceptance.py" "$port" "$WORK" "$mode" "$document" \
        "$WRITER_COPY" || return 1
    kill "$office" 2>/dev/null || true
    wait "$office" 2>/dev/null || true
    return 0
}

run_phase writer "$WRITER_COPY" || STATUS=1
# A reading session keeps the reader previews; the export materialises them.
run_phase draw "$DRAW_COPY" || STATUS=1
# The same document as a fully materialised Draw document, edited by the run.
if [ ! -f "$WORK/draw-full.odg" ]; then
    LOONGOFFICE_NATIVE_OFD=1 "$PROGRAM/soffice" --headless --norestore \
        --convert-to odg --outdir "$WORK" "$DRAW_COPY" >/dev/null 2>&1 || true
fi
DRAW_ODG=$(ls "$WORK"/*.odg 2>/dev/null | head -1 || true)
if [ -n "$DRAW_ODG" ]; then
    cp "$DRAW_ODG" "$WORK/draw-edit-src-$STAMP.odg"
    rm -f "$WORK"/.~lock.*# || true
    run_phase draw-edit "$WORK/draw-edit-src-$STAMP.odg" || STATUS=1
else
    echo "BLOCKED: the Draw document could not be converted to ODG"
    STATUS=1
fi
exit $STATUS
