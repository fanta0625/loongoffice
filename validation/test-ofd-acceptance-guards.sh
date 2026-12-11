#!/bin/bash
# Self test of the file requirements of the Calc OFD acceptance entry points.
#
#   validation/test-ofd-acceptance-guards.sh [work-dir]
#
# Runs on any machine, it needs no office build and no network:
#
#   * validation/run-calc-charts-ofd.sh and validation/run-calc-ofd-acceptance.sh
#     start the program that PROGRAM names (and not the default build) and fail
#     with a clear message - before starting anything - when that directory has
#     no soffice/soffice.bin,
#   * validation/ofd-acceptance.sh requires both files of a comparison, so a
#     missing (or empty) reference PDF fails the run instead of skipping it,
#   * validation/check-calc-ofd.py and validation/check-calc-charts-ofd.py fail
#     with an explicit message when the reference PDF of the comparison does not
#     exist.
#
# Exit code 0 only when every check passed.
set -u -o pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
WORK=${1:-$(mktemp -d)}
mkdir -p "$WORK"
TMP="$WORK/guards"
rm -rf "$TMP"
mkdir -p "$TMP/program"
FAILURES=0

fail() {
    echo "FAILED: $*"
    FAILURES=$((FAILURES + 1))
}

pass() { echo "ok: $*"; }

# --- the program under test ------------------------------------------------
stub() { # name exit-code
    printf '#!/bin/sh\necho "$0 $*" >> "%s/calls.log"\nexit %s\n' "$TMP" "$2" \
        > "$TMP/program/$1"
    chmod +x "$TMP/program/$1"
}
stub soffice 0
stub soffice.bin 0

# --- the files of a comparison --------------------------------------------
# The two entry points require them through validation/ofd-acceptance.sh, which
# is what accept_require() below checks on its own.
(
    set -eu
    REPORT="$TMP/report.txt"
    : > "$REPORT"
    # shellcheck source=validation/ofd-acceptance.sh
    . "$HERE/ofd-acceptance.sh"
    printf 'ofd' > "$TMP/sample.ofd"
    printf 'pdf' > "$TMP/sample.pdf"
    accept_require "the pair" "$TMP/sample.ofd" "$TMP/sample.pdf"

    if ( accept_require "the reference" "$TMP/sample.ofd" "$TMP/missing.pdf" ) \
        2>/dev/null; then
        echo "fail the missing reference PDF was accepted"
    else
        echo "pass a missing reference PDF fails the comparison"
    fi
    if ( accept_require "the export" "$TMP/missing.ofd" "$TMP/sample.pdf" ) \
        2>/dev/null; then
        echo "fail the missing OFD was accepted"
    else
        echo "pass a missing OFD fails the comparison"
    fi
    # An export that returned 0 but wrote nothing leaves an empty file behind.
    : > "$TMP/empty.pdf"
    if ( accept_require "the reference" "$TMP/sample.ofd" "$TMP/empty.pdf" ) \
        2>/dev/null; then
        echo "fail the empty reference PDF was accepted"
    else
        echo "pass an empty reference PDF fails the comparison"
    fi
) > "$TMP/lib.log" 2>&1
if grep -q '^fail ' "$TMP/lib.log"; then
    while read -r _ message; do fail "ofd-acceptance.sh: $message"; done \
        < <(grep '^fail ' "$TMP/lib.log")
else
    pass "the comparison helper requires both files of a pair"
fi

# --- the entry points use the program they are given -----------------------
run_entry() { # script program
    local script=$1
    local program=$2
    PROGRAM="$program" TREE="$TMP/tree" READY_ATTEMPTS=1 SETTLE_SECONDS=0 \
        PORT=$((20000 + RANDOM % 1000)) "$HERE/$script" "$TMP/work-$script" \
        >"$TMP/$script.log" 2>&1
}

mkdir -p "$TMP/tree"
: > "$TMP/calls.log"
if run_entry run-calc-charts-ofd.sh "$TMP/program"; then
    fail "run-calc-charts-ofd.sh accepted a program that offers no office"
else
    pass "run-calc-charts-ofd.sh fails when the program offers no office"
fi
if grep -q "$TMP/program/soffice" "$TMP/calls.log" \
    && grep -q "$TMP/program/soffice.bin" "$TMP/calls.log"; then
    pass "run-calc-charts-ofd.sh started the explicitly given PROGRAM"
else
    fail "run-calc-charts-ofd.sh did not start the given PROGRAM: $(cat "$TMP/calls.log")"
fi
if grep -q 'UNO socket' "$TMP/run-calc-charts-ofd.sh.log"; then
    pass "run-calc-charts-ofd.sh reports the missing socket"
else
    fail "run-calc-charts-ofd.sh did not report the missing socket: $(tail -3 "$TMP/run-calc-charts-ofd.sh.log")"
fi
if grep -q "program: $TMP/program" "$TMP/run-calc-charts-ofd.sh.log"; then
    pass "run-calc-charts-ofd.sh names the program it started in its report"
else
    fail "run-calc-charts-ofd.sh did not report its program: $(head -3 "$TMP/run-calc-charts-ofd.sh.log")"
fi

: > "$TMP/calls.log"
if run_entry run-calc-ofd-acceptance.sh "$TMP/program"; then
    fail "run-calc-ofd-acceptance.sh accepted a program that offers no office"
else
    pass "run-calc-ofd-acceptance.sh fails when the program offers no office"
fi
if grep -q "$TMP/program/soffice.bin" "$TMP/calls.log"; then
    pass "run-calc-ofd-acceptance.sh started the explicitly given PROGRAM"
else
    fail "run-calc-ofd-acceptance.sh did not start the given PROGRAM: $(cat "$TMP/calls.log")"
fi

# A PROGRAM without soffice fails before anything is started, instead of falling
# back to the default build of TREE.
: > "$TMP/calls.log"
if run_entry run-calc-charts-ofd.sh "$TMP/no-such-build"; then
    fail "run-calc-charts-ofd.sh accepted a PROGRAM without soffice"
else
    pass "run-calc-charts-ofd.sh rejects a PROGRAM without soffice"
fi
if grep -q 'set PROGRAM' "$TMP/run-calc-charts-ofd.sh.log" && [ ! -s "$TMP/calls.log" ]; then
    pass "the rejection names PROGRAM and starts nothing"
else
    fail "the rejection of a missing PROGRAM is not clear: $(cat "$TMP/run-calc-charts-ofd.sh.log")"
fi
if run_entry run-calc-ofd-acceptance.sh "$TMP/no-such-build"; then
    fail "run-calc-ofd-acceptance.sh accepted a PROGRAM without soffice"
else
    pass "run-calc-ofd-acceptance.sh rejects a PROGRAM without soffice"
fi

# --- the renderer variable ------------------------------------------------
mkdir -p "$TMP/engine/bin"
printf '#!/bin/sh\nexit 0\n' > "$TMP/engine/bin/ofd-render"
chmod +x "$TMP/engine/bin/ofd-render"
: > "$TMP/calls.log"
OFD_ENGINE="$TMP/engine" PROGRAM="$TMP/program" TREE="$TMP/tree" READY_ATTEMPTS=1 \
    SETTLE_SECONDS=0 PORT=$((20000 + RANDOM % 1000)) \
    "$HERE/run-calc-charts-ofd.sh" "$TMP/work-engine" > "$TMP/engine.log" 2>&1
if grep -q "renderer: $TMP/engine/bin/ofd-render" "$TMP/engine.log"; then
    pass "run-calc-charts-ofd.sh takes ofd-render from OFD_ENGINE"
else
    fail "run-calc-charts-ofd.sh did not use the renderer of OFD_ENGINE: $(grep renderer: "$TMP/engine.log" || echo none)"
fi
if grep -q "renderer: $TMP/engine/bin/ofd-render" "$TMP/work-engine/report.txt"; then
    pass "the report of the run names its renderer"
else
    fail "the report does not name the renderer: $(cat "$TMP/work-engine/report.txt")"
fi

mkdir -p "$TMP/engine-empty"
: > "$TMP/calls.log"
OFD_ENGINE="$TMP/engine-empty" PROGRAM="$TMP/program" TREE="$TMP/tree" \
    READY_ATTEMPTS=1 SETTLE_SECONDS=0 PORT=$((20000 + RANDOM % 1000)) \
    "$HERE/run-calc-charts-ofd.sh" "$TMP/work-engine-empty" \
    > "$TMP/engine-empty.log" 2>&1
if grep -q 'contains no ofd-render' "$TMP/engine-empty.log" && [ ! -s "$TMP/calls.log" ]; then
    pass "run-calc-charts-ofd.sh rejects an OFD_ENGINE without ofd-render before starting the office"
else
    fail "an OFD_ENGINE without ofd-render is not rejected clearly: $(cat "$TMP/engine-empty.log")"
fi

# --- the checkers require both files --------------------------------------
if python3 "$HERE/check-calc-ofd.py" "$TMP/sample.ofd" "$TMP/missing.pdf" \
    "$TMP/check" >"$TMP/check-calc-ofd.log" 2>&1; then
    fail "check-calc-ofd.py accepted a missing reference PDF"
else
    pass "check-calc-ofd.py fails for a missing reference PDF"
fi
if grep -q 'reference PDF does not exist' "$TMP/check-calc-ofd.log"; then
    pass "check-calc-ofd.py names the missing reference PDF"
else
    fail "check-calc-ofd.py did not name the missing PDF: $(tail -3 "$TMP/check-calc-ofd.log")"
fi
if python3 "$HERE/check-calc-ofd.py" "$TMP/missing.ofd" "$TMP/sample.pdf" \
    "$TMP/check" >"$TMP/check-calc-ofd-ofd.log" 2>&1; then
    fail "check-calc-ofd.py accepted a missing export"
else
    pass "check-calc-ofd.py fails for a missing export"
fi

if python3 "$HERE/check-calc-charts-ofd.py" "$TMP/sample.ofd" "$TMP/missing.pdf" \
    "$TMP/check-charts" >"$TMP/check-calc-charts.log" 2>&1; then
    fail "check-calc-charts-ofd.py accepted a missing reference PDF"
else
    pass "check-calc-charts-ofd.py fails for a missing reference PDF"
fi
if grep -q 'reference PDF does not exist' "$TMP/check-calc-charts.log"; then
    pass "check-calc-charts-ofd.py names the missing reference PDF"
else
    fail "check-calc-charts-ofd.py did not name the missing PDF: $(tail -3 "$TMP/check-calc-charts.log")"
fi

echo
if [ "$FAILURES" -eq 0 ]; then
    echo "acceptance guard self test passed"
else
    echo "acceptance guard self test FAILED: $FAILURES problem(s)"
fi
exit $((FAILURES > 0))
