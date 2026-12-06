#!/bin/bash
# Runs the independent ofdrw based OFD checker.  The ofdrw modules come from the
# built source tree, every other dependency from the local Maven repository; for
# each dependency only the highest available version is used.
#
#   run.sh inspect <file.ofd>
#   run.sh text    <file.ofd> <page-index>
#   run.sh render  <file.ofd> <page-index> <dpi> <out.png>
set -eu
here=$(cd "$(dirname "$0")" && pwd)
ofdrw=${OFDRW_SRC:-/mnt/e/projects/ofdrw}
m2=${M2_REPO:-$HOME/.m2/repository}
out="$here/target/classes"
cpfile="$here/target/classpath.txt"

collect_classpath() {
    python3 - "$ofdrw" "$m2" <<'PY'
import os, re, sys
ofdrw, m2 = sys.argv[1], sys.argv[2]
entries = []
for module in sorted(os.listdir(ofdrw)):
    target = os.path.join(ofdrw, module, "target")
    if not os.path.isdir(target):
        continue
    for name in sorted(os.listdir(target)):
        if name.endswith(".jar") and "sources" not in name and "javadoc" not in name:
            entries.append(os.path.join(target, name))

def version_key(path):
    name = os.path.basename(path)
    return [int(p) if p.isdigit() else p for p in re.split(r"[.\-_]", name)]

# group m2 jars by artifact directory, keep the highest version
groups = {}
for root, dirs, files in os.walk(m2):
    for name in files:
        if not name.endswith(".jar") or "sources" in name or "javadoc" in name:
            continue
        if os.sep + "org" + os.sep + "ofdrw" + os.sep in root:
            continue
        artifact = os.path.dirname(root)
        groups.setdefault(artifact, []).append(os.path.join(root, name))
for artifact, jars in groups.items():
    try:
        jars.sort(key=version_key)
    except TypeError:
        jars.sort()
    entries.append(jars[-1])
print(":".join(entries))
PY
}

if [ ! -f "$cpfile" ]; then
    mkdir -p "$here/target"
    collect_classpath > "$cpfile"
fi
cp="$(cat "$cpfile")"

if [ ! -f "$out/org/loongoffice/validation/OfdCheck.class" ] || \
   [ "$here/src/main/java/org/loongoffice/validation/OfdCheck.java" -nt "$out/org/loongoffice/validation/OfdCheck.class" ]; then
    mkdir -p "$out"
    javac -proc:none -encoding UTF-8 -cp "$cp" -d "$out" \
        "$here/src/main/java/org/loongoffice/validation/OfdCheck.java"
fi

exec java -Djava.awt.headless=true -cp "$out:$cp" org.loongoffice.validation.OfdCheck "$@"
