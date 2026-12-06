#!/bin/bash
# Starts a GUI office on the given document and probes its dispatch state.
#   validation/run-dispatch-probe.sh <document> <work-dir> [port]
set -u
DOC=${1:?usage: run-dispatch-probe.sh <document> <work-dir> [port]}
WORK=${2:?missing work dir}
PORT=${3:-2060}
TREE=${TREE:-$HOME/projects/loongoffice-pdf-fast-linux}
PROGRAM="$TREE/instdir/program"
PROFILE="file:///tmp/loong-probe-profile-$PORT"

mkdir -p "$WORK"
export DISPLAY=${DISPLAY:-:0}
export WAYLAND_DISPLAY=${WAYLAND_DISPLAY:-wayland-0}
export SAL_USE_VCLPLUGIN=${SAL_USE_VCLPLUGIN:-gen}
pkill -9 -f "UserInstallation=$PROFILE" 2>/dev/null || true
rm -rf "/tmp/loong-probe-profile-$PORT"
rm -f "$(dirname "$DOC")/.~lock.$(basename "$DOC")#"

"$PROGRAM/soffice" -env:UserInstallation="$PROFILE" --headless --norestore \
    --terminate_after_init >>"$WORK/office.log" 2>&1 || true

"$PROGRAM/soffice" -env:UserInstallation="$PROFILE" --norestore --nologo \
    --nofirststartwizard \
    --accept="socket,host=127.0.0.1,port=$PORT;urp;StarOffice.ServiceManager" \
    "$DOC" >>"$WORK/office.log" 2>&1 &
OFFICE=$!
trap 'kill $OFFICE 2>/dev/null; pkill -9 -f "UserInstallation=$PROFILE"' EXIT

for _ in $(seq 1 90); do
    if ss -lnt 2>/dev/null | grep -q ":$PORT "; then break; fi
    sleep 1
done
sleep 10
echo "--- environment"
echo "DISPLAY=$DISPLAY WAYLAND_DISPLAY=$WAYLAND_DISPLAY SAL_USE_VCLPLUGIN=$SAL_USE_VCLPLUGIN"
echo "--- windows on the display"
(wmctrl -l 2>&1 || true)
echo "--- xdotool window list"
(xdotool search --name "" getwindowname %@ 2>/dev/null | head -20 || true)
echo "--- dispatch state"
python3 "$(dirname "$0")/probe-writer-dispatch.py" "$PORT" || true
