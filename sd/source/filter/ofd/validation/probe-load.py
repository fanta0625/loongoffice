#!/usr/bin/env python3
"""Minimal UNO smoke test: connect, load a document, print the page count."""
import os
import sys
import time

import uno
from com.sun.star.beans import PropertyValue


def prop(name, value):
    item = PropertyValue()
    item.Name = name
    item.Value = value
    return item


def main():
    port = int(sys.argv[1])
    path = sys.argv[2]
    filter_name = sys.argv[3] if len(sys.argv) > 3 else "draw_ofd_import"
    local = uno.getComponentContext()
    resolver = local.ServiceManager.createInstanceWithContext(
        "com.sun.star.bridge.UnoUrlResolver", local)
    url = f"uno:socket,host=127.0.0.1,port={port};urp;StarOffice.ComponentContext"
    deadline = time.time() + 30
    context = None
    while time.time() < deadline:
        try:
            context = resolver.resolve(url)
            break
        except Exception:
            time.sleep(0.2)
    if context is None:
        print("connect failed", flush=True)
        return 1
    print("connected", flush=True)
    desktop = context.ServiceManager.createInstanceWithContext(
        "com.sun.star.frame.Desktop", context)
    print("desktop ok", flush=True)
    started = time.time()
    doc = desktop.loadComponentFromURL(uno.systemPathToFileUrl(os.path.abspath(path)),
                                       "_blank", 0, (
                                           prop("FilterName", filter_name),
                                           prop("Hidden", False),
                                       ))
    print(f"loaded in {time.time() - started:.3f}s", flush=True)
    if doc is None:
        return 1
    pages = doc.getDrawPages()
    print("pages", pages.getCount(), flush=True)
    controller = doc.getCurrentController()
    print("controller", controller is not None, "readonly", doc.isReadOnly(), flush=True)
    doc.close(True)
    print("closed", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
