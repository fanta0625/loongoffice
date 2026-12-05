#!/bin/sh
# Local regression and timing entry points for the deferred OFD edit mode.
#
#   validation/measure.sh sync-vs-async <sample.ofd>   # output equivalence
#   validation/measure.sh baseline <sample.ofd>        # draw_ofd_edit timing
#   validation/measure.sh async <sample.ofd>           # reader + save barrier
#
# TREE defaults to the build tree; the OFD libraries (libofd.so.0,
# libloongofdedit.so.0) must be installed in $TREE/instdir/program.
set -eu

MODE=${1:?usage: measure.sh <sync-vs-async|baseline|async> <sample.ofd>}
SAMPLE=${2:?missing sample}
TREE=${TREE:-/home/wangxin/projects/loongoffice-pdf-fast-linux}
PROGRAM="$TREE/instdir/program"
PROFILE=${PROFILE:-file:///tmp/loong-ofd-measure-profile}
OUT=${OUT:-/tmp/ofd-measure}
RUNS=${RUNS:-5}

export SAL_USE_VCLPLUGIN=${SAL_USE_VCLPLUGIN:-svp}
export LOONGOFFICE_NATIVE_OFD=1

run() {
    filter=$1
    target=$2
    runs=$3
    rm -rf "$target"
    mkdir -p "$target"
    "$PROGRAM/soffice.bin" -env:UserInstallation="$PROFILE" --headless --norestore \
        --infilter="$filter" --convert-to odg:draw8 --outdir "$target" "$SAMPLE" >/dev/null 2>&1 || true
    index=0
    while [ "$index" -lt "$runs" ]; do
        index=$((index + 1))
        /usr/bin/time -f "  run $index real=%e maxrss=%MkB" \
            "$PROGRAM/soffice.bin" -env:UserInstallation="$PROFILE" --headless --norestore \
            --infilter="$filter" --convert-to odg:draw8 --outdir "$target" "$SAMPLE" 2>&1 \
            | grep "run $index"
    done
}

case "$MODE" in
    baseline) run draw_ofd_edit "$OUT/sync" "$RUNS" ;;
    async) run draw_ofd_import "$OUT/async" "$RUNS" ;;
    sync-vs-async)
        run draw_ofd_edit "$OUT/sync" 1
        run draw_ofd_import "$OUT/async" 1
        for file in "$OUT"/sync/*.odg; do
            name=$(basename "$file")
            if cmp -s "$file" "$OUT/async/$name"; then
                echo "$name byte identical"
            else
                echo "$name differs, comparing structure"
                python3 "$(dirname "$0")/odg-compare.py" "$file" "$OUT/async/$name"
            fi
        done
        ;;
    *) echo "unknown mode $MODE" >&2; exit 2 ;;
esac
