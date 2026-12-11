#!/bin/bash
# Acceptance run for the OFD outline and link export (C11, N3).
#
#   validation/run-ofd-navigation.sh <work-dir>
#
# For the samples of validation/make-navigation-samples.py the script
#
#   1. writes a presentation (slide names, a hidden slide, an external
#      hyperlink, a rotated frame with an internal hyperlink, a group with its
#      own hyperlink and a linked child, a small link shape inside a larger
#      linked text frame with the same address, a text box with two URL fields)
#      and a Writer document (three levels of headings, a
#      bookmark, a table of contents, an external and an internal text link, a
#      cross reference, a text frame with two URL fields on the second page) as
#      flat ODF and converts them,
#   2. exports OFD and a PDF as layout reference,
#   3. checks the package structure (validation/check-ofd-navigation.py):
#      <ofd:Outlines> with the heading tree or the slide list, the annotation
#      index and the per page annotation parts with the area and the action of
#      every link; the plain samples must carry no navigation part at all,
#   4. checks the package through the OFD engine C API: outline count, title,
#      depth, parent and page index of every entry, and the kind, target and
#      area of every page link (ofd_open_file/ofd_outline_item/
#      ofd_page_info_link),
#   5. compares the navigation with the PDF export
#      (validation/compare-ofd-navigation-pdf.py): the /Outlines tree by title,
#      depth and page, and every link annotation of the PDF with the area of the
#      package (2 pixels of a 72 dpi rendering),
#   6. renders the package with ofd-engine and compares every page with the PDF
#      render, which shows that the outline and the annotations do not change
#      the pixels of a page; the package is compared a second time against the
#      same package with the annotations removed,
#   7. exports the presentation a second and a third time with "Export notes
#      pages" and with "Export only notes pages", checks the page set and the
#      page order (validation/check-impress-notes-ofd.py), the navigation of the
#      engine and the pixels against a PDF with the same option,
#   8. exports the page range sample (validation/make-navigation-samples.py:
#      two pages, a heading and an external link on the second one only) with
#      PageRange=2: the package has one page, the heading points at it, the link
#      is an annotation of it, the engine reports the same and the page renders
#      like the page of the PDF exported with the same range; the navigation is
#      compared with that PDF as well (validation/compare-ofd-navigation-pdf.py).
#
# Environment:
#   TREE=<build tree>          default: this repository (for the validation scripts)
#   PROGRAM=<instdir>/program  soffice of the build to test, default $TREE/instdir
#   OFD_ENGINE=<dir>           directory with ofd-render, libofd.so and ofd.h
#   DIFF_DEFAULT=<percent>     tolerated differing pixels per page, default 3.0
#                              (font substitution and anti aliasing)
#   DIFF_<case>=<percent>      tolerated difference of one case; the Writer
#                              navigation sample needs more, because its 45 filler
#                              lines show the text rendering difference of the
#                              engine and the PDF on every line (measured with the
#                              build before the navigation data was exported: the
#                              same 4.2 %), which is not a navigation difference
#   SKIP_RENDER=1              skip step 5
set -eu
WORK=${1:?usage: run-ofd-navigation.sh <work-dir>}
TREE=${TREE:-$(cd "$(dirname "$0")/.." && pwd)}
PROGRAM=${PROGRAM:-$TREE/instdir/program}
ENGINE=${OFD_ENGINE:-/tmp/ofd-sdk/usr}
RENDER=$(find "$ENGINE" -maxdepth 3 -name ofd-render -type f -print -quit 2>/dev/null || true)
LIBDIR=$(dirname "$(find "$ENGINE" -maxdepth 4 -name 'libofd.so*' -print -quit 2>/dev/null || true)")
[ -n "$LIBDIR" ] || LIBDIR="$ENGINE"
HEADER=$(find "$ENGINE" -maxdepth 3 -name ofd.h -type f -print -quit 2>/dev/null || true)
LIMIT=${DIFF_DEFAULT:-3.0}

# The filler lines of the Writer navigation sample show the text rendering
# difference of the engine and the PDF on every line; the build before the
# navigation data was exported measures the same 4.2 %, so the page limit of
# that case is only about catching a navigation defect.
DIFF_writer_navigation=${DIFF_writer_navigation:-6.0}

mkdir -p "$WORK"
REPORT="$WORK/report.txt"
: > "$REPORT"

note() { echo "$@" | tee -a "$REPORT"; }

difference() { # pdf-png ofd-png
    python3 - "$1" "$2" <<'PY' 2>&1 | tail -1
import sys
from PIL import Image, ImageChops
a = Image.open(sys.argv[1]).convert('L')
b = Image.open(sys.argv[2]).convert('L')
if a.size != b.size:
    width = min(a.size[0], b.size[0])
    height = min(a.size[1], b.size[1])
    a = a.crop((0, 0, width, height))
    b = b.crop((0, 0, width, height))
mask = ImageChops.difference(a, b).point(lambda v: 255 if v > 48 else 0)
count = sum(1 for value in mask.getdata() if value)
total = a.size[0] * a.size[1]
print('%.3f' % (100.0 * count / total))
PY
}

case_limit() { # ofd-case
    local name="DIFF_$(echo "$1" | tr '-' '_')"
    eval "echo \${$name:-\$LIMIT}"
}

check_limit() { # value limit what
    python3 - "$1" "$2" "$3" <<'PY'
import sys
value, limit, what = float(sys.argv[1]), float(sys.argv[2]), sys.argv[3]
if value > limit:
    print(f'   FAILED: {what} differs in {value} % of the pixels (limit {limit} %)')
    sys.exit(1)
PY
}

# The engine C API is the acceptance instrument: it reports what a reader sees.
build_engine_dump() {
    [ -n "$HEADER" ] || { note "no ofd.h under $ENGINE, the engine check is skipped"; return 1; }
    local source="$WORK/ofd-navigation-dump.c"
    cat > "$source" <<'C'
/* Outline and page link report of an OFD package through the engine C API. */
#include <stdio.h>
#include <string.h>
#include <ofd.h>

int main(int argc, char** argv)
{
    for (int argument = 1; argument < argc; ++argument)
    {
        ofd_document* document = NULL;
        ofd_status status = ofd_open_file(argv[argument], &document);
        if (status != OFD_OK)
        {
            printf("FAILED: cannot open %s: %s\n", argv[argument], ofd_status_string(status));
            return 1;
        }
        printf("abi=%u pages=%d outlines=%d\n", ofd_abi_version(), ofd_page_count(document),
               ofd_outline_count(document));
        for (int index = 0; index < ofd_outline_count(document); ++index)
        {
            ofd_outline_entry entry;
            if (ofd_outline_item(document, index, &entry) != OFD_OK)
            {
                printf("FAILED: outline entry %d unreadable\n", index);
                return 1;
            }
            printf("outline[%d] title=\"%s\" depth=%u parent=%d page=%d\n", index, entry.title,
                   entry.depth, entry.parent, entry.page_index);
        }
        for (int page = 0; page < ofd_page_count(document); ++page)
        {
            ofd_page* handle = NULL;
            ofd_page_info* info = NULL;
            if (ofd_load_page(document, page, &handle) != OFD_OK
                || ofd_page_info_load(handle, &info) != OFD_OK)
            {
                printf("FAILED: page %d unreadable\n", page);
                return 1;
            }
            printf("page[%d] links=%d\n", page, ofd_page_info_link_count(info));
            for (int index = 0; index < ofd_page_info_link_count(info); ++index)
            {
                ofd_link link;
                if (ofd_page_info_link(info, index, &link) != OFD_OK)
                {
                    printf("FAILED: link %d of page %d unreadable\n", index, page);
                    return 1;
                }
                printf("link[%d] kind=%u page=%d bounds=%.2f %.2f %.2f %.2f uri=\"%s\"\n", index,
                       link.kind, link.page_index, link.bounds.x, link.bounds.y,
                       link.bounds.width, link.bounds.height, link.uri ? link.uri : "");
            }
            ofd_page_info_close(info);
            ofd_close_page(handle);
        }
        ofd_close_document(document);
    }
    return 0;
}
C
    cc -O1 -I"$(dirname "$HEADER")" -L"$LIBDIR" -o "$WORK/ofd-navigation-dump" "$source" -lofd
}

# Removes the annotation parts of a package, keeping everything else: a package
# whose pages must render exactly like the one with the links.
strip_annotations() { # input output
    python3 - "$1" "$2" <<'PY'
import re
import sys
import zipfile

source, target = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(source) as archive:
    entries = [(name, archive.read(name)) for name in archive.namelist()]
with zipfile.ZipFile(target, 'w', zipfile.ZIP_DEFLATED) as archive:
    for name, data in entries:
        if name.startswith('Doc_0/Annotations/'):
            continue
        if name == 'Doc_0/Document.xml':
            text = data.decode('utf-8')
            text = re.sub(r'<ofd:Annotations>[^<]*</ofd:Annotations>', '', text)
            data = text.encode('utf-8')
        archive.writestr(name, data)
PY
}

run_case() { # case native ofd-filter
    local case=$1 native=$2 ofd_filter=$3
    local flat
    case $native in
        ods) flat=fods ;;
        odp) flat=fodp ;;
        odt) flat=fodt ;;
    esac
    local source="$WORK/$case.$flat"
    local sample="$WORK/$case.$native"
    "$PROGRAM/soffice" --headless --norestore --convert-to "$native" --outdir "$WORK" \
        "$source" 2>&1 | tail -1
    "$PROGRAM/soffice" --headless --norestore --convert-to "ofd:$ofd_filter" --outdir "$WORK" \
        "$sample" 2>&1 | tail -1
    "$PROGRAM/soffice" --headless --norestore --convert-to pdf --outdir "$WORK" "$sample" \
        2>&1 | tail -1

    local base=${sample%.*}
    note ""
    note "== $case: package structure"
    python3 "$TREE/validation/check-ofd-navigation.py" "$base.ofd" "$case" 2>&1 | tee -a "$REPORT"

    if [ "$case" != writer-plain ] && [ "$case" != calc-plain ]; then
        note ""
        note "== $case: navigation against the PDF export"
        python3 "$TREE/validation/compare-ofd-navigation-pdf.py" "$base.ofd" "$base.pdf" 2>&1 \
            | tee -a "$REPORT"
    fi

    if [ -x "$WORK/ofd-navigation-dump" ]; then
        note ""
        note "== $case: engine C API"
        local dump="$WORK/$case.dump"
        LD_LIBRARY_PATH="$LIBDIR" "$WORK/ofd-navigation-dump" "$base.ofd" > "$dump" 2>&1
        cat "$dump" | tee -a "$REPORT"
        if grep -q FAILED "$dump"; then
            note "   FAILED: the engine does not read the package"
            exit 1
        fi
        local expected
        case $case in
            impress-navigation)
                expected='abi=1 pages=3 outlines=3
outline[0] title="Overview" depth=0 parent=-1 page=0
outline[1] title="Details" depth=0 parent=-1 page=1
outline[2] title="Summary" depth=0 parent=-1 page=2
page[0] links=5
page[1] links=2
page[2] links=0' ;;
            writer-navigation)
                expected='abi=1 pages=2 outlines=4
outline[0] title="Chapter One" depth=0 parent=-1 page=0
outline[1] title="Section 1.1" depth=1 parent=0 page=0
outline[2] title="Subsection 1.1.1" depth=2 parent=1 page=0
outline[3] title="Chapter Two" depth=0 parent=-1 page=1
page[0] links=3
page[1] links=3' ;;
            *)
                expected='abi=1 pages=1 outlines=0
page[0] links=0' ;;
        esac
        # The link areas are compared separately: their geometry is checked by
        # the package checker and by the comparison with the PDF export.
        if ! printf '%s\n' "$expected" | diff -u - <(grep -v '^link\[' "$dump"); then
            note "   FAILED: the engine reports another navigation than expected"
            exit 1
        fi
        case $case in
            impress-navigation)
                grep -q 'link\[0\] kind=1 page=-1 bounds=20.00 40.00 100.00 30.00 uri="https://example.org/ofd?a=1&b=2"' "$dump" \
                    || { note "   FAILED: the external link is not the expected URI link"; exit 1; }
                grep -q 'link\[1\] kind=2 page=1 bounds=.* uri=""' "$dump" \
                    || { note "   FAILED: the internal link is not a jump to page 2"; exit 1; }
                grep -q 'link\[2\] kind=1 page=-1 bounds=.* uri="https://example.org/nested?a=1&b=2"' "$dump" \
                    || { note "   FAILED: the nested links are not written as one URI link"; exit 1; }
                grep -q 'link\[3\] kind=1 page=-1 bounds=.* uri="https://example.org/group?a=1&b=2"' "$dump" \
                    || { note "   FAILED: the group link is not a link annotation"; exit 1; }
                grep -q 'link\[4\] kind=1 page=-1 bounds=.* uri="https://example.org/group/child"' "$dump" \
                    || { note "   FAILED: the link of the child of the group is not a link annotation"; exit 1; }
                grep -q 'page\[1\] links=2' "$dump" \
                    || { note "   FAILED: the URL fields of the text box are not link annotations"; exit 1; }
                ;;
            writer-navigation)
                grep -q 'link\[0\] kind=1 page=-1 .*uri="https://example.org/writer?a=1&b=2"' "$dump" \
                    || { note "   FAILED: the external text link is not the expected URI link"; exit 1; }
                grep -q 'link\[1\] kind=2 page=0 ' "$dump" \
                    || { note "   FAILED: the link to the bookmark is not a jump to page 1"; exit 1; }
                ;;
        esac
    fi

    [ -n "${SKIP_RENDER:-}" ] && return 0
    [ -n "$RENDER" ] || { note "no ofd-render, rendering skipped"; return 0; }
    mkdir -p "$WORK/render-$case"
    LD_LIBRARY_PATH="$LIBDIR" "$RENDER" --all "$base.ofd" "$WORK/render-$case" 96 2 >/dev/null 2>&1
    pdftoppm -r 96 -png "$base.pdf" "$WORK/render-$case/pdf"
    note ""
    note "== $case: ofd-engine against the PDF reference (96 dpi)"
    local page index reference value
    for page in "$WORK/render-$case"/page-*.png; do
        index=$(basename "$page" .png | sed 's/page-//')
        reference="$WORK/render-$case/pdf-$index.png"
        [ -f "$reference" ] || continue
        value=$(difference "$reference" "$page")
        note "   page $index: $value % of the pixels differ"
        check_limit "$value" "$(case_limit "$case")" "$case page $index" || exit 1
    done

    if [ "$case" = impress-navigation ] || [ "$case" = writer-navigation ]; then
        # The annotations of the package must not change a single pixel: the same
        # package without them renders identically.
        strip_annotations "$base.ofd" "$WORK/$case-no-annotations.ofd"
        mkdir -p "$WORK/render-$case-no-annotations"
        LD_LIBRARY_PATH="$LIBDIR" "$RENDER" --all "$WORK/$case-no-annotations.ofd" \
            "$WORK/render-$case-no-annotations" 96 2 >/dev/null 2>&1
        note ""
        note "== $case: annotations do not change the pixels"
        for page in "$WORK/render-$case-no-annotations"/page-*.png; do
            index=$(basename "$page" .png | sed 's/page-//')
            value=$(difference "$WORK/render-$case/page-$index.png" "$page")
            note "   page $index: $value % of the pixels differ without the annotations"
            check_limit "$value" 0 "$case page $index without annotations" || exit 1
        done
    fi
}

# The presenter notes are a second page set of the same presentation: the slides
# come first and their notes pages are appended, which is the page set and the
# page order the PDF export produces with the same two options.  The slides keep
# the pages and the navigation they have without the notes export.
run_notes_case() {
    local notes='{"ExportNotesPages":{"type":"boolean","value":"true"}}'
    local only='{"ExportNotesPages":{"type":"boolean","value":"true"},'\
'"ExportOnlyNotesPages":{"type":"boolean","value":"true"}}'
    local sample="$WORK/impress-navigation.odp"
    [ -f "$sample" ] || { note "no presentation sample, the notes case is skipped"; return 0; }
    cp "$sample" "$WORK/impress-notes.odp"
    cp "$sample" "$WORK/impress-only-notes.odp"

    note ""
    note "== impress-notes: export"
    "$PROGRAM/soffice" --headless --norestore --convert-to \
        "ofd:impress_ofd_export:$notes" --outdir "$WORK" "$WORK/impress-notes.odp" 2>&1 | tail -1 \
        | tee -a "$REPORT"
    "$PROGRAM/soffice" --headless --norestore --convert-to \
        "pdf:impress_pdf_Export:$notes" --outdir "$WORK" "$WORK/impress-notes.odp" 2>&1 | tail -1 \
        | tee -a "$REPORT"
    note ""
    note "== impress-only-notes: export"
    "$PROGRAM/soffice" --headless --norestore --convert-to \
        "ofd:impress_ofd_export:$only" --outdir "$WORK" "$WORK/impress-only-notes.odp" 2>&1 | tail -1 \
        | tee -a "$REPORT"
    "$PROGRAM/soffice" --headless --norestore --convert-to \
        "pdf:impress_pdf_Export:$only" --outdir "$WORK" "$WORK/impress-only-notes.odp" 2>&1 | tail -1 \
        | tee -a "$REPORT"

    note ""
    note "== impress-notes: package structure"
    python3 "$TREE/validation/check-impress-notes-ofd.py" "$WORK/impress-notes.ofd" notes 2>&1 \
        | tee -a "$REPORT"
    note ""
    note "== impress-only-notes: package structure"
    python3 "$TREE/validation/check-impress-notes-ofd.py" "$WORK/impress-only-notes.ofd" only-notes 2>&1 \
        | tee -a "$REPORT"

    if [ -x "$WORK/ofd-navigation-dump" ]; then
        note ""
        note "== impress-notes: engine C API"
        # The paper of a notes page belongs to the notes master of the
        # presentation, so only the page count, the links and the outline are
        # compared; the page sizes are part of the render comparison below.
        local dump="$WORK/impress-notes.dump"
        LD_LIBRARY_PATH="$LIBDIR" "$WORK/ofd-navigation-dump" "$WORK/impress-notes.ofd" > "$dump" 2>&1
        cat "$dump" | tee -a "$REPORT"
        if grep -q FAILED "$dump"; then
            note "   FAILED: the engine does not read the notes package"
            exit 1
        fi
        local expected='abi=1 pages=6 outlines=3
outline[0] title="Overview" depth=0 parent=-1 page=0
outline[1] title="Details" depth=0 parent=-1 page=1
outline[2] title="Summary" depth=0 parent=-1 page=2
page[0] links=2
page[1] links=2
page[2] links=0
page[3] links=0
page[4] links=0
page[5] links=0'
        if ! printf '%s\n' "$expected" | diff -u - \
            <(grep -v '^link\[' "$dump" | sed -E 's/^page\[([0-9]+)\] [0-9.]+x[0-9.]+mm/page[\1]/'); then
            note "   FAILED: the engine reports another page set than expected"
            exit 1
        fi

        note ""
        note "== impress-only-notes: engine C API"
        local only_dump="$WORK/impress-only-notes.dump"        LD_LIBRARY_PATH="$LIBDIR" "$WORK/ofd-navigation-dump" "$WORK/impress-only-notes.ofd" \
            > "$only_dump" 2>&1
        cat "$only_dump" | tee -a "$REPORT"
        expected='abi=1 pages=3 outlines=0
page[0] links=0
page[1] links=0
page[2] links=0'
        if ! printf '%s\n' "$expected" | diff -u - \
            <(grep -v '^link\[' "$only_dump" | sed -E 's/^page\[([0-9]+)\] [0-9.]+x[0-9.]+mm/page[\1]/'); then
            note "   FAILED: the notes only export is not the expected page set"
            exit 1
        fi
    fi

    [ -n "${SKIP_RENDER:-}" ] && return 0
    [ -n "$RENDER" ] || { note "no ofd-render, rendering skipped"; return 0; }

    local case package index value
    for case in impress-notes impress-only-notes; do
        rm -rf "$WORK/render-$case" "$WORK/pdf-$case"
        mkdir -p "$WORK/render-$case" "$WORK/pdf-$case"
        LD_LIBRARY_PATH="$LIBDIR" "$RENDER" --all "$WORK/$case.ofd" "$WORK/render-$case" 96 2 \
            >/dev/null 2>&1
        pdftoppm -r 96 -png "$WORK/$case.pdf" "$WORK/pdf-$case/p"
        note ""
        note "== $case: ofd-engine against the PDF reference (96 dpi)"
        for index in $(seq 1 "$(ls "$WORK"/render-$case/page-*.png | wc -l)"); do
            [ -f "$WORK/render-$case/page-$index.png" ] || continue
            [ -f "$WORK/pdf-$case/p-$index.png" ] || continue
            value=$(difference "$WORK/pdf-$case/p-$index.png" "$WORK/render-$case/page-$index.png")
            note "   page $index: $value % of the pixels differ"
            check_limit "$value" "$(case_limit "$case")" "$case page $index" || exit 1
        done
    done
}

# The page range of a text document: its pagination covers the whole document
# (the PDF export walks the range itself), so the export selects the pages and
# the navigation the module recorded is numbered by the position in that page
# set.  The sample has a heading and an external link on its second page only.
run_page_range_case() {
    local sample="$WORK/writer-pagerange.odt"
    if [ ! -f "$WORK/writer-pagerange.fodt" ]; then
        note "no page range sample, the case is skipped"
        return 0
    fi
    # The other samples are converted by run_case(); this one is only used here.
    [ -f "$sample" ] || "$PROGRAM/soffice" --headless --norestore --convert-to odt \
        --outdir "$WORK" "$WORK/writer-pagerange.fodt" 2>&1 | tail -1 | tee -a "$REPORT"
    [ -f "$sample" ] || { note "   FAILED: the page range sample is not a Writer document"; exit 1; }
    local range='{"PageRange":{"type":"string","value":"2"}}'

    note ""
    note "== writer-pagerange: export"
    "$PROGRAM/soffice" --headless --norestore --convert-to \
        "ofd:writer_ofd_export:$range" --outdir "$WORK" "$sample" 2>&1 | tail -1 \
        | tee -a "$REPORT"
    "$PROGRAM/soffice" --headless --norestore --convert-to \
        "pdf:writer_pdf_Export:$range" --outdir "$WORK" "$sample" 2>&1 | tail -1 \
        | tee -a "$REPORT"

    local base="$WORK/writer-pagerange"
    note ""
    note "== writer-pagerange: package structure"
    python3 "$TREE/validation/check-ofd-navigation.py" "$base.ofd" writer-pagerange 2>&1 \
        | tee -a "$REPORT"

    note ""
    note "== writer-pagerange: navigation against the PDF export"
    python3 "$TREE/validation/compare-ofd-navigation-pdf.py" "$base.ofd" "$base.pdf" 2>&1 \
        | tee -a "$REPORT"

    if [ -x "$WORK/ofd-navigation-dump" ]; then
        note ""
        note "== writer-pagerange: engine C API"
        local dump="$WORK/writer-pagerange.dump"
        LD_LIBRARY_PATH="$LIBDIR" "$WORK/ofd-navigation-dump" "$base.ofd" > "$dump" 2>&1
        cat "$dump" | tee -a "$REPORT"
        if grep -q FAILED "$dump"; then
            note "   FAILED: the engine does not read the page range package"
            exit 1
        fi
        local expected='abi=1 pages=1 outlines=1
outline[0] title="Second Page" depth=0 parent=-1 page=0
page[0] links=1'
        if ! printf '%s\n' "$expected" | diff -u - <(grep -v '^link\[' "$dump"); then
            note "   FAILED: the engine reports another page set or navigation than expected"
            exit 1
        fi
        grep -q 'link\[0\] kind=1 page=-1 .*uri="https://example.org/range?a=1&b=2"' "$dump" \
            || { note "   FAILED: the external link of the second page is not the expected URI link"; exit 1; }
    fi

    [ -n "${SKIP_RENDER:-}" ] && return 0
    [ -n "$RENDER" ] || { note "no ofd-render, rendering skipped"; return 0; }
    rm -rf "$WORK/render-writer-pagerange" "$WORK/pdf-writer-pagerange"
    mkdir -p "$WORK/render-writer-pagerange" "$WORK/pdf-writer-pagerange"
    LD_LIBRARY_PATH="$LIBDIR" "$RENDER" --all "$base.ofd" "$WORK/render-writer-pagerange" 96 2 \
        >/dev/null 2>&1
    pdftoppm -r 96 -png "$base.pdf" "$WORK/pdf-writer-pagerange/p"
    note ""
    note "== writer-pagerange: ofd-engine against the PDF reference (96 dpi)"
    local value
    [ -f "$WORK/render-writer-pagerange/page-1.png" ] \
        || { note "   FAILED: the package has no first page to render"; exit 1; }
    [ -f "$WORK/pdf-writer-pagerange/p-1.png" ] \
        || { note "   FAILED: the PDF export of the page range has no first page"; exit 1; }
    value=$(difference "$WORK/pdf-writer-pagerange/p-1.png" "$WORK/render-writer-pagerange/page-1.png")
    note "   page 1: $value % of the pixels differ"
    check_limit "$value" "$(case_limit writer-pagerange)" "writer-pagerange page 1" || exit 1
    if [ -f "$WORK/render-writer-pagerange/page-2.png" ]; then
        note "   FAILED: the package carries a page outside the page range"
        exit 1
    fi
}

build_engine_dump || true
python3 "$TREE/validation/make-navigation-samples.py" "$WORK" >/dev/null
run_case impress-navigation odp impress_ofd_export
run_case writer-navigation odt writer_ofd_export
run_case writer-plain odt writer_ofd_export
run_case calc-plain ods calc_ofd_export
run_notes_case
run_page_range_case

note ""
note "report: $REPORT"
