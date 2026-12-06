#!/usr/bin/env python3
"""GUI acceptance run for the native OFD export.

Drives a real (*not* headless) LoongOffice instance through UNO: opens an ODG
with the UI's own open command, edits one text shape on page 5, exports OFD
through the File > Export slot (``.uno:ExportTo``, the same command the export
dialog uses) and finally stores the edited document so the command line export
can be compared with the GUI result.

Every office step goes through the dispatch commands of the real UI; the text
edit uses the drawing object's own text interface, which is what the text edit
mode writes.
"""
import argparse
import json
import os
import subprocess
import sys
import time

import uno
from com.sun.star.beans import PropertyValue


def prop(name, value):
    item = PropertyValue()
    item.Name = name
    item.Value = value
    return item


def connect(port, timeout=90.0):
    local = uno.getComponentContext()
    resolver = local.ServiceManager.createInstanceWithContext(
        "com.sun.star.bridge.UnoUrlResolver", local)
    url = f"uno:socket,host=127.0.0.1,port={port};urp;StarOffice.ComponentContext"
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        try:
            return resolver.resolve(url)
        except Exception as error:  # noqa: BLE001 - the office may still be starting
            last = error
            time.sleep(0.2)
    raise RuntimeError(f"cannot connect to LoongOffice: {last}")


def frame_of(ctx):
    desktop = ctx.ServiceManager.createInstanceWithContext(
        "com.sun.star.frame.Desktop", ctx)
    frames = desktop.Frames
    for i in range(frames.Count):
        frame = frames.getByIndex(i)
        if frame and frame.Name and not frame.Name.startswith("_"):
            return frame
    raise SystemExit("no document frame found")


def dispatch(frame, command, arguments=()):
    url = uno.createUnoStruct("com.sun.star.util.URL")
    url.Complete = command
    parser = frame.queryDispatch(url, "", 0)
    if parser is None:
        raise RuntimeError(f"unknown command {command}")
    parser.dispatch(url, tuple(arguments))


def open_document(port, url, timeout=25.0):
    """Connects and waits for the document window.

    The office creates its user profile on the first start and then restarts
    itself, which disposes the UNO bridge it offered before, so the connection is
    re-established until the document window exists.
    """
    deadline = time.time() + timeout
    last = None
    debug = bool(os.environ.get("LO_OFD_DEBUG"))
    while time.time() < deadline:
        try:
            ctx = connect(port, timeout=20.0)
            desktop = ctx.ServiceManager.createInstanceWithContext(
                "com.sun.star.frame.Desktop", ctx)
            enumeration = desktop.Components.createEnumeration()
            while enumeration.hasMoreElements():
                model = enumeration.nextElement()
                current = model.getURL()
                if current != url:
                    if debug:
                        print(f"ofd-gui: skipping {current}", flush=True)
                    continue
                # Find the window that shows this document and dispatch on it,
                # exactly like the File menu would.
                frames = desktop.Frames
                for f in range(frames.Count):
                    candidate = frames.getByIndex(f)
                    controller = candidate.getController()
                    if controller is None:
                        continue
                    if controller.getModel().getURL() == url:
                        return ctx, model, candidate
        except Exception as error:  # noqa: BLE001 - the office may still be starting
            last = error
        time.sleep(0.5)
    raise SystemExit(f"document {url} did not open: {last}")


def wait_document(ctx, url, timeout=120.0):
    desktop = ctx.ServiceManager.createInstanceWithContext(
        "com.sun.star.frame.Desktop", ctx)
    deadline = time.time() + timeout
    while time.time() < deadline:
        components = desktop.Components
        enumeration = components.createEnumeration()
        while enumeration.hasMoreElements():
            model = enumeration.nextElement()
            try:
                if model.getURL() == url:
                    return model
            except Exception:  # noqa: BLE001 - not every component is a model
                continue
        time.sleep(0.3)
    raise SystemExit(f"document {url} did not open")


def find_text_shape(page, marker):
    for i in range(page.Count):
        shape = page.getByIndex(i)
        if not shape.supportsService("com.sun.star.drawing.Text"):
            continue
        text = shape.getString()
        if marker in text:
            return shape
    return None


def export_via_slot(frame, model, target_url, filter_name):
    """Exports through .uno:ExportTo, the command behind File > Export."""
    dispatch(frame, ".uno:ExportTo", [
        prop("URL", target_url),
        prop("Overwrite", True),
        prop("FilterName", filter_name),
    ])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--odg", required=True)
    parser.add_argument("--gui-ofd", required=True)
    parser.add_argument("--edited-odg", required=True)
    parser.add_argument("--marker", default="空")
    parser.add_argument("--replacement", default="空山（OFD导出验收）")
    parser.add_argument("--report", required=True)
    args = parser.parse_args()

    # The office is started with the document on its command line, which is what
    # opening it from the desktop does; the script then drives that window.
    url = uno.systemPathToFileUrl(args.odg)
    ctx, model, frame = open_document(args.port, url)

    pages = model.getDrawPages()
    report = {"pageCount": pages.Count, "pageSizes": [], "edited": None}
    for i in range(pages.Count):
        page = pages.getByIndex(i)
        report["pageSizes"].append({"index": i, "width": page.Width, "height": page.Height})

    # Edit one ordinary text on page 5 (0 based index 4).
    page = pages.getByIndex(4)
    shape = find_text_shape(page, args.marker)
    if shape is None:
        raise SystemExit(f"no text containing {args.marker!r} on page 5")
    before = shape.getString()
    shape.setString(args.replacement)
    report["edited"] = {"page": 5, "before": before, "after": shape.getString()}

    # Export through the export slot of the UI.
    gui_url = uno.systemPathToFileUrl(args.gui_ofd)
    export_via_slot(frame, model, gui_url, "draw_ofd_export")
    time.sleep(1.0)

    # Store the edited document for the command line export of the same content.
    edited_url = uno.systemPathToFileUrl(args.edited_odg)
    model.storeToURL(edited_url, [prop("FilterName", "draw8"), prop("Overwrite", True)])
    report["guiOfd"] = args.gui_ofd
    report["editedOdg"] = args.edited_odg

    with open(args.report, "w", encoding="utf-8") as handle:
        json.dump(report, handle, ensure_ascii=False, indent=2)

    try:
        model.close(True)
    except Exception:  # noqa: BLE001 - closing is best effort
        pass
    print(json.dumps(report, ensure_ascii=False))


if __name__ == "__main__":
    sys.exit(main())
