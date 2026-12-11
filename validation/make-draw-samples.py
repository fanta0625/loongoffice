#!/usr/bin/env python3
"""Builds the Draw sample of the OFD common primitive regression (D1).

    python3 make-draw-samples.py <out-dir>

The script writes ``draw-elements.fodg``, a four page Draw document that
records every common mapping on a Draw page instead of a Writer/Calc/Impress
page.  Draw and Impress share the sd painter and the OFD mapper, so an OFD
export of these pages has to show the same mapping as the other modules:

  page 1  Scale      character scaling (``style:text-scale`` 100/50/150/58 %)
                     and character background (``fo:background-color``)
  page 2  Lines      solid, hairline, dotted, dashed, dash-dot, dash-dot-dot
                     and thick strokes on lines, rectangles and ellipses
  page 3  Fills      linear/radial/axial gradients, hatch fill, bitmap fill,
                     a 40 % opaque shape and a bitmap transparency
  page 4  Direction  a vertical (``tb-rl``) text box with CJK and Latin text,
                     an RTL paragraph and a horizontal reference
  page 5  Gradients  non-rectangular gradient fills: a triangle and a star
                     polygon (``draw:polygon``) and an ellipse, which VCL
                     records as GRADIENTEX actions

Every case carries a ``DRAW-<NAME>`` marker in its text object, or sits at a
fixed place on the page (the shapes), so that ``check-draw-ofd.py`` can find it
in the exported page.  The sample is plain flat ODF, so no office instance is
needed to write it; ``soffice --convert-to odg`` turns it into a document the
export runs on.

Text decorations (underline/strikeout/overline/emphasis/shadow/relief) are the
same EditEngine text as in Impress and are covered by
``make-decoration-samples.py draw`` and ``run-ofd-decorations.sh``; pictures
(rotation, flip, crop) are covered by ``make-image-samples.py`` and
``run-ofd-images.sh``.  ``run-draw-ofd.sh`` runs all three on Draw.
"""
import base64
import io
import math
import os
import sys

from PIL import Image, ImageDraw

NS = (
    'xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" '
    'xmlns:style="urn:oasis:names:tc:opendocument:xmlns:style:1.0" '
    'xmlns:fo="urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0" '
    'xmlns:draw="urn:oasis:names:tc:opendocument:xmlns:drawing:1.0" '
    'xmlns:svg="urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0" '
    'xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0" '
    'xmlns:xlink="http://www.w3.org/1999/xlink" '
    'xmlns:dc="http://purl.org/dc/elements/1.1/" '
    'xmlns:meta="urn:oasis:names:tc:opendocument:xmlns:meta:1.0" '
    'office:version="1.3"')

PAGE_WIDTH, PAGE_HEIGHT = 297.0, 210.0

ARABIC = '\u0645\u0631\u062d\u0628\u0627 \u0628\u0627\u0644\u0639\u0627\u0644\u0645'
VERTICAL_TEXT = '\u7ad6\u6392\u6587\u672c\u6d4b\u8bd5'  # 竖排文本测试
VERTICAL_LATIN = 'ABC 123'


def mm(value):
    return f'{value:.4f}mm'


# --------------------------------------------------------------------------
# styles
# --------------------------------------------------------------------------

#: Character scaling cases: marker, ``style:text-scale`` value, expected
#: scale factor in the OFD ``HScale`` attribute (1.0 = attribute omitted).
SCALE_CASES = [
    ('SCALE-100', '100%', 1.0),
    ('SCALE-50', '50%', 0.5),
    ('SCALE-150', '150%', 1.5),
    ('SCALE-58', '58%', 0.58),
]

#: Line cases: marker, dash definition name or None for a plain stroke,
#: stroke width in mm.  The dash definitions are the lengths ODF carries;
#: ``XDash::CreateDotDashArray()`` turns them into the VCL dash array in
#: 1/100 mm and the export has to write exactly those lengths in millimetres.
LINE_CASES = [
    ('LINE-SOLID', None, 0.5),
    ('LINE-HAIRLINE', None, 0.0),
    ('LINE-DOTTED', 'Dotted', 0.5),
    ('LINE-DASH', 'Dash', 0.5),
    ('LINE-DASHDOT', 'DashDot', 0.5),
    ('LINE-DASHDOTDOT', 'DashDotDot', 0.5),
    ('LINE-THICK', None, 2.0),
]

#: Dash definitions: name, dots, dot length, dashes, dash length, distance (mm).
DASHES = [
    ('Dotted', 1, 0.3, 0, 0.0, 1.2),
    ('Dash', 0, 0.0, 1, 3.0, 1.5),
    ('DashDot', 1, 0.3, 1, 3.0, 1.5),
    ('DashDotDot', 2, 0.3, 1, 3.0, 1.5),
]

#: Fill cases: marker, x, y, width, height, graphic properties.
FILL_CASES = [
    ('GRADIENT-LINEAR', 15, 20,
     '<style:graphic-properties draw:stroke="none" draw:fill="gradient" '
     'draw:fill-gradient-name="GradLinear"/>'),
    ('GRADIENT-RADIAL', 110, 20,
     '<style:graphic-properties draw:stroke="none" draw:fill="gradient" '
     'draw:fill-gradient-name="GradRadial"/>'),
    ('GRADIENT-AXIAL', 205, 20,
     '<style:graphic-properties draw:stroke="none" draw:fill="gradient" '
     'draw:fill-gradient-name="GradAxial"/>'),
    ('FILL-HATCH', 15, 105,
     '<style:graphic-properties draw:stroke="none" draw:fill="hatch" '
     'draw:fill-hatch-name="HatchA"/>'),
    ('FILL-BITMAP', 110, 105,
     '<style:graphic-properties draw:stroke="none" draw:fill="bitmap" '
     'draw:fill-image-name="FillBitmap"/>'),
    ('FILL-OPACITY', 205, 105,
     '<style:graphic-properties draw:stroke="none" draw:fill="solid" '
     'draw:fill-color="#cc0000" draw:opacity="40%"/>'),
]

FILL_SIZE = (75.0, 65.0)

#: Non-rectangular gradient cases: marker, x, y, shape, gradient name.
#: VCL records a gradient of a poly-polygon as a GRADIENTEX action.
POLYGON_FILLS = [
    ('GRADIENT-POLYGON-LINEAR', 15.0, 20.0, 'triangle', 'GradLinear'),
    ('GRADIENT-POLYGON-RADIAL', 110.0, 20.0, 'star', 'GradRadial'),
    ('GRADIENT-CURVE-AXIAL', 205.0, 20.0, 'ellipse', 'GradAxial'),
]

#: The triangle of the first non-rectangular case, in the 1000 x 1000 view box.
POLYGON_POINTS = '500,0 1000,1000 0,1000'


def star_points(view=1000.0):
    """A five pointed star in a square view box, as ``draw:points``."""
    points = []
    for index in range(10):
        radius = 0.5 if index % 2 == 0 else 0.2
        angle = -math.pi / 2.0 + index * math.pi / 5.0
        points.append('%.1f,%.1f' % (view / 2.0 + radius * view * math.cos(angle),
                                     view / 2.0 + radius * view * math.sin(angle)))
    return ' '.join(points)


def gradient_definitions():
    return '''
   <draw:gradient draw:name="GradLinear" draw:style="linear" draw:cx="0%"
       draw:cy="0%" draw:start-color="#ff0000" draw:end-color="#0000ff"
       draw:start-intensity="100%" draw:end-intensity="100%" draw:angle="0"
       draw:border="0%"/>
   <draw:gradient draw:name="GradRadial" draw:style="radial" draw:cx="50%"
       draw:cy="50%" draw:start-color="#ffff00" draw:end-color="#008000"
       draw:start-intensity="100%" draw:end-intensity="100%" draw:angle="0"
       draw:border="10%"/>
   <draw:gradient draw:name="GradAxial" draw:style="axial" draw:cx="50%"
       draw:cy="50%" draw:start-color="#ffffff" draw:end-color="#800080"
       draw:start-intensity="100%" draw:end-intensity="100%" draw:angle="45"
       draw:border="0%"/>
   <draw:hatch draw:name="HatchA" draw:style="single" draw:color="#008000"
       draw:distance="0.15cm" draw:rotation="450"/>
   <draw:fill-image draw:name="FillBitmap" svg:width="12mm" svg:height="9mm">
    <office:binary-data>{bitmap}</office:binary-data>
   </draw:fill-image>'''.format(bitmap=fill_image())


def fill_image():
    """A small two colour tile, written as inline PNG."""
    image = Image.new('RGB', (24, 18), (250, 240, 200))
    draw = ImageDraw.Draw(image)
    draw.rectangle([0, 0, 11, 8], fill=(20, 90, 160))
    draw.rectangle([12, 9, 23, 17], fill=(200, 60, 20))
    stream = io.BytesIO()
    image.save(stream, format='PNG')
    return base64.b64encode(stream.getvalue()).decode('ascii')


def common_styles():
    """Styles shared by all pages."""
    styles = []
    # Frame styles: no fill, no stroke; the text properties differ per case.
    styles.append(
        '<style:style style:name="Frame" style:family="graphic">'
        '<style:graphic-properties draw:stroke="none" draw:fill="none"/>'
        '</style:style>')
    for marker, scale, _ in SCALE_CASES:
        styles.append(
            f'<style:style style:name="P-{marker}" style:family="paragraph">'
            f'<style:text-properties fo:font-size="24pt" style:text-scale="{scale}"/>'
            '</style:style>')
    # Character background: EditEngine records EE_CHAR_BKGCOLOR in the font, the
    # mapper has to paint it behind the text.
    styles.append(
        '<style:style style:name="P-BACK" style:family="paragraph">'
        '<style:text-properties fo:font-size="24pt" fo:background-color="#ffff00"/>'
        '</style:style>')
    styles.append(
        '<style:style style:name="P-PLAIN" style:family="paragraph">'
        '<style:text-properties fo:font-size="24pt"/>'
        '</style:style>')
    # Lines and shapes.
    for name, dots, dot_len, dashes, dash_len, distance in DASHES:
        styles.append(
            f'<draw:stroke-dash draw:name="{name}" draw:style="rect" '
            f'draw:dots1="{dots}" draw:dots1-length="{mm(dot_len)}" '
            f'draw:dots2="{dashes}" draw:dots2-length="{mm(dash_len)}" '
            f'draw:distance="{mm(distance)}"/>')
    for name, dash, width in LINE_CASES:
        stroke = 'solid' if not dash else 'dash'
        extra = f' draw:stroke-dash="{dash}"' if dash else ''
        styles.append(
            f'<style:style style:name="L-{name}" style:family="graphic">'
            f'<style:graphic-properties draw:stroke="{stroke}"{extra} '
            f'svg:stroke-width="{mm(width)}" svg:stroke-color="#1a3d7c" '
            f'draw:fill="none"/>'
            '</style:style>')
    # Filled shapes.
    for index, (marker, _, _, properties) in enumerate(FILL_CASES):
        styles.append(
            f'<style:style style:name="F-{index}" style:family="graphic">'
            f'{properties}</style:style>')
    # Non-rectangular gradient fills (polygons and an ellipse).
    for index, (_, _, _, _, gradient) in enumerate(POLYGON_FILLS):
        styles.append(
            f'<style:style style:name="F-POLY-{index}" style:family="graphic">'
            f'<style:graphic-properties draw:stroke="none" draw:fill="gradient" '
            f'draw:fill-gradient-name="{gradient}"/></style:style>')
    # Text direction.
    styles.append(
        '<style:style style:name="Frame-Vertical" style:family="graphic">'
        '<style:graphic-properties draw:stroke="none" draw:fill="none"/>'
        '<style:paragraph-properties style:writing-mode="tb-rl"/>'
        '<style:text-properties fo:font-size="18pt"/>'
        '</style:style>')
    styles.append(
        '<style:style style:name="P-Vertical" style:family="paragraph">'
        '<style:paragraph-properties style:writing-mode="tb-rl"/>'
        '<style:text-properties fo:font-size="18pt"/>'
        '</style:style>')
    styles.append(
        '<style:style style:name="P-RTL" style:family="paragraph">'
        '<style:paragraph-properties style:writing-mode="rl-tb"/>'
        '<style:text-properties fo:font-size="18pt"/>'
        '</style:style>')
    styles.append(
        '<style:style style:name="P-Horizontal" style:family="paragraph">'
        '<style:paragraph-properties style:writing-mode="lr-tb"/>'
        '<style:text-properties fo:font-size="18pt"/>'
        '</style:style>')
    return ''.join(styles)


# --------------------------------------------------------------------------
# pages
# --------------------------------------------------------------------------

def text_frame(style, x, y, width, height, paragraph, body):
    return (f'   <draw:frame draw:style-name="{style}" draw:layer="layout" '
            f'svg:x="{mm(x)}" svg:y="{mm(y)}" svg:width="{mm(width)}" '
            f'svg:height="{mm(height)}">\n'
            f'    <draw:text-box><text:p text:style-name="{paragraph}">{body}</text:p>'
            f'</draw:text-box>\n   </draw:frame>')


def page_scale():
    frames = []
    y = 15.0
    for marker, _, _ in SCALE_CASES:
        frames.append(text_frame('Frame', 10, y, 200, 14,
                                 f'P-{marker}', f'{marker} scaled text reference'))
        y += 22.0
    frames.append(text_frame('Frame', 10, y, 200, 14, 'P-BACK',
                             'DRAW-BACK character background'))
    y += 22.0
    frames.append(text_frame('Frame', 10, y, 200, 14, 'P-PLAIN',
                             'DRAW-BACK-NONE no background'))
    return '\n'.join(frames)


def page_lines():
    shapes = []
    y = 20.0
    for marker, dash, width in LINE_CASES:
        shapes.append(
            f'   <draw:line draw:style-name="L-{marker}" draw:layer="layout" '
            f'svg:x1="30mm" svg:y1="{mm(y)}" svg:x2="150mm" svg:y2="{mm(y)}"/>')
        shapes.append(
            f'   <draw:frame draw:style-name="Frame" draw:layer="layout" '
            f'svg:x="155mm" svg:y="{mm(y - 4)}" svg:width="120mm" svg:height="8mm">'
            f'<draw:text-box><text:p text:style-name="P-Plain-Label">{marker}'
            f'</text:p></draw:text-box></draw:frame>')
        # A shape with the same stroke, so the mapping is checked on a closed
        # path as well (rectangle joins, ellipse arcs).
        shapes.append(
            f'   <draw:rect draw:style-name="L-{marker}" draw:layer="layout" '
            f'svg:x="30mm" svg:y="{mm(y + 3)}" svg:width="40mm" svg:height="9mm"/>')
        y += 26.0
    # Dashed ellipse and a dash-dot polygon.
    shapes.append(
        '   <draw:ellipse draw:style-name="L-LINE-DOTTED" draw:layer="layout" '
        'svg:x="110mm" svg:y="175mm" svg:width="60mm" svg:height="25mm"/>')
    shapes.append(
        '   <draw:custom-shape draw:style-name="L-LINE-DASHDOT" draw:layer="layout" '
        'svg:x="200mm" svg:y="175mm" svg:width="60mm" svg:height="25mm">'
        '<text:p/>'
        '<draw:enhanced-geometry draw:type="non-primitive" '
        'draw:enhanced-path="M 0 0 L 21600 0 L 10800 21600 Z"/>'
        '</draw:custom-shape>')
    return '\n'.join(shapes)


def page_fills():
    shapes = []
    for index, (marker, x, y, _) in enumerate(FILL_CASES):
        shapes.append(
            f'   <draw:rect draw:style-name="F-{index}" draw:layer="layout" '
            f'svg:x="{mm(x)}" svg:y="{mm(y)}" svg:width="{mm(FILL_SIZE[0])}" '
            f'svg:height="{mm(FILL_SIZE[1])}"/>')
        shapes.append(
            f'   <draw:frame draw:style-name="Frame" draw:layer="layout" '
            f'svg:x="{mm(x)}" svg:y="{mm(y + FILL_SIZE[1] + 1)}" '
            f'svg:width="120mm" svg:height="8mm">'
            f'<draw:text-box><text:p text:style-name="P-Plain-Label">{marker}'
            f'</text:p></draw:text-box></draw:frame>')
    return '\n'.join(shapes)


def page_gradients():
    """Non-rectangular gradient fills: two polygons and an ellipse.

    VCL records a gradient of a poly-polygon as an XGRAD sequence whose
    GRADIENTEX action carries the shape; the shading itself is painted on the
    bounding box of the shape and clipped to it.
    """
    shapes = []
    for index, (marker, x, y, shape, _) in enumerate(POLYGON_FILLS):
        width, height = FILL_SIZE
        if shape == 'ellipse':
            shapes.append(
                f'   <draw:ellipse draw:style-name="F-POLY-{index}" draw:layer="layout" '
                f'svg:x="{mm(x)}" svg:y="{mm(y)}" svg:width="{mm(width)}" '
                f'svg:height="{mm(height)}"/>')
        else:
            points = POLYGON_POINTS if shape == 'triangle' else star_points()
            shapes.append(
                f'   <draw:polygon draw:style-name="F-POLY-{index}" draw:layer="layout" '
                f'svg:x="{mm(x)}" svg:y="{mm(y)}" svg:width="{mm(width)}" '
                f'svg:height="{mm(height)}" svg:viewBox="0 0 1000 1000" '
                f'draw:points="{points}"/>')
        shapes.append(
            f'   <draw:frame draw:style-name="Frame" draw:layer="layout" '
            f'svg:x="{mm(x)}" svg:y="{mm(y + height + 1)}" '
            f'svg:width="120mm" svg:height="8mm">'
            f'<draw:text-box><text:p text:style-name="P-Plain-Label">{marker}'
            f'</text:p></draw:text-box></draw:frame>')
    return '\n'.join(shapes)


def page_direction():
    return '\n'.join([
        text_frame('Frame', 20, 10, 120, 12, 'P-Horizontal',
                   'DRAW-HORIZONTAL horizontal reference'),
        text_frame('Frame-Vertical', 20, 30, 30, 140, 'P-Vertical',
                   f'DRAW-VERTICAL {VERTICAL_TEXT}'),
        text_frame('Frame-Vertical', 70, 30, 30, 140, 'P-Vertical',
                   f'DRAW-VERTICAL-LATIN {VERTICAL_TEXT} {VERTICAL_LATIN}'),
        text_frame('Frame', 120, 30, 140, 30, 'P-RTL',
                   f'DRAW-RTL {ARABIC}'),
        text_frame('Frame', 120, 80, 140, 30, 'P-Horizontal',
                   f'DRAW-LTR {ARABIC}'),
    ])


PAGES = [
    ('Scale', page_scale),
    ('Lines', page_lines),
    ('Fills', page_fills),
    ('Direction', page_direction),
    ('Gradients', page_gradients),
]


def build_draw():
    pages = []
    for index, (name, builder) in enumerate(PAGES):
        pages.append(
            f'  <draw:page draw:name="{name}" draw:style-name="dp1" '
            f'draw:master-page-name="Default">\n{builder()}\n  </draw:page>')
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.graphics">
 <office:meta>
  <dc:title>Draw OFD common primitives</dc:title>
  <meta:generator>make-draw-samples.py</meta:generator>
 </office:meta>
 <office:automatic-styles>
  <style:page-layout style:name="pm1">
   <style:page-layout-properties fo:page-width="{mm(PAGE_WIDTH)}"
       fo:page-height="{mm(PAGE_HEIGHT)}" fo:margin="0mm"
       style:print-orientation="landscape"/>
  </style:page-layout>
  {common_styles()}
  {gradient_definitions()}
  <style:style style:name="dp1" style:family="drawing-page">
   <style:drawing-page-properties draw:fill="solid" draw:fill-color="#ffffff"/>
  </style:style>
  <style:style style:name="P-Plain-Label" style:family="paragraph">
   <style:text-properties fo:font-size="10pt"/>
  </style:style>
 </office:automatic-styles>
 <office:styles/>
 <office:master-styles>
  <style:master-page style:name="Default" style:page-layout-name="pm1"
      draw:style-name="dp1"/>
 </office:master-styles>
 <office:body>
  <office:drawing>
{chr(10).join(pages)}
  </office:drawing>
 </office:body>
</office:document>
'''


def main():
    out_dir = sys.argv[1] if len(sys.argv) > 1 else '.'
    os.makedirs(out_dir, exist_ok=True)
    target = os.path.join(out_dir, 'draw-elements.fodg')
    with open(target, 'w', encoding='utf-8') as stream:
        stream.write(build_draw())
    print(target)
    return 0


if __name__ == '__main__':
    sys.exit(main())
