#!/bin/bash
# Impress GUI acceptance: exports a presentation through the real File > Export
# menu of this build, in an interactive session of its own (Xvfb, VCL backend
# gen, independent user profile).
#
#   validation/run-impress-gui-export.sh <source.odp> <work-dir> [display]
#
# The menu is driven with xdotool against the 1920x1200 session: File (18,10),
# Export... (50,326), the file name field (783,686), the file type combo
# (783,717) - typing "ofd" selects the OFD entry - and the Export button
# (1197,686).  Screenshots of every step are kept in the work directory.
set -u
SOURCE=${1:?usage: run-impress-gui-export.sh <source.odp> <work-dir> [display]}
WORK=${2:?missing work directory}
DISPLAY_NUMBER=${3:-:97}
HERE=$(cd "$(dirname "$0")" && pwd)
TREE=${TREE:-$HOME/projects/loongoffice-pdf-fast-linux}
PROGRAM="$TREE/instdir/program"
TARGET="$WORK/gui"
DOC="$WORK/$(basename "$SOURCE")"

mkdir -p "$WORK" "$TARGET"
[ "$SOURCE" -ef "$DOC" ] || cp "$SOURCE" "$DOC"
rm -f "$WORK"/.~lock.*# || true

shot() {
    ffmpeg -loglevel error -f x11grab -video_size 1920x1200 -i "$DISPLAY_NUMBER" \
        -frames:v 1 -update 1 "$WORK/$1" -y
}

export DISPLAY=$DISPLAY_NUMBER
unset WAYLAND_DISPLAY
export SAL_USE_VCLPLUGIN=gen
export LO_OFD_DEBUG=1

pkill -9 -x "Xvfb" 2>/dev/null || true
sleep 1
setsid nohup Xvfb "$DISPLAY_NUMBER" -screen 0 1920x1200x24 -nolisten tcp \
    >>"$WORK/xvfb.log" 2>&1 &
sleep 3

# The profile has to exist before the office runs with a user interface.
for _ in 1 2; do
    "$PROGRAM/soffice" -env:UserInstallation=file:///tmp/loong-impress-gui-profile \
        --headless --norestore --terminate_after_init >>"$WORK/office.log" 2>&1 || true
done
setsid nohup "$PROGRAM/soffice" \
    -env:UserInstallation=file:///tmp/loong-impress-gui-profile \
    --norestore --nologo --nofirststartwizard "$DOC" \
    >>"$WORK/office.log" 2>&1 &

for _ in $(seq 1 60); do
    if xdotool search --onlyvisible --name "LoongOffice" >/dev/null 2>&1; then
        break
    fi
    sleep 1
done
sleep 8
shot 01-impress-window.png

# File > Export..., the command the File menu of the real UI offers.
xdotool mousemove 18 10 click 1
sleep 1
shot 02-file-menu.png
xdotool mousemove 50 326 click 1
sleep 3
shot 03-export-dialog.png

# File name, then the OFD entry of the file type combo (type ahead).
xdotool mousemove 783 686 click 1
sleep 0.5
xdotool key ctrl+a
xdotool type --delay 20 "$TARGET/impress-gui.ofd"
sleep 0.5
xdotool mousemove 783 717 click 1
sleep 1
xdotool key o
sleep 0.3
xdotool key f
sleep 0.3
xdotool key d
sleep 1
shot 04-format-ofd.png
xdotool key Return
sleep 1

xdotool mousemove 1197 686 click 1
for _ in $(seq 1 60); do
    if [ -f "$TARGET/impress-gui.ofd" ]; then break; fi
    sleep 2
done
sleep 3
shot 05-after-export.png

if [ ! -f "$TARGET/impress-gui.ofd" ]; then
    echo "FAILED: the GUI export produced no package ($TARGET/impress-gui.ofd)"
    exit 1
fi
ls -la "$TARGET/impress-gui.ofd"
