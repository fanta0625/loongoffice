"""Builds the minimal OFD samples for the clip regression tests.

The generated document has three 100 x 70 mm pages and only the objects that
the clip handling needs:

Page 1 - paths clip only through <Clips> (no rectangular clip element)
  11  filled square 10 10 20 20, one triangle clip        -> half the square
  12  same square, one rectangle clip 20 x 10             -> the top half
  13  dashed stroke square 70 10 20 20, triangle clip     -> outline inside
  14  filled and stroked square 10 40 20 20, a rectangle
      clip and a triangle clip                            -> a quadrilateral
  15  filled square 40 40 20 20, clip area beside it      -> nothing visible
  16  filled square 70 40 20 20, no clip                  -> unchanged reference

Page 2 - images, with and without a CTM (transform) on the object
  21  image 5 45 20 10, rectangle clip                    -> clipped path
  22  image scaled by its CTM, clip on the right half      -> exact source crop
  23  image rotated by 90 degrees, clip on the top half    -> exact source crop
  24  image rotated by 30 degrees, triangle clip           -> baked bitmap path
  25  image scaled by its CTM, clip area beside it         -> nothing visible
  26  image 5 25 10 15, no clip                            -> unchanged image

Page 3 - one filled square with a band clip, used to compare the materialised
         page with the reader outside the vertical band.

The samples are deterministic: fixed timestamps, sorted entries and a solid
4 x 4 PNG, so regenerating them does not produce binary churn.

    python3 sd/source/filter/ofd/validation/make-ofd-clip-sample.py [OUTPUT]
"""

import struct
import sys
import zlib
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

OFD_NS = 'xmlns:ofd="http://www.ofdspec.org/2016"'
EPOCH = (2020, 1, 1, 0, 0, 0)


def chunk(kind, data):
    return (struct.pack(">I", len(data)) + kind + data
            + struct.pack(">I", zlib.crc32(kind + data)))


def solid_png(width, height, rgba):
    raw = b"".join(b"\x00" + bytes(rgba) * width for _ in range(height))
    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 9))
            + chunk(b"IEND", b""))


def page(content):
    return ('<?xml version="1.0" encoding="UTF-8"?>\n'
            f'<ofd:Page {OFD_NS}><ofd:Content><ofd:Layer ID="2">{content}'
            '</ofd:Layer></ofd:Content></ofd:Page>\n')


def clips(areas, trans_flag=False):
    """One <Clips> list; each area is a (boundary, data, rule) tuple."""
    out = ['<ofd:Clips%s>' % (' TransFlag="true"' if trans_flag else "")]
    for boundary, data, rule in areas:
        out.append('<ofd:Clip><ofd:Area><ofd:Path Boundary="%s" Rule="%s">'
                   '<ofd:AbbreviatedData>%s</ofd:AbbreviatedData></ofd:Path>'
                   '</ofd:Area></ofd:Clip>' % (boundary, rule, data))
    out.append('</ofd:Clips>')
    return "".join(out)


def square(x, y, width, height):
    return "M 0 0 L %s 0 L %s %s L 0 %s C" % (width, width, height, height)


def path_object(object_id, boundary, fill=None, stroke=None, dash=None, extra=""):
    width, height = [float(value) for value in boundary.split()[2:]]
    body = []
    if fill:
        body.append('<ofd:FillColor Value="%s"/>' % fill)
    if stroke:
        body.append('<ofd:StrokeColor Value="%s"/>' % stroke)
        if dash:
            body.append('<ofd:DashPattern>%s</ofd:DashPattern>' % dash)
    body.append('<ofd:AbbreviatedData>%s</ofd:AbbreviatedData>'
                % square(0, 0, width, height))
    return ('<ofd:PathObject ID="%s" Boundary="%s" Fill="%s" Stroke="%s" LineWidth="%s">%s%s'
            '</ofd:PathObject>'
            % (object_id, boundary, "true" if fill else "false",
               "true" if stroke else "false", "0.8" if stroke else "0", "".join(body), extra))


TRIANGLE = "M 0 0 L 20 0 L 0 20 C"
BAND = "M 0 0 L 30 0 L 30 10 L 0 10 C"

paths = "".join((
    # A non-rectangular clip has to clip the visible geometry.
    path_object(11, "10 10 20 20", fill="0 128 255",
                extra=clips([("0 0 20 20", TRIANGLE, "NonZero")])),
    # The reference case: a rectangle clip inside one <Clips> element.
    path_object(12, "40 10 20 20", fill="255 0 0",
                extra=clips([("0 0 20 10", square(0, 0, 20, 10), "NonZero")])),
    # A dashed stroke keeps its dashes but loses the stroke style when clipped.
    path_object(13, "70 10 20 20", stroke="0 0 0", dash="2 1",
                extra=clips([("0 0 20 20", TRIANGLE, "NonZero")])),
    # A rectangle clip and a non-rectangular clip at the same time.
    path_object(14, "10 40 20 20", fill="0 160 0", stroke="0 0 0",
                extra=clips([("0 0 20 20", square(0, 0, 20, 20), "NonZero"),
                             ("0 0 20 20", "M 0 10 L 20 10 L 10 0 C", "NonZero")])),
    # The clip area is beside the object, so nothing stays visible.
    path_object(15, "40 40 20 20", fill="255 0 255",
                extra=clips([("30 0 10 10", square(0, 0, 10, 10), "NonZero")])),
    # No clip at all.
    path_object(16, "70 40 20 20", fill="255 128 0"),
))

# A CTM image fills the unit square, so the matrix carries the size and the
# Boundary only supplies the offset and the object clip. The rotated variants
# translate the unit square back into their Boundary box, which keeps the
# object clip from cutting the image in the reader.
images = "".join((
    '<ofd:ImageObject ID="21" ResourceID="101" Boundary="5 45 20 10">%s</ofd:ImageObject>'
    % clips([("0 0 20 5", square(0, 0, 20, 5), "NonZero")]),
    '<ofd:ImageObject ID="22" ResourceID="101" Boundary="35 45 10 20" CTM="10 0 0 20 0 0">%s'
    '</ofd:ImageObject>'
    % clips([("0 0 1 1", "M 0.5 0 L 1 0 L 1 1 L 0.5 1 C", "NonZero")], trans_flag=True),
    '<ofd:ImageObject ID="23" ResourceID="101" Boundary="50 45 10 10" CTM="0 10 -10 0 10 0">%s'
    '</ofd:ImageObject>'
    % clips([("0 0 1 1", "M 0 0 L 1 0 L 1 0.5 L 0 0.5 C", "NonZero")], trans_flag=True),
    '<ofd:ImageObject ID="24" ResourceID="101" Boundary="65 45 13 13" '
    'CTM="8.66 5 -5 8.66 5 5">%s</ofd:ImageObject>'
    % clips([("0 0 1 1", "M 0 0 L 1 0 L 0 1 C", "NonZero")], trans_flag=True),
    '<ofd:ImageObject ID="25" ResourceID="101" Boundary="80 25 10 10" CTM="10 0 0 10 0 0">%s'
    '</ofd:ImageObject>'
    % clips([("0 0 10 10", "M 1.1 0 L 1.2 0 L 1.2 0.1 L 1.1 0.1 C", "NonZero")],
            trans_flag=True),
    '<ofd:ImageObject ID="26" ResourceID="101" Boundary="5 25 10 15" CTM="10 0 0 15 0 0"/>',
))

band = path_object(31, "10 10 30 20", fill="0 0 0",
                   extra=clips([("0 5 30 10", BAND, "NonZero")]))

manifest = ('<?xml version="1.0" encoding="UTF-8"?>\n'
            f'<ofd:OFD {OFD_NS} DocType="OFD" Version="1.1"><ofd:DocBody>'
            '<ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody></ofd:OFD>\n')
document = ('<?xml version="1.0" encoding="UTF-8"?>\n'
            f'<ofd:Document {OFD_NS}><ofd:CommonData>'
            '<ofd:PageArea><ofd:PhysicalBox>0 0 100 70</ofd:PhysicalBox></ofd:PageArea>'
            '<ofd:DocumentRes>DocumentRes.xml</ofd:DocumentRes></ofd:CommonData>'
            '<ofd:Pages><ofd:Page ID="1" BaseLoc="Pages/Page_0/Content.xml"/>'
            '<ofd:Page ID="2" BaseLoc="Pages/Page_1/Content.xml"/>'
            '<ofd:Page ID="3" BaseLoc="Pages/Page_2/Content.xml"/>'
            '</ofd:Pages></ofd:Document>\n')
resources = ('<?xml version="1.0" encoding="UTF-8"?>\n'
             f'<ofd:Res {OFD_NS} BaseLoc="Res"><ofd:MultiMedias>'
             '<ofd:MultiMedia ID="101" Type="Image"><ofd:MediaFile>pixel.png</ofd:MediaFile>'
             '</ofd:MultiMedia></ofd:MultiMedias></ofd:Res>\n')

files = (
    ("OFD.xml", manifest),
    ("Doc_0/Document.xml", document),
    ("Doc_0/DocumentRes.xml", resources),
    ("Doc_0/Pages/Page_0/Content.xml", page(paths)),
    ("Doc_0/Pages/Page_1/Content.xml", page(images)),
    ("Doc_0/Pages/Page_2/Content.xml", page(band)),
)

output = sys.argv[1] if len(sys.argv) > 1 else "clip-shapes.ofd"


def entry(name):
    info = ZipInfo(name, EPOCH)
    info.compress_type = ZIP_DEFLATED
    info.external_attr = 0o644 << 16
    return info


with ZipFile(output, "w", ZIP_DEFLATED) as archive:
    for name, text in files:
        archive.writestr(entry(name), text)
    archive.writestr(entry("Doc_0/Res/pixel.png"), solid_png(4, 4, (255, 0, 0, 255)))
print("wrote", output)
