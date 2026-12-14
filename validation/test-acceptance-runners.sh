#!/bin/bash
# Regression harness for the OFD acceptance runners (R10).
#
#   validation/test-acceptance-runners.sh
#
# The real acceptance runs need an office build and ofd-engine.  This harness
# replaces them with stubs, so it exercises the logic of the runners alone:
#
#   * a mock soffice (PROGRAM) that can write the expected output, fail, return
#     zero without writing anything, or fail after writing,
#   * mock sample generators and mock checkers in a fake TREE (a checker that
#     passes, one that reports FAILED and one that dies with a traceback but
#     without a FAILED line),
#   * a mock ofd-engine (ofd-render), poppler, java and the Python module probe.
#
# For every runner the harness checks the success path, an export that returns
# non-zero, an export that returns zero without writing anything although a
# passing file set of an earlier run exists, a checker that fails and one that
# dies, SKIP_RENDER=1, a missing renderer while the rendering is requested and
# missing Python modules.  The Impress runner is additionally checked for the
# ofdrw fallback declaration, a mismatching renderer and a repeat export that
# differs.  Finally the harness verifies the shell syntax of every runner and
# the renderer resolution of the real check-impress-ofd.py.
#
#   KEEP=1   keep the sandbox for debugging (its path is printed)
set -u -o pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
KEEP=${KEEP:-0}
SANDBOX=$(mktemp -d "${TMPDIR:-/tmp}/ofd-acceptance-runners.XXXXXX")
LOG_DIR="$SANDBOX/logs"
mkdir -p "$LOG_DIR"

cleanup() {
    if [ "$KEEP" = 1 ]; then
        echo "sandbox kept: $SANDBOX"
    else
        rm -rf "$SANDBOX"
    fi
}
trap cleanup EXIT

PASS=0
FAIL=0
ok() { PASS=$((PASS + 1)); printf 'ok   %s\n' "$1"; }
not_ok() { FAIL=$((FAIL + 1)); printf 'FAIL %s\n' "$1"; }

REAL_PYTHON=$(command -v python3) || { echo "python3 is missing" >&2; exit 1; }

# ---------------------------------------------------------------------------
# shell syntax and the renderer resolution of the real checker

syntax_check() {
    local script status
    for script in ofd-acceptance.sh run-writer-table-ofd.sh run-writer-pages-ofd.sh \
                  run-impress-elements-ofd.sh run-ofd-images.sh run-ofd-decorations.sh \
                  run-ofd-pdf-text.sh run-ofd-pdf-jpeg.sh test-acceptance-runners.sh; do
        status=0
        bash -n "$HERE/$script" 2>"$LOG_DIR/syntax-$script.log" || status=$?
        if [ "$status" -eq 0 ]; then
            ok "syntax: $script"
        else
            not_ok "syntax: $script (see $LOG_DIR/syntax-$script.log)"
        fi
    done
    if command -v shellcheck >/dev/null 2>&1; then
        if shellcheck -S warning "$HERE/ofd-acceptance.sh" "$HERE/run-"*.sh \
                >"$LOG_DIR/shellcheck.log" 2>&1; then
            ok "shellcheck"
        else
            not_ok "shellcheck (see $LOG_DIR/shellcheck.log)"
        fi
    else
        printf 'skip shellcheck (not installed)\n'
    fi
}

checker_unit() {
    mkdir -p "$SANDBOX/unit/engine" "$SANDBOX/unit/prefix/bin"
    : > "$SANDBOX/unit/engine/ofd-render"
    : > "$SANDBOX/unit/prefix/bin/ofd-render"
    if "$REAL_PYTHON" - "$HERE/check-impress-ofd.py" "$SANDBOX/unit" <<'PY' \
            >"$LOG_DIR/checker-unit.log" 2>&1
import importlib.util
import os
import sys

spec = importlib.util.spec_from_file_location('check_impress_ofd', sys.argv[1])
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)

root = sys.argv[2]
direct = os.path.join(root, 'engine')
prefix = os.path.join(root, 'prefix')
assert module.engine_renderer(direct) == os.path.join(direct, 'ofd-render')
assert module.engine_renderer(prefix) == os.path.join(prefix, 'bin', 'ofd-render')
assert module.engine_renderer(os.path.join(root, 'missing')) is None
assert module.renderer_description(direct).startswith('ofd renderer: ofd-engine (')
assert module.renderer_description(None).startswith('ofd renderer: ofdrw fallback (')
print('renderer resolution ok')
PY
    then
        ok "check-impress-ofd.py: renderer resolution"
    else
        not_ok "check-impress-ofd.py: renderer resolution (see $LOG_DIR/checker-unit.log)"
    fi
    if "$REAL_PYTHON" "$HERE/check-impress-ofd.py" --help 2>&1 | grep -q -- '--renderer'; then
        ok "check-impress-ofd.py: --renderer option"
    else
        not_ok "check-impress-ofd.py: --renderer option"
    fi
}

pdf_jpeg_cases() {
    local runner="$SANDBOX/runner-pdf-jpeg" work="$SANDBOX/work/pdf-jpeg"
    mkdir -p "$runner" "$work/out" "$SANDBOX/engine-jpeg"
    cp "$HERE/ofd-acceptance.sh" "$HERE/run-ofd-pdf-jpeg.sh" "$runner/"
    cat > "$runner/check-ofd-pdf-jpeg.py" <<'EOF'
import sys
with open(sys.argv[1], 'rb') as handle:
    assert handle.read(), 'empty PDF'
with open(sys.argv[1] + '.args', 'w') as out:
    out.write(' '.join(sys.argv[2:]))
print('OK: mock PDF JPEG check passed')
EOF
    : > "$SANDBOX/engine-jpeg/libofd.so"
    printf 'sample' > "$SANDBOX/sample.ofd"
    printf 'keep this unrelated PDF\n' > "$work/out/keep.pdf"
    printf 'stale PDF of the same name\n' > "$work/out/sample.pdf"
    local log="$LOG_DIR/pdf-jpeg.log" status=0
    env -u PYTHONPATH PROGRAM="$SANDBOX/program" TREE="$SANDBOX/tree" \
        OFD_ENGINE="$SANDBOX/engine-jpeg" PAGES=all REQUIRE_DCT=1 DPI=144 \
        bash "$runner/run-ofd-pdf-jpeg.sh" "$SANDBOX/sample.ofd" "$work" \
        > "$log" 2>&1 || status=$?
    if [ "$status" -eq 0 ]; then
        ok "pdf-jpeg: exit 0"
    else
        not_ok "pdf-jpeg: exit $status instead of 0 (log: $log)"
    fi
    local output args
    output=$(find "$work" -mindepth 1 -maxdepth 1 -type d -name 'out.*' -print -quit)
    args=""
    [ -n "$output" ] && args=$(cat "$output/sample.pdf.args" 2>/dev/null || true)
    case "$args" in
        *"--ofd"*"--engine"*"--pages all"*"--dpi 144"*"--require-dct"*)
            ok "pdf-jpeg: checker options passed through" ;;
        *)
            not_ok "pdf-jpeg: checker options missing (args: $args)" ;;
    esac
    if [ "$(cat "$work/out/keep.pdf" 2>/dev/null)" = "keep this unrelated PDF" ] \
            && [ "$(cat "$work/out/sample.pdf" 2>/dev/null)" = "stale PDF of the same name" ]; then
        ok "pdf-jpeg: unrelated PDFs in $work/out are untouched"
    else
        not_ok "pdf-jpeg: a PDF in $work/out was removed or rewritten"
    fi
}

pdf_text_cases() {
    local runner="$SANDBOX/runner-pdf-text" work="$SANDBOX/work/pdf-text"
    mkdir -p "$runner" "$work/out" "$SANDBOX/engine-pdf"
    cp "$HERE/ofd-acceptance.sh" "$HERE/run-ofd-pdf-text.sh" "$runner/"
    cat > "$runner/check-ofd-pdf-text.py" <<'EOF'
import sys
with open(sys.argv[1], 'rb') as handle:
    assert handle.read(), 'empty PDF'
print('OK: mock PDF text check passed')
EOF
    : > "$SANDBOX/engine-pdf/libofd.so"
    printf 'sample' > "$SANDBOX/sample.ofd"
    printf 'keep this unrelated PDF\n' > "$work/out/keep.pdf"
    printf 'stale PDF of the same name\n' > "$work/out/sample.pdf"
    local log="$LOG_DIR/pdf-text-preserve.log" status=0
    env -u PYTHONPATH PROGRAM="$SANDBOX/program" TREE="$SANDBOX/tree" \
        OFD_ENGINE="$SANDBOX/engine-pdf" PAGES=1 \
        bash "$runner/run-ofd-pdf-text.sh" "$SANDBOX/sample.ofd" "$work" \
        > "$log" 2>&1 || status=$?
    if [ "$status" -eq 0 ]; then
        ok "pdf-text-preserve: exit 0"
    else
        not_ok "pdf-text-preserve: exit $status instead of 0 (log: $log)"
    fi
    if [ "$(cat "$work/out/keep.pdf" 2>/dev/null)" = "keep this unrelated PDF" ] \
            && [ "$(cat "$work/out/sample.pdf" 2>/dev/null)" = "stale PDF of the same name" ]; then
        ok "pdf-text-preserve: unrelated PDFs in $work/out are untouched"
    else
        not_ok "pdf-text-preserve: a PDF in $work/out was removed or rewritten"
    fi
    local output
    output=$(find "$work" -mindepth 1 -maxdepth 1 -type d -name 'out.*' -print -quit)
    if [ -n "$output" ] && [ -s "$output/sample.pdf" ] \
            && [ "$(cat "$output/sample.pdf")" = "mock pdf" ]; then
        ok "pdf-text-preserve: the export wrote into a fresh output directory"
    else
        not_ok "pdf-text-preserve: no fresh output directory with sample.pdf (output: $output)"
    fi
}

# ---------------------------------------------------------------------------
# stubs

make_stubs() {
    mkdir -p "$SANDBOX/program" "$SANDBOX/engine/bin" "$SANDBOX/engine-empty" \
             "$SANDBOX/tree/validation" "$SANDBOX/shim"

    # A real 8x8 PNG for the mock renderers (the runners compare them).
    "$REAL_PYTHON" - "$SANDBOX/mock.png" <<'PY'
import struct
import sys
import zlib


def chunk(tag, data):
    return (struct.pack('>I', len(data)) + tag + data
            + struct.pack('>I', zlib.crc32(tag + data) & 0xffffffff))


width = height = 8
raw = b''.join(b'\x00' + bytes([200, 200, 200, 255]) * width for _ in range(height))
png = (b'\x89PNG\r\n\x1a\n'
       + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 6, 0, 0, 0))
       + chunk(b'IDAT', zlib.compress(raw))
       + chunk(b'IEND', b''))
with open(sys.argv[1], 'wb') as handle:
    handle.write(png)
PY

    cat > "$SANDBOX/program/soffice" <<SH
#!$(command -v bash)
# Mock soffice of the acceptance runner harness.
set -u
mode=\${MOCK_SOFFICE:-ok}
outdir= filter= source=
while [ \$# -gt 0 ]; do
    case \$1 in
        --convert-to) filter=\$2; shift ;;
        --outdir) outdir=\$2; shift ;;
        --headless|--norestore) ;;
        *) source=\$1 ;;
    esac
    shift
done
name=\$(basename "\$source")
base=\${name%.*}
target=\${filter%%:*}

make_ofd() { # path [marker]
    "$REAL_PYTHON" - "\$1" "\${2:-}" <<'PY'
import sys
import zipfile

# Fixed timestamps: otherwise two exports of the same input differ whenever
# they cross a two second boundary of the zip format.
STAMP = (2020, 1, 1, 0, 0, 0)


def write(archive, name, data):
    archive.writestr(zipfile.ZipInfo(name, date_time=STAMP), data)


with zipfile.ZipFile(sys.argv[1], 'w') as archive:
    write(archive, 'OFD.xml', '<ofd:OFD/>')
    for page in range(2):
        write(archive, 'Doc_0/Pages/Page_%d/Content.xml' % page, '<ofd:Page/>')
    if len(sys.argv) > 2 and sys.argv[2]:
        write(archive, 'mock-export.txt', sys.argv[2])
PY
}

if [ "\$target" = ofd ]; then
    case \$mode in
        fail)
            echo "mock soffice: the OFD export failed" >&2
            exit 1 ;;
        silent)
            echo "mock soffice: pretending to convert \$source" >&2
            exit 0 ;;
        fail-after)
            make_ofd "\$outdir/\$base.ofd"
            echo "mock soffice: the OFD export failed after writing" >&2
            exit 1 ;;
        repeat-diff)
            counter="\${MOCK_COUNTER:-/tmp/mock-export-counter}"
            count=\$(cat "\$counter" 2>/dev/null || echo 0)
            count=\$((count + 1))
            echo "\$count" > "\$counter"
            make_ofd "\$outdir/\$base.ofd" "\$count"
            echo "convert \$source -> \$outdir/\$base.ofd (run \$count)"
            exit 0 ;;
    esac
    make_ofd "\$outdir/\$base.ofd"
    echo "convert \$source -> \$outdir/\$base.ofd"
    exit 0
fi
mkdir -p "\$outdir"
echo "mock \$target" > "\$outdir/\$base.\$target"
echo "convert \$source -> \$outdir/\$base.\$target"
SH
    chmod +x "$SANDBOX/program/soffice"

    cat > "$SANDBOX/engine/bin/ofd-render" <<SH
#!$(command -v bash)
# Mock ofd-engine renderer: --all <ofd> <dir> <dpi> <step>, or
# <ofd> <target.png> <page> <dpi>.
set -u
mode=\${MOCK_RENDER:-ok}
[ "\$mode" = fail ] && { echo "mock ofd-render: rendering failed" >&2; exit 1; }
[ "\$mode" = silent ] && exit 0
if [ "\${1:-}" = --all ]; then
    outdir=\${3:?}
    mkdir -p "\$outdir"
    cp "\${MOCK_PNG:?}" "\$outdir/page-1.png"
    exit 0
fi
cp "\${MOCK_PNG:?}" "\${2:?}"
SH
    chmod +x "$SANDBOX/engine/bin/ofd-render"

    cat > "$SANDBOX/shim/pdftoppm" <<SH
#!$(command -v bash)
set -u
mode=\${MOCK_PDFTOPPM:-ok}
[ "\$mode" = fail ] && { echo "mock pdftoppm: rendering failed" >&2; exit 1; }
[ "\$mode" = silent ] && exit 0
prefix=\${!#}
case " \$* " in
    *-singlefile*) target="\${prefix}.png" ;;
    *) target="\${prefix}-1.png" ;;
esac
cp "\${MOCK_PNG:?}" "\$target"
SH
    chmod +x "$SANDBOX/shim/pdftoppm"

    printf '#!/bin/bash\n# Mock java (the ofdrw fallback launcher only needs it present).\necho "mock java"\n' \
        > "$SANDBOX/shim/java"
    chmod +x "$SANDBOX/shim/java"

    cat > "$SANDBOX/shim/pdfinfo" <<'SH'
#!/bin/bash
# Mock pdfinfo.
if [ "${1:-}" = -box ]; then
    printf 'Pages:          2\nPage    1 size: 595.28 x 841.89 pts (A4)\nMediaBox:  0.00  0.00  595.28  841.89\n'
else
    printf 'Pages:          2\n'
fi
SH
    chmod +x "$SANDBOX/shim/pdfinfo"
    printf '#!/bin/bash\n# Mock pdftotext.\ncat >/dev/null 2>&1 || true\n' \
        > "$SANDBOX/shim/pdftotext"
    chmod +x "$SANDBOX/shim/pdftotext"

    cat > "$SANDBOX/shim/python3" <<SH
#!$(command -v bash)
# Python of the harness: the rendering dependency probe can be made to fail.
if [ "\${MOCK_PYTHON_DEPS:-ok}" = missing ] && [ "\${1:-}" = -c ]; then
    echo "ModuleNotFoundError: No module named 'PIL'" >&2
    exit 1
fi
exec "$REAL_PYTHON" "\$@"
SH
    chmod +x "$SANDBOX/shim/python3"

    # Sample generators of the fake tree.
    cat > "$SANDBOX/tree/validation/make-writer-table.py" <<'PY'
import sys
with open(sys.argv[1], 'w', encoding='utf-8') as handle:
    handle.write('<mock:document/>')
PY
    cp "$SANDBOX/tree/validation/make-writer-table.py" \
        "$SANDBOX/tree/validation/make-writer-pages.py"
    cat > "$SANDBOX/tree/validation/make-image-samples.py" <<'PY'
import os
import sys
os.makedirs(sys.argv[1], exist_ok=True)
for name in ('images-draw.fodg', 'images-impress.fodp', 'images-writer.fodt'):
    with open(os.path.join(sys.argv[1], name), 'w', encoding='utf-8') as handle:
        handle.write('<mock/>')
PY
    cat > "$SANDBOX/tree/validation/make-decoration-samples.py" <<'PY'
import sys
with open(sys.argv[2], 'w', encoding='utf-8') as handle:
    handle.write('<mock kind="%s"/>' % sys.argv[1])
PY
    cat > "$SANDBOX/tree/validation/make-impress-elements.py" <<'PY'
import os
import sys
os.makedirs(sys.argv[1], exist_ok=True)
with open(os.path.join(sys.argv[1], 'impress-elements.odp'), 'w', encoding='utf-8') as handle:
    handle.write('<mock/>')
with open(os.path.join(sys.argv[1], 'impress-elements.odp.json'), 'w', encoding='utf-8') as handle:
    handle.write('{"pages": [], "pageWidth": 254.0, "pageHeight": 190.5}')
PY

    # One stub checker for the five checker scripts.
    cat > "$SANDBOX/checker.py" <<'PY'
import os
import sys

arguments = sys.argv[1:]
print('mock checker:', ' '.join(arguments))
mode = os.environ.get('MOCK_CHECK', 'ok')
with_value = {'--manifest', '--dpi', '--engine', '--renderer', '--page-limits',
              '--picture-limit'}
files = []
index = 0
while index < len(arguments):
    argument = arguments[index]
    if argument in with_value:
        index += 2
        continue
    if argument.startswith('-'):
        index += 1
        continue
    files.append(argument)
    index += 1

if '--elements' in arguments:
    if '--structure-only' in arguments:
        print('MODE: structure-only')
    line = os.environ.get('MOCK_RENDERER_LINE', '').strip()
    if not line:
        if '--renderer' in arguments:
            which = arguments[arguments.index('--renderer') + 1]
            line = ('ofd renderer: ofd-engine (/mock/ofd-render)' if which == 'engine'
                    else 'ofd renderer: ofdrw fallback (/mock/ofdcheck/run.sh)')
        else:
            line = 'ofd renderer: ofdrw fallback (/mock/ofdcheck/run.sh)'
    print(line)

if mode == 'crash':
    raise RuntimeError('mock checker crashed without a FAILED line')
for path in files:
    if path.endswith(('.ofd', '.pdf', '.odp', '.json', '.fodt', '.fodp', '.fods')) \
            and not os.path.exists(path):
        print('FAILED: mock: {} does not exist'.format(path))
        sys.exit(1)
if mode == 'fail':
    print('FAILED: mock check failure')
    sys.exit(1)
if mode == 'fail-silent':
    print('FAILED: mock check failure without the exit status')
    sys.exit(0)
print('OK: mock check passed')
PY
    for checker in check-writer-table-ofd.py check-writer-pages-ofd.py \
                   check-ofd-images.py check-ofd-decorations.py check-impress-ofd.py; do
        cp "$SANDBOX/checker.py" "$SANDBOX/tree/validation/$checker"
    done
}

# ---------------------------------------------------------------------------
# case driver

EXTRA=()

# run_expect <name> <runner> <expected: 0|nonzero> <work> [pattern...]
# A pattern that starts with '!' has to be missing.
run_expect() {
    local name=$1 runner=$2 expected=$3 work=$4
    shift 4
    local soffice=${CASE_SOFFICE:-ok} check=${CASE_CHECK:-ok} render=${CASE_RENDER:-ok}
    local pdftoppm=${CASE_PDFTOPPM:-ok} renderer_line=${CASE_RENDERER_LINE:-}
    local deps=${CASE_DEPS:-ok} engine=${CASE_ENGINE:-$SANDBOX/engine}
    local skip=${CASE_SKIP:-} path=${CASE_PATH:-$SANDBOX/shim:$PATH} seed=${CASE_SEED:-}
    CASE_SOFFICE= CASE_CHECK= CASE_RENDER= CASE_PDFTOPPM= CASE_RENDERER_LINE=
    CASE_DEPS= CASE_ENGINE= CASE_SKIP= CASE_PATH= CASE_SEED=
    local log="$LOG_DIR/$name.log" status=0 pattern found
    rm -rf "$work"
    mkdir -p "$work"
    [ -n "$seed" ] && cp -a "$seed/." "$work/"
    rm -f "$SANDBOX/counter"
    env -u PYTHONPATH \
        MOCK_SOFFICE="$soffice" MOCK_CHECK="$check" MOCK_RENDER="$render" \
        MOCK_PDFTOPPM="$pdftoppm" MOCK_RENDERER_LINE="$renderer_line" \
        MOCK_PYTHON_DEPS="$deps" MOCK_COUNTER="$SANDBOX/counter" \
        MOCK_PNG="$SANDBOX/mock.png" \
        PROGRAM="$SANDBOX/program" TREE="$SANDBOX/tree" \
        OFD_ENGINE="$engine" SKIP_RENDER="$skip" PATH="$path" \
        bash "$HERE/$runner" "$work" "${EXTRA[@]}" > "$log" 2>&1
    status=$?
    if [ "$expected" = 0 ]; then
        if [ "$status" -eq 0 ]; then
            ok "$name: exit 0"
        else
            not_ok "$name: exit $status instead of 0 (log: $log)"
        fi
    else
        if [ "$status" -ne 0 ]; then
            ok "$name: exit $status"
        else
            not_ok "$name: exit 0 although the run had to fail (log: $log)"
        fi
    fi
    for pattern in "$@"; do
        found=0
        if grep -qF -- "${pattern#!}" "$log" 2>/dev/null \
                || { [ -f "$work/report.txt" ] \
                     && grep -qF -- "${pattern#!}" "$work/report.txt" 2>/dev/null; }; then
            found=1
        fi
        case $pattern in
            '!'*)
                if [ "$found" -eq 1 ]; then
                    not_ok "$name: unexpected \"${pattern#!}\" (log: $log)"
                else
                    ok "$name: no \"${pattern#!}\""
                fi
                ;;
            *)
                if [ "$found" -eq 1 ]; then
                    ok "$name: \"$pattern\""
                else
                    not_ok "$name: missing \"$pattern\" (log: $log)"
                fi
                ;;
        esac
    done
}

# expect_gone <name> <path>
expect_gone() {
    if [ -e "$2" ]; then
        not_ok "$1: the stale output $2 was not removed"
    else
        ok "$1: the stale output was removed before the export"
    fi
}

# ---------------------------------------------------------------------------
# the cases

make_stubs

writer_cases() { # runner base-name success-line skip-success-line
    local runner=$1 base=$2 success=$3 skip_success=$4
    local work="$SANDBOX/work/$runner"

    EXTRA=()
    run_expect "$base-ok" "$runner" 0 "$work/ok" \
        "== structure, geometry and render comparison" "$success" "!FAILED:"

    CASE_SOFFICE=fail
    run_expect "$base-export-fail" "$runner" nonzero "$work/export-fail" \
        "the OFD export failed with exit code 1" "!PASSED:"

    mkdir -p "$SANDBOX/seed/$base/ofd" "$SANDBOX/seed/$base/pdf"
    echo stale > "$SANDBOX/seed/$base/ofd/$base.ofd"
    echo stale > "$SANDBOX/seed/$base/pdf/$base.pdf"
    CASE_SOFFICE=silent CASE_SEED="$SANDBOX/seed/$base"
    run_expect "$base-silent-stale" "$runner" nonzero "$work/stale" \
        "the OFD export produced no output"
    expect_gone "$base-silent-stale" "$work/stale/ofd/$base.ofd"
    expect_gone "$base-silent-stale" "$work/stale/pdf/$base.pdf"

    CASE_CHECK=fail
    run_expect "$base-check-fail" "$runner" nonzero "$work/check-fail" \
        "FAILED: mock check failure" "the structure and render checker failed with exit code 1"

    CASE_CHECK=crash
    run_expect "$base-check-crash" "$runner" nonzero "$work/check-crash" \
        "the structure and render checker failed with exit code" "!FAILED: mock"

    CASE_CHECK=fail-silent
    run_expect "$base-check-fail-silent" "$runner" nonzero "$work/check-fail-silent" \
        "the structure and render checker reported a failure"

    CASE_SKIP=1 CASE_ENGINE="$SANDBOX/engine-empty"
    run_expect "$base-skip-render" "$runner" 0 "$work/skip-render" \
        "rendering skipped (SKIP_RENDER=1)" "$skip_success"
    if [ -e "$work/skip-render/render/ofd/page-1.png" ]; then
        not_ok "$base-skip-render: rendered although SKIP_RENDER=1"
    else
        ok "$base-skip-render: no rendering with SKIP_RENDER=1"
    fi

    CASE_ENGINE="$SANDBOX/engine-empty"
    run_expect "$base-no-renderer" "$runner" nonzero "$work/no-renderer" \
        "no ofd-render in"

    CASE_DEPS=missing
    run_expect "$base-no-python" "$runner" nonzero "$work/no-python" \
        "the render comparison needs the Python modules"
}

writer_cases run-writer-table-ofd.sh writer-table \
    "PASSED: complex table structure, border styles and the 96 dpi render comparison match" \
    "PASSED: complex table structure and border styles match (rendering skipped, SKIP_RENDER=1)"

writer_cases run-writer-pages-ofd.sh writer-pages \
    "PASSED: page structure, geometry and the 96 dpi render comparison match" \
    "PASSED: page structure and geometry match (rendering skipped, SKIP_RENDER=1)"

images_cases() {
    local work="$SANDBOX/work/images"

    EXTRA=()
    run_expect images-ok run-ofd-images.sh 0 "$work/ok" \
        "== writer: image objects" \
        "PASSED: image objects of Draw, Impress, Writer and Calc and the 96 dpi render comparison"

    CASE_SOFFICE=fail
    run_expect images-export-fail run-ofd-images.sh nonzero "$work/export-fail" \
        "the draw OFD export failed with exit code 1" "!PASSED:"

    mkdir -p "$SANDBOX/seed/images"
    echo stale > "$SANDBOX/seed/images/images-draw.ofd"
    echo stale > "$SANDBOX/seed/images/images-draw.pdf"
    CASE_SOFFICE=silent CASE_SEED="$SANDBOX/seed/images"
    run_expect images-silent-stale run-ofd-images.sh nonzero "$work/stale" \
        "the draw OFD export produced no output"
    expect_gone images-silent-stale "$work/stale/images-draw.ofd"
    expect_gone images-silent-stale "$work/stale/images-draw.pdf"

    CASE_CHECK=fail
    run_expect images-check-fail run-ofd-images.sh nonzero "$work/check-fail" \
        "FAILED: mock check failure" "the draw image checker failed with exit code 1"

    CASE_CHECK=crash
    run_expect images-check-crash run-ofd-images.sh nonzero "$work/check-crash" \
        "the draw image checker failed with exit code" "!FAILED: mock"

    CASE_CHECK=fail-silent
    run_expect images-check-fail-silent run-ofd-images.sh nonzero "$work/check-fail-silent" \
        "the draw image checker reported a failure"

    CASE_SKIP=1 CASE_ENGINE="$SANDBOX/engine-empty"
    run_expect images-skip-render run-ofd-images.sh 0 "$work/skip-render" \
        "SKIP_RENDER=1: only the image objects" \
        "PASSED: image objects of Draw, Impress, Writer and Calc (rendering skipped, SKIP_RENDER=1)"

    CASE_ENGINE="$SANDBOX/engine-empty"
    run_expect images-no-renderer run-ofd-images.sh nonzero "$work/no-renderer" \
        "no ofd-render in"

    CASE_DEPS=missing
    run_expect images-no-python run-ofd-images.sh nonzero "$work/no-python" \
        "the render comparison needs the Python modules PIL"

    CASE_RENDER=silent
    run_expect images-render-silent run-ofd-images.sh nonzero "$work/render-silent" \
        "the draw ofd-engine rendering produced no rendered page"

    CASE_PDFTOPPM=silent
    run_expect images-pdf-silent run-ofd-images.sh nonzero "$work/pdf-silent" \
        "the draw PDF rendering has no page 1"
}

images_cases

decorations_cases() {
    local work="$SANDBOX/work/decorations"

    EXTRA=()
    run_expect decorations-ok run-ofd-decorations.sh 0 "$work/ok" \
        "== impress: decoration objects" \
        "PASSED: decoration geometry and the 96/144 dpi render comparison of Writer, Calc and Impress"

    CASE_SOFFICE=fail
    run_expect decorations-export-fail run-ofd-decorations.sh nonzero "$work/export-fail" \
        "the writer OFD export failed with exit code 1" "!PASSED:"

    mkdir -p "$SANDBOX/seed/decorations"
    echo stale > "$SANDBOX/seed/decorations/writer.ofd"
    echo stale > "$SANDBOX/seed/decorations/writer.pdf"
    CASE_SOFFICE=silent CASE_SEED="$SANDBOX/seed/decorations"
    run_expect decorations-silent-stale run-ofd-decorations.sh nonzero "$work/stale" \
        "the writer OFD export produced no output"
    expect_gone decorations-silent-stale "$work/stale/writer.ofd"
    expect_gone decorations-silent-stale "$work/stale/writer.pdf"

    CASE_CHECK=fail
    run_expect decorations-check-fail run-ofd-decorations.sh nonzero "$work/check-fail" \
        "FAILED: mock check failure" "the writer decoration checker failed with exit code 1"

    CASE_CHECK=crash
    run_expect decorations-check-crash run-ofd-decorations.sh nonzero "$work/check-crash" \
        "the writer decoration checker failed with exit code" "!FAILED: mock"

    CASE_CHECK=fail-silent
    run_expect decorations-check-fail-silent run-ofd-decorations.sh nonzero \
        "$work/check-fail-silent" "the writer decoration checker reported a failure"

    CASE_SKIP=1 CASE_ENGINE="$SANDBOX/engine-empty"
    run_expect decorations-skip-render run-ofd-decorations.sh 0 "$work/skip-render" \
        "SKIP_RENDER=1: only the decoration geometry" \
        "PASSED: decoration geometry of Writer, Calc and Impress (rendering skipped, SKIP_RENDER=1)"

    CASE_ENGINE="$SANDBOX/engine-empty"
    run_expect decorations-no-renderer run-ofd-decorations.sh nonzero "$work/no-renderer" \
        "no ofd-render in"

    CASE_DEPS=missing
    run_expect decorations-no-python run-ofd-decorations.sh nonzero "$work/no-python" \
        "the render comparison needs the Python modules"

    CASE_RENDER=silent
    run_expect decorations-render-silent run-ofd-decorations.sh nonzero "$work/render-silent" \
        "the writer ofd-engine rendering at 96 dpi produced no output"

    CASE_PDFTOPPM=silent
    run_expect decorations-pdf-silent run-ofd-decorations.sh nonzero "$work/pdf-silent" \
        "the writer PDF rendering at 96 dpi produced no output"
}

decorations_cases

impress_cases() {
    local work="$SANDBOX/work/impress"

    EXTRA=()
    run_expect impress-ok run-impress-elements-ofd.sh 0 "$work/ok" \
        "repeat export: byte identical" \
        "rendering: ofd renderer: ofd-engine (" \
        "PASSED: Impress element objects and the 96 dpi render comparison (ofd-engine)"

    CASE_SOFFICE=fail
    run_expect impress-export-fail run-impress-elements-ofd.sh nonzero "$work/export-fail" \
        "the OFD export failed with exit code 1" "!PASSED:"

    mkdir -p "$SANDBOX/seed/impress"
    echo stale > "$SANDBOX/seed/impress/impress-elements.ofd"
    echo stale > "$SANDBOX/seed/impress/impress-elements.pdf"
    CASE_SOFFICE=silent CASE_SEED="$SANDBOX/seed/impress"
    run_expect impress-silent-stale run-impress-elements-ofd.sh nonzero "$work/stale" \
        "the OFD export produced no output"
    expect_gone impress-silent-stale "$work/stale/impress-elements.ofd"
    # The PDF is exported before the OFD, so this run replaced it with a fresh
    # (but unverifiable) reference; the stale content must be gone.
    if grep -q stale "$work/stale/impress-elements.pdf" 2>/dev/null; then
        not_ok "impress-silent-stale: the stale PDF was not replaced"
    else
        ok "impress-silent-stale: the PDF was re-exported in this run"
    fi

    CASE_CHECK=fail
    run_expect impress-check-fail run-impress-elements-ofd.sh nonzero "$work/check-fail" \
        "FAILED: mock check failure" "the element and render checker failed with exit code 1"

    CASE_CHECK=crash
    run_expect impress-check-crash run-impress-elements-ofd.sh nonzero "$work/check-crash" \
        "the element and render checker failed with exit code" "!FAILED: mock"

    CASE_CHECK=fail-silent
    run_expect impress-check-fail-silent run-impress-elements-ofd.sh nonzero \
        "$work/check-fail-silent" "the element and render checker reported a failure"

    CASE_SKIP=1 CASE_ENGINE="$SANDBOX/engine-empty"
    run_expect impress-skip-render run-impress-elements-ofd.sh 0 "$work/skip-render" \
        "SKIP_RENDER=1: only the objects of the package" \
        "MODE: structure-only" \
        "PASSED: Impress element objects of the package (rendering skipped, SKIP_RENDER=1)"

    # No ofd-render: the run announces the ofdrw fallback and forces it, so a
    # stale $OFD_ENGINE cannot make the checker render with another renderer.
    CASE_ENGINE="$SANDBOX/engine-empty"
    run_expect impress-ofdrw run-impress-elements-ofd.sh 0 "$work/ofdrw" \
        "the ofdrw reader of validation/ofdcheck/run.sh renders the OFD" \
        "rendering: ofd renderer: ofdrw fallback (" \
        "PASSED: Impress element objects and the 96 dpi render comparison (ofdrw)"

    CASE_ENGINE="$SANDBOX/engine-empty" \
        CASE_RENDERER_LINE="ofd renderer: ofd-engine (/mock/ofd-render)"
    run_expect impress-renderer-mismatch run-impress-elements-ofd.sh nonzero \
        "$work/renderer-mismatch" \
        "although the run announced the ofdrw fallback"

    CASE_SOFFICE=repeat-diff
    run_expect impress-repeat run-impress-elements-ofd.sh nonzero "$work/repeat" \
        "the second export differs from the first"

    CASE_DEPS=missing
    run_expect impress-no-python run-impress-elements-ofd.sh nonzero "$work/no-python" \
        "the render comparison needs the Python modules PIL"
}

impress_cases

# ---------------------------------------------------------------------------

syntax_check
checker_unit
pdf_text_cases
pdf_jpeg_cases

printf '\n%d passed, %d failed\n' "$PASS" "$FAIL"
[ "$FAIL" -eq 0 ]
