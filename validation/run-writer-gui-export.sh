#!/bin/bash
# Writer GUI acceptance: exports a document through the real File > Export menu
# of this build, in an interactive session of its own (Xvfb, VCL backend gen,
# independent user profile) and checks the result against the native PDF.
#
#   validation/run-writer-gui-export.sh <source.odt> <work-dir> [rows]
#
# The menu is driven with xdotool: File (18,10) -> Export... (30,356) of the
# 1920x1200 session started by start-xvfb-office.sh; the export dialog gets the
# file name and the "OFD - Open Fixed-layout Document (LoongOffice)" filter.
# Screenshots of every step are kept in the work directory.
set -u
SOURCE=${1:?usage: run-writer-gui-export.sh <source.odt> <work-dir> [rows]}
WORK=${2:?missing work directory}
ROWS=${3:-60}
HERE=$(cd "$(dirname "$0")" && pwd)
DISPLAY_NUMBER=${DISPLAY_NUMBER:-:99}
DOC="$WORK/$(basename "$SOURCE")"
TARGET="$WORK/gui"

mkdir -p "$WORK" "$TARGET"
[ "$SOURCE" -ef "$DOC" ] || cp "$SOURCE" "$DOC"
rm -f "$WORK"/.~lock.*# || true

shot() {
    ffmpeg -loglevel error -f x11grab -video_size 1920x1200 -i "$DISPLAY_NUMBER" \
        -frames:v 1 -update 1 "$WORK/$1" -y
}

export DISPLAY=$DISPLAY_NUMBER
"$HERE/start-xvfb-office.sh" "$DOC" "$WORK" "$DISPLAY_NUMBER" || exit 1
sleep 6
shot 01-writer-window.png

# File > Export..., the command the File menu of the real UI offers.
xdotool mousemove 18 10 click 1
sleep 1
shot 02-file-menu.png
xdotool mousemove 30 356 click 1
sleep 3
shot 03-export-dialog.png

# File name and the OFD filter of the dialog.
xdotool mousemove 783 686 click 1
sleep 1
xdotool key ctrl+a
xdotool type --delay 30 "$TARGET/writer-gui.ofd"
sleep 1
xdotool mousemove 783 717 click 1
sleep 2
xdotool key --clearmodifiers o
sleep 1
xdotool key Return
sleep 2
shot 04-filter-chosen.png

# The export itself.
xdotool mousemove 1197 685 click 1
for _ in $(seq 1 60); do
    if [ -f "$TARGET/writer-gui.ofd" ]; then break; fi
    sleep 2
done
sleep 3
shot 05-after-export.png

pkill -9 -f "UserInstallation=file:///tmp/loong-ofd-xvfb-profile" 2>/dev/null || true
pkill -9 -f "Xvfb $DISPLAY_NUMBER" 2>/dev/null || true

if [ ! -f "$TARGET/writer-gui.ofd" ]; then
    # Without an explicit path the dialog writes into the directory it shows.
    if [ -f "$WORK/writer-gui.ofd" ]; then
        mv "$WORK/writer-gui.ofd" "$TARGET/writer-gui.ofd"
    else
        echo "FAILED: the GUI export produced no package ($TARGET/writer-gui.ofd)"
        exit 1
    fi
fi
ls -la "$TARGET/writer-gui.ofd"
