# shellcheck shell=bash
# Common helpers of the OFD acceptance runners (validation/run-*.sh).
#
# The runners source this file after ``set -eu -o pipefail``.  The helpers keep
# the exit status of every step visible to the caller: an export, a renderer or
# a checker that fails fails the run, even when the command only reports the
# failure on its last line or not at all (a Python traceback without a
# ``FAILED:`` line).  They also make sure that the files a checker reads were
# written by this run: the callers remove the expected outputs before the
# export (``accept_expect``) and require them afterwards
# (``accept_require``), so a command that returns zero without writing cannot
# pass on the file of an earlier run.
#
# Every message goes to the console and to $REPORT (the report file of the
# run); failing helpers print ``FAILED: ...`` and exit with status 1.

# Prints a line to the console and the report.
accept_note() {
    printf '%s\n' "$*" | tee -a "$REPORT"
}

# Reports a failed acceptance and ends the run with status 1.
accept_fail() {
    printf 'FAILED: %s\n' "$*" | tee -a "$REPORT" >&2
    exit 1
}

# Removes the outputs the next step has to create.
accept_expect() {
    rm -f "$@"
}

# Fails unless every expected output exists and is not empty.
accept_require() { # what path...
    local what=$1 path
    shift
    for path in "$@"; do
        [ -f "$path" ] || accept_fail "$what produced no output ($path)"
        [ -s "$path" ] || accept_fail "$what produced an empty output ($path)"
    done
}

# Runs a converter (soffice): the complete output stays in the report as the
# diagnostic log, the last line is echoed, a non-zero status fails the run.
accept_soffice() { # what command...
    local what=$1 log status=0
    shift
    log=$(mktemp "${TMPDIR:-/tmp}/ofd-acceptance.XXXXXX")
    set +e
    "$@" >>"$log" 2>&1
    status=$?
    set -e
    cat "$log" >>"$REPORT"
    tail -1 "$log"
    rm -f "$log"
    [ "$status" -eq 0 ] || accept_fail "$what failed with exit code $status (log: $REPORT)"
}

# Runs a helper command and keeps its output in the report.
accept_run() { # what command...
    local what=$1 status=0
    shift
    set +e
    "$@" >>"$REPORT" 2>&1
    status=$?
    set -e
    [ "$status" -eq 0 ] || accept_fail "$what failed with exit code $status (log: $REPORT)"
}

# Runs a checker: the output is shown and logged, the exit status decides.  A
# checker that dies (a traceback without a "FAILED:" line) fails as well, and a
# checker that prints a failure line without setting the exit status fails too.
accept_check() { # what command...
    local what=$1 status=0 failed=0 log
    shift
    log=$(mktemp "${TMPDIR:-/tmp}/ofd-check.XXXXXX")
    set +e
    "$@" >"$log" 2>&1
    status=$?
    set -e
    cat "$log" >>"$REPORT"
    cat "$log"
    if grep -qE '^(FAILED:|MISSING )' "$log"; then
        failed=1
    fi
    rm -f "$log"
    [ "$status" -eq 0 ] || accept_fail "$what failed with exit code $status"
    [ "$failed" -eq 0 ] || accept_fail "$what reported a failure"
}

# Same, but only into the report; the caller prints the report section.
accept_check_log() { # what command...
    local what=$1 status=0 failed=0 log
    shift
    log=$(mktemp "${TMPDIR:-/tmp}/ofd-check.XXXXXX")
    set +e
    "$@" >"$log" 2>&1
    status=$?
    set -e
    cat "$log" >>"$REPORT"
    if grep -qE '^(FAILED:|MISSING )' "$log"; then
        failed=1
    fi
    rm -f "$log"
    [ "$status" -eq 0 ] || accept_fail "$what failed with exit code $status"
    [ "$failed" -eq 0 ] || accept_fail "$what reported a failure"
}

# Fails unless the Python modules the render comparison imports are available.
accept_require_python() { # module...
    local modules=$* code
    code="import ${modules// /, }"
    python3 -c "$code" >/dev/null 2>&1 || accept_fail \
        "the render comparison needs the Python modules ${modules} (python3 -c '$code' failed)"
}

# Fails unless the programs are in $PATH.
accept_require_program() { # program...
    local program
    for program in "$@"; do
        command -v "$program" >/dev/null 2>&1 || accept_fail "$program is missing"
    done
}

# Fails unless the rendering comparison can run: the caller only reaches this
# when the rendering was requested (SKIP_RENDER is not 1).
accept_require_rendering() { # module...
    [ -n "${RENDER:-}" ] || accept_fail \
        "no ofd-render in ${ENGINE:-the engine directory}; set OFD_ENGINE or SKIP_RENDER=1 to skip the rendering comparison"
    accept_require_program pdftoppm
    accept_require_python "$@"
}

# Fails unless a render directory holds rendered pages (page-N.png).
accept_require_pages() { # what directory
    local what=$1 directory=$2 page
    page=$(find "$directory" -maxdepth 1 -name 'page-*.png' -print -quit 2>/dev/null || true)
    [ -n "$page" ] || accept_fail "$what produced no rendered page in $directory"
}
