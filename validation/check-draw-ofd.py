#!/usr/bin/env python3
"""Checks the Draw sample of the common primitive regression (D1).

    check-draw-ofd.py <draw-elements.ofd> <draw-elements.pdf>

The sample is written by ``make-draw-samples.py``: a four page Draw document
with the common mappings every module has to produce, so that the Draw paint
path (sd/EditEngine) is covered as well as the Writer, Calc and Impress ones.
This script reads the page XML and verifies

  page 1  Scale      the ``HScale`` of the scaled runs (100/50/150/58 %) and the
                     width of the text objects, and the character background of
                     ``DRAW-BACK`` as a filled rect behind (and only behind) that
                     run,
  page 2  Lines      the ``DashPattern`` of every line style (dotted, dashed,
                     dash-dot, dash-dot-dot) on a line and on a rectangle, the
                     hairline width and the thick line,
  page 3  Fills      that the continuous rectangular gradients are a path
                     filled with an axial or radial shading over the geometry of
                     the shape only, that hatching and a bitmap fill are
                     rasterised over that same geometry (no page sized raster),
                     and that a 40 % opaque shape gets ``Alpha`` 102,
  page 5  Gradients  that a continuous gradient of a polygon or an ellipse is
                     one path of that shape filled with the shading, with the
                     even-odd rule and without a rasterised copy.

The vertical/RTL page is checked by ``check-ofd-vertical.py`` (``draw-vertical``
and ``draw-rtl``).  The page count is compared with the PDF reference.  On
failure the script prints one line per problem and exits nonzero.
"""
import argparse
import re
import subprocess
import sys
import zipfile

#: Character scaling cases: marker, expected scale (the OFD ``HScale``).
SCALE_CASES = [('SCALE-100', 1.0), ('SCALE-50', 0.5), ('SCALE-150', 1.5),
               ('SCALE-58', 0.58)]

#: First line of the stroke page and the distance between two cases (mm).
LINE_Y = 20.0
LINE_STEP = 26.0

#: Stroke cases: marker, expected DashPattern in millimetres (empty = solid),
#: stroke width in millimetres.
LINE_CASES = [
    ('LINE-SOLID', (), 0.5),
    ('LINE-HAIRLINE', (), 0.0),
    ('LINE-DOTTED', (0.3, 1.2), 0.5),
    ('LINE-DASH', (3.0, 1.5), 0.5),
    ('LINE-DASHDOT', (0.3, 1.5, 3.0, 1.5), 0.5),
    ('LINE-DASHDOTDOT', (0.3, 1.5, 0.3, 1.5, 3.0, 1.5), 0.5),
    ('LINE-THICK', (), 2.0),
]

#: Size of the filled shapes (mm).
FILL_SIZE = (75.0, 65.0)

#: Filled shapes whose continuous gradient becomes a path with a shading:
#: marker, x, y and the shading element of the OFD fill.
SHADED_FILLS = [('GRADIENT-LINEAR', 15.0, 20.0, 'AxialShd'),
                ('GRADIENT-RADIAL', 110.0, 20.0, 'RadialShd'),
                ('GRADIENT-AXIAL', 205.0, 20.0, 'AxialShd')]

#: Filled shapes that keep the rasterised fallback (OFD has no hatch shading).
RASTER_FILLS = [('FILL-HATCH', 15.0, 105.0), ('FILL-BITMAP', 110.0, 105.0)]

#: The solid fill with 40 % opacity and its expected OFD Alpha.
OPACITY_FILL = ('FILL-OPACITY', 205.0, 105.0, 102)

#: Non-rectangular gradient fills of page 5 and the shading element of each:
#: marker, x, y, the shading of the OFD fill and whether the shape fills its
#: whole box (the star leaves the corners of the box empty).
POLYGON_FILLS = [('GRADIENT-POLYGON-LINEAR', 15.0, 20.0, 'AxialShd', True),
                 ('GRADIENT-POLYGON-RADIAL', 110.0, 20.0, 'RadialShd', False),
                 ('GRADIENT-CURVE-AXIAL', 205.0, 20.0, 'AxialShd', True)]

#: Yellow character background of the sample.
BACKGROUND_COLOR = [255, 255, 0]

TOLERANCE = 0.1


class Object:
    def __init__(self, xml, kind):
        self.xml = xml
        self.kind = kind
        self.boundary = numbers(re.search(r'Boundary="([^"]*)"', xml).group(1))
        self.attributes = attributes(xml.split('>')[0])
        self.text = ''.join(re.findall(r'<ofd:TextCode[^>]*>([^<]*)</ofd:TextCode>', xml))
        self.colors = {}
        for element in ('FillColor', 'StrokeColor'):
            match = re.search(r'<ofd:%s ([^/]*)/>' % element, xml)
            found = re.search(r'Value="([^"]*)"', match.group(1)) if match else None
            if found:
                self.colors[element] = [round(float(v)) for v in found.group(1).split()]

    @property
    def x(self):
        return self.boundary[0]

    @property
    def y(self):
        return self.boundary[1]

    @property
    def width(self):
        return self.boundary[2]

    @property
    def height(self):
        return self.boundary[3]

    @property
    def right(self):
        return self.x + self.width

    @property
    def bottom(self):
        return self.y + self.height

    @property
    def dashes(self):
        value = self.attributes.get('DashPattern')
        return [float(v) for v in value.split()] if value else []

    @property
    def line_width(self):
        return float(self.attributes.get('LineWidth', '0'))

    @property
    def alpha(self):
        return int(self.attributes.get('Alpha', '255'))


def attributes(tag):
    return dict(re.findall(r'([A-Za-z]+)="([^"]*)"', tag))


def numbers(text):
    return [float(value) for value in text.split()] if text else []


def read_archive(path):
    with zipfile.ZipFile(path) as archive:
        pages = sorted(name for name in archive.namelist()
                       if re.fullmatch(r'Doc_0/Pages/Page_\d+/Content\.xml', name))
        contents = [archive.read(name).decode('utf-8') for name in pages]
    return contents


def objects(content):
    result = []
    pattern = re.compile(r'<ofd:(TextObject|PathObject|ImageObject)\b.*?</ofd:\1>', re.S)
    for match in pattern.finditer(content):
        result.append(Object(match.group(0), match.group(1)))
    return result


def overlapping(boxes, x, y, width, height, tolerance=0.5):
    """Objects whose box intersects the given box."""
    return [o for o in boxes
            if o.right > x - tolerance and o.x < x + width + tolerance
            and o.bottom > y - tolerance and o.y < y + height + tolerance]


def close(value, expected, tolerance=TOLERANCE):
    return abs(value - expected) <= tolerance


def check_scale(content, problems):
    page = objects(content)
    texts = [o for o in page if o.kind == 'TextObject']
    paths = [o for o in page if o.kind == 'PathObject']

    reference = None
    for marker, scale in SCALE_CASES:
        runs = [t for t in texts if marker in t.text]
        if not runs:
            problems.append('%s: no text object in the OFD page' % marker)
            continue
        run = runs[0]
        if reference is None:
            reference = run
        hscale = run.attributes.get('HScale')
        if scale == 1.0:
            if hscale is not None:
                problems.append('%s: unexpected HScale %s' % (marker, hscale))
        elif hscale is None:
            problems.append('%s: no HScale, expected %.2f' % (marker, scale))
        elif abs(float(hscale) - scale) > 0.01:
            problems.append('%s: HScale %s, expected %.2f' % (marker, hscale, scale))
        # The recorded advances are already scaled, so the run is about as wide
        # as the scale says.  VCL rounds every character advance of the scaled
        # font, so the sum is a few percent off the exact ratio.
        expected = reference.width * scale
        if abs(run.width - expected) > max(1.0, 0.05 * expected):
            problems.append('%s: width %.2f mm, expected %.2f mm (scale %.2f)'
                            % (marker, run.width, expected, scale))

    # The character background is a filled rect behind the run, and only there.
    for marker, expected in (('DRAW-BACK', True), ('DRAW-BACK-NONE', False)):
        runs = [t for t in texts if t.text.startswith(marker + ' ')]
        if not runs:
            problems.append('%s: no text object in the OFD page' % marker)
            continue
        run = runs[0]
        behind = [p for p in overlapping(paths, run.x, run.y, run.width, run.height)
                  if p.attributes.get('Fill') == 'true'
                  and p.colors.get('FillColor') == BACKGROUND_COLOR]
        if not expected:
            if behind:
                problems.append('%s: an unexpected character background was written' % marker)
            continue
        if not behind:
            problems.append('%s: no filled character background behind the run' % marker)
            continue
        background = behind[0]
        if background.width < run.width - 1.0 or background.height < run.height - 1.0:
            problems.append('%s: the character background (%.2f x %.2f mm) is smaller than '
                            'the run (%.2f x %.2f mm)' % (marker, background.width,
                                                          background.height, run.width,
                                                          run.height))


def check_lines(content, problems):
    page = objects(content)
    paths = [o for o in page if o.kind == 'PathObject'
             and o.attributes.get('Stroke') == 'true']
    for index, (marker, dashes, width) in enumerate(LINE_CASES):
        y = LINE_Y + index * LINE_STEP
        # The generator draws a line at y and a rectangle starting at y + 3 mm;
        # a thick stroke extends half its width above both.  The dashed ellipse
        # and the polygon at the bottom of the page share that y range, so the
        # x range of the two shapes selects them.
        strokes = [p for p in paths
                   if (close(p.y, y, 1.5) or close(p.y, y + 3, 1.5))
                   and p.x > 25.0 and p.right < 155.0]
        if len(strokes) < 2:
            problems.append('%s: %d stroked path(s) at y=%.1f mm, expected 2 (line and '
                            'rectangle)' % (marker, len(strokes), y))
            continue
        for path in strokes:
            if [round(v, 3) for v in path.dashes] != [round(v, 3) for v in dashes]:
                problems.append('%s: DashPattern %s, expected %s'
                                % (marker, path.dashes, list(dashes)))
            if not close(path.line_width, width, 0.05):
                problems.append('%s: LineWidth %.2f mm, expected %.2f mm'
                                % (marker, path.line_width, width))


def check_fills(content, problems):
    page = objects(content)
    images = [o for o in page if o.kind == 'ImageObject']
    paths = [o for o in page if o.kind == 'PathObject']

    for marker, x, y, shading in SHADED_FILLS:
        width, height = FILL_SIZE
        # The page background is a filled path over the whole page as well, so
        # pick the path that really carries the shading.
        fills = [path for path in overlapping(paths, x, y, width, height)
                 if path.attributes.get('Fill') == 'true'
                 and '<ofd:%s ' % shading in path.xml]
        if not fills:
            problems.append('%s: no filled path with an %s at %.1f %.1f mm'
                            % (marker, shading, x, y))
            continue
        shape = fills[0]
        if not (close(shape.x, x, 0.2) and close(shape.y, y, 0.2)
                and close(shape.width, width, 0.2)
                and close(shape.height, height, 0.2)):
            problems.append('%s: shaded path covers %.2f %.2f %.2f %.2f mm, expected '
                            '%.2f %.2f %.2f %.2f mm' % (marker, shape.x, shape.y,
                                                        shape.width, shape.height,
                                                        x, y, width, height))
        if overlapping(images, x, y, width, height):
            problems.append('%s: the gradient is still rasterised' % marker)

    for marker, x, y in RASTER_FILLS:
        width, height = FILL_SIZE
        tiles = overlapping(images, x, y, width, height)
        if not tiles:
            problems.append('%s: no rasterised fill image' % marker)
            continue
        # The raster must cover the shape and must not leave it: the export
        # rasterises the action geometry, not the clip region or the page.
        x0 = min(t.x for t in tiles)
        y0 = min(t.y for t in tiles)
        x1 = max(t.right for t in tiles)
        y1 = max(t.bottom for t in tiles)
        if not (close(x0, x, 0.2) and close(y0, y, 0.2)
                and close(x1, x + width, 0.2) and close(y1, y + height, 0.2)):
            problems.append('%s: rasterised fill covers %.2f %.2f %.2f %.2f mm, expected '
                            '%.2f %.2f %.2f %.2f mm' % (marker, x0, y0, x1 - x0, y1 - y0,
                                                        x, y, width, height))
        for tile in tiles:
            if tile.x < x - 0.2 or tile.y < y - 0.2 \
                    or tile.right > x + width + 0.2 or tile.bottom > y + height + 0.2:
                problems.append('%s: raster %.2f %.2f %.2f %.2f leaves the shape'
                                % (marker, tile.x, tile.y, tile.width, tile.height))
                break

    marker, x, y, alpha = OPACITY_FILL
    width, height = FILL_SIZE
    # The page background covers the whole page, so look for the shape itself.
    shapes = [p for p in overlapping(paths, x, y, width, height)
              if p.attributes.get('Fill') == 'true'
              and close(p.x, x) and close(p.y, y)
              and close(p.width, width) and close(p.height, height)]
    if not shapes:
        problems.append('%s: no filled path at %.1f %.1f %.1f %.1f mm'
                        % (marker, x, y, width, height))
    elif shapes[0].alpha != alpha:
        problems.append('%s: Alpha %d, expected %d (40 %% opacity)'
                        % (marker, shapes[0].alpha, alpha))


def check_gradient_polygons(content, problems):
    """Page 5: a continuous gradient of a polygon or an ellipse is one path of
    that shape with the shading as its fill."""
    page = objects(content)
    images = [o for o in page if o.kind == 'ImageObject']
    paths = [o for o in page if o.kind == 'PathObject']

    for marker, x, y, shading, exact in POLYGON_FILLS:
        width, height = FILL_SIZE
        # The page background is a filled path over the whole page as well, so
        # pick the path that really carries the shading.
        fills = [path for path in overlapping(paths, x, y, width, height)
                 if path.attributes.get('Fill') == 'true'
                 and '<ofd:%s ' % shading in path.xml]
        if not fills:
            problems.append('%s: no filled path with an %s for the polygon gradient'
                            % (marker, shading))
            continue
        shape = fills[0]
        if exact:
            # The shape fills its bounding box in both directions, so the object
            # is the shape itself and not a raster or the bounding box of a clip.
            if not (close(shape.x, x, 0.3) and close(shape.y, y, 0.3)
                    and close(shape.width, width, 0.3)
                    and close(shape.height, height, 0.3)):
                problems.append('%s: shaded path covers %.2f %.2f %.2f %.2f mm, expected '
                                '%.2f %.2f %.2f %.2f mm' % (marker, shape.x, shape.y,
                                                            shape.width, shape.height,
                                                            x, y, width, height))
        elif not (shape.x >= x - 0.3 and shape.y >= y - 0.3
                  and shape.right <= x + width + 0.3
                  and shape.bottom <= y + height + 0.3):
            problems.append('%s: shaded path %.2f %.2f %.2f %.2f mm leaves its box '
                            '%.2f %.2f %.2f %.2f mm' % (marker, shape.x, shape.y,
                                                        shape.width, shape.height,
                                                        x, y, width, height))
        if shape.attributes.get('Rule') != 'Even-Odd':
            problems.append('%s: the polygon is not filled with the even-odd rule'
                            % marker)
        if '<ofd:AbbreviatedData' not in shape.xml:
            problems.append('%s: the shaded path carries no geometry' % marker)
        if overlapping(images, x, y, width, height):
            problems.append('%s: the polygon gradient is still rasterised' % marker)


def read_pdf_pages(path):
    output = subprocess.run(['pdfinfo', path], capture_output=True, text=True,
                            check=True).stdout
    return int(re.search(r'Pages:\s+(\d+)', output).group(1))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('ofd')
    parser.add_argument('pdf')
    args = parser.parse_args()

    contents = read_archive(args.ofd)
    pages = read_pdf_pages(args.pdf)
    problems = []
    print('pages: OFD %d, PDF %d' % (len(contents), pages))
    if len(contents) != pages:
        problems.append('page count OFD %d != PDF %d' % (len(contents), pages))
    if len(contents) < 3:
        problems.append('the sample has %d pages, expected at least 3' % len(contents))

    for index, name, checker in ((0, 'Scale', check_scale), (1, 'Lines', check_lines),
                                 (2, 'Fills', check_fills),
                                 (4, 'Gradients', check_gradient_polygons)):
        if index >= len(contents):
            continue
        before = len(problems)
        checker(contents[index], problems)
        print('page %d (%s): %s' % (index + 1, name,
                                    'ok' if len(problems) == before else 'FAILED'))

    if problems:
        print('FAILED')
        for problem in problems:
            print('  ' + problem)
        return 1
    print('OK')
    return 0


if __name__ == '__main__':
    sys.exit(main())
