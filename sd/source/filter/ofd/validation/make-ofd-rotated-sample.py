"""Builds the minimal OFD sample for the rotated-text regression test.

The page holds the shapes Foxit writes for a run whose glyphs are turned away
from the run axis, which the editable import has to reproduce one text object
per glyph:

  11  "AB" horizontal                       -> one object, no shape rotation
  12  single "，" with CTM = rotate(-90) and ReadDirection="90"
                                            -> one object rotated by the glyph angle
  13  single "行" with the same matrix       -> one object rotated by the glyph angle
  14  single "唐" with CharDirection="90" of an unrotated matrix
                                            -> one object turned by CharDirection
  15  "带圈" with CTM = rotate(-90) and ReadDirection="90"
                                            -> two objects, both rotated
  16  "粗" with Weight="700"                 -> one bold text object
  17  "斜" with a sheared CTM                 -> one italic text object

Single glyph objects are the interesting case: a Draw text object rotates all of
its characters at once, so a lone glyph is turned by rotating its shape, while a
run of several glyphs needs one shape per character. Before the fix the angle of
a single glyph followed the run direction, which is page horizontal for these
runs, so the glyph stayed upright.

Objects 16 and 17 cover the font flags: Weight reaches the reader as
OFD_DRAW_BOLD, and a sheared text matrix is the oblique face Foxit writes for
italic text, reported as OFD_DRAW_ITALIC. The editable import has to turn them
into the Draw character weight and posture instead of dropping them.

The sample is deterministic: fixed timestamps and sorted entries, so
regenerating it does not produce binary churn.

    python3 sd/source/filter/ofd/validation/make-ofd-rotated-sample.py [OUTPUT]
"""

import sys
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

OFD_NS = 'xmlns:ofd="http://www.ofdspec.org/2016"'
EPOCH = (2020, 1, 1, 0, 0, 0)

# OFD text space: font height along local y, character steps along local x. A
# CTM of (0 -s s 0) rotates the glyphs by -90 degrees while ReadDirection="90"
# makes the run advance along page x.
ROTATED = "0 -4 4 0 0 0"


def text_object(object_id, boundary, value, ctm=None, read=None, char=None, size="1",
                x="0", y="0", code="", extra=""):
    attributes = ['ID="%s"' % object_id, 'Boundary="%s"' % boundary, 'Font="23"',
                  'Size="%s"' % size]
    if ctm:
        attributes.append('CTM="%s"' % ctm)
    if read is not None:
        attributes.append('ReadDirection="%s"' % read)
    if char is not None:
        attributes.append('CharDirection="%s"' % char)
    if extra:
        attributes.append(extra)
    return ('<ofd:TextObject %s><ofd:FillColor ColorSpace="1" Value="0 0 0"/>'
            '<ofd:TextCode X="%s" Y="%s"%s>%s</ofd:TextCode></ofd:TextObject>'
            % (" ".join(attributes), x, y, code, value))


def page(content):
    return ('<?xml version="1.0" encoding="UTF-8"?>\n'
            f'<ofd:Page {OFD_NS}><ofd:Content><ofd:Layer ID="2">{content}'
            '</ofd:Layer></ofd:Content></ofd:Page>\n')


objects = "".join((
    # Horizontal reference: one shape, no rotation.
    text_object(11, "10 5 20 4", "AB", ctm="4 0 0 4 0 0", y="1"),
    # Rotated punctuation: a single glyph object of a rotated line. The offsets
    # put the glyph origin on the Boundary corner the rotated text space starts
    # from, like the Foxit objects of 10页.ofd (X="-1" Y="0.999").
    text_object(12, "10 15 4 4", "，", ctm=ROTATED, read="90", x="-1", y="1"),
    # A lone CJK character of a rotated line (the "0 行" and "唐" cases).
    text_object(13, "20 15 4 4", "行", ctm=ROTATED, read="90", x="-1", y="1"),
    # CharDirection turns every glyph in place, on top of the matrix angle. The
    # turned glyph hangs below its origin, so the offset stays at the top edge.
    text_object(14, "30 15 4 4", "唐", ctm="4 0 0 4 0 0", char="90"),
    # A run of several glyphs keeps one shape per character.
    text_object(15, "10 25 8 4", "带圈", ctm=ROTATED, read="90", x="-1", y="1",
                code=' DeltaY="1"'),
    # Font weight and an oblique matrix are the two flags the editable import
    # used to lose: a bold run came back at regular weight, and a sheared run
    # came back upright.
    text_object(16, "10 33 4 4", "粗", ctm="4 0 0 4 0 0", y="1", extra='Weight="700"'),
    text_object(17, "20 33 4 4", "斜", ctm="4 0 1.4 4 0 0", y="1"),
))

manifest = ('<?xml version="1.0" encoding="UTF-8"?>\n'
            f'<ofd:OFD {OFD_NS} DocType="OFD" Version="1.1"><ofd:DocBody>'
            '<ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody></ofd:OFD>\n')
document = ('<?xml version="1.0" encoding="UTF-8"?>\n'
            f'<ofd:Document {OFD_NS}><ofd:CommonData>'
            '<ofd:PageArea><ofd:PhysicalBox>0 0 60 40</ofd:PhysicalBox></ofd:PageArea>'
            '<ofd:DocumentRes>DocumentRes.xml</ofd:DocumentRes></ofd:CommonData>'
            '<ofd:Pages><ofd:Page ID="1" BaseLoc="Pages/Page_0/Content.xml"/></ofd:Pages>'
            '</ofd:Document>\n')
resources = ('<?xml version="1.0" encoding="UTF-8"?>\n'
             f'<ofd:Res {OFD_NS}><ofd:Fonts>'
             '<ofd:Font ID="23" FontName="SimSun" FamilyName="SimSun" Charset="unicode"/>'
             '</ofd:Fonts><ofd:ColorSpaces><ofd:ColorSpace ID="1" Type="RGB"/>'
             '</ofd:ColorSpaces></ofd:Res>\n')

files = (
    ("OFD.xml", manifest),
    ("Doc_0/Document.xml", document),
    ("Doc_0/DocumentRes.xml", resources),
    ("Doc_0/Pages/Page_0/Content.xml", page(objects)),
)

output = sys.argv[1] if len(sys.argv) > 1 else "rotated-text.ofd"


def entry(name):
    info = ZipInfo(name, EPOCH)
    info.compress_type = ZIP_DEFLATED
    info.external_attr = 0o644 << 16
    return info


with ZipFile(output, "w", ZIP_DEFLATED) as archive:
    for name, text in files:
        archive.writestr(entry(name), text)
print("wrote", output)
