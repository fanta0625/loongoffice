#!/bin/bash
# Starts the office of this build on its own Xvfb display with an independent
# user profile: an interactive desktop session without the WSLg window manager.
#   validation/start-xvfb-office.sh <document> <work-dir> [display]
set -u
DOC=${1:?usage: start-xvfb-office.sh <document> <work-dir> [display]}
WORK=${2:?missing work directory}
DISPLAY_NUMBER=${3:-:99}
TREE=${TREE:-$HOME/projects/loongoffice-pdf-fast-linux}
PROGRAM="$TREE/instdir/program"
PROFILE="file:///tmp/loong-ofd-xvfb-profile"

mkdir -p "$WORK"
pkill -9 -f "Xvfb $DISPLAY_NUMBER" 2>/dev/null || true
pkill -9 -f "UserInstallation=$PROFILE" 2>/dev/null || true
sleep 1
rm -rf /tmp/loong-ofd-xvfb-profile

nohup setsid Xvfb "$DISPLAY_NUMBER" -screen 0 1920x1200x24 -nolisten tcp \
    >>"$WORK/xvfb.log" 2>&1 &
sleep 2

export DISPLAY=$DISPLAY_NUMBER
unset WAYLAND_DISPLAY
export SAL_USE_VCLPLUGIN=gen
export LO_OFD_DEBUG=1

"$PROGRAM/soffice" -env:UserInstallation="$PROFILE" --headless --norestore \
    --terminate_after_init >>"$WORK/office.log" 2>&1 || true

nohup setsid "$PROGRAM/soffice" -env:UserInstallation="$PROFILE" \
    --norestore --nologo --nofirststartwizard "$DOC" >>"$WORK/office.log" 2>&1 &

for _ in $(seq 1 60); do
    if xdotool search --onlyvisible --name "LoongOffice" >/dev/null 2>&1; then
        echo "office window on $DISPLAY_NUMBER"
        exit 0
    fi
    sleep 1
done
echo "no office window on $DISPLAY_NUMBER"
exit 1
