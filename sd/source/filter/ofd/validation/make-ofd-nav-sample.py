"""Adds a document outline to the deferred OFD edit sample.

The engine reports navigation entries from `<ofd:Outlines>` in Document.xml. An
entry is an `<ofd:Outline>` element whose `Title` attribute becomes the entry
text and whose `<ofd:Actions>/<ofd:Action><ofd:Goto><ofd:Dest PageID="...">`
child names the target page. Nested entries live in an `<ofd:Outlines>` child,
which is also where the reported depth comes from.

The sample is derived from the checked-in `deferred-edit.ofd`, so page content,
page IDs (1, 140, 239, 373) and page count stay the same and can be used
directly by the save tests:

    Cover          -> page 1 (ID 1)
    Chapter 1      -> page 2 (ID 140)
      Section 1.1  -> page 3 (ID 239)
    Appendix       -> page 4 (ID 373)

The output is deterministic: fixed timestamps and sorted entries, so
regenerating it does not produce binary churn.

    python3 sd/source/filter/ofd/validation/make-ofd-nav-sample.py [OUTPUT]

`SOURCE` can be set to the input sample, it defaults to the checked-in
`sd/qa/unit/data/ofd/deferred-edit.ofd`.
"""

import os
import sys
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

EPOCH = (2020, 1, 1, 0, 0, 0)

HERE = os.path.dirname(os.path.abspath(__file__))
SOURCE = os.environ.get(
    "SOURCE", os.path.join(HERE, "..", "..", "..", "..", "qa", "unit", "data", "ofd",
                           "deferred-edit.ofd"))
DEFAULT_OUTPUT = os.path.join(HERE, "..", "..", "..", "..", "qa", "unit", "data", "ofd",
                              "deferred-edit-nav.ofd")


def outline(title, page_id, children="", depth=0):
    """One outline entry with a Goto target, indented by its depth."""
    target = (f'<ofd:Actions><ofd:Action Event="Click"><ofd:Goto>'
              f'<ofd:Dest PageID="{page_id}" Type="Fit"/></ofd:Goto></ofd:Action>'
              f'</ofd:Actions>')
    nested = f'<ofd:Outlines>{children}</ofd:Outlines>' if children else ""
    return (f'<ofd:Outline Title="{title}">{target}{nested}</ofd:Outline>')


def outlines():
    section = outline("Section 1.1", "239")
    chapter = outline("Chapter 1", "140", section)
    return (f'<ofd:Outlines>{outline("Cover", "1")}{chapter}'
            f'{outline("Appendix", "373")}</ofd:Outlines>')


def entry(name):
    info = ZipInfo(name, EPOCH)
    info.compress_type = ZIP_DEFLATED
    info.external_attr = 0o644 << 16
    return info


def build(source, output):
    with ZipFile(source) as archive:
        names = sorted(archive.namelist())
        parts = {name: archive.read(name) for name in names}
    document_path = "Doc_0/Document.xml"
    document = parts[document_path].decode("utf-8")
    if "<ofd:Outlines>" in document:
        raise SystemExit(f"{source} already carries an outline")
    if "</ofd:Pages>" not in document:
        raise SystemExit(f"{source} has no page list")
    document = document.replace("</ofd:Pages>", "</ofd:Pages>" + outlines(), 1)
    parts[document_path] = document.encode("utf-8")
    with ZipFile(output, "w", ZIP_DEFLATED) as archive:
        for name in names:
            archive.writestr(entry(name), parts[name])
    print("wrote", output)


if __name__ == "__main__":
    build(SOURCE, sys.argv[1] if len(sys.argv) > 1 else DEFAULT_OUTPUT)
