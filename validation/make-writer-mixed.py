#!/usr/bin/env python3
"""Creates a Writer document for the OFD export acceptance run.

The document mixes the layouts the export has to page correctly:

* portrait and landscape pages (page layout + master page change in the text),
* a table that is longer than one page and therefore breaks across pages,
* a header and a footer on every page (the footer carries a page number field),
* a drawing (path) object and a bitmap (image) object.

    make-writer-mixed.py out.fodt [--rows N]

The flat XML is written as is; ``soffice --convert-to odt`` turns it into a
regular ODT that the acceptance script exports.
"""
import argparse
import base64
import struct
import sys
import zlib

NS = ('xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" '
      'xmlns:style="urn:oasis:names:tc:opendocument:xmlns:style:1.0" '
      'xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0" '
      'xmlns:table="urn:oasis:names:tc:opendocument:xmlns:table:1.0" '
      'xmlns:draw="urn:oasis:names:tc:opendocument:xmlns:drawing:1.0" '
      'xmlns:fo="urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0" '
      'xmlns:svg="urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0" '
      'xmlns:xlink="http://www.w3.org/1999/xlink" '
      'xmlns:dc="http://purl.org/dc/elements/1.1/" '
      'xmlns:meta="urn:oasis:names:tc:opendocument:xmlns:meta:1.0" '
      'xmlns:number="urn:oasis:names:tc:opendocument:xmlns:datastyle:1.0" '
      'xmlns:presentation="urn:oasis:names:tc:opendocument:xmlns:presentation:1.0" '
      'xmlns:of="urn:oasis:names:tc:opendocument:xmlns:of:1.2" '
      'office:version="1.3"')


def png(width, height):
    """Small RGB PNG with a few coloured blocks."""
    rows = []
    for y in range(height):
        row = b'\x00'
        for x in range(width):
            if x < width // 3:
                row += bytes((200, 30, 30))
            elif x < 2 * width // 3:
                row += bytes((30, 140, 60))
            else:
                row += bytes((40, 60, 200))
        rows.append(row)
    raw = b''.join(rows)

    def chunk(tag, data):
        return (struct.pack('>I', len(data)) + tag + data
                + struct.pack('>I', zlib.crc32(tag + data) & 0xffffffff))

    header = struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', header)
            + chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))


def master_pages():
    def page(name, layout, next_name=None):
        next_attribute = f' style:next-style-name="{next_name}"' if next_name else ''
        return f'''
   <style:master-page style:name="{name}" style:page-layout-name="{layout}"{next_attribute}>
    <style:header>
     <text:p text:style-name="Header">Writer OFD export acceptance - header</text:p>
    </style:header>
    <style:footer>
     <text:p text:style-name="Footer">Page
      <text:page-number text:select-page="current">1</text:page-number> of
      <text:page-count>1</text:page-count></text:p>
    </style:footer>
   </style:master-page>'''

    return (page('FirstPage', 'PL-Portrait', 'StandardPage')
            + page('StandardPage', 'PL-Portrait')
            + page('LandscapePage', 'PL-Landscape', 'LandscapePage'))


def page_layouts():
    def layout(name, width, height, orientation):
        return f'''
   <style:page-layout style:name="{name}">
    <style:page-layout-properties fo:page-width="{width}" fo:page-height="{height}"
        style:print-orientation="{orientation}" fo:margin-top="1.5cm"
        fo:margin-bottom="1.5cm" fo:margin-left="2cm" fo:margin-right="2cm"/>
    <style:header-style><style:header-footer-properties fo:min-height="1cm"
        fo:margin-bottom="0.4cm"/></style:header-style>
    <style:footer-style><style:header-footer-properties fo:min-height="1cm"
        fo:margin-top="0.4cm"/></style:footer-style>
   </style:page-layout>'''

    return (layout('PL-Portrait', '21cm', '29.7cm', 'portrait')
            + layout('PL-Landscape', '29.7cm', '21cm', 'landscape')
            + '\n   <style:style style:name="Header" style:family="paragraph">'
              '<style:paragraph-properties fo:text-align="center"/>'
              '<style:text-properties fo:font-size="9pt" fo:color="#444444"/>'
              '</style:style>'
            + '\n   <style:style style:name="Footer" style:family="paragraph">'
              '<style:paragraph-properties fo:text-align="center"/>'
              '<style:text-properties fo:font-size="9pt" fo:color="#444444"/>'
              '</style:style>'
            + '\n   <style:style style:name="Heading" style:family="paragraph">'
              '<style:text-properties fo:font-size="16pt" fo:font-weight="bold"/>'
              '</style:style>')


def paragraph_styles(rows):
    return f'''
   <style:style style:name="P-First" style:family="paragraph"
                style:master-page-name="FirstPage"/>
   <style:style style:name="P-Portrait" style:family="paragraph"
                style:master-page-name="StandardPage">
    <style:paragraph-properties fo:break-before="page"/>
   </style:style>
   <style:style style:name="P-Landscape" style:family="paragraph"
                style:master-page-name="LandscapePage">
    <style:paragraph-properties fo:break-before="page"/>
   </style:style>
   <style:style style:name="Table-Cell" style:family="paragraph">
    <style:paragraph-properties fo:margin-top="0.1cm" fo:margin-bottom="0.1cm"/>
    <style:text-properties fo:font-size="10pt"/>
   </style:style>
   <style:style style:name="Table-Head" style:family="paragraph">
    <style:text-properties fo:font-size="10pt" fo:font-weight="bold"/>
   </style:style>
   <style:style style:name="Frame" style:family="graphic">
    <style:graphic-properties style:run-through="foreground" style:wrap="none"
        style:vertical-pos="top" style:vertical-rel="paragraph"
        style:horizontal-pos="center" style:horizontal-rel="paragraph"/>
   </style:style>
   <style:style style:name="Red-Rect" style:family="graphic">
    <style:graphic-properties draw:fill="solid" draw:fill-color="#cc2222"
        draw:stroke="solid" draw:stroke-color="#222222"/>
    <style:paragraph-properties fo:margin-top="0.3cm" fo:margin-bottom="0.3cm"/>
   </style:style>
   <style:style style:name="T-Table" style:family="table">
    <style:table-properties style:width="17cm" table:align="center"/>
   </style:style>
   <style:style style:name="T-C1" style:family="table-column">
    <style:table-column-properties style:column-width="2cm"/>
   </style:style>
   <style:style style:name="T-C2" style:family="table-column">
    <style:table-column-properties style:column-width="9cm"/>
   </style:style>
   <style:style style:name="T-C3" style:family="table-column">
    <style:table-column-properties style:column-width="6cm"/>
   </style:style>
   <style:style style:name="T-Cell" style:family="table-cell">
    <style:table-cell-properties fo:border="0.02cm solid #666666"
        fo:padding="0.1cm" fo:background-color="#f4f4f4"/>
   </style:style>
'''


def table(rows):
    cells = []
    for index in range(rows):
        # Text long enough to wrap in the second column, so that rows keep a
        # realistic height and the table really needs more than one page.
        text = (f'Row {index + 1}: a cross page table cell with enough text to '
                f'wrap inside the column and to keep the row height realistic.')
        cells.append(f'''
    <table:table-row>
     <table:table-cell table:style-name="T-Cell" office:value-type="string">
      <text:p text:style-name="Table-Cell">{index + 1}</text:p>
     </table:table-cell>
     <table:table-cell table:style-name="T-Cell" office:value-type="string">
      <text:p text:style-name="Table-Cell">{text}</text:p>
     </table:table-cell>
     <table:table-cell table:style-name="T-Cell" office:value-type="string">
      <text:p text:style-name="Table-Cell">value {index * 7 % 13}</text:p>
     </table:table-cell>
    </table:table-row>''')
    return f'''
  <table:table table:name="CrossPage" table:style-name="T-Table">
   <table:table-column table:style-name="T-C1"/>
   <table:table-column table:style-name="T-C2"/>
   <table:table-column table:style-name="T-C3"/>
   <table:table-header-rows>
    <table:table-row>
     <table:table-cell table:style-name="T-Cell" office:value-type="string">
      <text:p text:style-name="Table-Head">#</text:p>
     </table:table-cell>
     <table:table-cell table:style-name="T-Cell" office:value-type="string">
      <text:p text:style-name="Table-Head">Description</text:p>
     </table:table-cell>
     <table:table-cell table:style-name="T-Cell" office:value-type="string">
      <text:p text:style-name="Table-Head">Value</text:p>
     </table:table-cell>
    </table:table-row>
   </table:table-header-rows>{''.join(cells)}
  </table:table>'''


def build(rows):
    image = base64.b64encode(png(180, 110)).decode('ascii')
    body = f'''
  <text:p text:style-name="P-First"><text:span text:style-name="Heading">Writer OFD
   export acceptance</text:span></text:p>
  <text:p text:style-name="Standard">This page is portrait. It carries the
   header and the footer of the document, a drawing object and a bitmap.</text:p>
  <text:p text:style-name="Standard">
   <draw:rect draw:style-name="Red-Rect" draw:text-style-name="Standard"
              text:anchor-type="paragraph" svg:width="6cm" svg:height="1.2cm"
              svg:x="0cm" svg:y="0cm">
    <text:p text:style-name="Standard">Red path object</text:p>
   </draw:rect>
  </text:p>
  <text:p text:style-name="Standard">
   <draw:frame draw:style-name="Frame" text:anchor-type="paragraph"
               svg:width="6cm" svg:height="3.67cm" svg:x="0cm" svg:y="0cm"
               draw:name="Image1">
    <draw:image>
     <office:binary-data>{image}</office:binary-data>
    </draw:image>
   </draw:frame>
  </text:p>
  <text:p text:style-name="Standard">The next page is landscape and holds the
   table that breaks across pages.</text:p>
  <text:p text:style-name="P-Landscape">Landscape page with a cross page table</text:p>
  {table(rows)}
  <text:p text:style-name="P-Portrait">Back to a portrait page: the table was
   broken across the landscape pages and the page sequence continues here.</text:p>
  <text:p text:style-name="Standard">End of the document.</text:p>
'''
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.text">
 <office:meta>
  <dc:title>Writer OFD export acceptance</dc:title>
  <meta:generator>make-writer-mixed.py</meta:generator>
 </office:meta>
 <office:settings/>
 <office:styles>
  <style:default-style style:family="paragraph">
   <style:paragraph-properties fo:hyphenation-ladder-count="no-limit"/>
   <style:text-properties style:font-name="Liberation Serif" fo:font-size="11pt"/>
  </style:default-style>
  <style:style style:name="Standard" style:family="paragraph"
               style:class="text"/>
 </office:styles>
 <office:automatic-styles>{page_layouts()}{paragraph_styles(rows)}</office:automatic-styles>
 <office:master-styles>{master_pages()}</office:master-styles>
 <office:body>
  <office:text>{body}
  </office:text>
 </office:body>
</office:document>
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output')
    parser.add_argument('--rows', type=int, default=60)
    args = parser.parse_args()
    with open(args.output, 'w', encoding='utf-8') as stream:
        stream.write(build(args.rows))
    print(f'wrote {args.output} ({args.rows} table rows)')


if __name__ == '__main__':
    sys.exit(main())
