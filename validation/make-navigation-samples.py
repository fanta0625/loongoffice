#!/usr/bin/env python3
"""Samples for the OFD outline and link export (C11).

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

    Every slide also carries a presenter notes page with ``NOTE-<slide name>``,
    so the same sample covers the notes export (see the I2 case of
    validation/run-ofd-navigation.sh): the notes pages are a second set of pages
    that only an explicit export option appends.

``writer-navigation``
    Headings of two levels, a bookmark and a hyperlink.  Writer only knows where
    these end up while it lays the page out, which the renderer interface of the
    OFD export does not expose, so the sample documents the limitation: the
    export keeps the pages and writes no outline and no link annotation (see
    validation/check-ofd-navigation.py).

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
    second = slide(SLIDE_NAMES[1], '''
    <draw:frame draw:style-name="gr2" draw:layer="layout" svg:width="8cm"
        svg:height="3cm" svg:x="2cm" svg:y="4cm">
     <draw:text-box><text:p>target of the internal link</text:p></draw:text-box>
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
   <style:page-layout style:name="PL-A4">
    <style:page-layout-properties fo:page-width="21cm" fo:page-height="29.7cm"
        style:print-orientation="portrait" fo:margin-top="2cm" fo:margin-bottom="2cm"
        fo:margin-left="2cm" fo:margin-right="2cm"/>
   </style:page-layout>'''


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
   <text:h text:outline-level="1">Chapter One</text:h>
   <text:p>Text of the first chapter with a bookmark <text:bookmark text:name="BM_chapter_one"/>and an external link <text:a xlink:href="https://example.org/writer?a=1&amp;b=2" xlink:type="simple">example.org</text:a>.</text:p>
   <text:h text:outline-level="2">Section 1.1</text:h>
   <text:p>Text of the first section.</text:p>
   <text:h text:outline-level="1">Chapter Two</text:h>
   <text:p>Text of the second chapter.</text:p>
  </office:text>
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
    ]
    for name, content in samples:
        path = os.path.join(args.outdir, name)
        with open(path, 'w', encoding='utf-8') as f:
            f.write(content)
        print(path)
    return 0


if __name__ == '__main__':
    sys.exit(main())
