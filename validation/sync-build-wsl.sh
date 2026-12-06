#!/bin/bash
# Sync a Windows worktree into a WSL incremental build tree.
#
# The worktree's .git file contains a Windows path, so the commit is read from
# the main repository and fetched from there.  Build output stays untouched.
#
#   bash validation/sync-build-wsl.sh [make targets...]
set -eu
WIN=${WIN:-/mnt/e/projects/loongoffice-pdf-fast-26.2.6}
BLD=${BLD:-$HOME/projects/loongoffice-pdf-fast-linux}

BRANCH=${BRANCH:-feat/pdf-fast-26.2.6}
# The worktree .git file contains a Windows path, so read the branch from the
# main repository that holds the objects and refs of this worktree.
REV=$(git -C "${MAIN_REPO:-/mnt/e/projects/loongoffice}" rev-parse "$BRANCH")
cd "$BLD"
git fetch -q win "$REV"
git reset -q --hard FETCH_HEAD
git clean -qfd -e workdir -e instdir
echo "synced to $(git log --oneline -1)"
cd "$BLD"
if [ "$#" -gt 0 ]; then
    exec make -j12 "$@"
fi
