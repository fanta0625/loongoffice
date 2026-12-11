#!/usr/bin/env python3
"""Creates a Writer document with the page structure the OFD export has to page.

The sample covers the Writer page layout features that W2 has to verify:

* page headers and footers that differ on the first page of a page style run
  (``style:header-first``/``style:footer-first``) and between left and right
  pages (``style:header-left``/``style:footer-left``),
* a page style with mirrored left/right margins (``style:page-usage``) and a
  footer that carries a page number field,
* a two column section with a column separator and an explicit column break
  (``fo:break-before="column"``) that spans two pages,
* page style changes in the text (``style:master-page-name``) that switch paper
  size, orientation and margins: A4 portrait, A4 landscape, A5 portrait and A3
  landscape,
* a page style that only starts on right pages (``style:page-usage="right"``),
  which makes Writer insert an empty page.  The empty page has to stay in the
  OFD output (``IsSkipEmptyPages=false``) while the native PDF export drops it
  by default,
* a plain right page of the mirrored main page style that is neither the first
  page of the style run nor a right-only page style (``MARK-RIGHT``): its
  header and footer are the right variants and its mirrored margins swap sides.

Every page carries unique single word markers (``MARK-P4``) so the acceptance
check can follow the page order and compare the position of the pagination
against the native PDF export.

    make-writer-pages.py out.fodt [--column-paragraphs N] [--page-column-paragraphs N]

The flat XML is written as is; ``soffice --convert-to odt`` turns it into a
regular ODT that the acceptance script exports.
"""
import argparse
import sys

NS = ('xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" '
      'xmlns:style="urn:oasis:names:tc:opendocument:xmlns:style:1.0" '
      'xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0" '
      'xmlns:fo="urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0" '
      'xmlns:svg="urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0" '
      'xmlns:dc="http://purl.org/dc/elements/1.1/" '
      'xmlns:meta="urn:oasis:names:tc:opendocument:xmlns:meta:1.0" '
      'office:version="1.3"')

# Page styles of the sample.  The name is the master page, the values are the
# layout properties of its page layout.
LAYOUTS = [
    # name, paper, orientation, margins (top, bottom, left, right), usage
    ('PL-A4P', ('21cm', '29.7cm'), 'portrait', ('2cm', '2cm', '2.5cm', '2cm'),
     'mirrored'),
    ('PL-A4L', ('29.7cm', '21cm'), 'landscape', ('1.5cm', '1.5cm', '2.5cm', '2.5cm'),
     'all'),
    ('PL-A5P', ('14.8cm', '21cm'), 'portrait', ('1cm', '1cm', '1.2cm', '2cm'),
     'all'),
    ('PL-A5P-RIGHT', ('14.8cm', '21cm'), 'portrait', ('1cm', '1cm', '1.2cm', '1.2cm'),
     'right'),
    ('PL-A5P-LEFT', ('14.8cm', '21cm'), 'portrait', ('1cm', '1cm', '1.2cm', '1.2cm'),
     'left'),
    ('PL-A3L', ('42cm', '29.7cm'), 'landscape', ('2cm', '2cm', '3cm', '3cm'),
     'all'),
]

# Page layouts that set their columns on the page style instead of on a section.
PAGE_COLUMNS = {'PL-A4P-2COL': ('21cm', '29.7cm', 'portrait',
                               ('2cm', '2cm', '2.5cm', '2cm'),
                               ('2', '0.8cm', '0.02cm'))}

# Master pages: name, page layout, follow up master page, header/footer texts.
# ``header`` is the header of the right pages (and the shared one), ``header-left``
# the header of the left pages, ``header-first`` the header of the first page of
# the run.  The main page style follows itself, so the page after the last
# paragraph of the sample (``MARK-RIGHT``) stays in the main page style and is a
# plain right page: not the first page of the run and not a right-only page
# style.
MASTERS = [
    ('Standard', 'PL-A4P', 'Standard',
     ('HEADER-R', 'HEADER-L', 'HEADER-FIRST', 'FOOTER-R', 'FOOTER-L', 'FOOTER-FIRST')),
    ('MF-Cols', 'PL-A4P-2COL', 'MF-Landscape',
     ('HEADER-COL2', None, None, 'FOOTER-COL2', None, None)),
    ('MF-Landscape', 'PL-A4L', 'MF-A5',
     ('HEADER-LAND', None, None, 'FOOTER-LAND', None, None)),
    ('MF-A5', 'PL-A5P', 'MF-A3',
     ('HEADER-A5', None, None, 'FOOTER-A5', None, None)),
    ('MF-A3', 'PL-A3L', 'MF-RightOnly',
     ('HEADER-A3', None, None, 'FOOTER-A3', None, None)),
    ('MF-RightOnly', 'PL-A5P-RIGHT', 'MF-LeftOnly',
     ('HEADER-RIGHTONLY', None, None, 'FOOTER-RIGHTONLY', None, None)),
    ('MF-LeftOnly', 'PL-A5P-LEFT', 'Standard',
     ('HEADER-LEFTONLY', None, None, 'FOOTER-LEFTONLY', None, None)),
]

# Text of one column paragraph.  The marker is a single word so the same token
# can be found in the OFD text objects and in the PDF word boxes.
COLUMN_TEXT = ('a paragraph of the two column section that is long enough to '
               'wrap over several lines, so a column holds only a few of them')


def page_layouts():
    result = []
    for name, (width, height, orientation, margins, (count, gap, width_sep)) \
            in PAGE_COLUMNS.items():
        top, bottom, left, right = margins
        result.append(f'''
   <style:page-layout style:name="{name}" style:page-usage="all">
    <style:page-layout-properties fo:page-width="{width}" fo:page-height="{height}"
        style:print-orientation="{orientation}"
        fo:margin-top="{top}" fo:margin-bottom="{bottom}"
        fo:margin-left="{left}" fo:margin-right="{right}">
     <style:header-style>
      <style:header-footer-properties fo:min-height="1cm" fo:margin-bottom="0.6cm"/>
     </style:header-style>
     <style:footer-style>
      <style:header-footer-properties fo:min-height="0.8cm" fo:margin-top="0.6cm"/>
     </style:footer-style>
     <style:columns fo:column-count="{count}" fo:column-gap="{gap}">
      <style:column-sep style:style="solid" style:width="{width_sep}"
          style:height="100%" style:vertical-align="top"/>
      <style:column fo:margin-left="0cm"/>
      <style:column fo:margin-left="0cm"/>
     </style:columns>
    </style:page-layout-properties>
   </style:page-layout>''')
    for name, (width, height), orientation, margins, usage in LAYOUTS:
        top, bottom, left, right = margins
        result.append(f'''
   <style:page-layout style:name="{name}" style:page-usage="{usage}">
    <style:page-layout-properties fo:page-width="{width}" fo:page-height="{height}"
        style:print-orientation="{orientation}"
        fo:margin-top="{top}" fo:margin-bottom="{bottom}"
        fo:margin-left="{left}" fo:margin-right="{right}">
     <style:header-style>
      <style:header-footer-properties fo:min-height="1cm" fo:margin-bottom="0.6cm"/>
     </style:header-style>
     <style:footer-style>
      <style:header-footer-properties fo:min-height="0.8cm" fo:margin-top="0.6cm"/>
     </style:footer-style>
    </style:page-layout-properties>
   </style:page-layout>''')
    return ''.join(result)


def header_footer(text, first_page):
    if text is None:
        return ''
    if first_page:
        number = '<text:page-number text:select-page="current">1</text:page-number>'
    else:
        number = ''
    return f'<text:p text:style-name="HF">{text}{number}</text:p>'


def master_pages():
    result = []
    for name, layout, follow, (header, header_left, header_first,
                               footer, footer_left, footer_first) in MASTERS:
        parts = [f'''
   <style:master-page style:name="{name}" style:page-layout-name="{layout}"
       style:next-style-name="{follow}">''']
        parts.append('    <style:header>'
                     + header_footer(header, False) + '</style:header>')
        if header_left:
            parts.append('    <style:header-left>'
                         + header_footer(header_left, False) + '</style:header-left>')
        if header_first:
            parts.append('    <style:header-first>'
                         + header_footer(header_first, False) + '</style:header-first>')
        parts.append('    <style:footer>'
                     + header_footer(footer, True) + '</style:footer>')
        if footer_left:
            parts.append('    <style:footer-left>'
                         + header_footer(footer_left, True) + '</style:footer-left>')
        if footer_first:
            parts.append('    <style:footer-first>'
                         + header_footer(footer_first, True) + '</style:footer-first>')
        parts.append('   </style:master-page>')
        result.append(''.join(parts))
    return ''.join(result)


def paragraph_styles():
    styles = '''
   <style:style style:name="Standard" style:family="paragraph" style:class="text"/>
   <style:style style:name="HF" style:family="paragraph">
    <style:paragraph-properties fo:text-align="start"/>
    <style:text-properties fo:font-size="9pt"/>
   </style:style>
   <style:style style:name="Title" style:family="paragraph">
    <style:text-properties fo:font-size="16pt" fo:font-weight="bold"/>
   </style:style>
   <style:style style:name="Marker" style:family="paragraph">
    <style:paragraph-properties fo:margin-top="0.1cm" fo:margin-bottom="0.1cm"
        fo:break-before="page"/>
   </style:style>
   <style:style style:name="Column-NewColumn" style:family="paragraph">
    <style:paragraph-properties fo:margin-top="0.1cm" fo:margin-bottom="0.1cm"
        fo:break-before="column"/>
   </style:style>
   <style:style style:name="Column" style:family="paragraph">
    <style:paragraph-properties fo:margin-top="0.1cm" fo:margin-bottom="0.1cm"
        fo:text-align="justify"/>
   </style:style>'''
    # One paragraph style per master page change: the page style of a page is
    # selected by the paragraph that starts the page.
    for name, _, _, _ in MASTERS:
        styles += f'''
   <style:style style:name="Master-{name}" style:family="paragraph"
       style:master-page-name="{name}">
    <style:paragraph-properties fo:break-before="page"/>
   </style:style>'''
    return styles


def section_style():
    return '''
   <style:style style:name="SEC-2COL" style:family="section">
    <style:section-properties style:writing-mode="lr-tb">
     <style:columns fo:column-count="2" fo:column-gap="1cm">
      <style:column-sep style:style="solid" style:width="0.03cm"
          style:height="100%" style:vertical-align="top"/>
      <style:column fo:margin-left="0cm"/>
     </style:columns>
    </style:section-properties>
   </style:style>'''


def column_paragraphs(count):
    """Paragraphs of the two column section.

    The column break sits in the middle, so the first column and the second
    column of the page hold a known half of the paragraphs.
    """
    body = []
    for index in range(1, count + 1):
        style = 'Column-NewColumn' if index == count // 2 + 1 else 'Column'
        body.append(f'<text:p text:style-name="{style}">COL-{index:02d} '
                    f'{COLUMN_TEXT}</text:p>')
    return ''.join(body)


def page_column_paragraphs(count):
    """Paragraphs of the page style that has its own two columns."""
    body = []
    for index in range(1, count + 1):
        style = 'Column-NewColumn' if index == count // 2 + 1 else 'Column'
        body.append(f'<text:p text:style-name="{style}">PCOL-{index:02d} '
                    f'{COLUMN_TEXT}</text:p>')
    return ''.join(body)


def body(count, page_columns_count):
    return f'''
  <text:p text:style-name="Title">Writer OFD export: page structure</text:p>
  <text:p text:style-name="Standard">MARK-P1 first page of the main page style,
   A4 portrait with 2 cm top and bottom and mirrored 2.5/2 cm margins.</text:p>
  <text:p text:style-name="Standard">The header and the footer of this page are
   the ``first`` variants of the page style; the following pages of the same page
   style use the left and the right variants.</text:p>
  <text:p text:style-name="Master-Standard">MARK-P2 the two column section starts
   on the second page of the main page style.</text:p>
  <text:section text:name="Sec2Col" text:style-name="SEC-2COL">
   {column_paragraphs(count)}
  </text:section>
  <text:p text:style-name="Master-MF-Landscape">MARK-LAND A4 landscape page with
   1.5 cm top and bottom and 2.5 cm left and right margins.</text:p>
  <text:p text:style-name="Standard">LAND-FILLER the landscape page is wider and
   lower than the portrait pages of the sample, so the text area and the header
   position change with the page style.</text:p>
  <text:p text:style-name="Master-MF-A5">MARK-A5 A5 portrait page with 1 cm top and
   bottom and 1.2/2 cm left and right margins.</text:p>
  <text:p text:style-name="Master-MF-A3">MARK-A3 A3 landscape page, the largest
   paper of the sample.  The empty page that Writer inserts for the right-only page
   style follows this page, so its own page style is the A3 page style while the
   reported size of an empty page is the size of the next page.</text:p>
  <text:p text:style-name="Master-MF-RightOnly">MARK-RIGHTONLY this page style only
   starts on right pages, so Writer inserts an empty page before this one.</text:p>
  <text:p text:style-name="Master-MF-LeftOnly">MARK-LEFTONLY a page style that only
   starts on left pages.  The page before it is a right page, so this one follows
   without an inserted empty page.</text:p>
  <text:p text:style-name="Master-MF-Cols">MARK-COLS the page style of this page
   sets two columns of its own, with a column separator and a column break.</text:p>
  {page_column_paragraphs(page_columns_count)}
  <text:p text:style-name="Master-Standard">MARK-END back on the main page style,
   end of the document.</text:p>
  <text:p text:style-name="Marker">MARK-RIGHT a normal right page of the main page
   style: the page follows the first page of the style run, so the header and the
   footer are the right variants and the mirrored margins put the body at 2.5 cm.
   This is the plain right page case next to the right-only page style above.</text:p>
'''


def build(count, page_columns_count):
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.text">
 <office:meta>
  <dc:title>Writer OFD export page structure</dc:title>
  <meta:generator>make-writer-pages.py</meta:generator>
 </office:meta>
 <office:settings/>
 <office:styles>
  <style:default-style style:family="paragraph">
   <style:paragraph-properties fo:line-height="100%"/>
   <style:text-properties style:font-name="Liberation Serif" fo:font-size="11pt"/>
  </style:default-style>
  <style:style style:name="Standard" style:family="paragraph" style:class="text"/>
 </office:styles>
 <office:automatic-styles>{page_layouts()}{paragraph_styles()}{section_style()}
 </office:automatic-styles>
 <office:master-styles>{master_pages()}
 </office:master-styles>
 <office:body>
  <office:text>{body(count, page_columns_count)}
  </office:text>
 </office:body>
</office:document>
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output')
    parser.add_argument('--column-paragraphs', type=int, default=20,
                        help='paragraphs of the two column section (default: 20)')
    parser.add_argument('--page-column-paragraphs', type=int, default=6,
                        help='paragraphs of the page style with two columns '
                             '(default: 6)')
    args = parser.parse_args()
    with open(args.output, 'w', encoding='utf-8') as stream:
        stream.write(build(args.column_paragraphs, args.page_column_paragraphs))
    print(f'wrote {args.output} ({args.column_paragraphs} section paragraphs, '
          f'{args.page_column_paragraphs} page column paragraphs)')


if __name__ == '__main__':
    sys.exit(main())
