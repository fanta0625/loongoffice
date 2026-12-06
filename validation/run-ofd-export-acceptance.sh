#!/bin/bash
# Acceptance run for the native OFD export of Draw.
#
#   validation/run-ofd-export-acceptance.sh <source.ofd> <work-dir>
#
# Produces in the work directory:
#   source.odg        the ODG created from the OFD with the native reader
#   cli.ofd           the OFD exported with soffice --convert-to
#   report.txt        page/object/size report of both files
#   render/           page renders of the source and of the export
set -eu
SOURCE=${1:?usage: run-ofd-export-acceptance.sh <source.ofd> <work-dir>}
WORK=${2:?usage: run-ofd-export-acceptance.sh <source.ofd> <work-dir>}
TREE=${TREE:-/home/wangxin/projects/loongoffice-pdf-fast-linux}
PROGRAM="$TREE/instdir/program"
ENGINE=${OFD_ENGINE:-/mnt/e/projects/ofd-engine/build-linux}
HERE=$(cd "$(dirname "$0")" && pwd)

mkdir -p "$WORK/render"
REPORT="$WORK/report.txt"
: > "$REPORT"

{
    echo "== source"
    echo "file: $SOURCE"
    LOONGOFFICE_NATIVE_OFD=1 "$PROGRAM/soffice" --headless --norestore \
        --convert-to odg --outdir "$WORK" "$SOURCE" 2>&1 | tail -1
} >> "$REPORT"

ODG=$(ls "$WORK"/*.odg | head -1)
{
    echo
    echo "== command line export"
    "$PROGRAM/soffice" --headless --norestore --convert-to "ofd:draw_ofd_export" \
        --outdir "$WORK/cli" "$ODG" 2>&1 | tail -1
} >> "$REPORT"

EXPORTED=$(ls "$WORK"/cli/*.ofd | head -1)
{
    echo
    echo "== independent reader (ofdrw)"
    "$HERE/ofdcheck/run.sh" inspect "$EXPORTED" 2>&1 | grep -v -i warning
    echo
    echo "== package structure"
    python3 - "$EXPORTED" <<'PY'
import re
import sys
import zipfile

with zipfile.ZipFile(sys.argv[1]) as archive:
    names = archive.namelist()
    print("entries:", len(names))
    for name in sorted(n for n in names if n.endswith(".xml"))[:4]:
        print("  ", name)
    print("  pages:", len([n for n in names if n.endswith("Content.xml")]))
    print("  images:", len([n for n in names if "/Res/" in n]))
    document = archive.read("Doc_0/Document.xml").decode("utf-8")
    print("  MaxUnitID:", re.search(r"MaxUnitID>(\d+)", document).group(1))
    for name in sorted(n for n in names if n.endswith("Content.xml")):
        content = archive.read(name).decode("utf-8")
        box = re.search(r"PhysicalBox>([^<]+)", content).group(1)
        counts = {kind: content.count("<ofd:%s " % kind)
                  for kind in ("TextObject", "PathObject", "ImageObject")}
        print(f"  {name}: PhysicalBox {box} {counts}")
PY
} >> "$REPORT" 2>&1

{
    echo
    echo "== rendering comparison (ofd-engine)"
    for page in 0 1 2 3 4 5 6 7 8 9; do
        LD_LIBRARY_PATH="$ENGINE" "$ENGINE/ofd-render" "$SOURCE" \
            "$WORK/render/source-$page.png" "$page" 96 >/dev/null 2>&1 || true
        LD_LIBRARY_PATH="$ENGINE" "$ENGINE/ofd-render" "$EXPORTED" \
            "$WORK/render/export-$page.png" "$page" 96 >/dev/null 2>&1 || true
    done
    python3 - "$WORK/render" <<'PY'
import sys
import numpy as np
from PIL import Image

directory = sys.argv[1]
for page in range(10):
    try:
        a = np.asarray(Image.open(f"{directory}/source-{page}.png").convert("RGB")).astype(int)
        b = np.asarray(Image.open(f"{directory}/export-{page}.png").convert("RGB")).astype(int)
    except OSError:
        print(f"page {page + 1}: render missing")
        continue
    if a.shape != b.shape:
        print(f"page {page + 1}: size mismatch {a.shape} {b.shape}")
        continue
    d = np.abs(a - b).max(axis=2)
    print(f"page {page + 1}: {b.shape[1]}x{b.shape[0]} "
          f"diff>64 {(d > 64).mean() * 100:.3f}% diff>128 {(d > 128).mean() * 100:.3f}%")
PY
} >> "$REPORT" 2>&1

echo "report written to $REPORT"
