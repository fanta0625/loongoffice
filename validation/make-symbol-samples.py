#!/usr/bin/env python3
"""Writer and Impress samples for the OFD font fallback and symbol glyph checks.

    make-symbol-samples.py <out-dir>

The samples contain the four cases the export has to get right (C7 of the OFD
development plan):

``BULLET``
    The list bullets of current Writer/Impress: OpenSymbol with the Unicode
    characters U+2022 / U+25E6 / U+25AA.  They must stay text objects (a reader
    without OpenSymbol draws them from a fallback font).
``PUA``
    A legacy bullet list that older documents still carry: OpenSymbol with the
    private use code points U+F0B7 / U+F0A7.  Current OpenSymbol has no glyph
    for those, so the run must stay a text object as well (see the README).
``WINGDINGS``
    Wingdings characters (U+F06C filled circle, U+F0FC checkmark), the way Word
    and PowerPoint bullets are imported.  The face maps the code points through
    its symbol cmap, so the export writes filled glyph outlines and the bullet
    survives a reader without Wingdings.
``TEXT``
    Ordinary runs of named fonts that must keep their family names.

The generated flat XML is converted with ``soffice --convert-to`` before the
export; no UNO session is needed (see validation/run-ofd-symbol-fallback.sh).
"""
import argparse
import os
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

#: Characters of the current Writer list styles (Unicode, open to any reader).
BULLET_L1 = '\u2022'
BULLET_L2 = '\u25e6'
BULLET_L3 = '\u25aa'
#: The private use bullets of documents written by older versions.
PUA_BULLET = '\uf0b7'
PUA_SQUARE = '\uf0a7'
#: Wingdings: private use code points of the Windows symbol face.
WINGDING_CIRCLE = '\uf06c'
WINGDING_CHECK = '\uf0fc'

MARK = {
    'bullet': 'MARK-BULLET',
    'pua': 'MARK-PUA',
    'wingdings': 'MARK-WINGDINGS',
    'text': 'MARK-TEXT',
}


def font_face(name, family=None, symbol=False):
    family = family if family is not None else name
    charset = ' style:font-charset="x-symbol"' if symbol else ''
    return ('<style:font-face style:name="%s" svg:font-family="&apos;%s&apos;"%s/>'
            % (name, family, charset))


def list_style(name, levels):
    out = ['<text:list-style style:name="%s">' % name]
    for level, (bullet, font) in enumerate(levels, start=1):
        out.append(
            '<text:list-level-style-bullet text:level="%d" text:bullet-char="%s">'
            '<style:list-level-properties text:space-before="%scm" '
            'text:min-label-width="0.6cm"/>'
            '<style:text-properties style:font-name="%s"/>'
            '</text:list-level-style-bullet>' % (level, bullet, 0.5 + 0.6 * (level - 1), font))
    out.append('</text:list-style>')
    return '\n   '.join(out)


WRITER_LISTS = {
    'Lbullet': [(BULLET_L1, 'OpenSymbol')],
    'Lpua': [(PUA_BULLET, 'OpenSymbol')],
    'Lwing': [(WINGDING_CIRCLE, 'Wingdings')],
}


def writer():
    faces = '\n'.join([
        font_face('OpenSymbol', symbol=True),
        font_face('Wingdings', symbol=True),
        font_face('Liberation Serif'),
        font_face('宋体', '宋体'),
    ])
    styles = '\n   '.join(list_style(name, levels) for name, levels in WRITER_LISTS.items())
    styles += """
   <text:list-style style:name="Lnum">
    <text:list-level-style-number text:level="1" text:num-format="1." text:num-suffix=" ">
     <style:list-level-properties text:space-before="0.5cm" text:min-label-width="0.6cm"/>
    </text:list-level-style-number>
   </text:list-style>"""

    automatic_styles = """
   <style:page-layout style:name="PM1">
    <style:page-layout-properties fo:page-width="28cm" fo:page-height="15.75cm" fo:orientation="landscape" fo:margin="1cm"/>
   </style:page-layout>
   <style:style style:name="PBullet" style:family="paragraph" style:parent-style-name="Standard" style:list-style-name="Lbullet"/>
   <style:style style:name="PPua" style:family="paragraph" style:parent-style-name="Standard" style:list-style-name="Lpua"/>
   <style:style style:name="PWing" style:family="paragraph" style:parent-style-name="Standard" style:list-style-name="Lwing"/>
   <style:style style:name="PNum" style:family="paragraph" style:parent-style-name="Standard" style:list-style-name="Lnum"/>
   <style:style style:name="TWing" style:family="text"><style:text-properties style:font-name="Wingdings"/></style:style>
   <style:style style:name="TPua" style:family="text"><style:text-properties style:font-name="OpenSymbol"/></style:style>
   <style:style style:name="TSerif" style:family="text"><style:text-properties style:font-name="Liberation Serif"/></style:style>
   <style:style style:name="TSong" style:family="text"><style:text-properties style:font-name="宋体"/></style:style>"""

    def items(*texts):
        return ''.join('<text:list-item><text:p text:style-name="Standard">%s</text:p>'
                       '</text:list-item>' % text for text in texts)

    body = """
  <text:h text:style-name="Heading_20_1" text:outline-level="1">%s</text:h>
  <text:p text:style-name="Standard">Writer bullets (OpenSymbol, U+2022/U+25AA):</text:p>
  <text:list text:style-name="Lbullet">%s</text:list>
  <text:p text:style-name="Standard">Legacy private use bullets (OpenSymbol, U+F0B7/U+F0A7):</text:p>
  <text:list text:style-name="Lpua">%s</text:list>
  <text:p text:style-name="Standard">Wingdings bullets (U+F06C):</text:p>
  <text:list text:style-name="Lwing">%s</text:list>
  <text:p text:style-name="Standard">Numbered list:</text:p>
  <text:list text:style-name="Lnum">%s</text:list>
  <text:p text:style-name="Standard">Wingdings characters in text:
   <text:span text:style-name="TWing">%s %s</text:span> between normal text.</text:p>
  <text:p text:style-name="Standard">Legacy private use characters: <text:span text:style-name="TPua">%s</text:span>.</text:p>
  <text:p text:style-name="Standard">%s <text:span text:style-name="TSerif">Liberation Serif</text:span>
   and <text:span text:style-name="TSong">宋体中文</text:span> stay as they are.</text:p>
""" % (MARK['bullet'], items('first item', 'second item'), items('legacy item', 'legacy item 2'),
       items('wingdings item', 'wingdings item 2'), items('one', 'two'),
       WINGDING_CIRCLE, WINGDING_CHECK, PUA_BULLET, MARK['text'])

    # The private use marks of each case, so the checker can find the runs.
    body += ('  <text:p text:style-name="Standard">%s</text:p>\n'
             '  <text:p text:style-name="Standard">%s</text:p>\n' % (MARK['pua'], MARK['wingdings']))

    return ('<?xml version="1.0" encoding="UTF-8"?>\n'
            '<office:document %s office:mimetype="application/vnd.oasis.opendocument.text">\n'
            '<office:font-face-decls>\n%s\n</office:font-face-decls>\n'
            '<office:styles>\n   %s\n  </office:styles>\n'
            '<office:automatic-styles>%s\n  </office:automatic-styles>\n'
            '<office:body><office:text>%s</office:text></office:body>\n'
            '</office:document>\n' % (NS, faces, styles, automatic_styles, body))


def impress():
    faces = '\n'.join([
        font_face('OpenSymbol', symbol=True),
        font_face('Wingdings', symbol=True),
        font_face('Liberation Sans'),
    ])
    styles = '\n   '.join(list_style(name, levels) for name, levels in WRITER_LISTS.items())
    masters = '<style:master-page style:name="Default" style:page-layout-name="PM1"/>' 
    automatic_styles = """
   <style:page-layout style:name="PM1">
    <style:page-layout-properties fo:page-width="28cm" fo:page-height="15.75cm" fo:orientation="landscape" fo:margin="1cm"/>
   </style:page-layout>
   <style:style style:name="PBullet" style:family="paragraph" style:parent-style-name="Standard" style:list-style-name="Lbullet"/>
   <style:style style:name="PWing" style:family="paragraph" style:parent-style-name="Standard" style:list-style-name="Lwing"/>
   <style:style style:name="TWing" style:family="text"><style:text-properties style:font-name="Wingdings"/></style:style>
   <style:style style:name="dp1" style:family="drawing-page">
    <style:drawing-page-properties presentation:background-visible="true" presentation:background-objects-visible="true"/>
   </style:style>"""

    def frame(text, height='8cm'):
        return ('<draw:frame presentation:class="title" presentation:style-name="Title" '
                'draw:layer="layout" svg:width="24cm" svg:height="%s" svg:x="1.5cm" '
                'svg:y="1.5cm"><draw:text-box>%s</draw:text-box></draw:frame>' % (height, text))

    def items(*texts):
        return ''.join('<text:list-item><text:p text:style-name="Standard">%s</text:p>'
                       '</text:list-item>' % text for text in texts)

    page1 = frame(
        '<text:p text:style-name="Standard">%s slide bullets</text:p>'
        '<text:list text:style-name="Lbullet">%s</text:list>' % (MARK['bullet'],
                                                                items('bullet item one', 'bullet item two')))
    # Impress replaces the list style of a text box with its own outline
    # numbering, so the Wingsdings case of the presentation is a text run.
    page2 = frame(
        '<text:p text:style-name="Standard">%s slide Wingdings</text:p>'
        '<text:p text:style-name="Standard"><text:span text:style-name="TWing">%s %s</text:span> '
        'wingdings run</text:p>'
        '<text:list text:style-name="Lbullet">%s</text:list>' % (
            MARK['wingdings'], WINGDING_CIRCLE, WINGDING_CHECK,
            items('slide bullet one', 'slide bullet two')))

    pages = """
  <draw:page draw:name="page1" draw:style-name="dp1" draw:master-page-name="Default">%s</draw:page>
  <draw:page draw:name="page2" draw:style-name="dp1" draw:master-page-name="Default">%s</draw:page>
""" % (page1, page2)

    return ('<?xml version="1.0" encoding="UTF-8"?>\n'
            '<office:document %s office:mimetype="application/vnd.oasis.opendocument.presentation">\n'
            '<office:font-face-decls>\n%s\n</office:font-face-decls>\n'
            '<office:styles>\n   %s\n  </office:styles>\n'
            '<office:automatic-styles>%s\n  </office:automatic-styles>\n'
            '<office:master-styles>%s</office:master-styles>\n'
            '<office:body><office:presentation>%s</office:presentation></office:body>\n'
            '</office:document>\n' % (NS, faces, styles, automatic_styles, masters, pages))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('outdir')
    args = parser.parse_args()
    os.makedirs(args.outdir, exist_ok=True)
    with open(os.path.join(args.outdir, 'symbol-writer.fodt'), 'w', encoding='utf-8') as f:
        f.write(writer())
    with open(os.path.join(args.outdir, 'symbol-impress.fodp'), 'w', encoding='utf-8') as f:
        f.write(impress())
    return 0


if __name__ == '__main__':
    sys.exit(main())
