#!/usr/bin/env python3
"""Changes one text shape on a page of a Draw document and stores it.

The text is changed through com.sun.star.drawing.Text::setString, which is the
interface the text edit mode writes to.

    python3 edit-text.py <port> <input.odg> <output.odg> <page-index> <marker> <replacement>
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
    port, source, target, page_index, marker, replacement = sys.argv[1:7]
    local = uno.getComponentContext()
    resolver = local.ServiceManager.createInstanceWithContext(
        "com.sun.star.bridge.UnoUrlResolver", local)
    ctx = resolver.resolve(f"uno:socket,host=127.0.0.1,port={port};urp;StarOffice.ComponentContext")
    desktop = ctx.ServiceManager.createInstanceWithContext(
        "com.sun.star.frame.Desktop", ctx)
    model = desktop.loadComponentFromURL(uno.systemPathToFileUrl(source), "_blank", 0,
                                        (prop("Hidden", True),))
    page = model.getDrawPages().getByIndex(int(page_index))
    for index in range(page.Count):
        shape = page.getByIndex(index)
        if not shape.supportsService("com.sun.star.drawing.Text"):
            continue
        text = shape.getString()
        if marker in text:
            print(f"page {int(page_index) + 1} text before: {text}")
            shape.setString(replacement)
            print(f"page {int(page_index) + 1} text after:  {shape.getString()}")
            break
    else:
        raise SystemExit(f"no text containing {marker!r} on page {int(page_index) + 1}")
    model.storeToURL(uno.systemPathToFileUrl(target),
                     (prop("FilterName", "draw8"), prop("Overwrite", True)))
    model.close(True)
    print("stored", target)


if __name__ == "__main__":
    main()
