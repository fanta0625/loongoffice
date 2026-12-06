#!/usr/bin/env python3
"""Builds the Calc sample for the native OFD export acceptance.

The document covers what a spreadsheet export has to page correctly:

* ``Data`` - A4 portrait, fitted to four pages (``style:scale-to-pages``),
  repeated title rows *and* the repeated title column, 70 data rows across a
  page break, a merged 2x2 cell, borders, percentages, formulas with cached
  values, Chinese cell text and a raster image anchored to a cell.  A block of
  tall empty rows between the data rows and the totals fills whole printed
  pages: the repeated title rows make them non-empty, so the native PDF export
  writes them out and the OFD export has to as well.
* ``Grid`` - A4 landscape, ``style:scale-to-X/Y="2"`` (exactly 2 x 2 pages),
  repeated title row and title column, so that the repeated column really has
  to appear on the right hand pages.
* ``Wide`` - A3 landscape with its own paper size and a print area that is
  fitted on one page (``style:scale-to-X/Y="1"``).
* ``Blank`` - a print area with a tall empty row block and *no* repeated rows:
  the empty page is suppressed by the native PDF export, the OFD export must
  not invent it.
* ``Hidden`` - a hidden sheet without a print area: not printed.
* ``Empty`` - a completely empty sheet: no pages.

Every page carries the page style name in the header and the per sheet page
number in the footer; the data rows carry ``Row <n>`` / ``GRID-ROW <n>``
markers, so a checker can compare the whole page sequence with the native PDF
export of the same build.

The flat ODF (``<output>.fods``) and the image (``<output>.png``) are written
next to the output first; the office loads the flat ODF, inserts the image (so
that the cell anchor ranges are computed by the office) and stores the result as
a regular ODS.

    make-calc-sample.py <uno-port> <output.ods>
"""
import struct
import sys
import time
import zlib

import uno
from com.sun.star.awt import Point, Size
from com.sun.star.beans import PropertyValue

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
      'xmlns:calcext="urn:org:documentfoundation:names:experimental:calc:xmlns:calcext:1.0" '
      'xmlns:of="urn:oasis:names:tc:opendocument:xmlns:of:1.2" '
      'office:version="1.3"')

DATA_ROWS = 70        # data rows of the "Data" sheet (one merged row extra)
GRID_ROWS = 60        # data rows of the "Grid" sheet
BLANK_ROWS = 40       # tall empty rows, about two printed pages
BLANK_SHEET_ROWS = 40
DATA_COLUMNS = ['行号', '数量', '两倍', '累计', '说明文字', '百分比', '编号', '备注']
GRID_COLUMNS = ['首列'] + [f'列 {chr(ord("B") + index)}' for index in range(11)]


def png(width, height):
    """Small RGB PNG with coloured blocks and a diagonal stripe."""
    rows = []
    for y in range(height):
        row = b'\x00'
        for x in range(width):
            if (x + y) % 40 < 12:
                row += bytes((230, 240, 250))
            elif x < width // 2:
                row += bytes((200, 60, 40))
            else:
                row += bytes((40, 90, 190))
        rows.append(row)
    raw = b''.join(rows)

    def chunk(tag, data):
        return (struct.pack('>I', len(data)) + tag + data
                + struct.pack('>I', zlib.crc32(tag + data) & 0xffffffff))

    header = struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', header)
            + chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))


def page_layouts():
    """Portrait A4 fitted to four pages, landscape A4 2x2, landscape A3, A4."""
    return '''
   <style:page-layout style:name="pmData">
    <style:page-layout-properties fo:page-width="21cm" fo:page-height="29.7cm"
        style:print-orientation="portrait" style:scale-to-pages="4"
        fo:margin-top="1.2cm" fo:margin-bottom="1.2cm"
        fo:margin-left="1.2cm" fo:margin-right="1.2cm"/>
    <style:header-style><style:header-footer-properties fo:min-height="0.8cm"
        fo:margin-bottom="0.2cm"/></style:header-style>
    <style:footer-style><style:header-footer-properties fo:min-height="0.6cm"
        fo:margin-top="0.2cm"/></style:footer-style>
   </style:page-layout>
   <style:page-layout style:name="pmGrid">
    <style:page-layout-properties fo:page-width="29.7cm" fo:page-height="21cm"
        style:print-orientation="landscape" style:scale-to-X="2" style:scale-to-Y="2"
        fo:margin-top="1.2cm" fo:margin-bottom="1.2cm"
        fo:margin-left="1.2cm" fo:margin-right="1.2cm"/>
    <style:header-style><style:header-footer-properties fo:min-height="0.8cm"
        fo:margin-bottom="0.2cm"/></style:header-style>
    <style:footer-style><style:header-footer-properties fo:min-height="0.6cm"
        fo:margin-top="0.2cm"/></style:footer-style>
   </style:page-layout>
   <style:page-layout style:name="pmWide">
    <style:page-layout-properties fo:page-width="42cm" fo:page-height="29.7cm"
        style:print-orientation="landscape" style:scale-to-X="1" style:scale-to-Y="1"
        fo:margin-top="1.5cm" fo:margin-bottom="1.5cm"
        fo:margin-left="1.5cm" fo:margin-right="1.5cm"/>
    <style:header-style><style:header-footer-properties fo:min-height="0.8cm"
        fo:margin-bottom="0.2cm"/></style:header-style>
    <style:footer-style><style:header-footer-properties fo:min-height="0.6cm"
        fo:margin-top="0.2cm"/></style:footer-style>
   </style:page-layout>
   <style:page-layout style:name="pmBlank">
    <style:page-layout-properties fo:page-width="21cm" fo:page-height="29.7cm"
        style:print-orientation="portrait"
        fo:margin-top="1.2cm" fo:margin-bottom="1.2cm"
        fo:margin-left="1.2cm" fo:margin-right="1.2cm"/>
    <style:header-style><style:header-footer-properties fo:min-height="0.8cm"
        fo:margin-bottom="0.2cm"/></style:header-style>
    <style:footer-style><style:header-footer-properties fo:min-height="0.6cm"
        fo:margin-top="0.2cm"/></style:footer-style>
   </style:page-layout>'''


def master_pages():
    def master(name, layout):
        return f'''
   <style:master-page style:name="{name}" style:page-layout-name="{layout}">
    <style:header>
     <text:p>CALC-OFD {name}</text:p>
    </style:header>
    <style:footer>
     <text:p>FOOTER <text:page-number text:select-page="current">1</text:page-number> of
      <text:page-count>1</text:page-count></text:p>
    </style:footer>
   </style:master-page>'''

    return (master('PageStyleData', 'pmData') + master('PageStyleGrid', 'pmGrid')
            + master('PageStyleWide', 'pmWide') + master('PageStyleBlank', 'pmBlank'))


def cell_styles():
    def cell(name, background=None, bold=False, size=None, data_style=None,
             align=None, border='0.02cm solid #7f7f7f'):
        properties = [f'fo:border="{border}"', 'fo:padding="0.05cm"']
        if background:
            properties.append(f'fo:background-color="{background}"')
        if align:
            properties.append(f'fo:text-align="{align}"')
        text = []
        if bold:
            text.append('fo:font-weight="bold"')
        if size:
            text.append(f'fo:font-size="{size}"')
        if data_style:
            text.append(f'style:data-style-name="{data_style}"')
        return (f'\n   <style:style style:name="{name}" style:family="table-cell">'
                f'\n    <style:table-cell-properties {" ".join(properties)}/>'
                + (f'\n    <style:text-properties {" ".join(text)}/>' if text else '')
                + '\n   </style:style>')

    return (cell('ceTitle', background='#dce6f1', bold=True, size='14pt', align='center')
            + cell('ceHead', background='#b8cce4', bold=True, align='center')
            + cell('ceText')
            + cell('ceNumber', align='end')
            + cell('cePercent', align='end', data_style='NPercent')
            + cell('ceMerged', background='#fff2cc', bold=True, align='center')
            + cell('ceTotal', background='#e2efda', bold=True)
            + cell('ceEmpty'))


def text(value):
    return (value.replace('&', '&amp;').replace('<', '&lt;').replace('>', '&gt;')
            .replace('"', '&quot;'))


def cell(style, content='', value_type=None, value=None, formula=None, span=None):
    attributes = [f'table:style-name="{style}"']
    if span:
        attributes.append(f'table:number-columns-spanned="{span[0]}"')
        attributes.append(f'table:number-rows-spanned="{span[1]}"')
    if value_type:
        attributes.append(f'office:value-type="{value_type}"')
    if value is not None:
        attributes.append(f'office:value="{value}"')
        attributes.append(f'calcext:value-type="{value_type}"')
    if formula:
        attributes.append(f'table:formula="{text(formula)}"')
    result = f'\n      <table:table-cell {" ".join(attributes)}>'
    if content:
        result += f'\n       <text:p>{content}</text:p>'
    result += '\n      </table:table-cell>'
    return result


def row(style, cells):
    return (f'\n     <table:table-row table:style-name="{style}">' + cells
            + '\n     </table:table-row>')


def data_sheet():
    """A4 portrait, fitted to four pages, repeated title row and column."""
    rows = []
    rows.append(row('roTitle', cell('ceTitle', 'REPEAT-COL-A', span=(1, 1))
                    + cell('ceTitle', 'Calc OFD 导出验收 - 数据表 DATA SHEET',
                           span=(7, 1))))
    rows.append(row('roHead', ''.join(cell('ceHead', name) for name in DATA_COLUMNS)))

    total = 0
    for index in range(1, DATA_ROWS + 1):
        total += index
        excel_row = index + 2
        if index == 12:
            # A merged block (2 columns x 2 rows).  The second row is an extra
            # row of the sheet, which is why the print area is one row taller
            # than the sum of the blocks below.
            rows.append(row('roData',
                            cell('ceText', f'Row {index}')
                            + cell('ceNumber', str(index), 'float', index)
                            + cell('ceNumber', str(index * 2), 'float', index * 2,
                                   formula=f'of:=[.B{excel_row}]*2')
                            + cell('ceNumber', str(total), 'float', total,
                                   formula=f'of:=SUM([.B$3:.B{excel_row}])')
                            + cell('ceMerged', '合并单元格 MERGED-CELL', span=(2, 2))
                            + cell('cePercent', '0.12', 'percentage', 0.12,
                                   formula=f'of:=[.B{excel_row}]/100')
                            + cell('ceNumber', str(1000 + index), 'float', 1000 + index)
                            + cell('ceText', f'第 {index} 行：中文文本')))
            rows.append(row('roData',
                            cell('ceText', '')
                            + cell('ceNumber', '', 'float', index + 100,
                                   formula=f'of:=[.B{excel_row}]+100')
                            + cell('ceNumber', '', 'float', 0,
                                   formula=f'of:=[.C{excel_row}]+1')
                            + cell('ceNumber', '', 'float', total,
                                   formula=f'of:=SUM([.B$3:.B{excel_row + 1}])')
                            + cell('ceText', '合并块的第二行')
                            + cell('cePercent', '0.13', 'percentage', 0.13)
                            + cell('ceNumber', '', 'float', 2000 + index)
                            + cell('ceText', '第二行第二列')))
        else:
            rows.append(row('roData',
                            cell('ceText', f'Row {index}')
                            + cell('ceNumber', str(index), 'float', index)
                            + cell('ceNumber', str(index * 2), 'float', index * 2,
                                   formula=f'of:=[.B{excel_row}]*2')
                            + cell('ceNumber', str(total), 'float', total,
                                   formula=f'of:=SUM([.B$3:.B{excel_row}])')
                            + cell('ceText', f'第 {index} 行：这一列是足够长的中文文本，'
                                             f'用于验证自动换行、跨页分页和文字还原。')
                            + cell('cePercent', '0.25', 'percentage', 0.25,
                                   formula=f'of:=[.B{excel_row}]/100')
                            + cell('ceNumber', str(1000 + index), 'float', 1000 + index)
                            + cell('ceText', '中文备注 with ASCII tail')))

    # Tall empty rows that fill whole printed pages.  The repeated title rows
    # make these pages non-empty for the native PDF export, so they are part of
    # the expected page sequence.
    for _ in range(BLANK_ROWS):
        rows.append(row('roBlank', ''.join(cell('ceEmpty') for _ in DATA_COLUMNS)))

    rows.append(row('roTotal',
                    cell('ceTotal', '合计 TOTAL')
                    + cell('ceTotal', str(total), 'float', total,
                           formula=f'of:=SUM([.B3:.B{DATA_ROWS + 3}])')
                    + cell('ceTotal', str(2 * total), 'float', 2 * total,
                           formula=f'of:=SUM([.C3:.C{DATA_ROWS + 3}])')
                    + cell('ceTotal', str(total), 'float', total)
                    + cell('ceTotal', '末尾的中文总计文字 TOTAL-TAIL', span=(2, 1))
                    + cell('ceTotal', '1.00', 'percentage', 1.0)
                    + cell('ceTotal', 'END')))

    last_row = 2 + DATA_ROWS + 1 + BLANK_ROWS + 1
    columns = ('\n    <table:table-header-columns>'
               '\n     <table:table-column table:style-name="coData"/>'
               '\n    </table:table-header-columns>'
               '\n    <table:table-columns>'
               + '\n     <table:table-column table:style-name="coData"/>' * 7
               + '\n    </table:table-columns>')
    header_rows = ('\n    <table:table-header-rows>' + ''.join(rows[:2])
                   + '\n    </table:table-header-rows>')
    return f'''
   <table:table table:name="Data" table:style-name="taData"
                table:print-ranges="Data.A1:H{last_row}">{columns}{header_rows}{''.join(rows[2:])}
   </table:table>'''


def grid_sheet():
    """A4 landscape, exactly 2 x 2 pages, repeated row and column."""
    rows = [row('roTitle', cell('ceTitle', 'GRID-COL-A', span=(1, 1))
                + cell('ceTitle', 'Calc OFD 导出验收 - 横向 2x2 分页 GRID SHEET',
                       span=(11, 1)))]
    rows.append(row('roHead', ''.join(cell('ceHead', name) for name in GRID_COLUMNS)))
    for index in range(1, GRID_ROWS + 1):
        excel_row = index + 2
        cells = [cell('ceText', f'GRID-ROW {index}'),
                 cell('ceNumber', str(index), 'float', index),
                 cell('ceNumber', str(index * 2), 'float', index * 2,
                      formula=f'of:=[.B{excel_row}]*2'),
                 cell('ceText', '横向页面中文内容')]
        cells += [cell('ceNumber', str(index * column), 'float', index * column)
                  for column in range(4, 12)]
        rows.append(row('roGrid', ''.join(cells)))
    rows.append(row('roTotal', cell('ceTotal', 'GRID-TOTAL')
                    + cell('ceTotal', str(sum(range(1, GRID_ROWS + 1))), 'float',
                           sum(range(1, GRID_ROWS + 1)))))
    columns = ('\n    <table:table-header-columns>'
               '\n     <table:table-column table:style-name="coGrid"/>'
               '\n    </table:table-header-columns>'
               '\n    <table:table-columns>'
               + '\n     <table:table-column table:style-name="coGrid"/>' * 11
               + '\n    </table:table-columns>')
    header_rows = ('\n    <table:table-header-rows>' + ''.join(rows[:2])
                   + '\n    </table:table-header-rows>')
    return f'''
   <table:table table:name="Grid" table:style-name="taGrid"
                table:print-ranges="Grid.A1:L{GRID_ROWS + 3}">{columns}{header_rows}{''.join(rows[2:])}
   </table:table>'''


def wide_sheet():
    """A3 landscape with its own print area, no repeated rows."""
    header = row('roHead', ''.join(
        cell('ceHead', name) for name in
        ['编号 ID', '数量', '说明', '公式结果', '中文列', '备注', '备注二', '备注三',
         '备注四']))
    rows = [header]
    for index in range(1, 31):
        excel_row = index + 1
        rows.append(row('roData',
                        cell('ceText', f'WIDE-ROW {index}')
                        + cell('ceNumber', str(index * 3), 'float', index * 3)
                        + cell('ceText', '宽表横向页面 LONG TEXT ON A LANDSCAPE A3 PAGE')
                        + cell('ceNumber', str(index * 6), 'float', index * 6,
                               formula=f'of:=[.B{excel_row}]*2')
                        + cell('ceText', '中文横向页面')
                        + cell('ceText', '备注')
                        + cell('ceText', 'more')
                        + cell('ceText', 'text')
                        + cell('ceText', 'tail')))
    rows.append(row('roTotal', cell('ceTotal', 'WIDE-TOTAL')
                    + cell('ceTotal', str(sum(index * 3 for index in range(1, 31))),
                           'float', sum(index * 3 for index in range(1, 31)))))
    columns = ('\n    <table:table-column table:style-name="coWide"/>'
               + '\n    <table:table-column table:style-name="coWide"/>' * 8)
    return f'''
   <table:table table:name="Wide" table:style-name="taWide"
                table:print-ranges="Wide.A1:I32">{columns}{''.join(rows)}
   </table:table>'''


def blank_sheet():
    """Print area with an empty page in the middle, no repeated rows.

    The native PDF export suppresses the empty page of this sheet because the
    "suppress empty pages" print option is on by default; the OFD export must
    produce the same page sequence.
    """
    rows = [row('roData', cell('ceText', 'BLANK-SHEET-TOP-ROW')
                + cell('ceText', f'前段 {index} 行')) for index in range(1, 11)]
    # Deliberately unstyled, completely empty cells: the page they fill is
    # empty for the native export and is suppressed.
    rows += [row('roBlank', '\n      <table:table-cell/>' * 2)
             for _ in range(BLANK_SHEET_ROWS)]
    rows += [row('roData', cell('ceText', f'BOTTOM-ROW {index}')
                 + cell('ceText', f'后段 {index} 行')) for index in range(11, 21)]
    columns = ('\n    <table:table-column table:style-name="coData"/>'
               '\n    <table:table-column table:style-name="coData"/>')
    return f'''
   <table:table table:name="Blank" table:style-name="taBlank"
                table:print-ranges="Blank.A1:B{10 + BLANK_SHEET_ROWS + 10}">{columns}{''.join(rows)}
   </table:table>'''


def hidden_sheet():
    rows = [row('roData', cell('ceText', 'HIDDEN-SHEET-CONTENT')
                + cell('ceText', '隐藏工作表'))]
    return f'''
   <table:table table:name="Hidden" table:style-name="taHidden" table:display="false">
    <table:table-column table:style-name="coData"/>
    <table:table-column table:style-name="coData"/>{''.join(rows)}
   </table:table>'''


def empty_sheet():
    return '''
   <table:table table:name="Empty" table:style-name="taEmpty">
    <table:table-column table:style-name="coData"/>
   </table:table>'''


def build():
    column_styles = '''
   <style:style style:name="coData" style:family="table-column">
    <style:table-column-properties style:column-width="3.4cm"/>
   </style:style>
   <style:style style:name="coGrid" style:family="table-column">
    <style:table-column-properties style:column-width="4.2cm"/>
   </style:style>
   <style:style style:name="coWide" style:family="table-column">
    <style:table-column-properties style:column-width="4cm"/>
   </style:style>
   <style:style style:name="roTitle" style:family="table-row">
    <style:table-row-properties style:row-height="1.2cm"/>
   </style:style>
   <style:style style:name="roHead" style:family="table-row">
    <style:table-row-properties style:row-height="0.8cm"/>
   </style:style>
   <style:style style:name="roData" style:family="table-row">
    <style:table-row-properties style:row-height="0.9cm"/>
   </style:style>
   <style:style style:name="roGrid" style:family="table-row">
    <style:table-row-properties style:row-height="0.9cm"/>
   </style:style>
   <style:style style:name="roBlank" style:family="table-row">
    <style:table-row-properties style:row-height="1.5cm"/>
   </style:style>
   <style:style style:name="roTotal" style:family="table-row">
    <style:table-row-properties style:row-height="1cm"/>
   </style:style>
   <style:style style:name="taData" style:family="table"
                style:master-page-name="PageStyleData">
    <style:table-properties table:display="true"/>
   </style:style>
   <style:style style:name="taGrid" style:family="table"
                style:master-page-name="PageStyleGrid">
    <style:table-properties table:display="true"/>
   </style:style>
   <style:style style:name="taWide" style:family="table"
                style:master-page-name="PageStyleWide">
    <style:table-properties table:display="true"/>
   </style:style>
   <style:style style:name="taBlank" style:family="table"
                style:master-page-name="PageStyleBlank">
    <style:table-properties table:display="true"/>
   </style:style>
   <style:style style:name="taHidden" style:family="table"
                style:master-page-name="PageStyleBlank">
    <style:table-properties table:display="false"/>
   </style:style>
   <style:style style:name="taEmpty" style:family="table"
                style:master-page-name="PageStyleBlank">
    <style:table-properties table:display="true"/>
   </style:style>'''
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.spreadsheet">
 <office:meta>
  <dc:title>Calc OFD export acceptance</dc:title>
  <meta:generator>make-calc-sample.py</meta:generator>
 </office:meta>
 <office:font-face-decls>
  <style:font-face style:name="Droid Sans Fallback"
                   svg:font-family="&apos;Droid Sans Fallback&apos;"
                   style:font-family-generic="swiss" style:font-pitch="variable"/>
 </office:font-face-decls>
 <office:styles>
  <style:default-style style:family="table-cell">
   <style:text-properties style:font-name="Droid Sans Fallback" fo:font-size="10pt"/>
  </style:default-style>
  <number:percentage-style style:name="NPercent">
   <number:number number:decimal-places="1" number:min-decimal-places="1"/>
   <number:text>%</number:text>
  </number:percentage-style>
 </office:styles>
 <office:automatic-styles>{column_styles}{cell_styles()}{page_layouts()}
 </office:automatic-styles>
 <office:master-styles>{master_pages()}
 </office:master-styles>
 <office:body>
  <office:spreadsheet>{data_sheet()}{grid_sheet()}{wide_sheet()}{blank_sheet()}{hidden_sheet()}{empty_sheet()}
  </office:spreadsheet>
 </office:body>
</office:document>
'''


def prop(name, value):
    item = PropertyValue()
    item.Name = name
    item.Value = value
    return item


def connect(port, timeout=90.0):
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


def main():
    port = int(sys.argv[1])
    output = sys.argv[2]
    flat = output + '.fods'
    image = output + '.png'
    with open(flat, 'w', encoding='utf-8') as stream:
        stream.write(build())
    with open(image, 'wb') as stream:
        stream.write(png(240, 120))

    context = connect(port)
    desktop = context.ServiceManager.createInstanceWithContext(
        "com.sun.star.frame.Desktop", context)
    document = desktop.loadComponentFromURL(
        uno.systemPathToFileUrl(flat), "_blank", 0, (prop("Hidden", True),))

    sheet = document.Sheets.getByName('Data')
    shape = document.createInstance("com.sun.star.drawing.GraphicObjectShape")
    shape.GraphicURL = uno.systemPathToFileUrl(image)
    shape.Position = Point(0, 0)
    shape.Size = Size(6500, 3250)
    sheet.DrawPage.add(shape)
    # Anchor the image to a cell of the data sheet, so that it moves and is
    # printed with the rows around it.
    shape.setPropertyValue("Anchor", sheet.getCellByPosition(1, 20))

    document.storeAsURL(uno.systemPathToFileUrl(output),
                        (prop("FilterName", "calc8"), prop("Overwrite", True)))
    document.close(True)
    print(f'sample: {output}')


if __name__ == '__main__':
    main()
