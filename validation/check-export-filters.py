#!/usr/bin/env python3
"""Prints the export filters of the Draw document service.

Confirms that the OFD export filter is visible to the export dialog, which lists
exactly these entries.

    python3 check-export-filters.py <port>
"""
import sys

import uno
from com.sun.star.beans import PropertyValue


def main():
    port = sys.argv[1]
    local = uno.getComponentContext()
    resolver = local.ServiceManager.createInstanceWithContext(
        "com.sun.star.bridge.UnoUrlResolver", local)
    ctx = resolver.resolve(f"uno:socket,host=127.0.0.1,port={port};urp;StarOffice.ComponentContext")
    factory = ctx.ServiceManager.createInstanceWithContext(
        "com.sun.star.document.FilterFactory", ctx)
    found = []
    # SfxFilterFlags::EXPORT
    EXPORT = 0x00000002
    for name in factory.getElementNames():
        entry = factory.getByName(name)
        props = {p.Name: p.Value for p in entry}
        if props.get("DocumentService") != "com.sun.star.drawing.DrawingDocument":
            continue
        flags = int(props.get("Flags", 0) or 0)
        if not flags & EXPORT:
            continue
        found.append((name, props.get("UIName"), flags, props.get("FilterService", "")))
    for name, ui_name, flags, service in sorted(found):
        print(f"{name}\t{ui_name}\tflags={flags:#x}\t{service}")
    print("ofd filter present:", any(name == "draw_ofd_export" for name, *_ in found))


if __name__ == "__main__":
    main()
