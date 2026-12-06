#!/usr/bin/env python3
"""Exports an OFD reading session that still holds reader preview pages.

Opens an OFD with the native reader (environment LOONGOFFICE_NATIVE_OFD=1), edits
one text on page 5 and exports OFD again through the export filter.  The other
pages must come out complete even though they still show the reader preview when
the export starts.

    python3 ofd-reading-export.py <port> <input.ofd> <output.ofd> [marker] [replacement]
"""
import sys

import uno
from com.sun.star.beans import PropertyValue


def prop(name, value):
    item = PropertyValue()
    item.Name = name
    item.Value = value
    return item


def main():
    port, source, target = sys.argv[1], sys.argv[2], sys.argv[3]
    marker = sys.argv[4] if len(sys.argv) > 4 else "空"
    replacement = sys.argv[5] if len(sys.argv) > 5 else "空山（已修改）"

    local = uno.getComponentContext()
    resolver = local.ServiceManager.createInstanceWithContext(
        "com.sun.star.bridge.UnoUrlResolver", local)
    ctx = resolver.resolve(f"uno:socket,host=127.0.0.1,port={port};urp;StarOffice.ComponentContext")
    desktop = ctx.ServiceManager.createInstanceWithContext(
        "com.sun.star.frame.Desktop", ctx)
    url = uno.systemPathToFileUrl(source)
    model = desktop.loadComponentFromURL(url, "_blank", 0, (prop("Hidden", True),))
    pages = model.getDrawPages()
    print("pages", pages.Count, flush=True)
    page = pages.getByIndex(4)
    edited = 0
    for i in range(page.Count):
        shape = page.getByIndex(i)
        if shape.supportsService("com.sun.star.drawing.Text") and marker in shape.getString():
            print("page 5 text before:", shape.getString(), flush=True)
            shape.setString(replacement)
            edited += 1
            break
    if not edited:
        raise SystemExit("no matching text found on page 5")
    model.storeToURL(uno.systemPathToFileUrl(target),
                     (prop("FilterName", "draw_ofd_export"), prop("Overwrite", True)))
    print("exported", target, flush=True)
    model.close(True)


if __name__ == "__main__":
    main()
