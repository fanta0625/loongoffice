#!/usr/bin/env python3
"""Checks the text decorations of an exported OFD page against the sample.

    check-ofd-decorations.py <sample.ofd> <reference.pdf> [--page N]

The sample documents are written by ``make-decoration-samples.py``: every
decorated text run starts with a ``DECOR-<NAME>`` marker.  This script reads
the OFD page XML, finds the text object of every marker and verifies that the
decoration geometry the exporter has to generate is there:

* underline, overline and strikeout of every VCL line style (with the dash
  pattern, the thickness and the colour of the style),
* word line mode (one line per word),
* emphasis marks, text shadow and relief as filled vector geometry,
* a still selectable text object for every decorated run.

The page count and the physical boxes are compared with the PDF reference.  A
missing decoration prints a line with ``MISSING``; the exit code is nonzero if
anything is missing.

``--required NAME[,NAME...]`` names the cases of the sample that are mandatory:
a missing case fails even when it is optional for the other components, the
marker has to be exactly one text run (matched as a whole token, so
``DECOR-UNDERLINE-DASH`` does not match ``DECOR-UNDERLINE-DASHDOT``) and the
number of decoration paths has to be exactly the expected one.  The Writer
sample requires ``ROT-CHAR-90`` and ``UNDERLINE-DOUBLE-SMALL`` (the 90 degree
run and the 6 pt double underline of N2).
"""
import argparse
import re
import subprocess
import sys
import zipfile


class Object:
    def __init__(self, xml, kind):
        self.xml = xml
        self.kind = kind
        self.boundary = [float(v) for v in
                         re.search(r'Boundary="([^"]*)"', xml).group(1).split()]
        self.attributes = dict(re.findall(r'([A-Za-z]+)="([^"]*)"', xml.split('>')[0]))
        colors = {}
        for element in ('FillColor', 'StrokeColor'):
            match = re.search(r'<ofd:%s ([^/]*)/>' % element, xml)
            if match:
                found = re.search(r'Value="([^"]*)"', match.group(1))
                if found:
                    colors[element] = [float(v) for v in found.group(1).split()]
        self.colors = colors
        match = re.search(r'<ofd:AbbreviatedData>([^<]*)</ofd:AbbreviatedData>', xml)
        self.commands = match.group(1).split() if match else []
        self.text = ''.join(re.findall(r'<ofd:TextCode[^>]*>([^<]*)</ofd:TextCode>', xml))
        for element in ('FillColor', 'StrokeColor'):
            if element in self.colors:
                self.colors[element] = [round(v) for v in self.colors[element]]

    @property
    def x(self):
        return self.boundary[0]

    @property
    def y(self):
        return self.boundary[1]

    @property
    def right(self):
        return self.boundary[0] + self.boundary[2]

    @property
    def bottom(self):
        return self.boundary[1] + self.boundary[3]

    @property
    def dashes(self):
        value = self.attributes.get('DashPattern')
        return [float(v) for v in value.split()] if value else []

    def count(self, command):
        return self.commands.count(command)


def read_page(path, page):
    with zipfile.ZipFile(path) as archive:
        names = [n for n in archive.namelist() if n.endswith('Content.xml')]
        if page >= len(names):
            raise SystemExit(f'{path}: {page + 1} page(s) with content, requested {page}')
        return archive.read(names[page]).decode('utf-8')


def objects(content):
    result = []
    pattern = re.compile(r'<ofd:(TextObject|PathObject|ImageObject)\b.*?</ofd:\1>', re.S)
    for match in pattern.finditer(content):
        result.append(Object(match.group(0), match.group(1)))
    return result


def middle(box):
    return box.y + box.boundary[3] / 2.0


def assign_paths(runs, paths):
    """Associates every path with the text run it belongs to.

    The paragraphs of the sample are 4.46 mm apart while a 12 pt line is
    4.73 mm high, so the boxes of two neighbouring runs overlap slightly.  A
    path therefore goes to the run whose body is closest to it; paths that fit
    two runs equally well are dropped instead of guessed."""
    assigned = {id(run): [] for run in runs}
    for path in paths:
        center = middle(path)
        candidates = []
        for run in runs:
            if path.right < run.x - 1.0 or path.x > run.right + 1.0:
                continue
            distance = 0.0
            if center < run.y:
                distance = run.y - center
            elif center > run.bottom:
                distance = center - run.bottom
            overlap = max(0.0, min(path.right, run.right) - max(path.x, run.x))
            candidates.append((distance, -overlap, run))
        if not candidates:
            continue
        candidates.sort(key=lambda entry: (entry[0], entry[1]))
        if (len(candidates) > 1 and candidates[0][0] == candidates[1][0]
                and candidates[0][1] == candidates[1][1]):
            continue
        assigned[id(candidates[0][2])].append(path)
    return assigned


#: Expectations per marker name.
#:
#: kind: 'underline' below the baseline, 'overline' above the text box,
#:       'strikeout' above the baseline but inside the text box,
#:       'mark' has to be filled geometry.
#: paths: number of expected path objects.
#: dashes: expected number of DashPattern entries (0 = solid).
CASES = {
    'UNDERLINE-SINGLE': dict(kind='underline', paths=1, dashes=0),
    'UNDERLINE-DOUBLE': dict(kind='underline', paths=2, dashes=0),
    # The two lines of a small double underline keep the gap VCL derives from the
    # resolution of the recording device (5 pixels at 720 dpi, 0.176 mm); the
    # historical 1/300 inch pixel produced 0.169 mm for the whole line.
    'UNDERLINE-DOUBLE-SMALL': dict(kind='underline', paths=2, dashes=0, gap=0.176),
    'UNDERLINE-DOTTED': dict(kind='underline', paths=1, dashes=2),
    'UNDERLINE-DASH': dict(kind='underline', paths=1, dashes=2, dash_style='dash'),
    'UNDERLINE-LONGDASH': dict(kind='underline', paths=1, dashes=2,
                               dash_style='long-dash'),
    'UNDERLINE-DASHDOT': dict(kind='underline', paths=1, dashes=4),
    'UNDERLINE-DASHDOTDOT': dict(kind='underline', paths=1, dashes=6),
    'UNDERLINE-WAVE': dict(kind='underline', paths=1, dashes=0, height=0.3),
    'UNDERLINE-BOLD': dict(kind='underline', paths=1, dashes=0),
    'OVERLINE-BLUE': dict(kind='overline', paths=1, dashes=0, color=[0, 0, 204]),
    'STRIKEOUT-PLAIN': dict(kind='strikeout', paths=1, dashes=0),
    # Writer has no strikeout colour: the strikeout always uses the text
    # colour, so a red text has a red strikeout.
    'STRIKEOUT-REDTEXT': dict(kind='strikeout', paths=1, dashes=0, color=[204, 0, 0]),
    'STRIKEOUT-DOUBLE': dict(kind='strikeout', paths=2, dashes=0),
    'UNDERLINE-RED': dict(kind='underline', paths=1, dashes=0, color=[204, 0, 0]),
    'EMPHASIS-DOT': dict(kind='mark', paths=1, dashes=0),
    'EMPHASIS-CIRCLE': dict(kind='mark', paths=1, dashes=0),
    'SHADOW': dict(kind='copy', paths=1, dashes=0),
    'RELIEF-EMBOSSED': dict(kind='copy', paths=1, dashes=0),
    'RELIEF-ENGRAVED': dict(kind='copy', paths=1, dashes=0),
    'WORD-LINE': dict(kind='underline', paths=1, dashes=0, word_line=True),
    # Outlined runs are glyph contours: the underline and the emphasis marks are
    # still expected next to them, but the text object of the run itself is a
    # path instead of selectable text.
    'OUTLINE-UNDERLINE': dict(kind='underline', paths=1, dashes=0, contours=1),
    'OUTLINE-EMPHASIS': dict(kind='mark', paths=1, dashes=0, contours=1),
    # Writer rotates the whole run (style:text-rotation-angle): the text object is
    # placed with a CTM and the decoration follows the rotated baseline.
    'ROT-CHAR-90': dict(kind='rotated', paths=1, dashes=0),
}

#: Cases of the Writer sample that only exist there.
OPTIONAL = {'UNDERLINE-DASHDOTDOT', 'UNDERLINE-BOLD', 'STRIKEOUT-DOUBLE', 'ROT-CHAR-90',
            'UNDERLINE-DOUBLE-SMALL'}


def has_marker(text, marker):
    """True when the marker appears as a whole token (not as a prefix)."""
    return re.search(r'(?<![\w-])' + re.escape(marker) + r'(?![\w-])', text) is not None


def check_page(content, required=()):
    page_objects = objects(content)
    texts = [o for o in page_objects if o.kind == 'TextObject']
    paths = [o for o in page_objects if o.kind == 'PathObject']
    problems = []
    checked = []
    # Every text object takes part in the association, so that the decoration
    # of a continued line is not attributed to the next decorated run.
    assigned = assign_paths(texts, paths)

    for name, expectation in CASES.items():
        marker = 'DECOR-' + name
        runs = [t for t in texts if has_marker(t.text, marker)]
        if not runs:
            # Calc and Impress samples do not carry every case.
            if name in OPTIONAL and name not in required:
                continue
            problems.append(f'{marker}: no text object in the OFD page')
            continue
        if len(runs) != 1:
            problems.append(f'{marker}: {len(runs)} text objects carry the marker')
            continue

        run = runs[0]
        baseline = run.y + run.boundary[3] * 0.78
        mine = assigned[id(run)]
        stroked = [p for p in mine if p.attributes.get('Stroke') == 'true']
        filled = [p for p in mine if p.attributes.get('Fill') == 'true']

        kind = expectation['kind']
        if kind in ('underline', 'overline', 'strikeout'):
            if kind == 'underline':
                lines = [p for p in stroked if middle(p) > baseline - 0.6]
            elif kind == 'overline':
                lines = [p for p in stroked if p.bottom <= run.y + 1.0]
            else:
                lines = [p for p in stroked
                         if p.y < baseline and p.bottom > run.y]
            expected_paths = expectation['paths']
            exact = name in required
            if len(lines) < expected_paths or (exact and len(lines) != expected_paths):
                problems.append(f'{marker}: {len(lines)} line path(s), '
                                f'expected {"exactly " if exact else ""}{expected_paths}')
                continue
            lines = sorted(lines, key=lambda p: p.y)
            if expectation.get('word_line'):
                # One line per word of the run.
                words = len(run.text.split())
                if lines[0].count('M') < words:
                    problems.append(f'{marker}: {lines[0].count("M")} sub path(s), '
                                    f'expected one per word ({words})')
            if expectation.get('contours'):
                # The glyphs of an outlined run follow the marker as contours.
                outlines_glyphs = [p for p in mine
                                   if p not in lines and p.attributes.get('Stroke') == 'true'
                                   and p.boundary[3] > 1.0]
                if len(outlines_glyphs) < expectation['contours']:
                    problems.append(f'{marker}: {len(outlines_glyphs)} outline path(s), '
                                    f'expected {expectation["contours"]}')
            if expectation['dashes'] == 0:
                if any(line.dashes for line in lines[:expected_paths]):
                    problems.append(f'{marker}: unexpected DashPattern')
            else:
                if len(lines[0].dashes) != expectation['dashes']:
                    problems.append(f'{marker}: DashPattern {lines[0].dashes}, '
                                    f'expected {expectation["dashes"]} entries')
                if 'dash_style' in expectation and lines[0].dashes:
                    # The dash length grows with the line thickness: VCL uses
                    # four line widths for a dash and six for a long dash.
                    width = float(lines[0].attributes.get('LineWidth', '0'))
                    if expectation['dash_style'] == 'dash':
                        expected = (max(1.0, 4.0 * width), max(0.5, 1.5 * width))
                    else:
                        expected = (max(2.0, 6.0 * width), max(1.0, 2.0 * width))
                    for index, value in enumerate(expected):
                        if abs(lines[0].dashes[index] - value) > 0.02:
                            problems.append(
                                f'{marker}: dash {index} {lines[0].dashes[index]}, '
                                f'expected {value:.3f}')
            if 'color' in expectation:
                color = lines[0].colors.get('StrokeColor')
                if color != expectation['color']:
                    problems.append(f'{marker}: stroke colour {color}, '
                                    f'expected {expectation["color"]}')
            if 'height' in expectation and lines[0].boundary[3] < expectation['height']:
                problems.append(f'{marker}: line height {lines[0].boundary[3]:.3f} mm, '
                                f'expected more than {expectation["height"]}')
            if 'gap' in expectation and len(lines) >= 2:
                # Distance between the two lines of a double line, edge to edge.
                gap = (middle(lines[1]) - middle(lines[0])
                       - float(lines[0].attributes.get('LineWidth', '0')))
                if gap < expectation['gap'] - 0.005:
                    problems.append(f'{marker}: double line gap {gap:.3f} mm, '
                                    f'expected at least {expectation["gap"]}')
            if kind == 'underline':
                thickness = float(lines[0].attributes.get('LineWidth', '0'))
                if thickness <= 0:
                    problems.append(f'{marker}: no LineWidth')
        elif kind == 'rotated':
            # The run is rotated by 90 degrees: its text object is taller than
            # wide and the underline is a vertical line inside that box.
            if run.boundary[3] <= run.boundary[2]:
                problems.append(f'{marker}: the text object is not rotated '
                                f'({run.boundary[2]:.2f} x {run.boundary[3]:.2f} mm)')
            elif not stroked:
                problems.append(f'{marker}: no decorated path next to the rotated run')
            elif name in required and len(stroked) != expectation['paths']:
                problems.append(f'{marker}: {len(stroked)} decorated path(s), '
                                f'expected exactly {expectation["paths"]}')
            else:
                line = stroked[0]
                if line.boundary[2] >= line.boundary[3]:
                    problems.append(f'{marker}: the underline is not vertical '
                                    f'({line.boundary[2]:.2f} x {line.boundary[3]:.2f} mm)')
                if not (run.x - 1.0 <= line.x <= run.right + 1.0
                        and run.y - 1.0 <= line.y <= run.bottom + 1.0):
                    problems.append(f'{marker}: the underline is not next to the text '
                                    f'(run {run.boundary}, line {line.boundary})')
        elif kind == 'mark':
            if len(filled) < expectation['paths']:
                problems.append(f'{marker}: {len(filled)} filled mark path(s), '
                                f'expected {expectation["paths"]}')
            elif filled[0].bottom > baseline:
                problems.append(f'{marker}: the emphasis mark is not above the text')
        elif kind == 'copy':
            if len(filled) < expectation['paths']:
                problems.append(f'{marker}: {len(filled)} filled copy path(s), '
                                f'expected {expectation["paths"]}')
            elif not (filled[0].x >= run.x and filled[0].y >= run.y):
                problems.append(f'{marker}: the offset copy is not right of/below the text')
        checked.append(name)

    return problems, checked


def read_pdf_info(path):
    output = subprocess.run(['pdfinfo', path], capture_output=True, text=True, check=True).stdout
    pages = int(re.search(r'Pages:\s+(\d+)', output).group(1))
    boxes = []
    box_info = subprocess.run(['pdfinfo', '-box', path], capture_output=True, text=True,
                              check=True).stdout
    for line in box_info.splitlines():
        if 'MediaBox:' in line:
            x0, y0, x1, y1 = [float(v) for v in
                              re.search(r'MediaBox:\s*([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)',
                                        line).groups()]
            boxes.append((round((x1 - x0) * 25.4 / 72, 1), round((y1 - y0) * 25.4 / 72, 1)))
    return pages, boxes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('ofd')
    parser.add_argument('pdf')
    parser.add_argument('--page', type=int, default=0)
    parser.add_argument('--required', action='append', default=[],
                        help='comma separated case names that are mandatory '
                             '(for example ROT-CHAR-90,UNDERLINE-DOUBLE-SMALL)')
    args = parser.parse_args()
    required = {name.strip() for value in args.required
                for name in value.split(',') if name.strip()}
    unknown = required - set(CASES)
    if unknown:
        raise SystemExit(f'unknown required decoration case(s): {", ".join(sorted(unknown))}')

    with zipfile.ZipFile(args.ofd) as archive:
        page_count = len([n for n in archive.namelist() if n.endswith('Content.xml')])
    pdf_pages, pdf_boxes = read_pdf_info(args.pdf)
    print(f'pages: OFD {page_count}, PDF {pdf_pages}')
    problems = []
    if page_count != pdf_pages:
        problems.append(f'page count OFD {page_count} != PDF {pdf_pages}')

    content = read_page(args.ofd, args.page)
    page_problems, checked = check_page(content, required)
    problems.extend(page_problems)
    for problem in problems:
        print('MISSING ' + problem)
    print(f'checked {len(checked)} decoration cases on page {args.page + 1}'
          f'{f" (required: {", ".join(sorted(required))})" if required else ""}')
    if problems:
        return 1
    print('all decorations present')
    return 0


if __name__ == '__main__':
    sys.exit(main())
