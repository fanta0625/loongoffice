#!/bin/sh
# Starts a real GUI LoongOffice instance on the WSLg display and runs the OFD
# export acceptance script against it.
#
#   run-gui-export.sh <input.odg> <gui-output.ofd> <edited.odg> <report.json>
set -u

TREE=${TREE:-/home/wangxin/projects/loongoffice-pdf-fast-linux}
PROGRAM="$TREE/instdir/program"
OUT=${OUT:-/tmp/ofd-export-gui}
PROFILE_URL=${PROFILE_URL:-file:///tmp/loong-ofd-export-profile}
PORT=${PORT:-2023}

mkdir -p "$OUT"
rm -f "$OUT/office.out"

# The office is sensitive to a forced LC_ALL here: it then fails to open the
# document given on the command line.
export DISPLAY=${DISPLAY:-:0}
export WAYLAND_DISPLAY=${WAYLAND_DISPLAY:-wayland-0}
export SAL_USE_VCLPLUGIN=${SAL_USE_VCLPLUGIN:-gen}
export LO_OFD_DEBUG=${LO_OFD_DEBUG:-1}

# A killed GUI session can leave a lock file behind, which makes the office wait
# in a "document is locked" dialog instead of opening it.
rm -f "$(dirname "$1")/.~lock.$(basename "$1")#"

listening() {
    ss -lnt 2>/dev/null | grep -q ":$PORT "
}

# Leftover sessions of an earlier attempt hold the document and make the office
# wait in a "Document in Use" dialog, so every run uses its own copy.
pkill -9 -f "UserInstallation=$PROFILE_URL" 2>/dev/null || true
mkdir -p "$OUT"
INPUT="$OUT/input-$(date +%s).odg"
cp "$1" "$INPUT"
set -- "$INPUT" "$2" "$3" "$4"

# Create the user profile once: the very first start restarts the office to
# finish the profile, which would invalidate the UNO bridge offered before.
"$PROGRAM/soffice" -env:UserInstallation="$PROFILE_URL" --headless --norestore \
    --terminate_after_init >>"$OUT/office.out" 2>&1 || true

ATTEMPT=0
RUN=0
STATUS=1
while [ "$RUN" -lt "${GUI_ATTEMPTS:-4}" ]; do
    RUN=$((RUN + 1))
    rm -f "$(dirname "$1")/.~lock.$(basename "$1")#"
    "$PROGRAM/soffice" \
        -env:UserInstallation="$PROFILE_URL" \
        --norestore --nologo --nofirststartwizard \
        --accept="socket,host=127.0.0.1,port=$PORT;urp;StarOffice.ServiceManager" \
        "$1" >>"$OUT/office.out" 2>&1 &
    OFFICE=$!

    # The launcher script exits once soffice.bin runs, so only the UNO socket
    # tells whether the office is ready.
    WAITED=0
    while [ "$WAITED" -lt 90 ]; do
        if listening; then
            break
        fi
        sleep 1
        WAITED=$((WAITED + 1))
    done
    if ! listening; then
        echo "attempt $RUN: office did not listen" >>"$OUT/office.out"
        kill "$OFFICE" 2>/dev/null || true
        wait "$OFFICE" 2>/dev/null || true
        continue
    fi

    # The first start creates the user profile and restarts the office, which
    # disposes the UNO bridge it offered before; give the window time to settle.
    sleep "${SETTLE_SECONDS:-30}"

    STATUS=0
    timeout 300 python3 "$(dirname "$0")/ofd-export-gui.py" --port "$PORT" \
        --odg "$1" --gui-ofd "$2" --edited-odg "$3" --report "$4" || STATUS=$?
    if [ "$STATUS" -eq 0 ]; then
        break
    fi
    echo "attempt $RUN: gui export failed with $STATUS" >>"$OUT/office.out"
    kill "$OFFICE" 2>/dev/null || true
    wait "$OFFICE" 2>/dev/null || true
    pkill -9 -f "UserInstallation=$PROFILE_URL" 2>/dev/null || true
    sleep 2
    PORT=$((PORT + 1))
done

cleanup() {
    kill "$OFFICE" 2>/dev/null || true
    wait "$OFFICE" 2>/dev/null || true
    pkill -9 -f "UserInstallation=$PROFILE_URL" 2>/dev/null || true
}
trap cleanup EXIT INT TERM

sleep 1
exit $STATUS
