#!/usr/bin/env python3
"""Builds the Impress sample for the OFD element acceptance (I1).

    make-impress-elements.py <out-dir>

The deck has the elements I1 of the OFD development plan is about, one slide
each, every slide carrying a ``MARK-<name>`` text so that the checker can find
the page:

``BG``
    A master page with a solid background colour and a decorative background
    object, plus a page level background override on the slide itself.
``VERTICAL``
    A horizontal reference text box and three vertical text boxes
    (``style:writing-mode="tb-rl"``): CJK only, CJK mixed with Latin and
    digits, and a vertical bullet list.
``BULLETS``
    The bullet sources of a presentation: the outline numbering of Impress
    (recorded as ``U+F095`` of OpenSymbol), the private use characters of an
    old document in the legacy ``Symbol`` face (``U+F0B7``/``U+F0A7``, the face
    has the glyphs), Wingdings characters of an imported PowerPoint
    (``U+F06C``/``U+F0FC``), the same ``U+F0B7`` in a face that has *no* glyph
    for it (OpenSymbol), and a StarSymbol bullet.
``IMAGES``
    The same picture eight times: as it is, mirrored horizontally (the ODF
    ``style:mirror`` property) and vertically (``draw:transform``, because
    Impress ignores the vertical mirror property), rotated by 90 and 30
    degrees, clipped, clipped while mirrored and rotated by 15 degrees while
    clipped on all four sides.
``TABLE``
    An Impress table whose header row has a cell spanning two columns (the
    third header cell is a covered cell), with cell borders and backgrounds.
``CHART``
    An embedded bar chart (``Object 1``) with a title, a legend, two axes and
    grid lines.

The package is written directly (mimetype, content.xml, styles.xml, meta.xml,
META-INF/manifest.xml and the embedded chart), so no office instance is needed.
The JSON next to the ODP records the marker, the frame geometry and the text of
every slide for validation/check-impress-ofd.py.
"""
import base64
import io
import json
import math
import os
import sys
import zipfile

from PIL import Image, ImageDraw

MIMETYPE = "application/vnd.oasis.opendocument.presentation"

NS = (
    'xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" '
    'xmlns:style="urn:oasis:names:tc:opendocument:xmlns:style:1.0" '
    'xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0" '
    'xmlns:table="urn:oasis:names:tc:opendocument:xmlns:table:1.0" '
    'xmlns:draw="urn:oasis:names:tc:opendocument:xmlns:drawing:1.0" '
    'xmlns:presentation="urn:oasis:names:tc:opendocument:xmlns:presentation:1.0" '
    'xmlns:fo="urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0" '
    'xmlns:svg="urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0" '
    'xmlns:xlink="http://www.w3.org/1999/xlink" '
    'xmlns:chart="urn:oasis:names:tc:opendocument:xmlns:chart:1.0" '
    'xmlns:number="urn:oasis:names:tc:opendocument:xmlns:datastyle:1.0" '
    'xmlns:dc="http://purl.org/dc/elements/1.1/" '
    'xmlns:meta="urn:oasis:names:tc:opendocument:xmlns:meta:1.0" '
    'xmlns:of="urn:oasis:names:tc:opendocument:xmlns:of:1.2" '
    'office:version="1.3"')

#: Slide size (16:9 in the format Impress uses for wide slides).
PAGE_WIDTH = 28.0
PAGE_HEIGHT = 15.75

VERTICAL_CJK = "\u7ad6\u6392\u6587\u672c\u6d4b\u8bd5"  # 竖排文本测试
VERTICAL_MIXED = "\u7ad6\u6392" + "ABC123"
LIST_ITEM_1 = "outline item one"
LIST_ITEM_2 = "outline item two"
LIST_ITEM_3 = "outline item three"
VERTICAL_ITEM_1 = "\u5217\u8868\u4e00"  # 列表一
VERTICAL_ITEM_2 = "\u5217\u8868\u4e8c"  # 列表二
PUA_BULLET = "\uf0b7"
PUA_SQUARE = "\uf0a7"
STAR_BULLET = "\u2022"
WINGDING_CIRCLE = "\uf06c"
WINGDING_CHECK = "\uf0fc"
CHART_TITLE = "MARK-CHART revenue per quarter"
CHART_SERIES = ["SERIES-ALPHA", "SERIES-BETA"]
CHART_CATEGORIES = ["Q1", "Q2", "Q3", "Q4"]

#: The text of the table cells; the second header cell spans two columns, so
#: the header row has two texts and one covered cell.
TABLE_CELLS = [["TABLE-HEAD-1", "TABLE-HEAD-2"],
               ["TABLE-A1", "TABLE-A2", "TABLE-A3"],
               ["TABLE-B1", "TABLE-B2", "TABLE-B3"],
               ["TABLE-C1", "TABLE-C2", "TABLE-C3"]]
#: Text of the merged header cell and of the cell it covers.
TABLE_MERGED = ["TABLE-HEAD-2", "TABLE-HEAD-3"]


def mm(value):
    return "%.4fmm" % value


def cm(value):
    """Formats a length given in centimetres as an ODF length in millimetres."""
    return "%.4fmm" % (value * 10.0)


# ---------------------------------------------------------------------------
# marker picture: four quadrants and an asymmetric "F", so a flip and a quarter
# turn can never be confused

def marker_picture():
    image = Image.new("RGB", (160, 120), "white")
    draw = ImageDraw.Draw(image)
    draw.rectangle([0, 0, 79, 59], fill=(220, 30, 30))       # top left, red
    draw.rectangle([80, 0, 159, 59], fill=(30, 160, 60))      # top right, green
    draw.rectangle([0, 60, 79, 119], fill=(30, 60, 200))      # bottom left, blue
    draw.rectangle([80, 60, 159, 119], fill=(240, 200, 20))   # bottom right, yellow
    draw.rectangle([24, 24, 40, 96], fill=(0, 0, 0))          # "F" stem
    draw.rectangle([24, 24, 120, 40], fill=(0, 0, 0))         # upper arm
    draw.rectangle([24, 54, 94, 68], fill=(0, 0, 0))          # lower arm
    buffer = io.BytesIO()
    image.save(buffer, "PNG")
    return buffer.getvalue()


def rotation_matrix(angle_degrees, x, y, width, height):
    """draw:transform that rotates a frame about its own centre."""
    angle = math.radians(angle_degrees)
    a, b = math.cos(angle), math.sin(angle)
    c, d = -math.sin(angle), math.cos(angle)
    cx, cy = x + width / 2.0, y + height / 2.0
    e = cx - (a * cx + c * cy)
    f = cy - (b * cx + d * cy)
    return ("matrix(%.6f %.6f %.6f %.6f %s %s)"
            % (a, b, c, d, cm(e), cm(f)))


def flip_matrix(mirror, x, y, width, height):
    """draw:transform that mirrors a frame about its own centre.

    ``style:mirror`` is not applied to the pictures of a *presentation* (Draw
    honours it), so the vertical flip is expressed with the transform that
    Impress itself writes for a flipped graphic: a negative scale in page space.
    """
    a = -1.0 if "horizontal" in mirror else 1.0
    d = -1.0 if "vertical" in mirror else 1.0
    e = 2.0 * (x + width / 2.0) if a < 0 else 0.0
    f = 2.0 * (y + height / 2.0) if d < 0 else 0.0
    return ("matrix(%g 0 0 %g %s %s)"
            % (a, d, cm(e) if e else "0cm", cm(f) if f else "0cm"))


def image_frame(index, transform, x, y, width, height, image):
    transform_attribute = ' draw:transform="%s"' % transform if transform else ""
    return ('<draw:frame draw:style-name="gr-image-%d" draw:layer="layout" '
            'svg:x="%s" svg:y="%s" svg:width="%s" svg:height="%s"%s>'
            '<draw:image><office:binary-data>%s</office:binary-data></draw:image>'
            "</draw:frame>"
            % (index, cm(x), cm(y), cm(width), cm(height), transform_attribute, image))


def text_frame(style, x, y, width, height, body, transform=None):
    transform_attribute = ' draw:transform="%s"' % transform if transform else ""
    return ('<draw:frame draw:style-name="%s" draw:layer="layout" svg:x="%s" '
            'svg:y="%s" svg:width="%s" svg:height="%s"%s>'
            "<draw:text-box>%s</draw:text-box></draw:frame>"
            % (style, cm(x), cm(y), cm(width), cm(height), transform_attribute, body))


def rectangle(style, x, y, width, height):
    return ('<draw:rect draw:style-name="%s" draw:layer="layout" svg:x="%s" '
            'svg:y="%s" svg:width="%s" svg:height="%s"/>'
            % (style, cm(x), cm(y), cm(width), cm(height)))


# ---------------------------------------------------------------------------
# styles

OUTLINE_STYLE = """
   <text:outline-style style:name="Outline">
    <text:outline-level-style text:level="1" text:bullet-char="\u2022">
     <style:list-level-properties text:space-before="0.6cm" text:min-label-width="0.6cm"/>
     <style:text-properties style:font-name="OpenSymbol"/>
    </text:outline-level-style>
    <text:outline-level-style text:level="2" text:bullet-char="\uf0b7">
     <style:list-level-properties text:space-before="1.2cm" text:min-label-width="0.6cm"/>
     <style:text-properties style:font-name="OpenSymbol"/>
    </text:outline-level-style>
    <text:outline-level-style text:level="3" text:bullet-char="\u25aa">
     <style:list-level-properties text:space-before="1.8cm" text:min-label-width="0.6cm"/>
     <style:text-properties style:font-name="OpenSymbol"/>
    </text:outline-level-style>
   </text:outline-style>"""


def font_faces():
    faces = [("OpenSymbol", "OpenSymbol", ' style:font-charset="x-symbol"'),
             ("StarSymbol", "StarSymbol", ' style:font-charset="x-symbol"'),
             ("Wingdings", "Wingdings", ' style:font-charset="x-symbol"'),
             ("Symbol", "Symbol", ' style:font-charset="x-symbol"'),
             ("Liberation Sans", "Liberation Sans", ""),
             ("Noto Sans CJK SC", "Noto Sans CJK SC", "")]
    return "".join(
        '<style:font-face style:name="%s" svg:font-family="&apos;%s&apos;"%s/>'
        % (name, family, extra) for name, family, extra in faces)


STYLES_COMMON = """
   <style:default-style style:family="graphic">
    <style:graphic-properties draw:stroke="none" draw:fill="none"
        draw:textarea-horizontal-align="left" draw:textarea-vertical-align="top"/>
    <style:paragraph-properties fo:margin="0cm"/>
    <style:text-properties style:font-name="Liberation Sans" fo:font-size="18pt"/>
   </style:default-style>
   <style:default-style style:family="paragraph">
    <style:paragraph-properties fo:margin="0cm"/>
    <style:text-properties style:font-name="Liberation Sans" fo:font-size="18pt"/>
   </style:default-style>
   <style:style style:name="Standard" style:family="paragraph" style:class="text">
    <style:paragraph-properties fo:margin="0cm"/>
    <style:text-properties style:font-name="Liberation Sans" fo:font-size="18pt"/>
   </style:style>
   <style:style style:name="PMarker" style:family="paragraph">
    <style:paragraph-properties fo:margin="0cm"/>
    <style:text-properties style:font-name="Liberation Sans" fo:font-size="18pt"
        fo:font-weight="bold" fo:color="#102040"/>
   </style:style>
   <style:style style:name="PItem" style:family="paragraph">
    <style:paragraph-properties fo:margin="0cm"/>
    <style:text-properties style:font-name="Liberation Sans" fo:font-size="16pt"/>
   </style:style>
   <style:style style:name="PVertical" style:family="paragraph">
    <style:paragraph-properties fo:margin="0cm"/>
    <style:text-properties style:font-name="Noto Sans CJK SC" fo:font-size="18pt"/>
   </style:style>
   <style:style style:name="PCell" style:family="paragraph">
    <style:paragraph-properties fo:margin="0cm"/>
    <style:text-properties style:font-name="Liberation Sans" fo:font-size="12pt"/>
   </style:style>
"""


STYLES_AUTOMATIC = """
   <style:page-layout style:name="PM1">
    <style:page-layout-properties fo:page-width="%s" fo:page-height="%s"
        fo:margin="0cm" style:print-orientation="landscape"/>
   </style:page-layout>
   <style:style style:name="dp-master" style:family="drawing-page">
    <style:drawing-page-properties draw:fill="solid" draw:fill-color="#dce6f5"
        presentation:background-visible="true" presentation:background-objects-visible="true"/>
   </style:style>
   <style:style style:name="gr-band" style:family="graphic">
    <style:graphic-properties draw:stroke="none" draw:fill="solid"
        draw:fill-color="#1e2a44"/>
   </style:style>""" % (cm(PAGE_WIDTH), cm(PAGE_HEIGHT))


MASTER_STYLES = """
   <style:master-page style:name="Default" style:page-layout-name="PM1"
       draw:style-name="dp-master">
    <draw:rect draw:style-name="gr-band" draw:layer="background" svg:x="0cm"
        svg:y="%s" svg:width="%s" svg:height="3cm"/>
    <draw:rect draw:style-name="gr-band" draw:layer="background" svg:x="0cm"
        svg:y="0cm" svg:width="%s" svg:height="0.8cm"/>
   </style:master-page>""" % (cm(PAGE_HEIGHT - 3.0), cm(PAGE_WIDTH), cm(PAGE_WIDTH))


def styles_xml():
    return ('<?xml version="1.0" encoding="UTF-8"?>\n'
            "<office:document-styles %s>\n"
            "<office:font-face-decls>%s</office:font-face-decls>\n"
            "<office:styles>%s%s</office:styles>\n"
            "<office:automatic-styles>%s</office:automatic-styles>\n"
            "<office:master-styles>%s</office:master-styles>\n"
            "</office:document-styles>\n"
            % (NS, font_faces(), STYLES_COMMON, OUTLINE_STYLE, STYLES_AUTOMATIC,
               MASTER_STYLES))


# ---------------------------------------------------------------------------
# content

CONTENT_AUTOMATIC = """
   <style:style style:name="dp-bg" style:family="drawing-page">
    <style:drawing-page-properties draw:fill="solid" draw:fill-color="#fff4c2"
        presentation:background-visible="true" presentation:background-objects-visible="true"/>
   </style:style>
   <style:style style:name="dp-plain" style:family="drawing-page">
    <style:drawing-page-properties presentation:background-visible="true"
        presentation:background-objects-visible="true"/>
   </style:style>
   <style:style style:name="gr-marker" style:family="graphic">
    <style:graphic-properties draw:stroke="none" draw:fill="none"/>
    <style:paragraph-properties style:writing-mode="lr-tb"/>
    <style:text-properties style:font-name="Liberation Sans" fo:font-size="18pt"/>
   </style:style>
   <style:style style:name="gr-vertical" style:family="graphic">
    <style:graphic-properties draw:stroke="solid" draw:stroke-color="#8090a0"
        draw:fill="none" draw:stroke-width="0.02cm"/>
    <style:paragraph-properties style:writing-mode="tb-rl"/>
    <style:text-properties style:font-name="Noto Sans CJK SC" fo:font-size="18pt"
        fo:color="#102040"/>
   </style:style>
   <style:style style:name="gr-list" style:family="graphic">
    <style:graphic-properties draw:stroke="none" draw:fill="none"/>
    <style:paragraph-properties style:writing-mode="lr-tb"/>
    <style:text-properties style:font-name="Liberation Sans" fo:font-size="16pt"/>
   </style:style>
   <style:style style:name="gr-table" style:family="graphic">
    <style:graphic-properties draw:stroke="none" draw:fill="none"/>
   </style:style>
   <style:style style:name="gr-chart" style:family="graphic">
    <style:graphic-properties draw:stroke="solid" draw:stroke-color="#c0c0c0"
        draw:fill="solid" draw:fill-color="#ffffff" draw:ole-draw-aspect="1"/>
   </style:style>
   <style:style style:name="gr-swatch" style:family="graphic">
    <style:graphic-properties draw:stroke="none" draw:fill="gradient"
        draw:gradient-name="gradient1"/>
   </style:style>
   <style:style style:name="TOpenSymbol" style:family="text">
    <style:text-properties style:font-name="OpenSymbol"/>
   </style:style>
   <style:style style:name="TStarSymbol" style:family="text">
    <style:text-properties style:font-name="StarSymbol"/>
   </style:style>
   <style:style style:name="TSymbol" style:family="text">
    <style:text-properties style:font-name="Symbol"/>
   </style:style>
   <style:style style:name="TWingdings" style:family="text">
    <style:text-properties style:font-name="Wingdings"/>
   </style:style>
   <style:style style:name="co1" style:family="table-column">
    <style:table-column-properties style:column-width="5cm"/>
   </style:style>
   <style:style style:name="ro-head" style:family="table-row">
    <style:table-row-properties style:row-height="1.2cm"/>
   </style:style>
   <style:style style:name="ce-head" style:family="table-cell">
    <style:table-cell-properties fo:border="0.03cm solid #333333"
        fo:background-color="#bfd0e6" fo:padding="0.15cm"/>
   </style:style>
   <style:style style:name="ce-plain" style:family="table-cell">
    <style:table-cell-properties fo:border="0.03cm solid #333333"
        fo:padding="0.15cm"/>
   </style:style>
   <style:style style:name="ce-merged" style:family="table-cell">
    <style:table-cell-properties fo:border="0.03cm solid #333333"
        fo:background-color="#f0e0b0" fo:padding="0.15cm"/>
   </style:style>
   <style:style style:name="gradient1" style:family="drawing-page">
    <style:drawing-page-properties/>
   </style:style>"""


def content_xml(marker_image):
    image = base64.b64encode(marker_image).decode("ascii")
    # Size of one picture on the slide, in centimetres.  The marker bitmap is
    # 160 x 120 pixels, so 6 x 4.5 cm is 96 dpi and the clip rectangles below
    # refer to its natural size (60 x 45 mm).
    picture = 6.0, 4.5

    # --- BG ---------------------------------------------------------------
    background = rectangle("gr-swatch", 16.0, 1.5, 10.0, 12.0) + text_frame(
        "gr-marker", 1.5, 1.5, 13.0, 1.5,
        '<text:p text:style-name="PMarker">MARK-BACKGROUND slide background</text:p>')

    # --- VERTICAL ---------------------------------------------------------
    vertical = text_frame(
        "gr-marker", 1.5, 1.3, 13.0, 1.4,
        '<text:p text:style-name="PMarker">MARK-VERTICAL horizontal reference</text:p>')
    vertical += text_frame(
        "gr-vertical", 1.5, 3.2, 3.0, 10.5,
        '<text:p text:style-name="PVertical">%s</text:p>' % VERTICAL_CJK)
    vertical += text_frame(
        "gr-vertical", 6.0, 3.2, 3.0, 10.5,
        '<text:p text:style-name="PVertical">%s</text:p>' % VERTICAL_MIXED)
    vertical += text_frame(
        "gr-vertical", 10.5, 3.2, 3.0, 10.5,
        '<text:list><text:list-item><text:p text:style-name="PVertical">%s</text:p>'
        "</text:list-item><text:list-item>"
        '<text:p text:style-name="PVertical">%s</text:p></text:list-item></text:list>'
        % (VERTICAL_ITEM_1, VERTICAL_ITEM_2))

    # --- BULLETS ----------------------------------------------------------
    # The outline numbering of the presentation: Impress draws the bullet of the
    # outline style (OpenSymbol) in front of every list item.  A nested list is
    # the next outline level, so all three bullet characters of the style are
    # used.
    def level3(outer):
        return ("<text:list><text:list-item>"
                '<text:p text:style-name="PItem">%s</text:p>'
                "<text:list><text:list-item>"
                '<text:p text:style-name="PItem">%s</text:p></text:list-item>'
                "</text:list></text:list-item></text:list>" % (outer, LIST_ITEM_3))

    outline_list = ('<text:list><text:list-item>'
                    '<text:p text:style-name="PItem">%s</text:p>'
                    "%s</text:list-item></text:list>"
                    % (LIST_ITEM_1, level3(LIST_ITEM_2)))
    bullets = text_frame(
        "gr-marker", 1.5, 1.0, 20.0, 1.2,
        '<text:p text:style-name="PMarker">MARK-BULLETS bullet sources</text:p>')
    bullets += text_frame(
        "gr-list", 1.5, 2.8, 8.5, 4.4,
        '<text:p text:style-name="PItem">default outline bullets:</text:p>'
        + outline_list)
    bullets += text_frame(
        "gr-list", 1.5, 7.6, 8.5, 3.4,
        '<text:p text:style-name="PItem">legacy Symbol private use:</text:p>'
        '<text:p text:style-name="PItem"><text:span text:style-name="TSymbol">'
        "%s</text:span> symbol bullet</text:p>"
        '<text:p text:style-name="PItem"><text:span text:style-name="TSymbol">'
        "%s</text:span> symbol square</text:p>" % (PUA_BULLET, PUA_SQUARE))
    bullets += text_frame(
        "gr-list", 10.5, 2.8, 8.5, 4.4,
        '<text:p text:style-name="PItem">Wingdings characters:</text:p>'
        '<text:p text:style-name="PItem"><text:span text:style-name="TWingdings">'
        "%s</text:span> wingdings circle</text:p>"
        '<text:p text:style-name="PItem"><text:span text:style-name="TWingdings">'
        "%s</text:span> wingdings check</text:p>"
        % (WINGDING_CIRCLE, WINGDING_CHECK))
    bullets += text_frame(
        "gr-list", 10.5, 7.6, 16.0, 3.4,
        '<text:p text:style-name="PItem">OpenSymbol private use, no glyph:</text:p>'
        '<text:p text:style-name="PItem"><text:span text:style-name="TOpenSymbol">'
        "%s</text:span> legacy bullet, OpenSymbol has no glyph</text:p>"
        '<text:p text:style-name="PItem"><text:span text:style-name="TStarSymbol">'
        "%s</text:span> StarSymbol bullet</text:p>"
        % (PUA_BULLET, STAR_BULLET))

    # --- IMAGES -----------------------------------------------------------
    images = text_frame(
        "gr-marker", 1.5, 1.3, 13.0, 1.4,
        '<text:p text:style-name="PMarker">MARK-IMAGES rotated pictures</text:p>')
    cases = image_cases()
    styles = []
    for index, case in enumerate(cases):
        _name, extra, angle, x, y, mirror = case
        styles.append('<style:style style:name="gr-image-%d" style:family="graphic">'
                      '<style:graphic-properties draw:stroke="none" draw:fill="none" '
                      "%s/></style:style>" % (index, extra))
        transform = None
        if angle is not None:
            transform = rotation_matrix(angle, x, y, *picture)
        elif mirror:
            transform = flip_matrix(mirror, x, y, *picture)
        images += image_frame(index, transform, x, y, picture[0], picture[1], image)

    # --- TABLE ------------------------------------------------------------
    def cell(style, text, extra=""):
        return ('<table:table-cell table:style-name="%s"%s office:value-type="string">'
                '<text:p text:style-name="PCell">%s</text:p></table:table-cell>'
                % (style, extra, text))

    rows = []
    rows.append('<table:table-row table:style-name="ro-head">'
                + cell("ce-head", TABLE_CELLS[0][0])
                + cell("ce-head", TABLE_MERGED[0], ' table:number-columns-spanned="2"')
                # The covered cell of the merged header carries no text.
                + '<table:covered-table-cell table:style-name="ce-head"/>'
                + "</table:table-row>")
    for row in TABLE_CELLS[1:]:
        rows.append("<table:table-row>"
                    + "".join(cell("ce-plain", text) for text in row)
                    + "</table:table-row>")
    table = text_frame(
        "gr-marker", 1.5, 1.3, 13.0, 1.4,
        '<text:p text:style-name="PMarker">MARK-TABLE table of cells</text:p>')
    table += ('<draw:frame draw:style-name="gr-table" draw:layer="layout" svg:x="1.5cm" '
              'svg:y="3.2cm" svg:width="15cm" svg:height="10cm">'
              '<table:table table:name="Table1">'
              '<table:table-column table:style-name="co1"/>'
              '<table:table-column table:style-name="co1"/>'
              '<table:table-column table:style-name="co1"/>'
              + "".join(rows)
              + "</table:table></draw:frame>")

    # --- CHART ------------------------------------------------------------
    chart = ('<draw:frame draw:style-name="gr-chart" draw:layer="layout" svg:x="2cm" '
             'svg:y="3.0cm" svg:width="24cm" svg:height="11cm">'
             '<draw:object xlink:href="./Object 1" xlink:type="simple" '
             'xlink:show="embed" xlink:actuate="onLoad"/>'
             "</draw:frame>")

    pages = [
        ("BG", "dp-bg", "MARK-BACKGROUND", background),
        ("VERTICAL", "dp-plain", "MARK-VERTICAL", vertical),
        ("BULLETS", "dp-plain", "MARK-BULLETS", bullets),
        ("IMAGES", "dp-plain", "MARK-IMAGES", images),
        ("TABLE", "dp-plain", "MARK-TABLE", table),
        ("CHART", "dp-plain", "MARK-CHART", chart),
    ]
    body = "".join(
        '<draw:page draw:name="%s" draw:style-name="%s" draw:master-page-name="Default">'
        "%s</draw:page>" % (name, style, content)
        for name, style, _marker, content in pages)

    return ('<?xml version="1.0" encoding="UTF-8"?>\n'
            "<office:document-content %s>\n"
            "<office:font-face-decls>%s</office:font-face-decls>\n"
            "<office:automatic-styles>%s\n%s\n</office:automatic-styles>\n"
            "<office:body><office:presentation>%s</office:presentation></office:body>\n"
            "</office:document-content>\n"
            % (NS, font_faces(), CONTENT_AUTOMATIC, "".join(styles), body))


# ---------------------------------------------------------------------------
# embedded chart

CHART_CONTENT = """<?xml version="1.0" encoding="UTF-8"?>
<office:document-content %s>
 <office:automatic-styles>
  <style:style style:name="ch1" style:family="chart">
   <style:graphic-properties draw:stroke="none" draw:fill="none"/>
  </style:style>
  <style:style style:name="ch-legend" style:family="chart">
   <style:chart-properties chart:auto-position="true"/>
   <style:graphic-properties draw:stroke="none" draw:fill="none"/>
   <style:text-properties fo:font-size="12pt"/>
  </style:style>
  <style:style style:name="ch-plot" style:family="chart">
   <style:chart-properties chart:include-hidden-cells="false" chart:auto-position="true"
       chart:auto-size="true" chart:treat-empty-cells="leave-gap"
       chart:right-angled-axes="true"/>
  </style:style>
  <style:style style:name="ch-axis" style:family="chart">
   <style:chart-properties chart:display-label="true" chart:logarithmic="false"
       chart:reverse-direction="false" text:line-break="false" chart:axis-position="0"/>
   <style:graphic-properties svg:stroke-color="#b3b3b3"/>
   <style:text-properties fo:font-size="12pt"/>
  </style:style>
  <style:style style:name="ch-grid" style:family="chart">
   <style:graphic-properties svg:stroke-color="#b3b3b3"/>
  </style:style>
  <style:style style:name="ch-series-1" style:family="chart">
   <style:graphic-properties draw:stroke="none" draw:fill="solid"
       draw:fill-color="#004586"/>
  </style:style>
  <style:style style:name="ch-series-2" style:family="chart">
   <style:graphic-properties draw:stroke="none" draw:fill="solid"
       draw:fill-color="#ff420e"/>
  </style:style>
  <style:style style:name="ch-wall" style:family="chart">
   <style:graphic-properties draw:stroke="solid" svg:stroke-color="#b3b3b3"
       draw:fill="none" draw:fill-color="#e6e6e6"/>
  </style:style>
 </office:automatic-styles>
 <office:body><office:chart>
  <chart:chart svg:width="24cm" svg:height="11cm" chart:class="chart:bar"
      chart:style-name="ch1">
   <chart:title><text:p>%s</text:p></chart:title>
   <chart:legend chart:legend-position="end" chart:style-name="ch-legend"/>
   <chart:plot-area chart:style-name="ch-plot" chart:data-source-has-labels="both"
       svg:x="0.5cm" svg:y="0.5cm" svg:width="23cm" svg:height="10cm">
    <chart:axis chart:dimension="x" chart:name="primary-x" chart:style-name="ch-axis">
     <chart:categories table:cell-range-address="local-table.$A$2:.$A$5"/>
    </chart:axis>
    <chart:axis chart:dimension="y" chart:name="primary-y" chart:style-name="ch-axis">
     <chart:grid chart:style-name="ch-grid" chart:class="major"/>
    </chart:axis>
    <chart:series chart:style-name="ch-series-1"
        chart:values-cell-range-address="local-table.$B$2:.$B$5"
        chart:label-cell-address="local-table.$B$1" chart:class="chart:bar">
     <chart:data-point chart:repeated="4"/>
    </chart:series>
    <chart:series chart:style-name="ch-series-2"
        chart:values-cell-range-address="local-table.$C$2:.$C$5"
        chart:label-cell-address="local-table.$C$1" chart:class="chart:bar">
     <chart:data-point chart:repeated="4"/>
    </chart:series>
    <chart:wall chart:style-name="ch-wall"/>
   </chart:plot-area>
   <table:table table:name="local-table">
    <table:table-header-columns><table:table-column/></table:table-header-columns>
    <table:table-columns>
     <table:table-column table:number-columns-repeated="2"/>
    </table:table-columns>
    <table:table-header-rows><table:table-row>
     <table:table-cell><text:p/></table:table-cell>
     <table:table-cell office:value-type="string"><text:p>%s</text:p></table:table-cell>
     <table:table-cell office:value-type="string"><text:p>%s</text:p></table:table-cell>
    </table:table-row></table:table-header-rows>
    <table:table-rows>
%s
    </table:table-rows>
   </table:table>
  </chart:chart>
 </office:chart></office:body>
</office:document-content>
"""


def chart_xml():
    values = [[9.1, 3.2], [2.4, 8.8], [3.1, 1.5], [4.3, 9.02]]
    rows = []
    for category, pair in zip(CHART_CATEGORIES, values):
        cells = ('<table:table-cell office:value-type="string"><text:p>%s</text:p>'
                 "</table:table-cell>" % category)
        for value in pair:
            cells += ('<table:table-cell office:value-type="float" office:value="%s">'
                      "<text:p>%s</text:p></table:table-cell>" % (value, value))
        rows.append("<table:table-row>%s</table:table-row>" % cells)
    return CHART_CONTENT % (NS, CHART_TITLE, CHART_SERIES[0], CHART_SERIES[1],
                            "\n".join(rows))


CHART_STYLES = """<?xml version="1.0" encoding="UTF-8"?>
<office:document-styles %s>
 <office:font-face-decls/>
 <office:styles/>
 <office:automatic-styles/>
 <office:master-styles/>
</office:document-styles>
""" % NS


MANIFEST = """<?xml version="1.0" encoding="UTF-8"?>
<manifest:manifest xmlns:manifest="urn:oasis:names:tc:opendocument:xmlns:manifest:1.0"
    manifest:version="1.3">
 <manifest:file-entry manifest:full-path="/" manifest:version="1.3"
     manifest:media-type="%s"/>
 <manifest:file-entry manifest:full-path="content.xml" manifest:media-type="text/xml"/>
 <manifest:file-entry manifest:full-path="styles.xml" manifest:media-type="text/xml"/>
 <manifest:file-entry manifest:full-path="meta.xml" manifest:media-type="text/xml"/>
 <manifest:file-entry manifest:full-path="Object 1/content.xml" manifest:media-type="text/xml"/>
 <manifest:file-entry manifest:full-path="Object 1/styles.xml" manifest:media-type="text/xml"/>
 <manifest:file-entry manifest:full-path="Object 1/meta.xml" manifest:media-type="text/xml"/>
 <manifest:file-entry manifest:full-path="Object 1/" manifest:media-type="application/vnd.oasis.opendocument.chart"/>
</manifest:manifest>
"""

META = """<?xml version="1.0" encoding="UTF-8"?>
<office:document-meta xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0"
    xmlns:meta="urn:oasis:names:tc:opendocument:xmlns:meta:1.0"
    xmlns:dc="http://purl.org/dc/elements/1.1/" office:version="1.3">
 <office:meta>
  <dc:title>Impress OFD element acceptance</dc:title>
  <dc:subject>vertical text, bullets, pictures, table and chart</dc:subject>
  <meta:generator>make-impress-elements.py</meta:generator>
 </office:meta>
</office:document-meta>
"""


def write_package(path, marker_image):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
        # The mimetype has to be the first entry and must not be compressed.
        info = zipfile.ZipInfo("mimetype")
        info.compress_type = zipfile.ZIP_STORED
        archive.writestr(info, MIMETYPE)
        archive.writestr("content.xml", content_xml(marker_image))
        archive.writestr("styles.xml", styles_xml())
        archive.writestr("meta.xml", META)
        archive.writestr("META-INF/manifest.xml", MANIFEST % MIMETYPE)
        archive.writestr("Object 1/content.xml", chart_xml())
        archive.writestr("Object 1/styles.xml", CHART_STYLES)
        archive.writestr("Object 1/meta.xml", META)


def millimetres(box):
    """Converts a frame given in centimetres to millimetres."""
    return [round(value * 10.0, 3) for value in box]


def image_cases():
    """The pictures of the images slide.

    (name, graphic properties, rotation, x, y, flip)  -  flip is the axis the
    picture has to be mirrored on; "horizontal" without a rotation is written
    as the ODF style:mirror property of the frame, every other flip as the
    draw:transform that Impress uses itself.
    """
    return [
        ("plain", "", None, 1.0, 3.2, ""),
        ("mirror-h", 'style:mirror="horizontal"', None, 7.6, 3.2, ""),
        ("mirror-v", "", None, 14.2, 3.2, "vertical"),
        ("rot-90", "", 90.0, 20.8, 3.2, ""),
        ("rot-30", "", 30.0, 1.0, 9.0, ""),
        ("clip-half", 'fo:clip="rect(0mm 30mm 0mm 0mm)"', None, 7.6, 9.0, ""),
        ("clip-mirror", 'fo:clip="rect(0mm 30mm 0mm 0mm)"', None, 14.2, 9.0,
         "horizontal"),
        ("rot-15-clip", 'fo:clip="rect(5mm 10mm 5mm 10mm)"', 15.0, 20.8, 9.0, ""),
    ]


def build_manifest():
    """Frame geometry (mm) and expected content of every slide, for the checker."""
    picture = millimetres([6.0, 4.5])
    pictures = []
    for name, extra, angle, x, y, flip in image_cases():
        pictures.append({
            "name": name,
            "frame": millimetres([x, y]) + picture,
            "rotation": angle,
            "mirror": flip or ("horizontal" if 'style:mirror="horizontal"' in extra else ""),
            "clipped": "fo:clip" in extra,
        })
    return {
        "pageWidth": PAGE_WIDTH * 10.0,
        "pageHeight": PAGE_HEIGHT * 10.0,
        "pages": [
            {"index": 1, "name": "BG", "marker": "MARK-BACKGROUND",
             "background": "#fff4c2", "masterBackground": "#dce6f5",
             "masterObject": "#1e2a44"},
            {"index": 2, "name": "VERTICAL", "marker": "MARK-VERTICAL",
             "verticalText": VERTICAL_CJK, "mixedText": VERTICAL_MIXED,
             "verticalItems": [VERTICAL_ITEM_1, VERTICAL_ITEM_2],
             "verticalFrame": millimetres([1.5, 3.2, 3.0, 10.5]),
             "mixedFrame": millimetres([6.0, 3.2, 3.0, 10.5]),
             "listFrame": millimetres([10.5, 3.2, 3.0, 10.5])},
            {"index": 3, "name": "BULLETS", "marker": "MARK-BULLETS",
             "outlineItems": [LIST_ITEM_1, LIST_ITEM_2, LIST_ITEM_3],
             "symbolBullets": [PUA_BULLET, PUA_SQUARE],
             "wingdingBullets": [WINGDING_CIRCLE, WINGDING_CHECK],
             "missingGlyphBullet": PUA_BULLET,
             "starBullet": STAR_BULLET,
             "outlineFrame": millimetres([1.5, 2.8, 8.5, 4.4]),
             "symbolFrame": millimetres([1.5, 7.6, 8.5, 3.4]),
             "wingdingFrame": millimetres([10.5, 2.8, 8.5, 4.4]),
             "missingGlyphFrame": millimetres([10.5, 7.6, 16.0, 3.4])},
            {"index": 4, "name": "IMAGES", "marker": "MARK-IMAGES",
             "pictures": pictures},
            {"index": 5, "name": "TABLE", "marker": "MARK-TABLE",
             "cells": TABLE_CELLS,
             "merged": TABLE_MERGED,
             "tableFrame": millimetres([1.5, 3.2, 15.0, 10.0])},
            {"index": 6, "name": "CHART", "marker": "MARK-CHART",
             "title": CHART_TITLE, "series": CHART_SERIES,
             "categories": CHART_CATEGORIES,
             "chartFrame": millimetres([2.0, 3.0, 24.0, 11.0])},
        ],
    }


def main():
    out_dir = sys.argv[1] if len(sys.argv) > 1 else "."
    os.makedirs(out_dir, exist_ok=True)
    target = os.path.join(out_dir, "impress-elements.odp")
    write_package(target, marker_picture())
    with open(target + ".json", "w", encoding="utf-8") as handle:
        json.dump(build_manifest(), handle, ensure_ascii=False, indent=2)
    print(target)
    return 0


if __name__ == "__main__":
    sys.exit(main())
