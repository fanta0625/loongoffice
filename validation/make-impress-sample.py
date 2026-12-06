#!/usr/bin/env python3
"""Builds the Impress sample for the native OFD export acceptance.

The document has what an Impress export has to handle:

* three master pages with different backgrounds (plain, dark, coloured) and,
  on the second one, a decorated background object,
* page level background overrides on two slides,
* one hidden slide in the middle of the deck,
* a different page size per slide (the OFD PhysicalBox has to follow),
* text, vector shapes (rectangle, ellipse, polygon, line, text on a curve is
  left out), a gradient filled shape and an embedded raster image,
* a speaker note with a marker, which must not reach the OFD output.

Every slide carries a ``SLIDE-<n>`` marker in its text so that the checker can
verify the order and the content of the pages.

    make-impress-sample.py <uno-port> <output.odp>
"""
import struct
import sys
import zlib

import uno
from com.sun.star.awt import Point, Size
from com.sun.star.beans import PropertyValue

# Numeric values of com.sun.star.drawing.FillStyle / LineStyle: the enums are
# only importable once the office is up.
FILL_NONE, FILL_SOLID, FILL_GRADIENT = 0, 1, 2
LINE_NONE, LINE_SOLID = 0, 1

# 16:9 slides, one A4 portrait slide and one small square slide.
SIZES = [
    (28000, 15750),
    (28000, 15750),
    (28000, 15750),
    (28000, 15750),
    (28000, 15750),
    (28000, 15750),
    (21000, 29700),
    (20000, 12000),
]

# Slide index -> master index.
MASTERS = [0, 0, 0, 0, 1, 1, 1, 2]

# Marker of the hidden slide (0 based index).
HIDDEN_SLIDE = 6


def prop(name, value):
    item = PropertyValue()
    item.Name = name
    item.Value = value
    return item


def connect(port, timeout=90.0):
    """Connects, retrying while the office is still finishing its startup."""
    import time

    local = uno.getComponentContext()
    resolver = local.ServiceManager.createInstanceWithContext(
        "com.sun.star.bridge.UnoUrlResolver", local)
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        try:
            return resolver.resolve(
                f"uno:socket,host=127.0.0.1,port={port};urp;StarOffice.ComponentContext")
        except Exception as error:  # noqa: BLE001 - the office may still be starting
            last = error
            time.sleep(0.5)
    raise RuntimeError(f"cannot connect to the office: {last}")


def write_png(path, width, height):
    """Writes a small RGB gradient PNG without any image library."""
    rows = bytearray()
    for y in range(height):
        rows.append(0)  # filter type of the row
        for x in range(width):
            rows.append(40 + x * 200 // width)
            rows.append(60 + y * 180 // height)
            rows.append(180)
    def chunk(kind, data):
        body = kind + data
        return (struct.pack(">I", len(data)) + body
                + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF))
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    with open(path, "wb") as handle:
        handle.write(b"\x89PNG\r\n\x1a\n")
        handle.write(chunk(b"IHDR", header))
        handle.write(chunk(b"IDAT", zlib.compress(bytes(rows), 9)))
        handle.write(chunk(b"IEND", b""))


def set_background(page, fill_style, color=None):
    background = page.getPropertyValue("Background")
    background.setPropertyValue("FillStyle", fill_style)
    if color is not None:
        background.setPropertyValue("FillColor", color)
    page.setPropertyValue("Background", background)


def add_text(doc, page, text, x, y, width, height, size=24, color=0x000000,
             bold=False, align=None):
    shape = doc.createInstance("com.sun.star.drawing.TextShape")
    shape.setPosition(Point(x, y))
    shape.setSize(Size(width, height))
    page.add(shape)
    shape.setString(text)
    shape.setPropertyValue("CharHeight", float(size))
    shape.setPropertyValue("CharColor", color)
    shape.setPropertyValue("CharWeight", 150.0 if bold else 100.0)
    if align is not None:
        shape.setPropertyValue("TextHorizontalAdjust", align)
    return shape


def add_rect(doc, page, x, y, width, height, fill, line=None, gradient=False):
    shape = doc.createInstance("com.sun.star.drawing.RectangleShape")
    shape.setPosition(Point(x, y))
    shape.setSize(Size(width, height))
    page.add(shape)
    if gradient:
        shape.setPropertyValue("FillStyle", FILL_GRADIENT)
        gradient_struct = shape.getPropertyValue("FillGradient")
        gradient_struct.StartColor = 0x3060C0
        gradient_struct.EndColor = 0x00C0A0
        gradient_struct.Style = 0
        gradient_struct.Angle = 600
        shape.setPropertyValue("FillGradient", gradient_struct)
    else:
        shape.setPropertyValue("FillStyle", FILL_SOLID)
        shape.setPropertyValue("FillColor", fill)
    if line is None:
        shape.setPropertyValue("LineStyle", LINE_NONE)
    else:
        shape.setPropertyValue("LineStyle", LINE_SOLID)
        shape.setPropertyValue("LineColor", line)
        shape.setPropertyValue("LineWidth", 40)
    return shape


def add_ellipse(doc, page, x, y, width, height, fill, line=None):
    shape = doc.createInstance("com.sun.star.drawing.EllipseShape")
    shape.setPosition(Point(x, y))
    shape.setSize(Size(width, height))
    page.add(shape)
    shape.setPropertyValue("FillStyle", FILL_SOLID)
    shape.setPropertyValue("FillColor", fill)
    if line is None:
        shape.setPropertyValue("LineStyle", LINE_NONE)
    else:
        shape.setPropertyValue("LineStyle", LINE_SOLID)
        shape.setPropertyValue("LineColor", line)
        shape.setPropertyValue("LineWidth", 60)
    return shape


def add_polygon(doc, page, points, fill, line):
    shape = doc.createInstance("com.sun.star.drawing.PolyPolygonShape")
    shape.setPosition(Point(0, 0))
    shape.setSize(Size(28000, 15750))
    page.add(shape)
    shape.setPropertyValue("PolyPolygon", (tuple(Point(x, y) for x, y in points),))
    shape.setPropertyValue("FillStyle", FILL_SOLID)
    shape.setPropertyValue("FillColor", fill)
    shape.setPropertyValue("LineStyle", LINE_SOLID)
    shape.setPropertyValue("LineColor", line)
    shape.setPropertyValue("LineWidth", 30)
    return shape


def add_line(doc, page, start, end, color, width=40):
    shape = doc.createInstance("com.sun.star.drawing.LineShape")
    shape.setPosition(Point(*start))
    shape.setSize(Size(abs(end[0] - start[0]), abs(end[1] - start[1])))
    page.add(shape)
    shape.setPropertyValue("LineStyle", LINE_SOLID)
    shape.setPropertyValue("LineColor", color)
    shape.setPropertyValue("LineWidth", width)
    return shape


def add_image(doc, ctx, page, path, x, y, width, height):
    provider = ctx.ServiceManager.createInstanceWithContext(
        "com.sun.star.graphic.GraphicProvider", ctx)
    graphic = provider.queryGraphic((prop("URL", uno.systemPathToFileUrl(path)),))
    shape = doc.createInstance("com.sun.star.drawing.GraphicObjectShape")
    shape.setPosition(Point(x, y))
    shape.setSize(Size(width, height))
    page.add(shape)
    shape.setPropertyValue("Graphic", graphic)
    return shape


def add_master_text(doc, master, text, x, y, size, color):
    add_text(doc, master, text, x, y, 12000, 2000, size=size, color=color)


def create_master(doc, index):
    masters = doc.getMasterPages()
    if index < masters.getCount():
        master = masters.getByIndex(index)
    else:
        master = masters.insertNewByIndex(masters.getCount())
    master.setPropertyValue("Name", f"OFD-Master-{index + 1}")
    if index == 0:
        # Plain white background, dark footer band drawn as an object.
        set_background(master, FILL_SOLID, 0xFFFFFF)
        add_master_text(doc, master, "OFD 验收 · Master 1", 1200, 13800, 12, 0x606060)
    elif index == 1:
        # Dark master with white text and a coloured bar object.
        set_background(master, FILL_SOLID, 0x1E2A44)
        add_rect(doc, master, 0, 0, 28000, 900, 0xE8B04B)
        add_master_text(doc, master, "OFD 验收 · Master 2", 1200, 13800, 12, 0xFFFFFF)
    else:
        # Coloured master, used by the last slide only.
        set_background(master, FILL_SOLID, 0xE8F4E2)
        add_rect(doc, master, 0, 11400, 20000, 600, 0x2E7D32)
    return master


def main():
    port, target = sys.argv[1], sys.argv[2]
    # The first start of a fresh profile restarts the office and disposes the
    # bridge that was offered before, so the whole run is retried once.
    try:
        return create(port, target)
    except Exception as error:  # noqa: BLE001 - see above
        print(f"retrying after: {error}", flush=True)
        import time
        time.sleep(5)
        return create(port, target)


def create(port, target):
    ctx = connect(port)
    desktop = ctx.ServiceManager.createInstanceWithContext(
        "com.sun.star.frame.Desktop", ctx)
    doc = desktop.loadComponentFromURL("private:factory/simpress", "_blank", 0,
                                       (prop("Hidden", True),))

    image_path = target + ".png"
    write_png(image_path, 160, 120)

    masters = [create_master(doc, index) for index in range(3)]

    pages = doc.getDrawPages()
    while pages.getCount() < len(SIZES):
        pages.insertNewByIndex(pages.getCount())

    for index, (width, height) in enumerate(SIZES):
        page = pages.getByIndex(index)
        page.Width = width
        page.Height = height
        page.setPropertyValue("MasterPage", masters[MASTERS[index]])
        page.setPropertyValue("Name", f"Slide {index + 1}")

    # --- slide 1: title slide on the plain master ---------------------------
    page = pages.getByIndex(0)
    add_text(doc, page, "SLIDE-1 OFD Impress 导出验收", 2000, 4500, 24000, 3000,
             size=40, bold=True)
    add_text(doc, page, "多母版 / 页面背景 / 隐藏页 / 矢量图 / 图片", 2000, 7600, 24000, 2000,
             size=18)

    # --- slide 2: bullets plus plain vector shapes --------------------------
    page = pages.getByIndex(1)
    add_text(doc, page, "SLIDE-2\n• 第一项：文字对象\n• 第二项：矩形与椭圆\n• 第三项：折线",
             1600, 1400, 18000, 8000, size=22)
    add_rect(doc, page, 1600, 10500, 7000, 3000, 0xC8DCF0, 0x30507A)
    add_ellipse(doc, page, 9500, 10500, 7000, 3000, 0xF0D8C8, 0x7A5030)
    add_line(doc, page, (17500, 10500), (25000, 13500), 0x30507A, 60)

    # --- slide 3: page level background override ----------------------------
    page = pages.getByIndex(2)
    set_background(page, FILL_SOLID, 0xFFF4C2)
    add_text(doc, page, "SLIDE-3 页面级背景", 2000, 2000, 24000, 3000, size=32, bold=True)
    add_polygon(doc, page, [(2000, 9000), (9000, 6000), (16000, 12000), (4000, 13000)],
                0x88C0E0, 0x204060)

    # --- slide 4: image, gradient and lines ---------------------------------
    page = pages.getByIndex(3)
    add_text(doc, page, "SLIDE-4 图片与渐变", 2000, 1200, 24000, 2000, size=28, bold=True)
    add_image(doc, ctx, page, image_path, 2000, 4000, 9000, 6700)
    add_rect(doc, page, 13000, 4000, 12000, 4000, None, 0x204060, gradient=True)
    add_line(doc, page, (13000, 9000), (25000, 9000), 0x000000, 40)
    add_line(doc, page, (13000, 9800), (25000, 9800), 0x000000, 100)

    # --- slide 5: dark master, light text -----------------------------------
    page = pages.getByIndex(4)
    add_text(doc, page, "SLIDE-5 深色母版", 2000, 2200, 24000, 3000, size=32, bold=True,
             color=0xFFFFFF)
    add_text(doc, page, "母版背景与母版上的色带必须出现在 OFD 里", 2000, 6000, 24000, 3000,
             size=20, color=0xFFFFFF)
    add_rect(doc, page, 2000, 10000, 10000, 3500, 0xE8B04B, 0x000000)

    # --- slide 6: dark master, vector shapes --------------------------------
    page = pages.getByIndex(5)
    add_text(doc, page, "SLIDE-6 矢量图形", 2000, 1500, 24000, 2000, size=28, bold=True,
             color=0xFFFFFF)
    for i in range(4):
        add_rect(doc, page, 2500 + i * 6000, 4500, 4500, 4500, 0x30507A + i * 0x101010,
                 0xFFFFFF)
    add_ellipse(doc, page, 2500, 10500, 6000, 3000, 0x60A0D0, 0xFFFFFF)

    # --- slide 7: hidden slide on the dark master ---------------------------
    page = pages.getByIndex(HIDDEN_SLIDE)
    add_text(doc, page, "SLIDE-7 隐藏页", 2000, 2200, 24000, 3000, size=32, bold=True,
             color=0xFFFFFF)
    add_rect(doc, page, 2000, 7000, 12000, 4000, 0xE04040, 0xFFFFFF)
    page.setPropertyValue("Visible", False)

    # --- slide 8: coloured master, own page size ----------------------------
    page = pages.getByIndex(7)
    set_background(page, FILL_SOLID, 0xFDFDF0)
    add_text(doc, page, "SLIDE-8 自定义页面尺寸", 1200, 1200, 17600, 2500, size=26, bold=True)
    add_rect(doc, page, 1200, 5000, 8000, 3500, 0x2E7D32, 0x000000)
    add_ellipse(doc, page, 10500, 5000, 8000, 3500, 0xC8E6C9, 0x2E7D32)

    # --- speaker note that must stay out of the OFD output ------------------
    notes = pages.getByIndex(1).getNotesPage()
    note = doc.createInstance("com.sun.star.drawing.TextShape")
    note.setPosition(Point(2000, 2000))
    note.setSize(Size(14000, 3000))
    notes.add(note)
    note.setString("NOTES-MARKER-2 演讲者备注")

    doc.storeToURL(uno.systemPathToFileUrl(target),
                   (prop("FilterName", "impress8"), prop("Overwrite", True)))
    print(f"wrote {target}: {pages.getCount()} slide(s), "
          f"{doc.getMasterPages().getCount()} master page(s), "
          f"hidden slide {HIDDEN_SLIDE + 1}")
    doc.close(True)


if __name__ == "__main__":
    sys.exit(main())
