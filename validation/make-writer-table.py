#!/usr/bin/env python3
"""Creates a Writer document with the complex tables the OFD export has to page.

The document covers the Writer specific table layouts that W1 has to verify:

* a table longer than one page with a repeated two row header,
* merged cells (column spans, row spans and a two by two block),
* table and cell borders with solid, dashed, dotted and double line styles,
  including borders that differ per side and a cell without a border,
* cells with a fixed (not optimal) row height whose text has to be clipped,
* an unbreakable word that overflows its narrow column,
* a nested table inside a table cell,
* a wide table (twelve columns) with many rows,
* a row that is taller than a page and therefore breaks inside the row
  (``style:may-break-between-rows``).

    make-writer-table.py out.fodt [--rows N]

The flat XML is written as is; ``soffice --convert-to odt`` turns it into a
regular ODT that the acceptance script exports.
"""
import argparse
import sys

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
      'office:version="1.3"')

# Every table row carries the number of the row it represents in its second
# column, so the acceptance check can follow the row sequence across pages.
ROW_TEXT = ('Row {row}: a table cell with enough text to wrap inside the '
            'column and to keep the row height realistic.')


def page_layouts():
    return '''
   <style:page-layout style:name="PL-A4">
    <style:page-layout-properties fo:page-width="21cm" fo:page-height="29.7cm"
        style:print-orientation="portrait" fo:margin-top="2cm"
        fo:margin-bottom="2cm" fo:margin-left="2cm" fo:margin-right="2cm"/>
   </style:page-layout>'''


def paragraph_styles():
    return '''
   <style:style style:name="Standard" style:family="paragraph"/>
   <style:style style:name="Heading" style:family="paragraph">
    <style:paragraph-properties fo:margin-top="0.5cm" fo:margin-bottom="0.2cm"/>
    <style:text-properties fo:font-size="13pt" fo:font-weight="bold"/>
   </style:style>
   <style:style style:name="Cell" style:family="paragraph">
    <style:paragraph-properties fo:margin-top="0.05cm" fo:margin-bottom="0.05cm"/>
    <style:text-properties fo:font-size="9pt"/>
   </style:style>
   <style:style style:name="Cell-Big" style:family="paragraph">
    <style:paragraph-properties fo:margin-top="0.05cm" fo:margin-bottom="0.05cm"/>
    <style:text-properties fo:font-size="16pt"/>
   </style:style>
   <style:style style:name="Cell-Head" style:family="paragraph">
    <style:paragraph-properties fo:text-align="center"/>
    <style:text-properties fo:font-size="9pt" fo:font-weight="bold"/>
   </style:style>'''


def table_styles():
    def column(name, width):
        return ('\n   <style:style style:name="' + name + '" style:family="table-column">'
                '<style:table-column-properties style:column-width="' + width + '"/>'
                '</style:style>')

    def table(name, width, border=None, extra=''):
        border_attribute = ' fo:border="' + border + '"' if border else ''
        return ('\n   <style:style style:name="' + name + '" style:family="table">'
                '<style:table-properties style:width="' + width + '" table:align="left"'
                ' style:may-break-between-rows="true"' + border_attribute + extra
                + '/></style:style>')

    def cell(name, border='0.02cm solid #000000', padding='0.08cm',
             background=None, extra='', border_line_width=None):
        background_attribute = (' fo:background-color="' + background + '"'
                                if background else '')
        line_width_attribute = (' style:border-line-width="' + border_line_width + '"'
                                if border_line_width else '')
        border_attribute = ' fo:border="' + border + '"' if border else ''
        return ('\n   <style:style style:name="' + name + '" style:family="table-cell">'
                '<style:table-cell-properties' + border_attribute
                + ' fo:padding="' + padding + '"' + background_attribute
                + line_width_attribute + extra + '/></style:style>')

    def row(name, height, optimal=False):
        return ('\n   <style:style style:name="' + name + '" style:family="table-row">'
                '<style:table-row-properties style:row-height="' + height + '"'
                ' style:use-optimal-row-height="' + ('true' if optimal else 'false')
                + '"/></style:style>')

    return (column('C-12', '1.2cm') + column('C-14', '1.4cm')
            + column('C-22', '2.2cm') + column('C-30', '3cm')
            + column('C-35', '3.5cm') + column('C-40', '4cm')
            + column('C-50', '5cm') + column('C-60', '6cm')
            + column('C-75', '7.5cm')
            + table('T-Cross', '15.5cm')
            + table('T-Merged', '15.5cm')
            + table('T-Border', '15.5cm')
            + table('T-Clip', '15.5cm')
            + table('T-Nested', '6cm')
            + table('T-Inner', '5cm')
            + table('T-Wide', '15.5cm')
            + table('T-SplitRow', '15.5cm')
            + cell('TC')
            + cell('TC-Span', background='#e8eef8')
            + cell('TC-Head', border='0.02cm solid #000000', background='#d8d8d8')
            + cell('TC-Dashed', border='0.04cm dashed #224488')
            + cell('TC-Dotted', border='0.04cm dotted #aa2222')
            + cell('TC-Double', border='0.09cm double #000000',
                   border_line_width='0.025cm 0.04cm 0.025cm')
            + cell('TC-Mixed',
                   border='0.02cm solid #000000',
                   extra=' fo:border-left="0.09cm double #000000"'
                         ' fo:border-right="0.04cm dashed #224488"'
                         ' fo:border-top="0.04cm dotted #aa2222"'
                         ' style:border-line-width-left="0.025cm 0.04cm 0.025cm"')
            + cell('TC-Thick', border='0.12cm solid #106010')
            + cell('TC-Thin', border='0.01cm solid #000000')
            + cell('TC-None', border='')
            + cell('TC-Nested', border='0.03cm solid #000000', padding='0.15cm')
            + row('TR-Fixed', '0.62cm')
            + row('TR-Short', '0.4cm'))


def cell(text, style='TC', paragraph='Cell', span=None):
    span_attribute = ''
    if span:
        span_attribute = f' table:number-columns-spanned="{span}"'
    return (f'<table:table-cell table:style-name="{style}"{span_attribute}'
            f' office:value-type="string">'
            f'<text:p text:style-name="{paragraph}">{text}</text:p>'
            f'</table:table-cell>')


def covered(count=1):
    return '<table:covered-table-cell/>' * count


def cross_page_table(rows):
    body = []
    for index in range(rows):
        body.append(
            '<table:table-row>'
            + cell(str(index + 1), paragraph='Cell')
            + cell(ROW_TEXT.format(row=index + 1))
            + cell(f'value {index * 7 % 13}')
            + cell(f'{index * 37 % 101}.{index % 10}')
            + '</table:table-row>')
    return f'''
  <table:table table:name="CrossPage" table:style-name="T-Cross">
   <table:table-column table:style-name="C-12"/>
   <table:table-column table:style-name="C-75"/>
   <table:table-column table:style-name="C-60"/>
   <table:table-column table:style-name="C-22"/>
   <table:table-header-rows>
    <table:table-row>
     {cell('#', 'TC-Head', 'Cell-Head')}
     {cell('Description (repeated header row)', 'TC-Head', 'Cell-Head')}
     {cell('Value (repeated header row)', 'TC-Head', 'Cell-Head')}
     {cell('Scale', 'TC-Head', 'Cell-Head')}
    </table:table-row>
    <table:table-row>
     {cell('header 2', 'TC-Head', 'Cell-Head')}
     {cell('second header row that is repeated on every page', 'TC-Head', 'Cell-Head')}
     {cell('header 2', 'TC-Head', 'Cell-Head')}
     {cell('header 2', 'TC-Head', 'Cell-Head')}
    </table:table-row>
   </table:table-header-rows>
   {''.join(body)}
  </table:table>'''


def merged_table():
    return f'''
  <table:table table:name="Merged" table:style-name="T-Merged">
   <table:table-column table:style-name="C-35"/>
   <table:table-column table:style-name="C-35"/>
   <table:table-column table:style-name="C-35"/>
   <table:table-column table:style-name="C-35"/>
   <table:table-row>
    <table:table-cell table:style-name="TC-Span" table:number-columns-spanned="2"
        office:value-type="string">
     <text:p text:style-name="Cell">Merged A1:B1 - two columns</text:p>
    </table:table-cell>
    {covered()}
    <table:table-cell table:style-name="TC-Span" table:number-rows-spanned="3"
        office:value-type="string">
     <text:p text:style-name="Cell">Merged C1:C3 - three rows</text:p>
    </table:table-cell>
    {cell('D1')}
   </table:table-row>
   <table:table-row>
    {cell('A2')}
    {cell('B2')}
    {covered()}
    {cell('D2')}
   </table:table-row>
   <table:table-row>
    <table:table-cell table:style-name="TC-Span" table:number-columns-spanned="2"
        office:value-type="string">
     <text:p text:style-name="Cell">Merged A3:B3 - two columns</text:p>
    </table:table-cell>
    {covered()}
    {covered()}
    {cell('D3')}
   </table:table-row>
   <table:table-row>
    <table:table-cell table:style-name="TC-Span" table:number-columns-spanned="2"
        table:number-rows-spanned="2" office:value-type="string">
     <text:p text:style-name="Cell">Merged A4:B5 - two columns and two rows</text:p>
    </table:table-cell>
    {covered()}
    <table:table-cell table:style-name="TC-Span" table:number-rows-spanned="2"
        office:value-type="string">
     <text:p text:style-name="Cell">Merged C4:C5</text:p>
    </table:table-cell>
    {cell('D4')}
   </table:table-row>
   <table:table-row>
    {covered(3)}
    {cell('D5')}
   </table:table-row>
   <table:table-row>
    {cell('A6')}
    {cell('B6')}
    {cell('C6')}
    {cell('D6')}
   </table:table-row>
  </table:table>'''


def border_table():
    def row_of(styles, texts):
        return ('<table:table-row>'
                + ''.join(cell(text, style) for style, text in zip(styles, texts))
                + '</table:table-row>')

    return f'''
  <table:table table:name="Borders" table:style-name="T-Border">
   <table:table-column table:style-name="C-35"/>
   <table:table-column table:style-name="C-35"/>
   <table:table-column table:style-name="C-35"/>
   <table:table-column table:style-name="C-35"/>
   {row_of(['TC'] * 4, ['solid 0.02cm', 'solid 0.02cm', 'solid 0.02cm', 'solid 0.02cm'])}
   {row_of(['TC-Dashed', 'TC-Dotted', 'TC-Double', 'TC-Mixed'],
           ['dashed 0.04cm', 'dotted 0.04cm', 'double 0.09cm', 'per side mixed'])}
   {row_of(['TC-Thick', 'TC-Thin', 'TC-None', 'TC'],
           ['solid 0.12cm', 'solid 0.01cm', 'no cell border', 'solid 0.02cm'])}
   {row_of(['TC-Dashed', 'TC-Dotted', 'TC-Double', 'TC-None'],
           ['dashed again', 'dotted again', 'double again', 'no border again'])}
  </table:table>'''


def clip_table():
    long_word = 'A' * 60
    lines = '<text:line-break/>'.join(['fixed height row, line %d' % (i + 1)
                                       for i in range(6)])
    return f'''
  <table:table table:name="Clipping" table:style-name="T-Clip">
   <table:table-column table:style-name="C-22"/>
   <table:table-column table:style-name="C-22"/>
   <table:table-column table:style-name="C-40"/>
   <table:table-column table:style-name="C-50"/>
   <table:table-row table:style-name="TR-Fixed">
    {cell('clip 0.62cm')}
    {cell('vertical clip: ' + lines, paragraph='Cell-Big')}
    {cell('unbreakable ' + long_word)}
    {cell('neighbour cell with text so the long word cannot spill into it')}
   </table:table-row>
   <table:table-row table:style-name="TR-Short">
    {cell('clip 0.4cm')}
    {cell('short row, 16pt text that does not fit into the fixed row height at all',
          paragraph='Cell-Big')}
    {cell('wrapping text in a narrow column with a fixed row height, so it is clipped at the bottom of the row')}
    {cell('middle')}
   </table:table-row>
   <table:table-row>
    {cell('optimal')}
    {cell('this row uses the optimal row height, so the whole text is visible')}
    {cell('compare with the clipped rows above')}
    {cell('bottom')}
   </table:table-row>
  </table:table>'''


def nested_table():
    inner = ['<table:table-row>'
             + ''.join(cell(f'{r}{c}', 'TC', 'Cell') for c in range(1, 4))
             + '</table:table-row>' for r in ('A', 'B')]
    inner.append('<table:table-row>'
                 '<table:table-cell table:style-name="TC" table:number-columns-spanned="3"'
                 ' office:value-type="string">'
                 '<text:p text:style-name="Cell">nested merged row</text:p>'
                 '</table:table-cell>' + covered(2) + '</table:table-row>')
    return f'''
  <table:table table:name="Nested" table:style-name="T-Nested">
   <table:table-column table:style-name="C-30"/>
   <table:table-column table:style-name="C-30"/>
   <table:table-row>
    <table:table-cell table:style-name="TC-Nested" office:value-type="string">
     <text:p text:style-name="Cell">cell with a nested table:</text:p>
     <table:table table:name="Inner" table:style-name="T-Inner">
      <table:table-column table:style-name="C-14"/>
      <table:table-column table:style-name="C-14"/>
      <table:table-column table:style-name="C-14"/>
      {''.join(inner)}
     </table:table>
    </table:table-cell>
    {cell('plain neighbour of the nested table')}
   </table:table-row>
   <table:table-row>
    {cell('outer row 2')}
    {cell('outer row 2')}
   </table:table-row>
  </table:table>'''


def wide_table(rows):
    header = ('<table:table-row>'
              + ''.join(cell(f'c{index + 1}', 'TC-Head', 'Cell-Head')
                        for index in range(12))
              + '</table:table-row>')
    body = []
    for index in range(rows):
        body.append('<table:table-row>'
                    + ''.join(cell(f'{index + 1}.{column + 1}', 'TC', 'Cell')
                              for column in range(12))
                    + '</table:table-row>')
    columns = ''.join(
        f'<table:table-column table:style-name="C-{width}"/>'
        for width in (14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14))
    return f'''
  <table:table table:name="Wide" table:style-name="T-Wide">
   {columns}
   <table:table-header-rows>{header}</table:table-header-rows>
   {''.join(body)}
  </table:table>'''


def split_row_table():
    paragraphs = ''.join(
        f'<text:p text:style-name="Cell">tall row paragraph {index + 1}: a row '
        f'that is taller than the remaining page space has to be split inside '
        f'the row.</text:p>' for index in range(36))
    return f'''
  <table:table table:name="SplitRow" table:style-name="T-SplitRow">
   <table:table-column table:style-name="C-22"/>
   <table:table-column table:style-name="C-75"/>
   <table:table-row>
    <table:table-cell table:style-name="TC" office:value-type="string">
     <text:p text:style-name="Cell">row 1</text:p>
    </table:table-cell>
    <table:table-cell table:style-name="TC" office:value-type="string">
     <text:p text:style-name="Cell">short row before the tall one</text:p>
    </table:table-cell>
   </table:table-row>
   <table:table-row>
    <table:table-cell table:style-name="TC" office:value-type="string">{paragraphs}
    </table:table-cell>
    <table:table-cell table:style-name="TC" office:value-type="string">
     <text:p text:style-name="Cell">the tall neighbouring cell</text:p>
    </table:table-cell>
   </table:table-row>
   <table:table-row>
    <table:table-cell table:style-name="TC" office:value-type="string">
     <text:p text:style-name="Cell">row 3</text:p>
    </table:table-cell>
    <table:table-cell table:style-name="TC" office:value-type="string">
     <text:p text:style-name="Cell">short row after the tall one</text:p>
    </table:table-cell>
   </table:table-row>
  </table:table>'''


def build(rows, wide_rows):
    body = f'''
  <text:p text:style-name="Heading">Writer OFD export: complex tables</text:p>
  <text:p text:style-name="Standard">Table 1: cross page table with a repeated
   two row header.</text:p>
  {cross_page_table(rows)}
  <text:p text:style-name="Heading">Table 2: merged cells</text:p>
  {merged_table()}
  <text:p text:style-name="Heading">Table 3: border line styles</text:p>
  {border_table()}
  <text:p text:style-name="Heading">Table 4: cell text clipping</text:p>
  {clip_table()}
  <text:p text:style-name="Heading">Table 5: nested table</text:p>
  {nested_table()}
  <text:p text:style-name="Heading">Table 6: wide table</text:p>
  {wide_table(wide_rows)}
  <text:p text:style-name="Heading">Table 7: row split across pages</text:p>
  {split_row_table()}
  <text:p text:style-name="Standard">End of the document.</text:p>
'''
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.text">
 <office:meta>
  <dc:title>Writer OFD export complex tables</dc:title>
  <meta:generator>make-writer-table.py</meta:generator>
 </office:meta>
 <office:settings/>
 <office:styles>
  <style:default-style style:family="paragraph">
   <style:paragraph-properties fo:hyphenation-ladder-count="no-limit"/>
   <style:text-properties style:font-name="Liberation Serif" fo:font-size="9pt"/>
  </style:default-style>
  <style:style style:name="Standard" style:family="paragraph" style:class="text"/>
 </office:styles>
 <office:automatic-styles>{page_layouts()}{paragraph_styles()}{table_styles()}
 </office:automatic-styles>
 <office:master-styles>
  <style:master-page style:name="Standard" style:page-layout-name="PL-A4"/>
 </office:master-styles>
 <office:body>
  <office:text>{body}
  </office:text>
 </office:body>
</office:document>
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output')
    parser.add_argument('--rows', type=int, default=70,
                        help='rows of the cross page table (default: 70)')
    parser.add_argument('--wide-rows', type=int, default=26,
                        help='rows of the wide table (default: 26)')
    args = parser.parse_args()
    with open(args.output, 'w', encoding='utf-8') as stream:
        stream.write(build(args.rows, args.wide_rows))
    print(f'wrote {args.output} ({args.rows} cross page rows, '
          f'{args.wide_rows} wide rows)')


if __name__ == '__main__':
    sys.exit(main())
