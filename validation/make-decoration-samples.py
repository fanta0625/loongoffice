#!/usr/bin/env python3
"""Creates text decoration samples for the OFD export acceptance run.

Every sample carries one short marker per decoration so that the acceptance
script can find the text run in the OFD page and check the decoration
geometry next to it:

    make-decoration-samples.py writer  out.fodt
    make-decoration-samples.py calc    out.fods
    make-decoration-samples.py impress out.fodp
    make-decoration-samples.py draw    out.fodg

Draw and Impress carry the same EditEngine text (both are painted by sd), the
Draw sample exists to prove that the decoration mapping does not depend on the
presentation paint path.

The markers are ``DECOR-<NAME>`` with ``<NAME>`` from :data:`CASES`; the
acceptance script (``check-ofd-decorations.py``) knows what to expect for each
name.  ``soffice --convert-to odt|ods|odp`` turns the flat XML into a regular
document that the export runs on.
"""
import argparse
import sys

NS = ('xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" '
      'xmlns:style="urn:oasis:names:tc:opendocument:xmlns:style:1.0" '
      'xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0" '
      'xmlns:table="urn:oasis:names:tc:opendocument:xmlns:table:1.0" '
      'xmlns:draw="urn:oasis:names:tc:opendocument:xmlns:drawing:1.0" '
      'xmlns:presentation="urn:oasis:names:tc:opendocument:xmlns:presentation:1.0" '
      'xmlns:fo="urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0" '
      'xmlns:svg="urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0" '
      'xmlns:xlink="http://www.w3.org/1999/xlink" '
      'xmlns:dc="http://purl.org/dc/elements/1.1/" '
      'xmlns:meta="urn:oasis:names:tc:opendocument:xmlns:meta:1.0" '
      'office:version="1.3"')

#: One entry per decoration case: marker name, text style properties.
CASES = [
    ('UNDERLINE-SINGLE',
     'style:text-underline-style="solid" style:text-underline-type="single" '
     'style:text-underline-width="auto"'),
    ('UNDERLINE-DOUBLE',
     'style:text-underline-style="solid" style:text-underline-type="double" '
     'style:text-underline-width="auto"'),
    # Small font: VCL keeps the two lines of a double underline 1 + DPIY/150 device
    # pixels apart, which is what keeps a six point double underline from merging.
    # Writer only, the fixed grid of the Impress and Draw samples has no room for
    # another frame (the geometry is covered by the unit tests for every module).
    ('UNDERLINE-DOUBLE-SMALL',
     'style:text-underline-style="solid" style:text-underline-type="double" '
     'style:text-underline-width="auto" fo:font-size="6pt"'),
    ('UNDERLINE-DOTTED', 'style:text-underline-style="dotted"'),
    ('UNDERLINE-DASH', 'style:text-underline-style="dash"'),
    ('UNDERLINE-LONGDASH', 'style:text-underline-style="long-dash"'),
    ('UNDERLINE-DASHDOT', 'style:text-underline-style="dot-dash"'),
    ('UNDERLINE-DASHDOTDOT', 'style:text-underline-style="dot-dot-dash"'),
    ('UNDERLINE-WAVE', 'style:text-underline-style="wave"'),
    ('UNDERLINE-BOLD', 'style:text-underline-style="solid" '
                       'style:text-underline-width="bold"'),
    ('OVERLINE-BLUE', 'style:text-overline-style="solid" '
                      'style:text-overline-color="#0000cc"'),
    ('STRIKEOUT-PLAIN', 'style:text-line-through-style="solid"'),
    ('STRIKEOUT-REDTEXT', 'style:text-line-through-style="solid" '
                          'fo:color="#cc0000"'),
    ('STRIKEOUT-DOUBLE', 'style:text-line-through-style="solid" '
                         'style:text-line-through-type="double"'),
    ('UNDERLINE-RED', 'style:text-underline-style="solid" '
                      'style:text-underline-color="#cc0000"'),
    ('EMPHASIS-DOT', 'style:text-emphasize="dot above"'),
    ('EMPHASIS-CIRCLE', 'style:text-emphasize="circle above"'),
    ('SHADOW', 'fo:text-shadow="1pt 1pt"'),
    ('RELIEF-EMBOSSED', 'style:font-relief="embossed"'),
    ('RELIEF-ENGRAVED', 'style:font-relief="engraved"'),
    ('WORD-LINE', 'style:text-underline-style="solid" '
                  'style:text-underline-mode="skip-white-space"'),
    # Outlined text (Draw's outline font) is emitted as glyph contours, VCL still
    # draws its text lines and emphasis marks.
    ('OUTLINE-UNDERLINE', 'style:text-outline="true" '
                          'style:text-underline-style="solid"'),
    ('OUTLINE-EMPHASIS', 'style:text-outline="true" '
                         'style:text-emphasize="dot above"'),
    # Writer's rotated characters: the run is placed by a CTM, its decoration
    # follows the baseline.  Writer only, the other modules ignore the property.
    ('ROT-CHAR-90', 'style:text-rotation-angle="90" '
                    'style:text-rotation-scale="line-height" '
                    'style:text-underline-style="solid"'),
]

#: Cases that only the Writer sample carries.
WRITER_ONLY = {'ROT-CHAR-90', 'UNDERLINE-DOUBLE-SMALL'}

#: Cases whose decorated part is outlined: the marker itself stays normal text
#: so that the acceptance script can still find the run.
OUTLINED = {'OUTLINE-UNDERLINE', 'OUTLINE-EMPHASIS'}


def marker(case):
    return f'DECOR-{case[0]}'


def decorated_run(case):
    """The decorated text of one case; outlined cases keep the marker plain."""
    name = case[0]
    if name in OUTLINED:
        # The marker stays selectable normal text, the following run carries the
        # outline and the decoration.
        return f'<text:span text:style-name="T-{name}">outlined</text:span>'
    return f'<text:span text:style-name="T-{name}">{marker(case)}</text:span>'


def text_styles(indent='   '):
    styles = []
    for name, properties in CASES:
        styles.append(f'\n{indent}<style:style style:name="T-{name}" '
                      f'style:family="text">\n'
                      f'{indent} <style:text-properties {properties}/>\n'
                      f'{indent}</style:style>')
    return ''.join(styles)


def writer_body():
    paragraphs = []
    for case in CASES:
        name = case[0]
        if name in OUTLINED:
            # The marker stays plain selectable text, the following run carries
            # the outline and the decoration.
            body = f'{marker(case)}  {decorated_run(case)}'
        elif name == 'WORD-LINE':
            body = (f'<text:span text:style-name="T-WORD-LINE">{marker(case)}'
                    f' writer word underline sample</text:span>')
        else:
            body = (f'<text:span text:style-name="T-{name}">{marker(case)}'
                    f' the quick brown fox jumps over the lazy dog</text:span>')
        paragraphs.append(f'  <text:p text:style-name="Standard">{body}</text:p>')
    return '\n'.join(paragraphs)


def writer_page_styles():
    return '''
   <style:default-style style:family="paragraph">
    <style:paragraph-properties fo:hyphenation-ladder-count="no-limit"/>
    <style:text-properties style:font-name="Liberation Serif" fo:font-size="11pt"/>
   </style:default-style>
   <style:style style:name="Standard" style:family="paragraph" style:class="text"/>
   <style:page-layout style:name="PL-A4">
    <style:page-layout-properties fo:page-width="21cm" fo:page-height="29.7cm"
        style:print-orientation="portrait" fo:margin-top="1.5cm"
        fo:margin-bottom="1.5cm" fo:margin-left="2cm" fo:margin-right="2cm"/>
   </style:page-layout>'''


def build_writer():
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.text">
 <office:meta>
  <dc:title>Writer OFD text decorations</dc:title>
  <meta:generator>make-decoration-samples.py</meta:generator>
 </office:meta>
 <office:styles>{writer_page_styles()}</office:styles>
 <office:automatic-styles>{text_styles()}</office:automatic-styles>
 <office:master-styles>
  <style:master-page style:name="Standard" style:page-layout-name="PL-A4"/>
 </office:master-styles>
 <office:body>
  <office:text>
{writer_body()}
  </office:text>
 </office:body>
</office:document>
'''


def build_calc():
    rows = []
    for case in CASES:
        if case[0] in WRITER_ONLY:
            continue
        if case[0] in OUTLINED:
            body = f'{marker(case)}  {decorated_run(case)}'
        else:
            body = f'{decorated_run(case)} calc sample'
        rows.append(f'''    <table:table-row>
     <table:table-cell table:style-name="Cell" office:value-type="string">
      <text:p text:style-name="Cell">{body}</text:p>
     </table:table-cell>
    </table:table-row>''')
    styles = '''
   <style:style style:name="Cell" style:family="paragraph">
    <style:paragraph-properties fo:margin="0cm"/>
    <style:text-properties fo:font-size="12pt"/>
   </style:style>
   <style:style style:name="CellBox" style:family="table-cell">
    <style:table-cell-properties fo:border="0.02cm solid #000000" fo:padding="0.1cm"/>
   </style:style>
   <style:style style:name="T-Table" style:family="table">
    <style:table-properties style:width="17cm" table:align="left"/>
   </style:style>'''
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.spreadsheet">
 <office:meta>
  <dc:title>Calc OFD text decorations</dc:title>
  <meta:generator>make-decoration-samples.py</meta:generator>
 </office:meta>
 <office:automatic-styles>{styles}{text_styles()}</office:automatic-styles>
 <office:body>
  <office:spreadsheet>
   <table:table table:name="Decorations" table:style-name="T-Table">
    <table:table-column table:number-columns-repeated="1"/>
{chr(10).join(rows)}
   </table:table>
  </office:spreadsheet>
 </office:body>
</office:document>
'''


def slide_frames():
    """The decorated text boxes of a slide or a Draw page."""
    frames = []
    for index, case in enumerate([c for c in CASES if c[0] not in WRITER_ONLY]):
        row, column = divmod(index, 2)
        # Keep the run short: the frames are 1 cm high and 1.4 cm apart, so a
        # wrapped line would overlap the next frame.
        if case[0] in OUTLINED:
            body = f'{marker(case)}  {decorated_run(case)}'
        else:
            body = decorated_run(case)
        frames.append(f'''   <draw:frame draw:style-name="Box" draw:text-style-name="Box-Text"
       svg:width="12cm" svg:height="1cm" svg:x="{1 + column * 13}cm"
       svg:y="{1 + row * 1.4}cm">
    <draw:text-box>
     <text:p text:style-name="Box-Text">{body}</text:p>
    </draw:text-box>
   </draw:frame>''')
    return chr(10).join(frames)


def slide_styles():
    return '''
   <style:style style:name="Box" style:family="graphic">
    <style:graphic-properties draw:fill="none" draw:stroke="none"
        style:vertical-pos="top" style:vertical-rel="page"
        style:horizontal-pos="left" style:horizontal-rel="page"/>
   </style:style>
   <style:style style:name="Box-Text" style:family="paragraph">
    <style:text-properties fo:font-size="12pt"/>
   </style:style>'''


def slide_page_layout():
    return '''
   <style:page-layout style:name="PL-Slide">
    <style:page-layout-properties fo:page-width="28cm" fo:page-height="15.8cm"
        style:print-orientation="landscape"/>
   </style:page-layout>'''


def build_impress():
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.presentation">
 <office:meta>
  <dc:title>Impress OFD text decorations</dc:title>
  <meta:generator>make-decoration-samples.py</meta:generator>
 </office:meta>
 <office:automatic-styles>{slide_page_layout()}{slide_styles()}
 {text_styles()}</office:automatic-styles>
 <office:master-styles>
  <style:master-page style:name="Default" style:page-layout-name="PL-Slide"/>
 </office:master-styles>
 <office:body>
  <office:presentation>
   <draw:page draw:name="Decorations" draw:style-name="dp1"
       draw:master-page-name="Default">
{slide_frames()}
   </draw:page>
  </office:presentation>
 </office:body>
</office:document>
'''


def build_draw():
    # The same EditEngine text as the Impress sample, on a Draw page: Draw and
    # Impress share the sd painter, so the OFD mapping has to be identical.
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.graphics">
 <office:meta>
  <dc:title>Draw OFD text decorations</dc:title>
  <meta:generator>make-decoration-samples.py</meta:generator>
 </office:meta>
 <office:styles/>
 <office:automatic-styles>{slide_page_layout()}
   <style:style style:name="dp1" style:family="drawing-page">
    <style:drawing-page-properties draw:fill="solid" draw:fill-color="#ffffff"/>
   </style:style>{slide_styles()}{text_styles()}</office:automatic-styles>
 <office:master-styles>
  <style:master-page style:name="Default" style:page-layout-name="PL-Slide"
      draw:style-name="dp1"/>
 </office:master-styles>
 <office:body>
  <office:drawing>
   <draw:page draw:name="Decorations" draw:style-name="dp1"
       draw:master-page-name="Default">
{slide_frames()}
   </draw:page>
  </office:drawing>
 </office:body>
</office:document>
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('kind', choices=('writer', 'calc', 'impress', 'draw'))
    parser.add_argument('output')
    args = parser.parse_args()
    builder = {'writer': build_writer, 'calc': build_calc, 'impress': build_impress,
               'draw': build_draw}
    with open(args.output, 'w', encoding='utf-8') as stream:
        stream.write(builder[args.kind]())
    print(f'wrote {args.output} ({len(CASES)} decoration cases)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
