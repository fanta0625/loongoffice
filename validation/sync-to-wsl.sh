#!/bin/bash
# Copy the worktree sources of the OFD export into the WSL build tree and build.
#   validation/sync-to-wsl.sh [make targets...]
set -eu
W=${W:-/mnt/e/projects/loongoffice-pdf-fast-26.2.6}
B=${B:-$HOME/projects/loongoffice-pdf-fast-linux}
mkdir -p "$B/filter/source/ofd" "$B/filter/qa/ofd" "$B/include/filter/ofd"
cp -a "$W"/filter/source/ofd/*.cxx "$W"/filter/source/ofd/*.hxx "$W"/filter/source/ofd/README.md "$B/filter/source/ofd/"
cp -a "$W"/filter/qa/ofd/. "$B/filter/qa/ofd/"
cp -a "$W"/filter/CppunitTest_filter_ofd.mk "$B/filter/CppunitTest_filter_ofd.mk"
cp -a "$W"/include/filter/ofd/. "$B/include/filter/ofd/"
cd "$B"
make -j12 "$@"
