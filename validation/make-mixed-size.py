#!/usr/bin/env python3
"""Creates a Draw document whose pages have different paper sizes.

Used to verify that the OFD exporter writes the real page size into the
PhysicalBox of every page.  Run it against a headless office that offers a UNO
socket:

    python3 make-mixed-size.py <port> <output.odg>
"""
import sys

import uno
from com.sun.star.beans import PropertyValue
from com.sun.star.awt import Point, Size

PAGES = [(21000, 29700), (14800, 21000), (29700, 21000)]


def prop(name, value):
    item = PropertyValue()
    item.Name = name
    item.Value = value
    return item


def set_value(obj, name, value):
    obj.setPropertyValue(name, value)


def main():
    port, output = sys.argv[1], sys.argv[2]
    local = uno.getComponentContext()
    resolver = local.ServiceManager.createInstanceWithContext(
        "com.sun.star.bridge.UnoUrlResolver", local)
    ctx = resolver.resolve(f"uno:socket,host=127.0.0.1,port={port};urp;StarOffice.ComponentContext")
    desktop = ctx.ServiceManager.createInstanceWithContext(
        "com.sun.star.frame.Desktop", ctx)
    model = desktop.loadComponentFromURL("private:factory/sdraw", "_blank", 0,
                                        (prop("Hidden", True),))
    pages = model.getDrawPages()
    while pages.getCount() > 1:
        pages.remove(pages.getByIndex(pages.getCount() - 1))
    for index, (width, height) in enumerate(PAGES):
        if index:
            pages.insertNewByIndex(index)
        page = pages.getByIndex(index)
        set_value(page, "Width", width)
        set_value(page, "Height", height)

        text = model.createInstance("com.sun.star.drawing.TextShape")
        set_value(text, "Position", Point(1000, 1000))
        set_value(text, "Size", Size(9000, 4000))
        set_value(text, "String", f"Page {index + 1}: {width / 100} x {height / 100} mm")
        page.add(text)

        rect = model.createInstance("com.sun.star.drawing.RectangleShape")
        set_value(rect, "Position", Point(2000, 7000))
        set_value(rect, "Size", Size(6000, 4000))
        set_value(rect, "FillColor", 0x3366CC)
        page.add(rect)

    for index in range(pages.getCount()):
        page = pages.getByIndex(index)
        print("page", index, page.getPropertyValue("Width"), page.getPropertyValue("Height"),
              "shapes", page.getCount())
    model.storeToURL(uno.systemPathToFileUrl(output),
                     (prop("FilterName", "draw8"), prop("Overwrite", True)))
    model.close(True)
    print("wrote", output)


if __name__ == "__main__":
    main()
