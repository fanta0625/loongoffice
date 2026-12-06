#!/usr/bin/env python3
"""Builds a minimal Draw sample for the transparency mapping of the OFD export.

    python3 make-transparency-odg.py <output.fodg>

The four pages cover the cases the exporter has to distinguish:

 1. one object with a uniform 50% transparency (vector remains possible)
 2. a group whose objects overlap, with a uniform transparency (needs the group
    composite)
 3. a fill with a transparency gradient (no vector counterpart)
 4. a transparent group that starts inside the page and is clipped by the page
    edge (offset and clip)
"""
import sys

NS = (
    'xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" '
    'xmlns:style="urn:oasis:names:tc:opendocument:xmlns:style:1.0" '
    'xmlns:fo="urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0" '
    'xmlns:draw="urn:oasis:names:tc:opendocument:xmlns:drawing:1.0" '
    'xmlns:svg="urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0" '
    'xmlns:dc="http://purl.org/dc/elements/1.1/" '
    'xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0"'
)

STYLES = """
   <style:style style:name="solid-red" style:family="graphic">
    <style:graphic-properties draw:fill="solid" draw:fill-color="#ff0000"
        draw:stroke="none" draw:opacity="50%"/>
   </style:style>
   <style:style style:name="solid-blue" style:family="graphic">
    <style:graphic-properties draw:fill="solid" draw:fill-color="#0000ff"
        draw:stroke="none" draw:opacity="50%"/>
   </style:style>
   <style:style style:name="solid-green" style:family="graphic">
    <style:graphic-properties draw:fill="solid" draw:fill-color="#00c000"
        draw:stroke="none" draw:opacity="50%"/>
   </style:style>
   <style:style style:name="group-half" style:family="graphic">
    <style:graphic-properties draw:fill="none" draw:stroke="none" draw:opacity="50%"/>
   </style:style>
   <style:style style:name="gradient-fill" style:family="graphic">
    <style:graphic-properties draw:fill="gradient" draw:fill-gradient-name="fill-grad"
        draw:stroke="none" draw:opacity-name="trans-grad"/>
   </style:style>
   <style:style style:name="solid-black" style:family="graphic">
    <style:graphic-properties draw:fill="solid" draw:fill-color="#000000" draw:stroke="none"/>
   </style:style>
   <draw:gradient draw:name="fill-grad" draw:style="linear" draw:start-color="#ff8000"
       draw:end-color="#ffff00" draw:angle="0" draw:border="0%"/>
   <draw:opacity draw:name="trans-grad" draw:style="linear" draw:start="0%" draw:end="100%"
       draw:angle="0" draw:border="0%"/>
   <style:page-layout style:name="pm1">
    <style:page-layout-properties fo:page-width="21cm" fo:page-height="29.7cm"
        fo:margin-top="0cm" fo:margin-bottom="0cm" fo:margin-left="0cm"
        fo:margin-right="0cm" />
   </style:page-layout>
   <style:style style:name="dp1" style:family="drawing-page">
    <style:drawing-page-properties/>
    <style:page-layout-properties fo:page-width="21cm" fo:page-height="29.7cm"
        fo:margin-top="0cm" fo:margin-bottom="0cm" fo:margin-left="0cm"
        fo:margin-right="0cm"/>
   </style:style>
"""


def rect(style, x, y, w, h):
    return (f'<draw:rect draw:style-name="{style}" draw:text-style-name="P1" '
            f'svg:width="{w}mm" svg:height="{h}mm" svg:x="{x}mm" svg:y="{y}mm">'
            f'<text:p/></draw:rect>')


def main():
    target = sys.argv[1]
    pages = []

    # 1: one object, uniform transparency.
    pages.append(rect("solid-red", 30, 40, 90, 60))

    # 2: three overlapping objects in a group that carries the transparency.
    pages.append(
        f'<draw:g draw:style-name="group-half">'
        f'{rect("solid-red", 30, 40, 90, 60)}'
        f'{rect("solid-blue", 70, 70, 90, 60)}'
        f'{rect("solid-green", 40, 120, 90, 60)}'
        f'</draw:g>')

    # 3: a fill with a transparency gradient.
    pages.append(rect("gradient-fill", 40, 50, 120, 150))

    # 4: transparent group with overlapping objects, extending over the page
    #    edge, so that the export has to apply the page clip.
    pages.append(
        f'<draw:g draw:style-name="group-half">'
        f'{rect("solid-red", 120, 200, 120, 120)}'
        f'{rect("solid-blue", 150, 230, 120, 120)}'
        f'</draw:g>')

    body = "".join(f'<draw:page draw:name="page{i + 1}" draw:master-page-name="Default" '
                   f'draw:style-name="dp1">'
                   f'{content}</draw:page>' for i, content in enumerate(pages))
    document = (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        f'<office:document {NS} office:mimetype="application/vnd.oasis.opendocument.graphics"'
        ' office:version="1.3">\n'
        f'<office:automatic-styles>{STYLES}</office:automatic-styles>\n'
        '<office:master-styles><style:master-page style:name="Default" '
        'style:page-layout-name="pm1"/></office:master-styles>\n'
        f'<office:body><office:drawing>{body}</office:drawing></office:body>\n'
        '</office:document>\n')
    with open(target, "w", encoding="utf-8") as handle:
        handle.write(document)
    print(f"wrote {target} with {len(pages)} page(s)")


if __name__ == "__main__":
    main()
