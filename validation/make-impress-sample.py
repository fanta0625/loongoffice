#!/usr/bin/env python3
"""Builds the Impress sample for the native OFD export acceptance.

The document has what a presentation export has to handle:

* three master pages with different background colours and a decorative
  background object on two of them,
* page level background overrides on two slides,
* one hidden slide in the middle of the deck,
* a different page size for the slides of the third master,
* text, vector shapes (rectangle, ellipse, polygon, line), a gradient filled
  shape and an embedded raster image,
* a speaker note with a marker, which must not reach the OFD output.

Every slide carries a ``SLIDE-<n>`` marker in its text so that the checker can
verify the order and the content of the pages.

The backgrounds are written into the ODF styles directly: the master page
background of a presentation is the ``drawing-page-properties`` of the master's
drawing page style, and the UNO property write path does not carry the colour.

    make-impress-sample.py <uno-port> <output.odp>
"""
import re
import struct
import sys
import zipfile
import zlib

import uno
from com.sun.star.awt import Point, Size
from com.sun.star.beans import PropertyValue

# Numeric values of com.sun.star.drawing.FillStyle / LineStyle: the enums are
# only importable once the office is up.
FILL_NONE, FILL_SOLID, FILL_GRADIENT = 0, 1, 2
LINE_NONE, LINE_SOLID = 0, 1

# Slide index -> master index.
MASTERS = [0, 0, 0, 0, 1, 1, 1, 2]
# Paper size of the slides of a master, in 1/100 mm (0 = keep the document size).
MASTER_SIZES = [(0, 0), (28000, 15750), (20000, 12000)]
# Background of a master page, as #rrggbb, or None for "no fill".
MASTER_BACKGROUND = ["#FFFFFF", "#1E2A44", "#E8F4E2"]
# Page level background overrides: slide index -> colour.
PAGE_BACKGROUND = {2: "#FFF4C2", 7: "#FDFDF0"}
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


def add_text(doc, page, text, x, y, width, height, size=24, color=0x000000, bold=False):
    shape = doc.createInstance("com.sun.star.drawing.TextShape")
    shape.setPosition(Point(x, y))
    shape.setSize(Size(width, height))
    page.add(shape)
    shape.setString(text)
    shape.setPropertyValue("CharHeight", float(size))
    shape.setPropertyValue("CharColor", color)
    shape.setPropertyValue("CharWeight", 150.0 if bold else 100.0)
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


def create_master(doc, index):
    masters = doc.getMasterPages()
    if index == 0:
        master = masters.getByIndex(0)
    else:
        master = masters.insertNewByIndex(masters.getCount())
        width, height = MASTER_SIZES[index]
        if width:
            master.Width = width
            master.Height = height
        if index == 1:
            # Decorative background object of the dark master.
            bar = doc.createInstance("com.sun.star.drawing.RectangleShape")
            bar.setPosition(Point(0, 0))
            bar.setSize(Size(width, 900))
            master.add(bar)
            bar.setPropertyValue("FillStyle", FILL_SOLID)
            bar.setPropertyValue("FillColor", 0xE8B04B)
            bar.setPropertyValue("LineStyle", LINE_NONE)
        elif index == 2:
            bar = doc.createInstance("com.sun.star.drawing.RectangleShape")
            bar.setPosition(Point(0, 10200))
            bar.setSize(Size(width, 600))
            master.add(bar)
            bar.setPropertyValue("FillStyle", FILL_SOLID)
            bar.setPropertyValue("FillColor", 0x2E7D32)
            bar.setPropertyValue("LineStyle", LINE_NONE)
    return master


def create(port, target):
    ctx = connect(port)
    desktop = ctx.ServiceManager.createInstanceWithContext(
        "com.sun.star.frame.Desktop", ctx)
    doc = desktop.loadComponentFromURL("private:factory/simpress", "_blank", 0,
                                       (prop("Hidden", True),))

    image_path = target + ".png"
    write_png(image_path, 160, 120)

    masters = [create_master(doc, index) for index in range(3)]
    target_type = uno.getTypeByName("com.sun.star.drawing.XMasterPageTarget")

    pages = doc.getDrawPages()
    while pages.getCount() < len(MASTERS):
        pages.insertNewByIndex(pages.getCount())

    for index in range(len(MASTERS)):
        page = pages.getByIndex(index)
        page.queryInterface(target_type).setMasterPage(masters[MASTERS[index]])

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
    add_text(doc, page, "SLIDE-3 页面级背景", 2000, 2000, 24000, 3000, size=32, bold=True)
    # Rotated rectangle: the OFD path has to carry the rotation as a matrix.
    turn = add_rect(doc, page, 6000, 9000, 9000, 3500, 0x88C0E0, 0x204060)
    turn.setPropertyValue("RotateAngle", 2000)
    add_ellipse(doc, page, 18000, 8000, 6000, 4500, 0xC8E6C9, 0x2E7D32)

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
    apply_backgrounds(target)
    write_manifest(target)


def write_manifest(path):
    """Writes what the checker has to expect: page order and page sizes.

    The PDF export uses the print area of the document as the size of every
    page, so the slide sizes of the masters are the only reference for the
    PhysicalBox of an OFD page.
    """
    import json

    page_size = (280.0, 157.5)
    entries = []
    for index in range(len(MASTERS)):
        width, height = MASTER_SIZES[MASTERS[index]]
        if not width:
            width, height = page_size
        else:
            width, height = width / 100.0, height / 100.0
        entries.append({"slide": index + 1, "marker": index + 1,
                        "width": width, "height": height,
                        "hidden": index == HIDDEN_SLIDE})
    manifest = {
        "document": path,
        "pages": [entry for entry in entries if not entry["hidden"]],
        "hiddenSlides": [entry["marker"] for entry in entries if entry["hidden"]],
    }
    with open(path + ".json", "w", encoding="utf-8") as handle:
        json.dump(manifest, handle, ensure_ascii=False, indent=2)
    print(f"wrote {path}.json: {len(manifest['pages'])} exported page(s), "
          f"hidden {manifest['hiddenSlides']}")


def drawing_page_style(content, name):
    match = re.search(r'<style:style style:name="%s"[^>]*style:family="drawing-page"[^>]*>'
                      r'.*?</style:style>' % re.escape(name), content, re.S)
    return match.group(0) if match else None


def set_fill(style_xml, color):
    """Gives a drawing-page style a solid fill of the given colour."""
    properties = re.search(r'<style:drawing-page-properties[^>]*/?>', style_xml)
    if properties is None:
        return style_xml
    tag = properties.group(0)
    if color:
        replacement = re.sub(r'\s*draw:fill="[^"]*"', '', tag)
        replacement = re.sub(r'\s*draw:fill-color="[^"]*"', '', replacement)
        replacement = replacement.replace(
            '<style:drawing-page-properties',
            f'<style:drawing-page-properties draw:fill="solid" draw:fill-color="{color}"', 1)
    else:
        replacement = re.sub(r'\s*draw:fill-color="[^"]*"', '', tag)
        replacement = re.sub(r'\s*draw:fill="[^"]*"', '', replacement)
        replacement = replacement.replace(
            '<style:drawing-page-properties',
            '<style:drawing-page-properties draw:fill="none"', 1)
    return style_xml.replace(tag, replacement, 1)


def apply_backgrounds(path):
    """Writes the master and page backgrounds into the ODF styles.

    The UNO property write path of a page background does not carry the colour,
    so the fill of the master page (its drawing page style) and of a page level
    background (the drawing page style of that slide) is written here.
    """
    with zipfile.ZipFile(path) as archive:
        entries = {name: archive.read(name) for name in archive.namelist()}
    styles = entries["styles.xml"].decode("utf-8")
    content = entries["content.xml"].decode("utf-8")

    # Master pages: name -> drawing page style.
    master_styles = {}
    for match in re.finditer(r'<style:master-page style:name="([^"]*)"[^>]*'
                             r'draw:style-name="([^"]*)"', styles):
        master_styles[match.group(1)] = match.group(2)

    pages = []
    for match in re.finditer(r'<draw:page [^>]*>', content):
        tag = match.group(0)
        page_master = re.search(r'draw:master-page-name="([^"]*)"', tag)
        page_style = re.search(r'draw:style-name="([^"]*)"', tag)
        pages.append((page_master.group(1) if page_master else None,
                      page_style.group(1) if page_style else None))

    used_masters = []
    for name, _style in pages:
        if name and name not in used_masters:
            used_masters.append(name)

    # Page level background: the fill of the slide's own drawing page style.
    for index, (_name, style_name) in enumerate(pages):
        if index not in PAGE_BACKGROUND or not style_name:
            continue
        block = drawing_page_style(content, style_name)
        if block:
            content = content.replace(block, set_fill(block, PAGE_BACKGROUND[index]), 1)
        else:
            print(f"warning: slide {index + 1} has no drawing page style {style_name}")

    # Master page background: the fill of the master's drawing page style.
    for index, name in enumerate(used_masters):
        style_name = master_styles.get(name)
        if not style_name or index >= len(MASTER_BACKGROUND):
            continue
        block = drawing_page_style(styles, style_name)
        if block:
            styles = styles.replace(block, set_fill(block, MASTER_BACKGROUND[index]), 1)
        else:
            print(f"warning: master {name} has no drawing page style {style_name}")

    entries["styles.xml"] = styles.encode("utf-8")
    entries["content.xml"] = content.encode("utf-8")
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, data in entries.items():
            archive.writestr(name, data)
    print(f"masters {used_masters} with backgrounds {MASTER_BACKGROUND}")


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


if __name__ == "__main__":
    sys.exit(main())
