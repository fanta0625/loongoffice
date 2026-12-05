#!/bin/sh
# Starts an isolated LoongOffice instance for the deferred OFD edit acceptance
# runs. Usage: run-gui.sh <script arguments...>
set -u

TREE=${TREE:-/home/wangxin/projects/loongoffice-pdf-fast-linux}
PROGRAM="$TREE/instdir/program"
OUT=${OUT:-/tmp/ofd-async-out}
LOG=${LOG:-/tmp/ofd-async-sal.log}
PROFILE_URL=${PROFILE_URL:-file:///tmp/loong-ofd-async-profile}
PORT=${PORT:-2011}
DISPLAY_NUMBER=${DISPLAY_NUMBER:-:0}

mkdir -p "$OUT"
rm -f "$LOG" "$OUT/office.out"

export DISPLAY="$DISPLAY_NUMBER"
export SAL_USE_VCLPLUGIN=${SAL_USE_VCLPLUGIN:-gen}
export SAL_LOG=${SAL_LOG:-+INFO.sd.ofd}
export LD_LIBRARY_PATH=/tmp/ofd-engine-deps/sysroot/usr/lib/x86_64-linux-gnu
export LOONGOFFICE_NATIVE_OFD=1

listening() {
    ss -lnt 2>/dev/null | grep -q ":$PORT "
}

# A fresh user installation may exit once with EXITHELPER_NORMAL_RESTART while
# it prepares its profile, so start the office until the UNO socket accepts.
ATTEMPT=0
while [ "$ATTEMPT" -lt 5 ]; do
    ATTEMPT=$((ATTEMPT + 1))
    "$PROGRAM/soffice.bin" \
        -env:UserInstallation="$PROFILE_URL" \
        --norestore --nologo --nofirststartwizard \
        --accept="socket,host=127.0.0.1,port=$PORT;urp;StarOffice.ServiceManager" \
        >>"$OUT/office.out" 2>&1 &
    OFFICE=$!
    WAITED=0
    while [ "$WAITED" -lt 20 ]; do
        if listening; then
            break 2
        fi
        kill -0 "$OFFICE" 2>/dev/null || break
        sleep 1
        WAITED=$((WAITED + 1))
    done
    kill "$OFFICE" 2>/dev/null || true
    wait "$OFFICE" 2>/dev/null || true
    echo "office start attempt $ATTEMPT did not listen, retrying" >>"$OUT/office.out"
    sleep 1
done

if ! listening; then
    echo "office did not start" >&2
    exit 1
fi

cleanup() {
    kill "$OFFICE" 2>/dev/null || true
    wait "$OFFICE" 2>/dev/null || true
    pkill -9 -f "UserInstallation=$PROFILE_URL" 2>/dev/null || true
}
trap cleanup EXIT INT TERM

STATUS=0
python3 "$(dirname "$0")/ofd_async_gui.py" --port "$PORT" --log "$OUT/office.out" \
    --outdir "$OUT" --report "$OUT/report.json" "$@" || STATUS=$?
sleep 1
exit $STATUS
