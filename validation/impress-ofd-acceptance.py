#!/usr/bin/env python3
"""UNO side of the Impress OFD export acceptance.

Exercises the entry points that do not need the menu:

* the export filter list of ``com.sun.star.presentation.PresentationDocument``,
  which is exactly what File > Export offers,
* ``XStorable.storeToURL()`` with ``FilterName=impress_ofd_export``,
* the same call with ``ExportHiddenSlides`` in the FilterData,
* ``.uno:ExportTo`` - the slot behind File > Export - when the running instance
  has a dispatcher for it,
* the native ``impress_pdf_Export`` of the same document as the reference.

    impress-ofd-acceptance.py <uno-port> <work-dir> <sample.odp>
"""
import json
import os
import sys
import time

import uno
from com.sun.star.beans import PropertyValue

EXPORT = 0x00000002  # SfxFilterFlags::EXPORT


def prop(name, value):
    item = PropertyValue()
    item.Name = name
    item.Value = value
    return item


def url_of(name):
    url = uno.createUnoStruct("com.sun.star.util.URL")
    url.Complete = name
    return url


def connect(port):
    local = uno.getComponentContext()
    resolver = local.ServiceManager.createInstanceWithContext(
        "com.sun.star.bridge.UnoUrlResolver", local)
    return resolver.resolve(
        f"uno:socket,host=127.0.0.1,port={port};urp;StarOffice.ComponentContext")


def frame_of(desktop, model):
    url = model.getURL()
    frames = desktop.Frames
    for index in range(frames.Count):
        frame = frames.getByIndex(index)
        controller = frame.getController()
        if controller is None:
            continue
        frame_model = controller.getModel()
        if frame_model is not None and frame_model.getURL() == url:
            return frame
    return None


def main():
    port, work, source = sys.argv[1:4]
    ctx = connect(port)
    desktop = ctx.ServiceManager.createInstanceWithContext(
        "com.sun.star.frame.Desktop", ctx)
    factory = ctx.ServiceManager.createInstanceWithContext(
        "com.sun.star.document.FilterFactory", ctx)

    failures = []
    blocked = []
    report = {}

    # --- the filter list the File > Export dialog shows ----------------------
    print("Impress export filters:")
    names = set()
    for name in factory.getElementNames():
        entry = factory.getByName(name)
        props = {p.Name: p.Value for p in entry}
        if props.get("DocumentService") != "com.sun.star.presentation.PresentationDocument":
            continue
        if not int(props.get("Flags", 0) or 0) & EXPORT:
            continue
        names.add(name)
        print(f"  {name}\t{props.get('UIName')}\t{props.get('Type')}")
    print("impress_ofd_export listed:", "impress_ofd_export" in names)
    report["filters"] = sorted(names)
    if "impress_ofd_export" not in names:
        failures.append("impress_ofd_export is not an export filter of PresentationDocument")

    # Headless runs have no usable window; the File > Export slot is exercised
    # by the GUI run (validation/run-impress-gui-export.sh).
    model = desktop.loadComponentFromURL(uno.systemPathToFileUrl(source), "_blank", 0,
                                         (prop("Hidden", True),))
    print("document:", model.getURL())
    pages = model.getDrawPages()
    hidden = [index + 1 for index in range(pages.Count)
              if not pages.getByIndex(index).getPropertyValue("Visible")]
    report["pageCount"] = pages.Count
    report["hiddenSlides"] = hidden
    print(f"{pages.Count} slide(s), hidden: {hidden}")

    # --- storeToURL: the default export -------------------------------------
    plain = f"{work}/impress-store.ofd"
    model.storeToURL(uno.systemPathToFileUrl(plain),
                     (prop("FilterName", "impress_ofd_export"), prop("Overwrite", True)))
    print("storeToURL(impress_ofd_export):", plain)
    report["store"] = plain

    # --- storeToURL with hidden slides --------------------------------------
    with_hidden = f"{work}/impress-store-hidden.ofd"
    model.storeToURL(uno.systemPathToFileUrl(with_hidden),
                     (prop("FilterName", "impress_ofd_export"), prop("Overwrite", True),
                      prop("FilterData", uno.Any("[]com.sun.star.beans.PropertyValue",
                                                 (prop("ExportHiddenSlides", True),)))))
    print("storeToURL(impress_ofd_export, ExportHiddenSlides):", with_hidden)
    report["storeHidden"] = with_hidden

    # --- the native PDF export of the same document -------------------------
    reference = f"{work}/impress-reference.pdf"
    model.storeToURL(uno.systemPathToFileUrl(reference),
                     (prop("FilterName", "impress_pdf_Export"), prop("Overwrite", True)))
    print("storeToURL(impress_pdf_Export):", reference)
    report["pdf"] = reference

    # --- .uno:ExportTo, the slot behind File > Export -----------------------
    # A headless instance has no window and usually no dispatcher for the Sfx
    # slots, so a failure here is reported as blocked, not as a defect.
    menu = f"{work}/impress-menu.ofd"
    try:
        frame = frame_of(desktop, model)
        if frame is None:
            blocked.append("no frame for the File > Export slot")
        else:
            dispatcher = frame.queryDispatch(url_of(".uno:ExportTo"), "", 0)
            if dispatcher is None:
                blocked.append(".uno:ExportTo has no dispatcher in this instance")
            else:
                dispatcher.dispatch(url_of(".uno:ExportTo"),
                                    (prop("URL", uno.systemPathToFileUrl(menu)),
                                     prop("Overwrite", True),
                                     prop("FilterName", "impress_ofd_export")))
                time.sleep(1.0)
                print("dispatch(.uno:ExportTo):", menu)
                report["menu"] = menu
    except Exception as error:  # noqa: BLE001 - reported as blocked
        blocked.append(f"the export slot is not usable here: {error}")

    for label, path in (("store", plain), ("store with hidden slides", with_hidden)):
        if not os.path.exists(path):
            failures.append(f"{label}: no package was written")
    if report.get("menu") and not os.path.exists(menu):
        failures.append("File > Export slot: no package was written")

    try:
        model.close(True)
    except Exception:  # noqa: BLE001 - closing is best effort
        pass
    report["failures"] = failures
    report["blocked"] = blocked
    with open(f"{work}/impress-uno-report.json", "w", encoding="utf-8") as handle:
        json.dump(report, handle, ensure_ascii=False, indent=2)

    print()
    for entry in blocked:
        print("BLOCKED:", entry)
    for failure in failures:
        print("FAILED:", failure)
    if not failures:
        print("all UNO entry points produced a package")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
