#!/usr/bin/env python3
"""Samples for the OFD outline and link export (C11, N3).

    make-navigation-samples.py <out-dir>

``impress-navigation``
    Four slides named ``Overview``, ``Details``, ``Hidden`` and ``Summary``;
    ``Hidden`` is a hidden slide, which the export skips and which must not
    shift the page a later outline entry jumps to.  Slide 1
    carries an external hyperlink whose URL has a query string (an XML hostile
    ``&``), and a frame that is rotated by 15 degrees and links to the page
    ``Details`` from inside the document.  Slide 4 carries a shape without a
    hyperlink.  The slides are the outline of the export and the hyperlinks are
    the link annotations.

    Slide 1 also carries the two link shapes of the Impress/Draw collection: a
    group whose hyperlink makes the whole group clickable and which contains a
    child with a link of its own (``GROUP-URL`` and ``CHILD-URL``), and a small
    link shape inside a larger linked text frame with the same address
    (``NESTED-URL``): both areas describe the same part of the page, so only the
    larger one is written, and the part of the text link around the shape stays
    clickable.

    Slide 2 carries a text box with a URL field (an external address) and with a
    link to the slide ``Summary``: a text range link is painted through the
    drawinglayer, which records it in the PDF export data of the render device,
    so it becomes a link annotation of the export as well (``TEXT-URL`` and
    ``TEXT-GOTO`` mark the runs).

    Every slide also carries a presenter notes page with ``NOTE-<slide name>``,
    so the same sample covers the notes export (see the I2 case of
    validation/run-ofd-navigation.sh): the notes pages are a second set of pages
    that only an explicit export option appends.

``writer-navigation``
    Three levels of headings, a bookmark, a table of contents, an external text
    link, an internal link to the bookmark, a cross reference to a heading and a
    drawing shape whose text carries an external URL field and a link to the
    bookmark.  The heading tree is the outline of the package (the table of
    contents is body text and must not appear in it), the links are the link
    annotations.  ``Chapter Two`` is on the second page, after a manual page
    break, so the outline shows that a target on another page is not written to
    the first one.

``writer-plain`` and ``calc-plain``
    Documents without a heading, a bookmark or a link: they must export without
    the optional navigation parts, exactly like before this feature existed.

``writer-pagerange``
    Two pages; only the second one carries a heading and an external link (the
    first page is marked ``FIRST-PAGE``).  Exported with ``PageRange=2`` (see the
    page range step of validation/run-ofd-navigation.sh) the package has one page,
    the heading points at that page, the link is an annotation of it and the text
    of the first page is not part of the package at all.  The page numbers a text
    document records are the positions in that output page set, so using them as
    renderer indices moved the navigation to another page or dropped it.

The flat XML is converted to a regular document with ``soffice --convert-to``
before the OFD export (see validation/run-ofd-navigation.sh); no UNO session is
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

#: Slide names of the presentation, in page order.
SLIDE_NAMES = ['Overview', 'Details', 'Hidden', 'Summary']
#: Index of the slide that is hidden, so it is not part of the export.
HIDDEN_SLIDE = 2
#: External target of the link of slide 1; the ``&`` has to survive as XML and
#: as an OFD attribute.
EXTERNAL_URL = 'https://example.org/ofd?a=1&b=2'
#: Rotation of the linked frame of slide 1, in degrees.
ROTATION_DEGREES = 15
#: External target of the URL field of the text box of slide 2.
TEXT_URL = 'https://example.org/text?x=1&y=2'
#: Target of the group of slide 1 and of the child shape of the group.
GROUP_URL = 'https://example.org/group?a=1&b=2'
CHILD_URL = 'https://example.org/group/child'
#: Target of the small link shape and of the larger linked text frame that
#: contains it.
NESTED_URL = 'https://example.org/nested?a=1&b=2'
#: External target of the URL field of the drawing shape of the Writer sample.
SHAPE_URL = 'https://example.org/shape?a=1&b=2'
#: Name of the bookmark of the Writer sample.
BOOKMARK_NAME = 'BM_chapter_one'
#: External target of the link of the page range sample.
PAGE_RANGE_URL = 'https://example.org/range?a=1&b=2'


def impress_styles():
    return '''
   <style:style style:name="dp1" style:family="drawing-page"/>
   <style:style style:name="dp2" style:family="drawing-page">
    <style:drawing-page-properties presentation:visibility="hidden"/>
   </style:style>
   <style:style style:name="gr1" style:family="graphic">
    <style:graphic-properties draw:stroke="none" draw:fill="solid" draw:fill-color="#c8d8ff"/>
    <style:paragraph-properties fo:text-align="center"/>
    <style:text-properties fo:font-size="18pt"/>
   </style:style>
   <style:style style:name="dpnotes" style:family="drawing-page">
    <style:drawing-page-properties presentation:display-page-number="true"/>
   </style:style>
   <style:style style:name="gr2" style:family="graphic">
    <style:graphic-properties draw:stroke="solid" draw:stroke-width="0.05cm"
        draw:fill="none" draw:stroke-color="#204080"/>
    <style:paragraph-properties fo:text-align="center"/>
    <style:text-properties fo:font-size="16pt"/>
   </style:style>
   <style:page-layout style:name="PM1">
    <style:page-layout-properties fo:page-width="28cm" fo:page-height="15.75cm"
        fo:margin="1cm"/>
   </style:page-layout>
   <style:style style:name="Standard" style:family="paragraph" style:class="text"/>'''


def notes(name):
    """The presenter notes page of a slide.

    The text is marked with ``NOTE-`` so a check can tell a notes page from a
    slide, and the page keeps the default notes paper of the notes master.
    """
    return f'''
    <presentation:notes draw:style-name="dpnotes">
     <draw:frame draw:style-name="gr1" draw:layer="layout" svg:width="16cm"
         svg:height="2cm" svg:x="2cm" svg:y="2cm">
      <draw:text-box><text:p>NOTE-{name}</text:p></draw:text-box>
     </draw:frame>
    </presentation:notes>'''


def slide(name, shapes, page_style='dp1'):
    return (f'''
   <draw:page draw:name="{name}" draw:style-name="{page_style}" draw:master-page-name="Default">
    <draw:frame draw:style-name="gr1" draw:layer="layout" svg:width="24cm"
        svg:height="2cm" svg:x="2cm" svg:y="0.5cm">
     <draw:text-box><text:p>{name}</text:p></draw:text-box>
    </draw:frame>{shapes}{notes(name)}
   </draw:page>''')


def build_impress_navigation():
    plain = slide(SLIDE_NAMES[3], '''
    <draw:frame draw:style-name="gr2" draw:layer="layout" svg:width="8cm"
        svg:height="3cm" svg:x="2cm" svg:y="4cm">
     <draw:text-box><text:p>no hyperlink</text:p></draw:text-box>
    </draw:frame>''')
    # The second slide carries a text box with two URL fields, which the
    # drawinglayer records for the PDF export while the text is painted.
    second = slide(SLIDE_NAMES[1], f'''
    <draw:frame draw:style-name="gr2" draw:layer="layout" svg:width="8cm"
        svg:height="3cm" svg:x="2cm" svg:y="4cm">
     <draw:text-box><text:p>target of the internal link</text:p></draw:text-box>
    </draw:frame>
    <draw:frame draw:style-name="gr1" draw:layer="layout" svg:width="20cm"
        svg:height="2cm" svg:x="2cm" svg:y="9cm">
     <draw:text-box><text:p>TEXT-URL <text:a xlink:href="{TEXT_URL.replace('&', '&amp;')}" xlink:type="simple">external text link</text:a> TEXT-GOTO <text:a xlink:href="#{SLIDE_NAMES[3]}" xlink:type="simple">go to the summary</text:a></text:p></draw:text-box>
    </draw:frame>''')
    hidden = slide(SLIDE_NAMES[HIDDEN_SLIDE], '''
    <draw:frame draw:style-name="gr2" draw:layer="layout" svg:width="8cm"
        svg:height="3cm" svg:x="2cm" svg:y="4cm">
     <draw:text-box><text:p>MARK-HIDDEN slide of a hidden page</text:p></draw:text-box>
    </draw:frame>''', 'dp2')
    first = slide(SLIDE_NAMES[0], f'''
    <draw:a xlink:href="{EXTERNAL_URL.replace('&', '&amp;')}" xlink:type="simple">
     <draw:frame draw:style-name="gr2" draw:layer="layout" svg:width="10cm"
         svg:height="3cm" svg:x="2cm" svg:y="4cm">
      <draw:text-box><text:p>external link</text:p></draw:text-box>
     </draw:frame>
    </draw:a>
    <draw:a xlink:href="#Details" xlink:type="simple">
     <draw:frame draw:style-name="gr2" draw:layer="layout" svg:width="8cm"
         svg:height="2cm" svg:x="16cm" svg:y="8cm"
         draw:transform="rotate({ROTATION_DEGREES * 3.141592653589793 / 180:.9f})">
      <draw:text-box><text:p>rotated internal link</text:p></draw:text-box>
     </draw:frame>
    </draw:a>
    <draw:a xlink:href="{NESTED_URL.replace('&', '&amp;')}" xlink:type="simple">
     <draw:frame draw:style-name="gr2" draw:layer="layout" svg:width="1cm"
         svg:height="3.5cm" svg:x="2cm" svg:y="11cm">
      <draw:text-box><text:p>small</text:p></draw:text-box>
     </draw:frame>
    </draw:a>
    <draw:a xlink:href="{NESTED_URL.replace('&', '&amp;')}" xlink:type="simple">
     <draw:frame draw:style-name="gr2" draw:layer="layout" svg:width="12cm"
         svg:height="4cm" svg:x="2cm" svg:y="11cm">
      <draw:text-box><text:p>MARK-NESTED text link with the same target</text:p></draw:text-box>
     </draw:frame>
    </draw:a>
    <draw:a xlink:href="{GROUP_URL.replace('&', '&amp;')}" xlink:type="simple">
     <draw:g>
      <draw:a xlink:href="{CHILD_URL}" xlink:type="simple">
       <draw:frame draw:style-name="gr2" draw:layer="layout" svg:width="4cm"
           svg:height="4cm" svg:x="16cm" svg:y="11cm">
        <draw:text-box><text:p>MARK-CHILD child link</text:p></draw:text-box>
       </draw:frame>
      </draw:a>
      <draw:frame draw:style-name="gr2" draw:layer="layout" svg:width="4cm"
          svg:height="4cm" svg:x="21cm" svg:y="11cm">
       <draw:text-box><text:p>MARK-PLAINCHILD child without a link</text:p></draw:text-box>
      </draw:frame>
     </draw:g>
    </draw:a>''')
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.presentation">
 <office:meta>
  <dc:title>Impress OFD outline and links</dc:title>
  <meta:generator>make-navigation-samples.py</meta:generator>
 </office:meta>
 <office:automatic-styles>{impress_styles()}</office:automatic-styles>
 <office:master-styles>
  <style:master-page style:name="Default" style:page-layout-name="PM1"/>
 </office:master-styles>
 <office:body>
  <office:presentation>{first}{second}{hidden}{plain}
  </office:presentation>
 </office:body>
</office:document>
'''


def writer_styles():
    return '''
   <style:style style:name="Standard" style:family="paragraph" style:class="text"/>
   <style:style style:name="Heading_20_1" style:family="paragraph" style:class="text"
       style:default-outline-level="1" style:display-name="Heading 1">
    <style:paragraph-properties fo:margin-top="0.5cm"/>
    <style:text-properties fo:font-size="18pt"/>
   </style:style>
   <style:style style:name="Heading_20_2" style:family="paragraph" style:class="text"
       style:default-outline-level="2" style:display-name="Heading 2">
    <style:text-properties fo:font-size="15pt"/>
   </style:style>
   <style:style style:name="Heading_20_3" style:family="paragraph" style:class="text"
       style:default-outline-level="3" style:display-name="Heading 3">
    <style:text-properties fo:font-size="13pt"/>
   </style:style>
   <style:style style:name="Contents_20_1" style:family="paragraph"
       style:parent-style-name="Standard"/>
   <style:style style:name="gr3" style:family="graphic">
    <style:graphic-properties style:vertical-pos="top" style:vertical-rel="baseline"
        style:horizontal-pos="left" style:horizontal-rel="paragraph"
        draw:stroke="solid" draw:stroke-width="0.03cm"
        draw:fill="none" draw:stroke-color="#204080"/>
    <style:text-properties fo:font-size="12pt"/>
   </style:style>
   <text:outline-style style:name="Outline">
    <text:outline-level-style text:level="1" style:num-format=""/>
    <text:outline-level-style text:level="2" style:num-format=""/>
    <text:outline-level-style text:level="3" style:num-format=""/>
   </text:outline-style>
   <style:page-layout style:name="PL-A4">
    <style:page-layout-properties fo:page-width="21cm" fo:page-height="29.7cm"
        style:print-orientation="portrait" fo:margin-top="2cm" fo:margin-bottom="2cm"
        fo:margin-left="2cm" fo:margin-right="2cm"/>
   </style:page-layout>'''


def filler(count):
    """Paragraphs that fill the rest of the first page."""
    return ''.join(f'\n   <text:p>Filler paragraph {index} of the first chapter.</text:p>'
                   for index in range(1, count + 1))


def build_writer_navigation():
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.text">
 <office:meta>
  <dc:title>Writer OFD outline and links</dc:title>
  <meta:generator>make-navigation-samples.py</meta:generator>
 </office:meta>
 <office:automatic-styles>{writer_styles()}</office:automatic-styles>
 <office:master-styles>
  <style:master-page style:name="Standard" style:page-layout-name="PL-A4"/>
 </office:master-styles>
 <office:body>
  <office:text>
   <text:table-of-content text:name="Table of Contents">
    <text:table-of-content-source text:outline-level="3"/>
   </text:table-of-content>
   <text:h text:style-name="Heading_20_1" text:outline-level="1">Chapter One</text:h>
   <text:p>Text of the first chapter with a bookmark <text:bookmark text:name="{BOOKMARK_NAME}"/>and an external link <text:a xlink:href="https://example.org/writer?a=1&amp;b=2" xlink:type="simple">example.org</text:a>.</text:p>
   <text:h text:style-name="Heading_20_2" text:outline-level="2">Section 1.1</text:h>
   <text:p>Text of the first section with an internal link <text:a xlink:href="#{BOOKMARK_NAME}" xlink:type="simple">to the bookmark</text:a> and a cross reference <text:bookmark-ref text:reference-format="chapter" text:ref-name="{BOOKMARK_NAME}">Chapter One</text:bookmark-ref>.</text:p>
   <text:h text:style-name="Heading_20_3" text:outline-level="3">Subsection 1.1.1</text:h>
   <text:p>Text of the first subsection.</text:p>{filler(45)}
   <text:p text:style-name="Standard">SHAPE-URL <draw:frame text:anchor-type="as-char"
       draw:style-name="gr3" draw:text-style-name="Standard" draw:layer="layout"
       svg:width="9cm" svg:height="2.5cm"><draw:text-box>
    <text:p><text:a xlink:href="{SHAPE_URL.replace('&', '&amp;')}" xlink:type="simple">external shape link</text:a> SHAPE-GOTO <text:a xlink:href="#{BOOKMARK_NAME}" xlink:type="simple">bookmark shape link</text:a></text:p>
    </draw:text-box></draw:frame></text:p>
   <text:h text:style-name="Heading_20_1" text:outline-level="1">Chapter Two</text:h>
   <text:p>Text of the second chapter.</text:p>
  </office:text>
 </office:body>
</office:document>
'''


def build_writer_page_range():
    """Two pages with a heading and a link on the second one only.

    The manual page break puts the heading and the link on page two, which
    ``PageRange=2`` selects: the export then writes one page whose heading and
    whose link belong to that page.
    """
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.text">
 <office:meta>
  <dc:title>Writer OFD page range and links</dc:title>
  <meta:generator>make-navigation-samples.py</meta:generator>
 </office:meta>
 <office:automatic-styles>{writer_styles()}
   <style:style style:name="PageBreak" style:family="paragraph"
       style:parent-style-name="Standard">
    <style:paragraph-properties fo:break-before="page"/>
   </style:style></office:automatic-styles>
 <office:master-styles>
  <style:master-page style:name="Standard" style:page-layout-name="PL-A4"/>
 </office:master-styles>
 <office:body>
  <office:text>
   <text:p>FIRST-PAGE text without a heading and without a link.</text:p>
   <text:p text:style-name="PageBreak">SECOND-PAGE text before the heading.</text:p>
   <text:h text:style-name="Heading_20_1" text:outline-level="1">Second Page</text:h>
   <text:p>Text of the second page with an external link <text:a xlink:href="{PAGE_RANGE_URL.replace('&', '&amp;')}" xlink:type="simple">example.org</text:a>.</text:p>
  </office:text>
 </office:body>
</office:document>
'''


def writer_plain():
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.text">
 <office:meta>
  <dc:title>Writer without navigation</dc:title>
  <meta:generator>make-navigation-samples.py</meta:generator>
 </office:meta>
 <office:automatic-styles>{writer_styles()}</office:automatic-styles>
 <office:master-styles>
  <style:master-page style:name="Standard" style:page-layout-name="PL-A4"/>
 </office:master-styles>
 <office:body>
  <office:text>
   <text:p>Plain text without a heading, a bookmark or a link.</text:p>
   <text:p>Second paragraph of the plain sample.</text:p>
  </office:text>
 </office:body>
</office:document>
'''


def calc_styles():
    return '''
   <style:page-layout style:name="PM1">
    <style:page-layout-properties fo:page-width="21cm" fo:page-height="29.7cm"
        style:print-orientation="portrait" fo:margin="2cm"/>
   </style:page-layout>
   <style:style style:name="ce1" style:family="table-cell"/>


'''


def calc_plain():
    rows = ''.join(f'<table:table-row><table:table-cell office:value-type="float" '
                   f'office:value="{index}"><text:p>Value {index}</text:p>'
                   f'</table:table-cell></table:table-row>'
                   for index in range(1, 4))
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.spreadsheet">
 <office:meta>
  <dc:title>Calc without navigation</dc:title>
  <meta:generator>make-navigation-samples.py</meta:generator>
 </office:meta>
 <office:automatic-styles>{calc_styles()}</office:automatic-styles>
 <office:master-styles>
  <style:master-page style:name="Default" style:page-layout-name="PM1"/>
 </office:master-styles>
 <office:body>
  <office:spreadsheet>
   <table:table table:name="Data" table:style-name="ta1">
{rows}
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
        ('impress-navigation.fodp', build_impress_navigation()),
        ('writer-navigation.fodt', build_writer_navigation()),
        ('writer-pagerange.fodt', build_writer_page_range()),
        ('writer-plain.fodt', writer_plain()),
        ('calc-plain.fods', calc_plain()),
    ]
    for name, content in samples:
        path = os.path.join(args.outdir, name)
        with open(path, 'w', encoding='utf-8') as f:
            f.write(content)
        print(path)
    return 0


if __name__ == '__main__':
    sys.exit(main())
