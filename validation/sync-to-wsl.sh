#!/bin/bash
# Copy the worktree sources of the OFD export into the WSL build tree and build.
#   validation/sync-to-wsl.sh [make targets...]
set -eu
W=${W:-/mnt/e/projects/loongoffice-pdf-fast-26.2.6}
B=${B:-$HOME/projects/loongoffice-pdf-fast-linux}
mkdir -p "$B/filter/source/ofd" "$B/filter/qa/ofd" "$B/include/filter/ofd"
mkdir -p "$B/filter/source/config/fragments/filters" "$B/validation"
cp -a "$W"/filter/source/ofd/. "$B/filter/source/ofd/"
cp -a "$W"/filter/qa/ofd/. "$B/filter/qa/ofd/"
cp -a "$W"/filter/CppunitTest_filter_ofd.mk "$B/filter/CppunitTest_filter_ofd.mk"
cp -a "$W"/filter/Configuration_filter.mk "$B/filter/Configuration_filter.mk"
cp -a "$W"/filter/source/config/fragments/filters/*ofd*.xcu \
    "$B/filter/source/config/fragments/filters/"
cp -a "$W"/include/filter/ofd/. "$B/include/filter/ofd/"
# Validation scripts are only needed for the acceptance runs, not for the build.
if [ -d "$W/validation" ]; then
    cp -a "$W"/validation/. "$B/validation/" 2>/dev/null || true
fi
cd "$B"
make -j12 "$@"
