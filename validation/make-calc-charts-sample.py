#!/usr/bin/env python3
"""Builds the Calc sample for the chart and conditional format OFD acceptance.

The document has what a spreadsheet with charts and conditional formats has to
export:

* ``ChartBar`` - a bar chart with a title, a legend, both axis titles and major
  grid lines on the value axis,
* ``ChartLine`` - a line chart with the same parts, the title in italic and the
  category labels rotated by 45 degrees,
* ``ChartPie`` - a pie chart with a title and a legend, no axes,
* ``Fills`` - a rectangle with a gradient fill, a rectangle with a hatch fill, a
  rectangle with a solid fill at 40 % opacity and a rectangle with a gradient
  fill at 40 % opacity,
* ``CondFmt`` - a data bar, a three colour scale and a three icon set, plus a
  column of cells with 90 degree rotated text and a column with italic text.

Every sheet carries a marker (``CHARTBAR-SHEET`` ...) in its title cell and in
the page header, so that a checker can find the page of every feature in the
PDF text and in the OFD text objects.  The legend entries are ``Q1-WEST`` ...
and the category labels ``Q1`` ... so that title, legend and axis text can be
checked as well.

The flat ODF (``<output>.fods``) is written next to the output first: the cells,
the page styles and the print ranges are part of the flat document.  The charts
(taking the cell range and the anchor rectangle), the four shapes with their
gradient/hatch/transparency fills and the conditional formats are added through
UNO afterwards, then the office stores the result as a regular ODS.

    make-calc-charts-sample.py <uno-port> <output.ods>
"""
import sys
import time

import uno
from com.sun.star.awt import Rectangle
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
      'xmlns:of="urn:oasis:names:tc:opendocument:xmlns:of:1.2" '
      'xmlns:calcext="urn:org:documentfoundation:names:experimental:calc:xmlns:calcext:1.0" '
      'office:version="1.3"')

# One page per feature; every sheet is scaled onto exactly one A4 landscape page.
SHEETS = ('ChartBar', 'ChartLine', 'ChartPie', 'Fills', 'CondFmt')

QUARTERS = ('Q1', 'Q2', 'Q3', 'Q4')
SERIES = ('Q1-WEST', 'Q2-NORTH', 'Q3-EAST')
VALUES = (
    (12.0, 18.0, 9.0, 15.0),
    (7.0, 21.0, 13.0, 11.0),
    (19.0, 6.0, 17.0, 8.0),
)


def cell(style, content='', value_type=None, value=None, span=None):
    attributes = f' table:style-name="{style}"'
    if span:
        attributes += (f' table:number-columns-spanned="{span[0]}"'
                       f' table:number-rows-spanned="{span[1]}"')
    if value_type is None:
        return f'<table:table-cell{attributes}><text:p>{content}</text:p></table:table-cell>'
    return (f'<table:table-cell{attributes} office:value-type="{value_type}"'
            f' office:value="{value}"><text:p>{content}</text:p></table:table-cell>')


def raw_cell(style, content):
    return f'<table:table-cell table:style-name="{style}">{content}</table:table-cell>'


def row(*cells, style='roData'):
    return (f'<table:table-row table:style-name="{style}">'
            + ''.join(cells) + '</table:table-row>')


def data_rows():
    """The chart source data: a label column and four value columns."""
    rows = [row(cell('ceHead', 'Series'),
                *(cell('ceHead', quarter) for quarter in QUARTERS), style='roHead')]
    for series, values in zip(SERIES, VALUES):
        rows.append(row(cell('ceText', series),
                        *(cell('ceNumber', f'{value:g}', 'float', value)
                          for value in values)))
    return ''.join(rows)


def chart_sheet(name, marker):
    return f'''
  <table:table table:name="{name}" table:style-name="ta{name}">
   <table:table-column table:style-name="coName"/>
   <table:table-column table:style-name="coValue" table:number-columns-repeated="4"/>
   <table:table-column table:style-name="coWide" table:number-columns-repeated="6"/>
   <table:table-row table:style-name="roTitle">
    <table:table-cell table:style-name="ceTitle" table:number-columns-spanned="10">
     <text:p>{marker}</text:p>
    </table:table-cell>
   </table:table-row>
   {data_rows()}
  </table:table>'''


def fills_sheet():
    """A label column plus one shape per fill, anchored to the label cell.

    A shape anchored to a cell is written directly into the cell (that is how
    the office stores it), and the gradient and hatch it names are defined in
    office:styles, so the sample carries its own fill definitions.
    """
    labels = ('FILL-GRADIENT', 'FILL-HATCH', 'FILL-40PCT', 'FILL-GRADIENT-40PCT')
    styles = ('grGradient', 'grHatch', 'grTransparent', 'grGradientTransparent')
    rows = [row(cell('ceTitle', 'FILLS-SHEET', span=(6, 1)))]
    for index, (label, style) in enumerate(zip(labels, styles)):
        shape = (f'<draw:rect draw:z-index="{index}" draw:style-name="{style}"'
                 f' svg:width="7cm" svg:height="3.6cm" svg:x="0.2cm"'
                 f' svg:y="0.2cm"><text:p/></draw:rect>')
        rows.append(row(cell('ceText', label), raw_cell('ceShape', shape),
                        style='roShape'))
    return f'''
  <table:table table:name="Fills" table:style-name="taFills">
   <table:table-column table:style-name="coName"/>
   <table:table-column table:style-name="coShape"/>
   <table:table-column table:style-name="coWide" table:number-columns-repeated="4"/>
   {''.join(rows)}
  </table:table>'''


def condfmt_sheet():
    rows = [row(cell('ceTitle', 'CONDFMT-SHEET', span=(6, 1)))]
    rows.append(row(cell('ceHead', 'Kind'), cell('ceHead', 'Data bar'),
                    cell('ceHead', 'Colour scale'), cell('ceHead', 'Icon set'),
                    cell('ceHead', 'Rotated'), cell('ceHead', 'Italic'),
                    style='roHead'))
    for index in range(10):
        rows.append(row(
            cell('ceText', f'COND-{index + 1}'),
            cell('ceNumber', f'{index + 1}', 'float', index + 1),
            cell('ceNumber', f'{index * 10}', 'float', index * 10),
            cell('ceNumber', f'{(index % 5) + 1}', 'float', (index % 5) + 1),
            cell('ceRotated', f'ROT-{index + 1}'),
            cell('ceItalic', f'SLANT-{index + 1}')))
    # The three rule kinds are written as the calcext extension of ODF: the API
    # creates a data bar (through XConditionalFormat::createEntry) but cannot add
    # the colour scale and icon set entries, which exist only as read-only
    # sequences there.
    rules = '''
   <calcext:conditional-formats>
    <calcext:conditional-format calcext:target-range-address="CondFmt.B7:CondFmt.B16">
     <calcext:data-bar calcext:positive-color="#2e75b6" calcext:axis-color="#000000"
         calcext:negative-color="#ff0000" calcext:min-length="0"
         calcext:max-length="100">
      <calcext:formatting-entry calcext:value="0" calcext:type="auto-minimum"/>
      <calcext:formatting-entry calcext:value="0" calcext:type="auto-maximum"/>
     </calcext:data-bar>
    </calcext:conditional-format>
    <calcext:conditional-format calcext:target-range-address="CondFmt.C7:CondFmt.C16">
     <calcext:color-scale>
      <calcext:color-scale-entry calcext:value="0" calcext:type="minimum"
          calcext:color="#f8696b"/>
      <calcext:color-scale-entry calcext:value="50" calcext:type="percentile"
          calcext:color="#ffeb84"/>
      <calcext:color-scale-entry calcext:value="0" calcext:type="maximum"
          calcext:color="#63be7b"/>
     </calcext:color-scale>
    </calcext:conditional-format>
    <calcext:conditional-format calcext:target-range-address="CondFmt.D7:CondFmt.D16">
     <calcext:icon-set calcext:icon-set-type="3Arrows">
      <calcext:formatting-entry calcext:value="0" calcext:type="percent"/>
      <calcext:formatting-entry calcext:value="33" calcext:type="percent"/>
      <calcext:formatting-entry calcext:value="67" calcext:type="percent"/>
     </calcext:icon-set>
    </calcext:conditional-format>
   </calcext:conditional-formats>'''
    return f'''
  <table:table table:name="CondFmt" table:style-name="taCondFmt">
   <table:table-column table:style-name="coName"/>
   <table:table-column table:style-name="coValue" table:number-columns-repeated="5"/>
   <table:table-column table:style-name="coWide" table:number-columns-repeated="4"/>
   {''.join(rows)}{rules}
  </table:table>'''


def styles():
    """Column, cell and page styles of the flat document."""
    columns = '''
   <style:style style:name="coName" style:family="table-column">
    <style:table-column-properties style:column-width="4.6cm"/>
   </style:style>
   <style:style style:name="coValue" style:family="table-column">
    <style:table-column-properties style:column-width="2.6cm"/>
   </style:style>
   <style:style style:name="coShape" style:family="table-column">
    <style:table-column-properties style:column-width="7.6cm"/>
   </style:style>
   <style:style style:name="coWide" style:family="table-column">
    <style:table-column-properties style:column-width="3cm"/>
   </style:style>
   <style:style style:name="roTitle" style:family="table-row">
    <style:table-row-properties style:row-height="1.1cm"/>
   </style:style>
   <style:style style:name="roHead" style:family="table-row">
    <style:table-row-properties style:row-height="0.8cm"/>
   </style:style>
   <style:style style:name="roData" style:family="table-row">
    <style:table-row-properties style:row-height="1.2cm"/>
   </style:style>
   <style:style style:name="roShape" style:family="table-row">
    <style:table-row-properties style:row-height="4.4cm"/>
   </style:style>
   <style:style style:name="ceTitle" style:family="table-cell">
    <style:table-cell-properties fo:background-color="#dddddd"/>
    <style:text-properties fo:font-weight="bold" fo:font-size="12pt"/>
   </style:style>
   <style:style style:name="ceHead" style:family="table-cell">
    <style:table-cell-properties fo:background-color="#c0c0c0"
        fo:border="0.02cm solid #000000"/>
    <style:text-properties fo:font-weight="bold"/>
   </style:style>
   <style:style style:name="ceText" style:family="table-cell">
    <style:table-cell-properties fo:border="0.02cm solid #000000"/>
   </style:style>
   <style:style style:name="ceNumber" style:family="table-cell">
    <style:table-cell-properties fo:border="0.02cm solid #000000"
        style:vertical-align="middle"/>
    <style:paragraph-properties fo:text-align="end"/>
   </style:style>
   <style:style style:name="ceShape" style:family="table-cell">
    <style:table-cell-properties style:vertical-align="top"/>
   </style:style>
   <style:style style:name="ceRotated" style:family="table-cell">
    <style:table-cell-properties fo:border="0.02cm solid #000000"
        style:rotation-angle="90"/>
   </style:style>
   <style:style style:name="ceItalic" style:family="table-cell">
    <style:table-cell-properties fo:border="0.02cm solid #000000"/>
    <style:text-properties fo:font-style="italic"/>
   </style:style>'''

    pages = []
    layouts = []
    masters = []
    for name in SHEETS:
        pages.append(f'''
   <style:style style:name="ta{name}" style:family="table"
       style:master-page-name="PageStyle{name}">
    <style:table-properties table:display="true"
        table:print-ranges="{name}.A1:J40"/>
   </style:style>''')
        layouts.append(f'''
   <style:page-layout style:name="pm{name}">
    <style:page-layout-properties fo:page-width="29.7cm" fo:page-height="21cm"
        style:print-orientation="landscape" style:scale-to-pages="1"
        fo:margin-top="1cm" fo:margin-bottom="1cm"
        fo:margin-left="1cm" fo:margin-right="1cm"/>
    <style:header-style><style:header-footer-properties fo:min-height="0.6cm"
        fo:margin-bottom="0.15cm"/></style:header-style>
   </style:page-layout>''')
        masters.append(f'''
   <style:master-page style:name="PageStyle{name}" style:page-layout-name="pm{name}">
    <style:header><text:p>CALC-CHART-OFD {name}</text:p></style:header>
   </style:master-page>''')
    graphics = '''
   <style:style style:name="grGradient" style:family="graphic">
    <style:graphic-properties draw:fill="gradient" draw:fill-gradient-name="gradBlue"
        svg:stroke-color="#000080" svg:stroke-width="0.05cm"/>
   </style:style>
   <style:style style:name="grHatch" style:family="graphic">
    <style:graphic-properties draw:fill="hatch" draw:fill-hatch-name="hatchDiagonal"
        svg:stroke-color="#000080" svg:stroke-width="0.05cm"/>
   </style:style>
   <style:style style:name="grTransparent" style:family="graphic">
    <style:graphic-properties draw:fill="solid" draw:fill-color="#cc6600"
        draw:opacity="40%" svg:stroke-color="#662200" svg:stroke-width="0.05cm"/>
   </style:style>
   <style:style style:name="grGradientTransparent" style:family="graphic">
    <style:graphic-properties draw:fill="gradient" draw:fill-gradient-name="gradGreen"
        draw:opacity="40%" svg:stroke-color="#006600" svg:stroke-width="0.05cm"/>
   </style:style>'''
    return ''.join(columns) + graphics + ''.join(pages), ''.join(layouts), \
        ''.join(masters)


def build():
    automatic, layouts, masters = styles()
    sheets = ''.join(chart_sheet(name, name.upper() + '-SHEET')
                     for name in ('ChartBar', 'ChartLine', 'ChartPie'))
    sheets += fills_sheet() + condfmt_sheet()
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.spreadsheet">
 <office:meta>
  <dc:title>Calc OFD chart and conditional format acceptance</dc:title>
  <meta:generator>make-calc-charts-sample.py</meta:generator>
 </office:meta>
 <office:styles>
  <draw:gradient draw:name="gradBlue" draw:style="linear"
      draw:start-color="#ffffff" draw:end-color="#1a4f9c" draw:start-intensity="100%"
      draw:end-intensity="100%" draw:angle="45deg" draw:border="0%"/>
  <draw:gradient draw:name="gradGreen" draw:style="radial"
      draw:start-color="#ffffff" draw:end-color="#0f7a2f" draw:start-intensity="100%"
      draw:end-intensity="100%" draw:center-x="0.5" draw:center-y="0.5" draw:border="0%"/>
  <draw:hatch draw:name="hatchDiagonal" draw:style="single" draw:color="#3366cc"
      draw:distance="0.08cm" draw:rotation="45"/>
  <style:default-style style:family="table-cell">
   <style:text-properties fo:font-size="10pt"/>
  </style:default-style>
 </office:styles>
 <office:automatic-styles>{automatic}{layouts}
 </office:automatic-styles>
 <office:master-styles>{masters}
 </office:master-styles>
 <office:body>
  <office:spreadsheet>{sheets}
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


def add_chart(sheet, name, title, diagram, axis_titles, grid, rect, title_style=None,
              label_rotation=0):
    """Adds a chart with its title, legend, axis titles and grid lines.

    The source range keeps the label column and the label row, so the series
    names become the legend entries and the quarter names the category labels.
    """
    charts = sheet.getCharts()
    address = sheet.getCellRangeByName("A2:E5").getRangeAddress()
    charts.addNewByName(name, rect, (address,), True, True)
    document = charts.getByName(name).getEmbeddedObject()
    document.setPropertyValue("Diagram", document.createInstance(diagram))
    document.setPropertyValue("HasLegend", True)
    document.setPropertyValue("HasMainTitle", True)
    title_object = document.getTitle()
    title_object.setPropertyValue("String", title)
    title_object.setPropertyValue("CharHeight", 14.0)
    for item in title_style or ():
        title_object.setPropertyValue(*item)
    if axis_titles:
        document.setPropertyValue("HasXAxisTitle", True)
        document.getDiagram().getXAxis().getAxisTitle().setPropertyValue(
            "String", axis_titles[0])
        document.setPropertyValue("HasYAxisTitle", True)
        document.getDiagram().getYAxis().getAxisTitle().setPropertyValue(
            "String", axis_titles[1])
        document.setPropertyValue("HasXAxisGrid", grid[0])
        document.setPropertyValue("HasYAxisGrid", grid[1])
        if label_rotation:
            document.getDiagram().getXAxis().setPropertyValue("TextRotation",
                                                              label_rotation)
    document.getDiagram().setPropertyValue(
        "DataRowSource", uno.Enum("com.sun.star.chart.ChartDataRowSource", "ROWS"))
    return document


def main():
    port = int(sys.argv[1])
    output = sys.argv[2]
    flat = output + '.fods'
    with open(flat, 'w', encoding='utf-8') as stream:
        stream.write(build())

    context = connect(port)
    desktop = context.ServiceManager.createInstanceWithContext(
        "com.sun.star.frame.Desktop", context)
    document = desktop.loadComponentFromURL(
        uno.systemPathToFileUrl(flat), "_blank", 0, (prop("Hidden", True),))

    def rect(x, y, width, height):
        value = Rectangle()
        value.X, value.Y, value.Width, value.Height = x, y, width, height
        return value

    # The charts are 12 x 9 cm at 15 cm / 2.5 cm: inside the print area
    # (A1:J40 of an A4 landscape page scaled to one page).
    add_chart(document.Sheets.getByName('ChartBar'), 'BarChart',
              'BAR: quarterly revenue', "com.sun.star.chart.BarDiagram",
              ('Quarter', 'Units'), (False, True),
              rect(15000, 2500, 12000, 8000))
    add_chart(document.Sheets.getByName('ChartLine'), 'LineChart',
              'LINE: quarterly revenue', "com.sun.star.chart.LineDiagram",
              ('Quarter', 'Units'), (True, True),
              rect(15000, 2500, 12000, 8000),
              title_style=(("CharPosture",
                            uno.Enum("com.sun.star.awt.FontSlant", "ITALIC")),),
              label_rotation=4500)
    add_chart(document.Sheets.getByName('ChartPie'), 'PieChart',
              'PIE: share per series', "com.sun.star.chart.PieDiagram", None,
              (False, False), rect(15000, 2500, 12000, 8000))


    document.storeAsURL(uno.systemPathToFileUrl(output),
                        (prop("FilterName", "calc8"), prop("Overwrite", True)))
    document.close(True)
    print(f'sample: {output}')


if __name__ == '__main__':
    main()
