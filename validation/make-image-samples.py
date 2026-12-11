#!/usr/bin/env python3
"""Builds the image samples of the OFD image mapping (rotation, crop, flip).

    python3 make-image-samples.py <out-dir>

The script writes a marker picture and three documents that place it with every
transformation OFD has to reproduce:

  images.fodg  Draw      one page with a plain, horizontally/vertically mirrored,
                         clipped and clipped+mirrored picture and with pictures
                         rotated by 90, 180, 270, 30 and 45 degrees (the last one
                         mirrored), plus a scaled down one
  images.fodp  Impress   the same transformations on a slide, with a picture
                         that has an alpha channel
  images.fodt  Writer    inline pictures that are mirrored, clipped, clipped and
                         mirrored, rotated by 90/30 degrees and rotated+mirrored
  images-calc.fods Calc  page anchored pictures: plain, rotated by 90, 30 and
                         180 degrees (C9: the Calc rotation path)

The transformations are written with plain ODF attributes, so no office
instance is needed:

  style:mirror     flips the picture inside its frame
  fo:clip          crops the picture (rect(top right bottom left)); the lengths
                   refer to the natural size of the picture, so half of the
                   120 x 90 pixel marker at 96 dpi is 15.875 x 11.90625 mm
  draw:transform   places a rotated picture: the matrix rotates the frame about
                   its own centre, because the attribute is applied in page
                   space after the frame geometry

The marker picture has four coloured quadrants and an asymmetric "F", so a flip
and a quarter turn cannot be confused; the second picture has an opaque red
half, a blue half with two transparency levels and fully transparent corners.
"""
import base64
import math
import os
import sys

from PIL import Image, ImageDraw

MARKER_WIDTH, MARKER_HEIGHT = 120, 90


def make_marker(path):
    image = Image.new("RGB", (MARKER_WIDTH, MARKER_HEIGHT), "white")
    draw = ImageDraw.Draw(image)
    draw.rectangle([0, 0, 59, 44], fill=(220, 30, 30))        # top left, red
    draw.rectangle([60, 0, 119, 44], fill=(30, 160, 60))      # top right, green
    draw.rectangle([0, 45, 59, 89], fill=(30, 60, 200))       # bottom left, blue
    draw.rectangle([60, 45, 119, 89], fill=(240, 200, 20))    # bottom right, yellow
    # Asymmetric marker: an "F" whose stem sits on the left and whose arms point
    # right, and which is top heavy.
    draw.rectangle([18, 18, 30, 72], fill=(0, 0, 0))
    draw.rectangle([18, 18, 90, 30], fill=(0, 0, 0))
    draw.rectangle([18, 40, 70, 50], fill=(0, 0, 0))
    image.save(path)


def make_alpha(path):
    """Opaque red half, blue half with two transparency levels, clear corners."""
    image = Image.new("RGBA", (120, 90), (0, 0, 0, 0))
    draw = ImageDraw.Draw(image)
    draw.ellipse([10, 10, 110, 80], fill=(220, 30, 30, 255))
    draw.rectangle([40, 0, 50, 90], fill=(0, 0, 0, 180))
    draw.rectangle([52, 0, 60, 90], fill=(0, 0, 0, 90))
    image.save(path)


def mm(value):
    return f"{value:.4f}mm"


def rotation_matrix(angle_degrees, x, y, width, height):
    """draw:transform that rotates a frame about its own centre.

    The attribute is applied in page space after the frame geometry, so the
    matrix carries the centre point in page millimetres.
    """
    angle = math.radians(angle_degrees)
    a, b = math.cos(angle), math.sin(angle)
    c, d = -math.sin(angle), math.cos(angle)
    cx, cy = x + width / 2.0, y + height / 2.0
    e = cx - (a * cx + c * cy)
    f = cy - (b * cx + d * cy)
    return f"matrix({a:.6f} {b:.6f} {c:.6f} {d:.6f} {e:.4f}mm {f:.4f}mm)"


def rotate(properties):
    """Splits a 'ROTATE:<degrees>' marker out of the graphic properties."""
    if "ROTATE:" not in properties:
        return properties, None
    head, _, tail = properties.partition("ROTATE:")
    angle, _, rest = tail.partition(" ")
    return f"{head}{rest}".strip(), float(angle)


DRAW_NS = (
    'xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" '
    'xmlns:style="urn:oasis:names:tc:opendocument:xmlns:style:1.0" '
    'xmlns:fo="urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0" '
    'xmlns:draw="urn:oasis:names:tc:opendocument:xmlns:drawing:1.0" '
    'xmlns:svg="urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0" '
    'xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0"'
)

# (column, row, graphic properties, image index) on a 40 x 30 mm grid
DRAW_CASES = [
    (0, 0, "", 0),
    (1, 0, 'style:mirror="horizontal"', 0),
    (2, 0, 'style:mirror="vertical"', 0),
    (3, 0, 'style:mirror="horizontal vertical"', 0),
    (0, 1, 'fo:clip="rect(0mm 15.875mm 0mm 0mm)"', 0),
    (1, 1, 'fo:clip="rect(11.90625mm 0mm 0mm 0mm)"', 0),
    (2, 1, 'fo:clip="rect(0mm 15.875mm 0mm 0mm)" style:mirror="horizontal"', 0),
    (3, 1, 'fo:clip="rect(11.90625mm 0mm 0mm 0mm)" style:mirror="vertical"', 0),
    (0, 2, "ROTATE:90", 0),
    (1, 2, "ROTATE:180", 0),
    (2, 2, "ROTATE:270", 0),
    (3, 2, "ROTATE:30", 0),
    (0, 3, 'ROTATE:45 style:mirror="horizontal"', 0),
    (1, 3, 'fo:clip="rect(5.953125mm 15.875mm 5.953125mm 0mm)"', 0),
    (2, 3, "SCALED", 0),
    (3, 3, "ROTATE:15 fo:clip=\"rect(2.9765625mm 7.9375mm 2.9765625mm 7.9375mm)\"", 0),
]

DRAW_SIZE = (40.0, 30.0)
DRAW_STEP = (70.0, 60.0)
DRAW_ORIGIN = (10.0, 14.0)
DRAW_COLUMNS = 4


def build_draw(target, images):
    styles = []
    frames = []
    for index, (column, row, raw, image) in enumerate(DRAW_CASES):
        x = DRAW_ORIGIN[0] + column * DRAW_STEP[0]
        y = DRAW_ORIGIN[1] + row * DRAW_STEP[1]
        properties, angle = rotate(raw)
        size = (60.0, 45.0) if properties == "SCALED" else DRAW_SIZE
        if properties == "SCALED":
            properties = ""
        transform = ""
        if angle is not None:
            transform = (f' draw:transform="{rotation_matrix(angle, x, y, *size)}"')
        styles.append(
            f'<style:style style:name="fr{index}" style:family="graphic">'
            f'<style:graphic-properties draw:stroke="none" draw:fill="none" {properties}/>'
            f"</style:style>")
        frames.append(
            f'<draw:frame draw:style-name="fr{index}" draw:layer="layout" '
            f'svg:x="{mm(x)}" svg:y="{mm(y)}" svg:width="{mm(size[0])}" '
            f'svg:height="{mm(size[1])}"{transform}>'
            f"<draw:image><office:binary-data>{images[image]}</office:binary-data>"
            f"</draw:image></draw:frame>")
        frames.append(
            f'<draw:frame draw:style-name="tx" draw:layer="layout" svg:x="{mm(x)}" '
            f'svg:y="{mm(y + size[1] + 1)}" svg:width="40mm" svg:height="5mm">'
            f"<draw:text-box><text:p>case {index}</text:p></draw:text-box></draw:frame>")

    rows = (len(DRAW_CASES) + DRAW_COLUMNS - 1) // DRAW_COLUMNS
    height = DRAW_ORIGIN[1] + rows * DRAW_STEP[1] + 10
    document = (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        f'<office:document {DRAW_NS} office:version="1.3" '
        'office:mimetype="application/vnd.oasis.opendocument.graphics">'
        # ODF requires office:styles before office:automatic-styles; with the
        # styles element after the master pages the import does not register the
        # page master and the page falls back to the default paper.
        '<office:styles><style:default-style style:family="graphic">'
        '<style:graphic-properties draw:stroke="none" draw:fill="none"/>'
        "</style:default-style></office:styles>"
        '<office:automatic-styles>'
        + "".join(styles)
        + '<style:style style:name="tx" style:family="graphic">'
        '<style:graphic-properties/></style:style>'
        '<style:style style:name="dp1" style:family="drawing-page">'
        '<style:drawing-page-properties draw:fill="solid" draw:fill-color="#f0f0f0"/>'
        "</style:style>"
        # The page size of a Draw page is the page master its master page names
        # (style:page-layout in the automatic styles).  A page layout inside the
        # drawing page style is not valid ODF; the import then falls back to the
        # default paper, which silently dropped the pictures of the last column.
        '<style:page-layout style:name="pm1"><style:page-layout-properties '
        f'fo:page-width="290mm" fo:page-height="{height}mm" fo:margin="0mm" '
        'style:print-orientation="portrait"/></style:page-layout>'
        "</office:automatic-styles>"
        '<office:master-styles><style:master-page style:name="mp1" '
        'style:page-layout-name="pm1" draw:style-name="dp1"/></office:master-styles>'
        '<office:body><office:drawing><draw:page draw:name="page1" '
        'draw:master-page-name="mp1" draw:style-name="dp1">' + "".join(frames) +
        "</draw:page></office:drawing></office:body></office:document>")
    open(target, "w", encoding="utf-8").write(document)


IMPRESS_NS = DRAW_NS + (
    ' xmlns:presentation="urn:oasis:names:tc:opendocument:xmlns:presentation:1.0"')

# (column, row, graphic properties, image index)
IMPRESS_CASES = [
    (0, 0, "", 0),
    (1, 0, 'style:mirror="horizontal"', 0),
    (2, 0, 'style:mirror="vertical"', 0),
    (3, 0, 'style:mirror="horizontal vertical"', 0),
    (0, 1, 'fo:clip="rect(0mm 15.875mm 0mm 0mm)"', 0),
    (1, 1, 'fo:clip="rect(0mm 15.875mm 0mm 0mm)" style:mirror="horizontal"', 0),
    (2, 1, "ROTATE:30", 0),
    (3, 1, 'ROTATE:90 style:mirror="horizontal"', 0),
    (0, 2, "", 1),
    (1, 2, "ROTATE:45", 1),
    (2, 2, "ROTATE:270", 0),
    (3, 2, 'ROTATE:15 fo:clip="rect(2.9765625mm 7.9375mm 2.9765625mm 7.9375mm)"', 0),
]

IMPRESS_SIZE = (60.0, 45.0)
IMPRESS_STEP = (70.0, 60.0)
IMPRESS_ORIGIN = (10.0, 15.0)
IMPRESS_COLUMNS = 4


def build_impress(target, images):
    styles = []
    frames = []
    for index, (column, row, raw, image) in enumerate(IMPRESS_CASES):
        x = IMPRESS_ORIGIN[0] + column * IMPRESS_STEP[0]
        y = IMPRESS_ORIGIN[1] + row * IMPRESS_STEP[1]
        properties, angle = rotate(raw)
        transform = ""
        if angle is not None:
            transform = (f' draw:transform="'
                         f'{rotation_matrix(angle, x, y, *IMPRESS_SIZE)}"')
        styles.append(
            f'<style:style style:name="gr{index}" style:family="graphic">'
            f'<style:graphic-properties draw:stroke="none" draw:fill="none" {properties}/>'
            f"</style:style>")
        frames.append(
            f'<draw:frame draw:style-name="gr{index}" draw:layer="layout" '
            f'svg:x="{mm(x)}" svg:y="{mm(y)}" svg:width="{mm(IMPRESS_SIZE[0])}" '
            f'svg:height="{mm(IMPRESS_SIZE[1])}"{transform}>'
            f"<draw:image><office:binary-data>{images[image]}</office:binary-data>"
            f"</draw:image></draw:frame>")

    document = (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        f'<office:document {IMPRESS_NS} office:version="1.3" '
        'office:mimetype="application/vnd.oasis.opendocument.presentation">'
        '<office:automatic-styles>'
        + "".join(styles)
        + '<style:style style:name="dp1" style:family="drawing-page">'
        '<style:drawing-page-properties/>'
        '<style:page-layout-properties fo:page-width="28cm" fo:page-height="16cm" '
        'fo:margin="0cm"/></style:style>'
        '<style:page-layout style:name="pm1"><style:page-layout-properties '
        'fo:page-width="28cm" fo:page-height="16cm" fo:margin="0cm" '
        'style:print-orientation="landscape"/></style:page-layout>'
        "</office:automatic-styles>"
        '<office:master-styles><style:master-page style:name="mp1" '
        'style:page-layout-name="pm1"/></office:master-styles>'
        '<office:body><office:presentation><draw:page draw:name="page1" '
        'draw:master-page-name="mp1" draw:style-name="dp1">' + "".join(frames) +
        "</draw:page></office:presentation></office:body></office:document>")
    open(target, "w", encoding="utf-8").write(document)


WRITER_NS = DRAW_NS

# (graphic properties, image index)
WRITER_CASES = [
    ("", 0),
    ('style:mirror="horizontal"', 0),
    ('fo:clip="rect(0mm 15.875mm 0mm 0mm)"', 0),
    ('fo:clip="rect(0mm 15.875mm 0mm 0mm)" style:mirror="horizontal"', 0),
    ("ROTATE:90", 0),
    ("ROTATE:30", 0),
    ('ROTATE:180 style:mirror="vertical"', 0),
]

WRITER_SIZE = (60.0, 45.0)


CALC_NS = DRAW_NS + (
    ' xmlns:table="urn:oasis:names:tc:opendocument:xmlns:table:1.0"')

# (name, graphic properties, x, y in mm) of the page anchored pictures of the
# Calc sample.  A picture rotated in Calc is stored as a draw:transform matrix on
# the frame (LibreOffice itself writes the same matrix as
# "rotate (...) translate (...)"); the transform rotates the frame about its own
# centre in sheet coordinates, exactly like the Draw and Impress samples.
CALC_CASES = [
    ("plain", "", 20.0, 30.0),
    ("rot-90", "ROTATE:90", 120.0, 30.0),
    ("rot-30", "ROTATE:30", 20.0, 120.0),
    ("rot-180", "ROTATE:180", 120.0, 120.0),
]

CALC_SIZE = (60.0, 45.0)


def build_calc(target, images):
    """A Calc sheet with page anchored pictures, three of them rotated.

    Calc anchors a drawing object to a cell (``table:end-cell-address``) or to
    the page.  The page anchor keeps the frame geometry in ``svg:x``/``svg:y``
    page millimetres, which a flat ODF file can express without an office
    instance; LibreOffice converts the file to a regular ODS before the export.
    """
    styles = []
    frames = []
    for index, (name, raw, x, y) in enumerate(CALC_CASES):
        properties, angle = rotate(raw)
        transform = ""
        if angle is not None:
            transform = (f' draw:transform="'
                         f'{rotation_matrix(angle, x, y, *CALC_SIZE)}"')
        styles.append(
            f'<style:style style:name="gr{index}" style:family="graphic">'
            f'<style:graphic-properties draw:stroke="none" draw:fill="none" '
            f'{properties}/></style:style>')
        frames.append(
            f'<draw:frame draw:style-name="gr{index}" draw:layer="layout" '
            f'draw:name="Image {index}" text:anchor-type="page" '
            f'svg:x="{mm(x)}" svg:y="{mm(y)}" svg:width="{mm(CALC_SIZE[0])}" '
            f'svg:height="{mm(CALC_SIZE[1])}"{transform}>'
            f'<draw:image><office:binary-data>{images[0]}</office:binary-data>'
            f'</draw:image></draw:frame>')

    document = (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        f'<office:document {CALC_NS} office:version="1.3" '
        'office:mimetype="application/vnd.oasis.opendocument.spreadsheet">'
        '<office:automatic-styles>'
        + "".join(styles)
        + '<style:style style:name="ta1" style:family="table">'
        '<style:table-properties table:display="true"/></style:style>'
        '<style:style style:name="co1" style:family="table-column">'
        '<style:table-column-properties style:column-width="2cm"/>'
        '</style:style>'
        '<style:style style:name="ro1" style:family="table-row">'
        '<style:table-row-properties style:row-height="0.6cm"/>'
        '</style:style>'
        '<style:page-layout style:name="pm1">'
        '<style:page-layout-properties fo:page-width="29.7cm" '
        'fo:page-height="21cm" style:print-orientation="landscape" '
        'fo:margin="1cm"/></style:page-layout>'
        '</office:automatic-styles>'
        '<office:master-styles><style:master-page style:name="Default" '
        'style:page-layout-name="pm1"/></office:master-styles>'
        '<office:body><office:spreadsheet>'
        '<table:table table:name="Sheet1" table:style-name="ta1">'
        '<table:table-column table:style-name="co1" '
        'table:number-columns-repeated="15"/>'
        + ''.join('<table:table-row table:style-name="ro1">'
                  + ('<table:table-cell>' + ''.join(frames) + '</table:table-cell>'
                     if index == 0 else '<table:table-cell/>')
                  + '</table:table-row>' for index in range(30))
        + '</table:table></office:spreadsheet></office:body></office:document>')
    open(target, "w", encoding="utf-8").write(document)


def build_writer(target, images):
    styles = []
    paragraphs = []
    for index, (raw, image) in enumerate(WRITER_CASES):
        properties, angle = rotate(raw)
        transform = ""
        if angle is not None:
            # An inline frame rotates about its own centre.
            transform = (f' draw:transform="'
                         f'{rotation_matrix(angle, 0.0, 0.0, *WRITER_SIZE)}"')
        styles.append(
            f'<style:style style:name="fr{index}" style:family="graphic">'
            f'<style:graphic-properties style:vertical-pos="top" '
            f'style:vertical-rel="baseline" style:horizontal-pos="left" '
            f'style:horizontal-rel="paragraph" draw:stroke="none" draw:fill="none" '
            f"{properties}/></style:style>")
        paragraphs.append(
            f'<text:p text:style-name="Standard">case {index} '
            f'<draw:frame text:anchor-type="as-char" draw:style-name="fr{index}" '
            f'svg:width="{mm(WRITER_SIZE[0])}" svg:height="{mm(WRITER_SIZE[1])}"'
            f'{transform}><draw:image>'
            f'<office:binary-data>{images[image]}</office:binary-data>'
            f"</draw:image></draw:frame></text:p>")

    document = (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        f'<office:document {WRITER_NS} office:version="1.3" '
        'office:mimetype="application/vnd.oasis.opendocument.text">'
        '<office:automatic-styles>'
        + "".join(styles)
        + '<style:style style:name="Standard" style:family="paragraph">'
        '<style:paragraph-properties fo:margin-top="0.4cm" fo:margin-bottom="0.4cm"/>'
        "</style:style>"
        "</office:automatic-styles>"
        '<office:body><office:text>' + "".join(paragraphs) +
        "</office:text></office:body></office:document>")
    open(target, "w", encoding="utf-8").write(document)


def main():
    out_dir = sys.argv[1] if len(sys.argv) > 1 else "."
    os.makedirs(out_dir, exist_ok=True)
    marker = os.path.join(out_dir, "image-marker.png")
    alpha = os.path.join(out_dir, "image-alpha.png")
    make_marker(marker)
    make_alpha(alpha)
    images = [base64.b64encode(open(marker, "rb").read()).decode("ascii"),
              base64.b64encode(open(alpha, "rb").read()).decode("ascii")]
    build_draw(os.path.join(out_dir, "images-draw.fodg"), images)
    build_impress(os.path.join(out_dir, "images-impress.fodp"), images)
    build_writer(os.path.join(out_dir, "images-writer.fodt"), images)
    build_calc(os.path.join(out_dir, "images-calc.fods"), images)
    print(out_dir)


if __name__ == "__main__":
    main()
