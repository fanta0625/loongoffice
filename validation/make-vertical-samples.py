#!/usr/bin/env python3
"""Writer / Impress / Calc samples for the OFD vertical text and RTL checks.

    make-vertical-samples.py <out-dir>

The samples of C10 (OFD development plan) are:

``writer-vertical``
    Writer paragraphs with ``style:writing-mode="tb-rl"`` (CJK vertical layout)
    and a horizontal reference paragraph.  The vertical run mixes CJK and
    Latin text so that the export has to keep one advance per character along
    the vertical axis.
``impress-vertical``
    A text box whose graphic style carries ``style:writing-mode="tb-rl"``.
``calc-vertical``
    Calc cells with stacked text (``style:writing-mode="tb-rl"``) and rotated
    text (``style:text-rotation-angle`` 90 / 270).
``rtl``
    Writer paragraphs with ``style:writing-mode="rl-tb"``: Arabic only, Latin
    only and a mixed paragraph, so that the visual order of the recorded
    characters can be compared with the PDF.

The flat XML is converted to a regular document with ``soffice --convert-to``
before the OFD export (see validation/run-ofd-vertical.sh); no UNO session is
needed.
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

#: Vertical CJK text of the Writer sample, one run per style variant.
VERTICAL_TEXT = '\u7ad6\u6392\u6587\u672c\u6d4b\u8bd5'  # 竖排文本测试
VERTICAL_LATIN = 'ABC123'
ARABIC = '\u0645\u0631\u062d\u0628\u0627 \u0628\u0627\u0644\u0639\u0627\u0644\u0645'  # مرحبا بالعالم
ARABIC_B = '\u0627\u0644\u0639\u0631\u0628\u064a\u0629'  # العربية


def vertical_styles():
    return '''
   <style:style style:name="V-Text" style:family="paragraph">
    <style:paragraph-properties style:writing-mode="tb-rl"/>
    <style:text-properties style:font-name="Noto Serif CJK SC" fo:font-size="16pt"/>
   </style:style>
   <style:style style:name="V-Latin" style:family="paragraph">
    <style:paragraph-properties style:writing-mode="tb-rl"/>
    <style:text-properties style:font-name="Liberation Serif" fo:font-size="14pt"/>
   </style:style>
   <style:style style:name="RTL" style:family="paragraph">
    <style:paragraph-properties style:writing-mode="rl-tb"/>
    <style:text-properties style:font-name="Liberation Serif" fo:font-size="14pt"/>
   </style:style>
   <style:style style:name="LTR" style:family="paragraph">
    <style:paragraph-properties style:writing-mode="lr-tb"/>
    <style:text-properties style:font-name="Liberation Serif" fo:font-size="14pt"/>
   </style:style>
   <style:style style:name="Standard" style:family="paragraph" style:class="text"/>'''


def vertical_page_layouts():
    # Page layouts are automatic styles; Writer takes the text direction of a
    # page from its page style, a paragraph cannot switch a page to vertical.
    return '''
   <style:page-layout style:name="PL-A4">
    <style:page-layout-properties fo:page-width="21cm" fo:page-height="29.7cm"
        style:print-orientation="portrait" fo:margin-top="1.5cm"
        fo:margin-bottom="1.5cm" fo:margin-left="2cm" fo:margin-right="2cm"/>
   </style:page-layout>
   <style:page-layout style:name="PL-A4-VERT">
    <style:page-layout-properties fo:page-width="21cm" fo:page-height="29.7cm"
        style:print-orientation="portrait" style:writing-mode="tb-rl"
        fo:margin-top="1.5cm" fo:margin-bottom="1.5cm" fo:margin-left="2.5cm"
        fo:margin-right="2cm"/>
   </style:page-layout>'''


def build_writer_vertical():
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.text">
 <office:meta>
  <dc:title>Writer OFD vertical text</dc:title>
  <meta:generator>make-vertical-samples.py</meta:generator>
 </office:meta>
 <office:styles>{vertical_styles()}</office:styles>
 <office:automatic-styles>{vertical_page_layouts()}</office:automatic-styles>
 <office:master-styles>
  <style:master-page style:name="Standard" style:page-layout-name="PL-A4-VERT"/>
 </office:master-styles>
 <office:body>
  <office:text>
   <text:p text:style-name="V-Text">{VERTICAL_TEXT}</text:p>
   <text:p text:style-name="V-Text">{VERTICAL_TEXT} 0123456789</text:p>
   <text:p text:style-name="V-Latin">{VERTICAL_LATIN}</text:p>
  </office:text>
 </office:body>
</office:document>
'''


def build_rtl():
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.text">
 <office:meta>
  <dc:title>Writer OFD RTL text</dc:title>
  <meta:generator>make-vertical-samples.py</meta:generator>
 </office:meta>
 <office:styles>{vertical_styles()}</office:styles>
 <office:automatic-styles>{vertical_page_layouts()}</office:automatic-styles>
 <office:master-styles>
  <style:master-page style:name="Standard" style:page-layout-name="PL-A4"/>
 </office:master-styles>
 <office:body>
  <office:text>
   <text:p text:style-name="RTL">{ARABIC}</text:p>
   <text:p text:style-name="RTL">{ARABIC_B} 123</text:p>
   <text:p text:style-name="RTL">{ARABIC} Latin</text:p>
   <text:p text:style-name="LTR">{ARABIC}</text:p>
  </office:text>
 </office:body>
</office:document>
'''


def impress_styles():
    return '''
   <style:style style:name="dp1" style:family="drawing-page"/>
   <style:style style:name="gr1" style:family="graphic">
    <style:graphic-properties draw:stroke="none" draw:fill="none"/>
    <style:paragraph-properties style:writing-mode="lr-tb"/>
    <style:text-properties fo:font-size="18pt"/>
   </style:style>
   <style:style style:name="gr2" style:family="graphic">
    <style:graphic-properties draw:stroke="none" draw:fill="none"/>
    <style:paragraph-properties style:writing-mode="tb-rl"/>
    <style:text-properties fo:font-size="18pt"/>
   </style:style>
   <style:page-layout style:name="PM1">
    <style:page-layout-properties fo:page-width="21cm" fo:page-height="29.7cm"
        fo:margin="1cm"/>
   </style:page-layout>
   <style:style style:name="Standard" style:family="paragraph" style:class="text"/>'''


def build_impress_vertical():
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.presentation">
 <office:meta>
  <dc:title>Impress OFD vertical text</dc:title>
  <meta:generator>make-vertical-samples.py</meta:generator>
 </office:meta>
 <office:automatic-styles>{impress_styles()}</office:automatic-styles>
 <office:master-styles>
  <style:master-page style:name="Default" style:page-layout-name="PM1"/>
 </office:master-styles>
 <office:body>
  <office:presentation>
   <draw:page draw:name="VERTICAL" draw:style-name="dp1" draw:master-page-name="Default">
    <draw:frame draw:style-name="gr1" draw:layer="layout" svg:width="12cm"
        svg:height="2.5cm" svg:x="2cm" svg:y="2cm">
     <draw:text-box><text:p>MARK-HORIZONTAL horizontal reference</text:p></draw:text-box>
    </draw:frame>
    <draw:frame draw:style-name="gr2" draw:layer="layout" svg:width="3cm"
        svg:height="12cm" svg:x="2cm" svg:y="6cm">
     <draw:text-box><text:p>{VERTICAL_TEXT}</text:p></draw:text-box>
    </draw:frame>
    <draw:frame draw:style-name="gr2" draw:layer="layout" svg:width="3cm"
        svg:height="12cm" svg:x="8cm" svg:y="6cm">
     <draw:text-box><text:p>{VERTICAL_TEXT} {VERTICAL_LATIN}</text:p></draw:text-box>
    </draw:frame>
   </draw:page>
  </office:presentation>
 </office:body>
</office:document>
'''


def calc_styles():
    return '''
   <style:style style:name="co1" style:family="table-column">
    <style:table-column-properties style:column-width="3cm"/>
   </style:style>
   <style:style style:name="ro1" style:family="table-row">
    <style:table-row-properties style:row-height="6cm"/>
   </style:style>
   <style:style style:name="ta1" style:family="table">
    <style:table-properties table:display="true" style:writing-mode="lr-tb"/>
   </style:style>
   <style:style style:name="ce-stacked" style:family="table-cell">
    <style:table-cell-properties fo:border="0.02cm solid #000000"
        style:direction="ttb"/>
    <style:text-properties fo:font-size="14pt"/>
   </style:style>
   <style:style style:name="ce-rot90" style:family="table-cell">
    <style:table-cell-properties fo:border="0.02cm solid #000000"
        style:rotation-angle="90"/>
    <style:text-properties fo:font-size="14pt"/>
   </style:style>
   <style:style style:name="ce-rot270" style:family="table-cell">
    <style:table-cell-properties fo:border="0.02cm solid #000000"
        style:rotation-angle="270"/>
    <style:text-properties fo:font-size="14pt"/>
   </style:style>
   <style:style style:name="ce-plain" style:family="table-cell">
    <style:table-cell-properties fo:border="0.02cm solid #000000"/>
    <style:text-properties fo:font-size="14pt"/>
   </style:style>
   <style:style style:name="P1" style:family="paragraph">
    <style:paragraph-properties fo:margin="0cm"/>
   </style:style>'''


def calc_cell(style, text):
    return f'''    <table:table-cell table:style-name="{style}" office:value-type="string">
     <text:p text:style-name="P1">{text}</text:p>
    </table:table-cell>'''


def build_calc_vertical():
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.spreadsheet">
 <office:meta>
  <dc:title>Calc OFD vertical text</dc:title>
  <meta:generator>make-vertical-samples.py</meta:generator>
 </office:meta>
 <office:automatic-styles>{calc_styles()}</office:automatic-styles>
 <office:body>
  <office:spreadsheet>
   <table:table table:name="Vertical" table:style-name="ta1">
    <table:table-column table:style-name="co1"/>
    <table:table-column table:style-name="co1"/>
    <table:table-column table:style-name="co1"/>
    <table:table-row table:style-name="ro1">
{calc_cell('ce-stacked', VERTICAL_TEXT)}
{calc_cell('ce-rot90', 'ROT90 ABC')}
{calc_cell('ce-rot270', 'ROT270 ABC')}
    </table:table-row>
    <table:table-row table:style-name="ro1">
{calc_cell('ce-plain', 'MARK-HORIZONTAL plain')}
{calc_cell('ce-plain', 'plain 2')}
{calc_cell('ce-plain', 'plain 3')}
    </table:table-row>
   </table:table>
  </office:spreadsheet>
 </office:body>
</office:document>
'''


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('outdir')
    args = parser.parse_args()
    os.makedirs(args.outdir, exist_ok=True)
    samples = [
        ('writer-vertical.fodt', build_writer_vertical()),
        ('impress-vertical.fodp', build_impress_vertical()),
        ('calc-vertical.fods', build_calc_vertical()),
        ('rtl.fodt', build_rtl()),
    ]
    for name, content in samples:
        path = os.path.join(args.outdir, name)
        with open(path, 'w', encoding='utf-8') as f:
            f.write(content)
        print(path)
    return 0


if __name__ == '__main__':
    sys.exit(main())
