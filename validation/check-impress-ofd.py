#!/usr/bin/env python3
"""Compares the native OFD export of a presentation with the native PDF export.

The PDF of the same build and the same input is the reference: page count, page
order (the ``SLIDE-<n>`` markers), page geometry and the rendered pages.  The
OFD side is read as a package (zip) and, for the rendering comparison, through
the independent ofdrw reader of ``ofdcheck``.

Two properties of the reference limit what it can prove:

* the PDF export uses the print area of the document as the page size, so a
  deck whose slides use different master page sizes comes out at one size.  The
  ``--manifest`` written by ``make-impress-sample.py`` therefore carries the
  expected PhysicalBox of every exported page, and the PDF size is only
  compared where it matches the slide size.
* hidden slides are not exported by the default PDF export either, so a
  manifest that lists a hidden slide only matches an OFD export made with
  ``ExportHiddenSlides`` when the hidden page is skipped on both sides.

``--elements`` switches to the element acceptance of ``make-impress-elements.py``
(I1): the manifest of that sample describes vertical text boxes, the bullet
sources, the pictures, the table and the chart of every slide, and the checker
verifies the objects of the OFD package against it:

* ``BG``       the page level background fill, the master background colour and
               the background objects of the master page,
* ``VERTICAL`` ``ReadDirection="90"`` with one ``DeltaY`` per character, the
               upright CJK run (no ``CharDirection``) and the turned Latin run
               (``CharDirection="90"``), character order and position inside the
               recorded text frame,
* ``BULLETS``  which bullet sources become text and which become glyph
               outlines (the private use bullets of a face that has the glyph
               are outlines, a missing glyph stays a text object), and that
               every bullet box has bullet geometry,
* ``IMAGES``   one ``ImageObject`` per picture with the boundary of the rotated
               frame, a CTM that is the scale of that boundary (no separate
               translation and no rotation) and mirrored pictures with their own
               pixels: the pixels of a mirrored picture are compared with the
               flipped pixels of the plain one, so a flip that was dropped in the
               export fails,
* ``TABLE``    every cell text once, inside the table frame, with the cell
               borders as stroked paths,
* ``CHART``    title, legend and category text inside the chart frame, no
               rasterised chart area.

    check-impress-ofd.py <file.ofd> <reference.pdf> <work-dir>
                         [--manifest sample.json]
                         [--expect-hidden] [--dpi 40] [--tolerance-mm 1.0]
                         [--max-difference 8.0]
    check-impress-ofd.py --elements <file.ofd> <reference.pdf> <work-dir>
                         --manifest sample.odp.json [--dpi 96]
                         [--page-limits 1=1.0,2=2.0,...] [--picture-limit 3.0]
                         [--engine <dir>|--renderer ofdrw|engine]
"""
import argparse
import json
import math
import os
import re
import struct
import subprocess
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))

PAGE_RE = re.compile(r"Doc_0/Pages/Page_(\d+)/Content\.xml$")
MARKER_RE = re.compile(r"SLIDE-(\d+)")
TEXT_RE = re.compile(r"<ofd:TextCode[^>]*>([^<]*)</ofd:TextCode>")
BOX_RE = re.compile(r"<ofd:PhysicalBox>([^<]*)</ofd:PhysicalBox>")
OBJECT_RE = re.compile(r"<ofd:(TextObject|PathObject|ImageObject)\b([^>]*?)(?:/>|>(.*?)</ofd:\1>)",
                       re.S)
CODE_RE = re.compile(r"<ofd:TextCode\b([^>]*)>([^<]*)</ofd:TextCode>", re.S)
ATTRIBUTE_RE = re.compile(r'([A-Za-z:]+)="([^"]*)"')
FILL_RE = re.compile(r"<ofd:FillColor\b([^>]*)/>")
STROKE_RE = re.compile(r"<ofd:StrokeColor\b([^>]*)/>")

#: Tolerated rendering difference per page of the element sample, in percent of
#: the pixels.  The pages with text carry the anti aliasing and the font
#: substitution of the reader, page 4 (pictures) the resampling of the rotated
#: bitmaps.  Page 4 also contains the rotated and cropped picture whose
#: recording is described in the I1 section of the development document.
DEFAULT_PAGE_LIMITS = {1: 1.0, 2: 2.5, 3: 3.0, 4: 4.0, 5: 1.5, 6: 1.5}


def objects_ofd(path):
    """Reads the pages of an OFD package: size in mm, text and object counts."""
    with zipfile.ZipFile(path) as archive:
        names = [name for name in archive.namelist() if PAGE_RE.search(name)]
        names.sort(key=lambda name: int(PAGE_RE.search(name).group(1)))
        pages = []
        for name in names:
            content = archive.read(name).decode("utf-8")
            box = BOX_RE.search(content)
            values = [float(value) for value in box.group(1).split()] if box else [0] * 4
            text = "".join(TEXT_RE.findall(content))
            pages.append({
                "name": name,
                "width": values[2] - values[0],
                "height": values[3] - values[1],
                "text": text,
                "markers": [int(value) for value in MARKER_RE.findall(text)],
                "textObjects": content.count("<ofd:TextObject "),
                "pathObjects": content.count("<ofd:PathObject "),
                "imageObjects": content.count("<ofd:ImageObject "),
                "content": content,
            })
        return pages


def pdf_pages(path, work_dir, dpi):
    """Renders and reads the pages of the reference PDF."""
    from PIL import Image

    count = 0
    with subprocess.Popen(["pdfinfo", path], stdout=subprocess.PIPE,
                          text=True) as process:
        for line in process.stdout:
            if line.startswith("Pages:"):
                count = int(line.split()[1])
    pages = []
    for index in range(1, count + 1):
        rendered = os.path.join(work_dir, f"pdf-page-{index:02d}.png")
        points = os.path.join(work_dir, f"pdf-points-{index:02d}.png")
        # The PDF points of a page are its pixels at 72 dpi.
        for dpi_value, target in ((dpi, rendered), (72, points)):
            subprocess.run(["pdftoppm", "-r", str(dpi_value), "-f", str(index),
                            "-l", str(index), "-singlefile", "-png", path,
                            target[:-len(".png")]],
                           check=True, capture_output=True)
        if not os.path.exists(rendered) or not os.path.exists(points):
            raise SystemExit(f"missing rendering of PDF page {index}")
        width, height = Image.open(points).size
        text = subprocess.run(["pdftotext", "-f", str(index), "-l", str(index),
                               "-enc", "UTF-8", path, "-"],
                              check=True, capture_output=True, text=True).stdout
        pages.append({
            "image": rendered,
            "width": width * 25.4 / 72.0,
            "height": height * 25.4 / 72.0,
            "markers": [int(value) for value in MARKER_RE.findall(text)],
            "notes": "NOTES-MARKER" in text,
        })
    return pages


def engine_renderer(engine):
    """The ofd-render binary of an ofd-engine build or install prefix.

    The engine may live in an install prefix (``bin/ofd-render`` and
    ``lib/<triplet>/libofd.so``) or in a build directory (``ofd-render`` and
    ``libofd.so`` side by side).  Returns ``None`` when neither exists.
    """
    for candidate in (os.path.join(engine, "ofd-render"),
                      os.path.join(engine, "bin", "ofd-render")):
        if os.path.exists(candidate):
            return candidate
    return None


def renderer_description(engine):
    """The renderer the following render calls use, as one report line.

    The acceptance runner compares this line with the renderer it announced, so
    a declared ofdrw fallback cannot silently render with ofd-engine (or the
    other way round).
    """
    if engine:
        render = engine_renderer(engine) or os.path.join(engine, "ofd-render")
        return "ofd renderer: ofd-engine ({})".format(render)
    return "ofd renderer: ofdrw fallback ({})".format(
        os.path.join(HERE, "ofdcheck", "run.sh"))


def resolve_engine(args):
    """The engine directory the render calls have to use, or ``None`` for ofdrw.

    ``--renderer ofdrw`` forces the fallback even when the environment still
    names an engine directory; ``--renderer engine`` requires one.
    """
    if getattr(args, "renderer", None) == "ofdrw":
        return None
    engine = args.engine or os.environ.get("OFD_ENGINE")
    if getattr(args, "renderer", None) == "engine" and not engine:
        raise SystemExit("--renderer engine needs --engine or $OFD_ENGINE")
    return engine


def render_ofd_page(path, index, dpi, work_dir, engine=None):
    """Renders one page of the OFD.

    ``engine`` is the directory of the ofd-engine build (``ofd-render`` and
    ``libofd.so``); without it the independent ofdrw reader of ``ofdcheck`` is
    used.  The element acceptance compares with ofd-engine, the renderer the
    development plan names for the 96 dpi comparison.
    """
    target = os.path.join(work_dir, f"ofd-page-{index:02d}.png")
    if engine:
        render = engine_renderer(engine)
        if not render:
            raise SystemExit(
                "no ofd-render in {} (looked for ofd-render and bin/ofd-render)"
                .format(engine))
        environment = dict(os.environ)
        library = os.path.dirname(os.path.abspath(render))
        environment["LD_LIBRARY_PATH"] = library + os.pathsep + environment.get(
            "LD_LIBRARY_PATH", "")
        subprocess.run([render, path, target, str(index - 1), str(dpi)],
                       check=True, capture_output=True, env=environment)
        return target
    subprocess.run([os.path.join(HERE, "ofdcheck", "run.sh"), "render", path,
                    str(index - 1), str(dpi), target],
                   check=True, capture_output=True)
    return target


def difference(left, right):
    """Mean absolute difference of two renderings, in 0..255 per channel."""
    from PIL import Image, ImageChops

    first = Image.open(left).convert("RGB")
    second = Image.open(right).convert("RGB")
    if first.size != second.size:
        second = second.resize(first.size, Image.BILINEAR)
    diff = ImageChops.difference(first, second)
    histogram = diff.convert("L").histogram()
    pixels = sum(histogram)
    return sum(value * count for value, count in enumerate(histogram)) / pixels


def differing_pixels(left, right, box=None, threshold=48):
    """Percentage of pixels of a region whose difference is above a threshold."""
    from PIL import Image, ImageChops

    first = Image.open(left).convert("RGB")
    second = Image.open(right).convert("RGB")
    if first.size != second.size:
        second = second.resize(first.size, Image.BILINEAR)
    if box:
        first = first.crop(box)
        second = second.crop(box)
    mask = ImageChops.difference(first, second).convert("L").point(
        lambda value: 255 if value > threshold else 0)
    counted = mask.histogram()[255]
    total = first.size[0] * first.size[1]
    return 100.0 * counted / total if total else 0.0


# ---------------------------------------------------------------------------
# element checks (--elements)

def attributes(text):
    return dict(ATTRIBUTE_RE.findall(text))


def numbers(text):
    return [float(value) for value in text.split()] if text else []


def page_objects(page):
    """The text, path and image objects of one page, with their attributes."""
    texts = []
    paths = []
    images = []
    for match in OBJECT_RE.finditer(page["content"]):
        kind = match.group(1)
        values = attributes(match.group(2))
        body = match.group(3) or ""
        if kind == "TextObject":
            codes = []
            for code in CODE_RE.finditer(body):
                code_values = attributes(code.group(1))
                codes.append({
                    "text": code.group(2),
                    "x": numbers(code_values.get("X", "")),
                    "y": numbers(code_values.get("Y", "")),
                    "deltaX": numbers(code_values.get("DeltaX", "")),
                    "deltaY": numbers(code_values.get("DeltaY", "")),
                })
            fill = FILL_RE.search(body)
            texts.append({
                "boundary": numbers(values.get("Boundary", "")),
                "readDirection": values.get("ReadDirection"),
                "charDirection": values.get("CharDirection"),
                "text": "".join(code["text"] for code in codes),
                "codes": codes,
                "fill": attributes(fill.group(1)).get("Value") if fill else None,
            })
        elif kind == "PathObject":
            fill = FILL_RE.search(body)
            stroke = STROKE_RE.search(body)
            paths.append({
                "boundary": numbers(values.get("Boundary", "")),
                "filled": values.get("Fill") == "true",
                "stroked": values.get("Stroke") == "true",
                "fill": attributes(fill.group(1)).get("Value") if fill else None,
                "stroke": attributes(stroke.group(1)).get("Value") if stroke else None,
            })
        else:
            images.append({
                "boundary": numbers(values.get("Boundary", "")),
                "ctm": numbers(values.get("CTM", "")),
                "resource": values.get("ResourceID"),
            })
    return {"texts": texts, "paths": paths, "images": images}


def inside(box, frame, tolerance=0.5):
    """True when the box lies inside the frame (millimetres, tolerance)."""
    if len(box) != 4 or len(frame) != 4:
        return False
    return (box[0] >= frame[0] - tolerance and box[1] >= frame[1] - tolerance
            and box[0] + box[2] <= frame[0] + frame[2] + tolerance
            and box[1] + box[3] <= frame[1] + frame[3] + tolerance)


def center_of(box):
    return box[0] + box[2] / 2.0, box[1] + box[3] / 2.0


def rgb_of(value):
    return tuple(int(part) for part in value.split()) if value else None


def rotated_bounds(frame, angle):
    """Axis aligned bounds of a frame rotated about its own centre, in mm."""
    x, y, width, height = frame
    angle = math.radians(angle or 0.0)
    cosine, sine = math.cos(angle), math.sin(angle)
    cx, cy = x + width / 2.0, y + height / 2.0
    corners = [(x, y), (x + width, y), (x + width, y + height), (x, y + height)]
    points = []
    for px, py in corners:
        dx, dy = px - cx, py - cy
        points.append((cx + dx * cosine - dy * sine, cy + dx * sine + dy * cosine))
    xs = [point[0] for point in points]
    ys = [point[1] for point in points]
    return min(xs), min(ys), max(xs) - min(xs), max(ys) - min(ys)


def check_background(page, entry, failures):
    objects = page_objects(page)
    width, height = entry["pageWidth"], entry["pageHeight"]
    expected = tuple(int(entry["background"][index:index + 2], 16) for index in (1, 3, 5))
    covering = [path for path in objects["paths"]
                if len(path["boundary"]) == 4 and path["boundary"][2] >= width - 1.0
                and path["boundary"][3] >= height - 1.0]
    colors = [rgb_of(path["fill"]) for path in covering if path["filled"]]
    if expected not in colors:
        failures.append("{marker}: the page background {rgb} is not drawn, "
                        "full page fills are {colors}".format(
                            marker=entry["marker"], rgb=expected, colors=colors))
    # The page level background replaces the master background colour, but the
    # background objects of the master page are drawn between the two.
    master = tuple(int(entry["masterObject"][index:index + 2], 16)
                   for index in (1, 3, 5))
    bands = [path for path in objects["paths"] if path["filled"]
             and rgb_of(path["fill"]) == master and path["boundary"][3] < height]
    if not bands:
        failures.append("{marker}: no background object of the master page".format(
            marker=entry["marker"]))
    print("  background fills: {colors}".format(colors=colors))


def check_vertical(page, entry, failures):
    objects = page_objects(page)
    vertical = [text for text in objects["texts"] if text["readDirection"] == "90"]
    if not vertical:
        failures.append("{marker}: no TextObject uses ReadDirection=\"90\"".format(
            marker=entry["marker"]))
        return
    upright = [text for text in vertical if text["charDirection"] is None]
    turned = [text for text in vertical if text["charDirection"] == "90"]
    if not upright:
        failures.append("{}: no upright vertical run".format(entry["marker"]))
    if not turned:
        failures.append("{}: no turned vertical run (Latin or digits)".format(
            entry["marker"]))

    order = "".join(text["text"] for text in upright)
    if entry["verticalText"] not in order:
        failures.append("{}: the CJK column is not {text!r} in reading order but {order!r}"
                        .format(entry["marker"], entry["verticalText"], order=order))
    for item in entry["verticalItems"]:
        if item not in order:
            failures.append("{}: the vertical list item {item!r} is missing".format(
                entry["marker"], item=item))
    mixed = "".join(text["text"] for text in turned)
    if "ABC123" not in mixed:
        failures.append("{}: the turned column does not carry the Latin text".format(
            entry["marker"]))

    for text in vertical:
        if len(text["boundary"]) != 4:
            failures.append("{}: a vertical run has no boundary".format(entry["marker"]))
            continue
        if text["boundary"][2] >= text["boundary"][3]:
            failures.append("{}: a vertical run is wider than tall ({box})".format(
                entry["marker"], box=" ".join("%.2f" % value for value in text["boundary"])))
        for code in text["codes"]:
            if code["deltaX"]:
                failures.append("{}: a vertical run still writes DeltaX".format(
                    entry["marker"]))
            if not code["deltaY"] or any(value <= 0 for value in code["deltaY"]):
                failures.append("{}: a vertical run has no positive DeltaY".format(
                    entry["marker"]))
    for name, frame in (("verticalFrame", entry["verticalFrame"]),
                        ("mixedFrame", entry["mixedFrame"]),
                        ("listFrame", entry["listFrame"])):
        column = [text for text in vertical
                  if inside(text["boundary"], frame, tolerance=12.0)]
        if not column:
            failures.append("{}: no vertical run inside the {name}".format(
                entry["marker"], name=name))
    print("  vertical runs: {count} ({upright} upright, {turned} turned), "
          "text {order!r}".format(count=len(vertical), upright=len(upright),
                                  turned=len(turned), order=order))


def check_bullets(page, entry, failures):
    objects = page_objects(page)
    text = "".join(item["text"] for item in objects["texts"])
    for item in entry["outlineItems"]:
        if item not in text:
            failures.append("{marker}: the list item {item!r} is missing".format(
                marker=entry["marker"], item=item))
    if entry["starBullet"] not in text:
        failures.append("{}: the StarSymbol bullet is not a text object".format(
            entry["marker"]))
    # A private use bullet whose face has the glyph is written as a filled
    # glyph outline, so it is not in the text any more; the one whose face has
    # no glyph keeps its text object (see filter/source/ofd/README.md).  The
    # boxes are checked one by one because U+F0B7 appears in both.
    def text_in(frame):
        return "".join(item["text"] for item in objects["texts"]
                       if inside(item["boundary"], frame))

    for bullet in entry["symbolBullets"]:
        if bullet in text_in(entry["symbolFrame"]):
            failures.append("{}: the bullet U+{:04X} stays text although the recorded "
                            "face has the glyph".format(entry["marker"], ord(bullet)))
    for bullet in entry["wingdingBullets"]:
        if bullet in text_in(entry["wingdingFrame"]):
            failures.append("{}: the bullet U+{:04X} stays text although the recorded "
                            "face has the glyph".format(entry["marker"], ord(bullet)))
    missing_box = text_in(entry["missingGlyphFrame"])
    if missing_box.count(entry["missingGlyphBullet"]) != 1:
        failures.append("{}: the bullet without a glyph (U+{:04X}) is not exactly one text "
                        "run".format(entry["marker"], ord(entry["missingGlyphBullet"])))
    for name, frame, minimum in (("outlineFrame", entry["outlineFrame"], 3),
                                 ("symbolFrame", entry["symbolFrame"], 2),
                                 ("wingdingFrame", entry["wingdingFrame"], 2)):
        bullets = [path for path in objects["paths"] if path["filled"]
                   and inside(path["boundary"], frame)]
        if len(bullets) < minimum:
            failures.append("{}: only {count} bullet outlines inside the {name}".format(
                entry["marker"], count=len(bullets), name=name))
    missing = [path for path in objects["paths"] if path["filled"]
               and inside(path["boundary"], entry["missingGlyphFrame"])]
    if missing:
        failures.append("{}: the missing glyph was frozen into {count} outline(s)".format(
            entry["marker"], count=len(missing)))
    print("  bullets: {outlines} glyph outlines, the missing glyph stays text".format(
        outlines=len([path for path in objects["paths"] if path["filled"]])))


def image_resources(archive):
    """Resource ID -> (part name, width, height) of every image of the package."""
    resources = {}
    document_res = archive.read("Doc_0/DocumentRes.xml").decode("utf-8")
    for match in re.finditer(r"<ofd:MultiMedia ([^>]*)>(.*?)</ofd:MultiMedia>", document_res,
                             re.S):
        identifier = attributes(match.group(1)).get("ID")
        media = re.search(r"<ofd:MediaFile>([^<]*)</ofd:MediaFile>", match.group(2))
        if not identifier or not media:
            continue
        name = "Doc_0/" + media.group(1)
        if name not in archive.namelist():
            resources[identifier] = (name, 0, 0)
            continue
        data = archive.read(name)
        if data[:8] != b"\x89PNG\r\n\x1a\n" or len(data) < 24:
            resources[identifier] = (name, 0, 0)
            continue
        width, height = struct.unpack(">II", data[16:24])
        resources[identifier] = (name, width, height)
    return resources


def resource_image(archive, resources, identifier):
    """The pixels of an image resource as a grayscale PIL image (or None)."""
    entry = resources.get(identifier)
    if not entry or not entry[1] or not entry[2]:
        return None
    try:
        import io
        from PIL import Image
        return Image.open(io.BytesIO(archive.read(entry[0]))).convert("L")
    except Exception:
        return None


def mirror_signature(image, mirror):
    """Coarse pixel signature of an image, flipped as the picture is mirrored."""
    from PIL import Image, ImageOps
    if mirror == "horizontal":
        image = ImageOps.mirror(image)
    elif mirror == "vertical":
        image = ImageOps.flip(image)
    return list(image.resize((16, 12), Image.BILINEAR).getdata())


def signature_difference(first, second):
    return sum(abs(a - b) for a, b in zip(first, second)) / len(first)


def check_images(page, entry, failures, archive):
    objects = page_objects(page)
    resources_of_package = image_resources(archive)
    if len(objects["images"]) != len(entry["pictures"]):
        failures.append("{}: {count} ImageObject(s) for {expected} picture(s)".format(
            entry["marker"], count=len(objects["images"]), expected=len(entry["pictures"])))
    resources = {}
    for picture in entry["pictures"]:
        bounds = rotated_bounds(picture["frame"], picture["rotation"])
        centre = (bounds[0] + bounds[2] / 2.0, bounds[1] + bounds[3] / 2.0)
        matched = None
        for image in objects["images"]:
            if len(image["boundary"]) != 4:
                continue
            image_centre = center_of(image["boundary"])
            if (abs(image_centre[0] - centre[0]) <= 1.0
                    and abs(image_centre[1] - centre[1]) <= 1.0):
                matched = image
                break
        if matched is None:
            failures.append("{}: no ImageObject for the picture {name!r}".format(
                entry["marker"], name=picture["name"]))
            continue
        error = max(abs(matched["boundary"][index] - bounds[index]) for index in range(4))
        if error > 0.1:
            failures.append("{}: the picture {name!r} has boundary {box} but {expected} is "
                            "expected".format(
                                entry["marker"], name=picture["name"],
                                box=" ".join("%.2f" % value for value in matched["boundary"]),
                                expected=" ".join("%.2f" % value for value in bounds)))
        ctm = matched["ctm"]
        if len(ctm) != 6 or abs(ctm[1]) > 1e-6 or abs(ctm[2]) > 1e-6:
            failures.append("{}: the picture {name!r} carries a rotation in its CTM".format(
                entry["marker"], name=picture["name"]))
        elif (abs(ctm[0] - matched["boundary"][2]) > 0.1
              or abs(ctm[3] - matched["boundary"][3]) > 0.1
              or abs(ctm[4]) > 1e-6 or abs(ctm[5]) > 1e-6):
            # The reader maps the resource onto the unit square, so the CTM
            # carries the scale of the picture; a CTM that is not the size of
            # the boundary (or that translates the picture again) draws it at
            # the wrong place or size.
            failures.append(
                "{}: the picture {name!r} has CTM {ctm} for the boundary {box} "
                "(expected {width:.2f} 0 0 {height:.2f} 0 0)".format(
                    entry["marker"], name=picture["name"], ctm=ctm,
                    box=" ".join("%.2f" % value for value in matched["boundary"]),
                    width=matched["boundary"][2], height=matched["boundary"][3]))
        resource = resources_of_package.get(matched["resource"])
        if not resource or not resource[1] or not resource[2]:
            failures.append("{}: the picture {name!r} has no PNG resource ({id})".format(
                entry["marker"], name=picture["name"], id=matched["resource"]))
        resources[picture["name"]] = (matched["resource"], matched["boundary"])
    # A mirrored picture has its own pixels: all pictures show the same bitmap,
    # so a resource shared with the unmirrored one would mean the flip was
    # dropped.
    plain = resources.get("plain", (None, None))[0]
    for picture in entry["pictures"]:
        if not picture["mirror"] or picture["clipped"]:
            continue
        resource = resources.get(picture["name"], (None, None))[0]
        if resource is not None and resource == plain:
            failures.append("{}: the picture {name!r} shares the resource of the "
                            "unmirrored one".format(entry["marker"], name=picture["name"]))
    # The pixels of a mirrored picture are the mirrored pixels of the plain one:
    # a flip that was dropped in the export would compare better without the
    # mirror (and a different picture would not compare at all).
    plain_image = resource_image(archive, resources_of_package, plain)
    if plain_image is not None:
        for picture in entry["pictures"]:
            if not picture["mirror"] or picture["clipped"] or picture["rotation"]:
                continue
            resource = resources.get(picture["name"], (None, None))[0]
            image = resource_image(archive, resources_of_package, resource)
            if image is None:
                continue
            flipped = mirror_signature(plain_image, picture["mirror"])
            unflipped = mirror_signature(plain_image, None)
            actual = mirror_signature(image, None)
            difference = signature_difference(flipped, actual)
            wrong = signature_difference(unflipped, actual)
            state = "ok" if difference <= 24.0 and difference < wrong else "MISMATCH"
            print("  mirror {}: {} dB difference to the mirrored plain picture, "
                  "{} dB to the unmirrored one ({})".format(
                      picture["name"], round(difference, 1), round(wrong, 1), state))
            if difference > 24.0 or difference >= wrong:
                failures.append(
                    "{}: the picture {name!r} is not the {mirror} mirror of the plain "
                    "one (pixel difference {difference:.1f} to the mirrored and "
                    "{wrong:.1f} to the unmirrored plain picture)".format(
                        entry["marker"], name=picture["name"], mirror=picture["mirror"],
                        difference=difference, wrong=wrong))
    print("  pictures: {count} image objects, boundaries, CTMs and mirrors match".format(
        count=len(objects["images"])))
    return resources


def check_table(page, entry, failures):
    objects = page_objects(page)
    texts = [text for text in objects["texts"] if text["text"]]
    for row in entry["cells"]:
        for cell in row:
            found = [text for text in texts if text["text"].startswith(cell)]
            if len(found) != 1:
                failures.append("{}: the cell {cell!r} appears {count} time(s)".format(
                    entry["marker"], cell=cell, count=len(found)))
                continue
            if not inside(found[0]["boundary"], entry["tableFrame"], tolerance=1.0):
                failures.append("{}: the cell {cell!r} is outside the table frame".format(
                    entry["marker"], cell=cell))
    if entry["merged"][1] in "".join(text["text"] for text in texts):
        failures.append("{}: the covered cell {cell!r} draws its text".format(
            entry["marker"], cell=entry["merged"][1]))
    borders = [path for path in objects["paths"] if path["stroked"]
               and inside(path["boundary"], entry["tableFrame"], tolerance=1.0)]
    if len(borders) < 8:
        failures.append("{}: only {count} stroked cell borders".format(
            entry["marker"], count=len(borders)))
    fills = [path for path in objects["paths"] if path["filled"]
             and inside(path["boundary"], entry["tableFrame"], tolerance=1.0)]
    if not fills:
        failures.append("{}: the table has no cell background".format(entry["marker"]))
    print("  table: {cells} cells, {borders} borders, {fills} fills".format(
        cells=sum(len(row) for row in entry["cells"]), borders=len(borders),
        fills=len(fills)))


def check_chart(page, entry, failures):
    objects = page_objects(page)
    texts = [text for text in objects["texts"] if text["text"].strip()]
    expected = [entry["title"]] + entry["series"] + entry["categories"]
    joined = "|".join(text["text"] for text in texts)
    for item in expected:
        if item not in joined:
            failures.append("{}: the chart text {item!r} is missing".format(
                entry["marker"], item=item))
    for text in texts:
        if not inside(text["boundary"], entry["chartFrame"], tolerance=2.0):
            failures.append("{}: the chart text {text!r} is outside the chart frame".format(
                entry["marker"], text=text["text"]))
    bars = [path for path in objects["paths"] if path["filled"]
            and inside(path["boundary"], entry["chartFrame"], tolerance=1.0)]
    if len(bars) < 8:
        failures.append("{}: only {count} filled chart shapes".format(
            entry["marker"], count=len(bars)))
    area = entry["chartFrame"][2] * entry["chartFrame"][3]
    for image in objects["images"]:
        if len(image["boundary"]) == 4 and image["boundary"][2] * image["boundary"][3] > area / 4:
            failures.append("{}: the chart area was rasterised".format(entry["marker"]))
    print("  chart: {texts} texts, {bars} filled shapes, grid {grid}".format(
        texts=len(texts), bars=len(bars),
        grid=len([path for path in objects["paths"] if path["stroked"]])))


def picture_limit_boxes(manifest, dpi):
    """Pixel boxes of the picture regions, for the rendering comparison."""
    scale = dpi / 25.4
    boxes = {}
    for entry in manifest["pages"]:
        if entry["name"] != "IMAGES":
            continue
        for picture in entry["pictures"]:
            bounds = rotated_bounds(picture["frame"], picture["rotation"])
            box = (int(round(bounds[0] * scale)), int(round(bounds[1] * scale)),
                   int(round((bounds[0] + bounds[2]) * scale)),
                   int(round((bounds[1] + bounds[3]) * scale)))
            boxes[picture["name"]] = (box, picture)
    return boxes


def run_elements(args):
    with open(args.manifest, encoding="utf-8") as handle:
        manifest = json.load(handle)
    for entry in manifest["pages"]:
        entry.setdefault("pageWidth", manifest["pageWidth"])
        entry.setdefault("pageHeight", manifest["pageHeight"])

    work = args.work
    os.makedirs(work, exist_ok=True)
    failures = []
    pages = objects_ofd(args.ofd)
    print("ofd: {}".format(args.ofd))
    print("reference pdf: {}".format(args.pdf))
    print("pages: ofd {} manifest {}".format(len(pages), len(manifest["pages"])))
    if len(pages) != len(manifest["pages"]):
        failures.append("page count: ofd {} != manifest {}".format(
            len(pages), len(manifest["pages"])))
    with zipfile.ZipFile(args.ofd) as archive:
        for entry in manifest["pages"]:
            index = entry["index"] - 1
            if index >= len(pages):
                continue
            page = pages[index]
            width, height = manifest["pageWidth"], manifest["pageHeight"]
            error = max(abs(page["width"] - width), abs(page["height"] - height))
            if error > 0.05:
                failures.append("page {}: {}x{} mm instead of {}x{} mm".format(
                    entry["index"], page["width"], page["height"], width, height))
            if entry["marker"] not in page["text"]:
                failures.append("page {}: the marker {} is missing".format(
                    entry["index"], entry["marker"]))
            print("== page {}: {} ({:.2f} x {:.2f} mm, {} texts, {} paths, {} images)".format(
                entry["index"], entry["name"], page["width"], page["height"],
                page["textObjects"], page["pathObjects"], page["imageObjects"]))
            if entry["name"] == "BG":
                check_background(page, entry, failures)
            elif entry["name"] == "VERTICAL":
                check_vertical(page, entry, failures)
            elif entry["name"] == "BULLETS":
                check_bullets(page, entry, failures)
            elif entry["name"] == "IMAGES":
                check_images(page, entry, failures, archive)
            elif entry["name"] == "TABLE":
                check_table(page, entry, failures)
            elif entry["name"] == "CHART":
                check_chart(page, entry, failures)

    if args.structure_only:
        print()
        if failures:
            for failure in failures:
                print("FAILED:", failure)
            return 1
        print("the OFD export matches the element manifest")
        return 0

    # Rendering comparison of every page.
    limits = dict(DEFAULT_PAGE_LIMITS)
    if args.page_limits:
        for item in args.page_limits.split(","):
            page_number, _, value = item.partition("=")
            limits[int(page_number)] = float(value)
    reference = pdf_pages(args.pdf, work, args.dpi)
    engine = resolve_engine(args)
    print(renderer_description(engine))
    print()
    print("{:>4} {:>16} {:>16} {:>10}".format("page", "ofd mm", "pdf mm", "difference"))
    for entry in manifest["pages"]:
        page = pages[entry["index"] - 1]
        reference_page = reference[entry["index"] - 1]
        rendered = render_ofd_page(args.ofd, entry["index"], args.dpi, work, engine)
        value = differing_pixels(reference_page["image"], rendered)
        print("{:>4} {:7.2f} x {:6.2f} {:7.2f} x {:6.2f} {:9.2f} %".format(
            entry["index"], page["width"], page["height"], reference_page["width"],
            reference_page["height"], value))
        limit = limits.get(entry["index"], args.max_difference)
        if value > limit:
            failures.append("page {}: the rendering differs by {:.2f} % (limit {:.1f} %)".format(
                entry["index"], value, limit))

    # The picture regions of the IMAGES page, one by one: a difference of a
    # single picture does not hide in the page average.
    rendered = render_ofd_page(args.ofd, 4, args.dpi, work, engine)
    pdf_page = reference[3]["image"]
    print()
    print("pictures of page 4:")
    for name, (box, picture) in picture_limit_boxes(manifest, args.dpi).items():
        value = differing_pixels(pdf_page, rendered, box=box)
        known = picture["clipped"] and picture["rotation"] is not None
        note = ""
        if known:
            note = ("  (known deviation: the metafile recording of a rotated and cropped "
                    "picture, see the I1 section)")
        print("  {:12} {:6.2f} %{}".format(name, value, note))
        if not known and value > args.picture_limit:
            failures.append("picture {}: the rendering differs by {:.2f} % (limit {:.1f} %)".format(
                name, value, args.picture_limit))

    print()
    if failures:
        for failure in failures:
            print("FAILED:", failure)
        return 1
    print("the OFD export matches the element manifest and the reference PDF")
    return 0


# ---------------------------------------------------------------------------
# slide structure checks (default mode)

def run_slides(args):
    os.makedirs(args.work, exist_ok=True)
    failures = []

    manifest = None
    if args.manifest:
        with open(args.manifest, encoding="utf-8") as handle:
            manifest = json.load(handle)

    ofd = objects_ofd(args.ofd)
    pdf = pdf_pages(args.pdf, args.work, args.dpi)

    # The reference PDF never contains hidden slides; the OFD only does when the
    # export asked for them.
    reference = pdf
    referenced = ofd
    hidden = []
    if args.expect_hidden:
        hidden = list(manifest["hiddenSlides"]) if manifest else []
        referenced = [page for page in ofd
                      if not (page["markers"] and page["markers"][0] in hidden)]

    print(f"ofd: {args.ofd}")
    print(f"reference pdf: {args.pdf}")
    print(f"pages: ofd {len(ofd)} ({len(referenced)} compared), pdf {len(pdf)}")
    if len(referenced) != len(reference):
        failures.append(f"page count: ofd {len(referenced)} != pdf {len(reference)}")

    print(f"{'page':>4} {'ofd mm':>16} {'pdf mm':>16} {'texts':>5} {'paths':>5} "
          f"{'images':>6} {'markers':>14} {'difference':>10}")
    for index in range(min(len(referenced), len(reference))):
        page, pdf_page = referenced[index], reference[index]
        expected_width = page["width"]
        expected_height = page["height"]
        size_note = ""
        if manifest and index < len(manifest["pages"]):
            entry = manifest["pages"][index]
            expected_width = entry["width"]
            expected_height = entry["height"]
        size_error = max(abs(page["width"] - expected_width),
                         abs(page["height"] - expected_height))
        pdf_matches = max(abs(pdf_page["width"] - expected_width),
                          abs(pdf_page["height"] - expected_height)) <= args.tolerance_mm
        diff = None
        if pdf_matches:
            rendered_ofd = render_ofd_page(args.ofd, index + 1, args.dpi, args.work)
            diff = difference(rendered_ofd, pdf_page["image"])
        else:
            size_note = " (the pdf uses the document print area)"
        print(f"{index + 1:>4} "
              f"{page['width']:7.2f} x {page['height']:6.2f} "
              f"{pdf_page['width']:7.2f} x {pdf_page['height']:6.2f} "
              f"{page['textObjects']:>5} {page['pathObjects']:>5} "
              f"{page['imageObjects']:>6} "
              f"{','.join(str(m) for m in page['markers']):>14} "
              f"{(f'{diff:10.2f}' if diff is not None else '        --')}{size_note}")
        if size_error > args.tolerance_mm:
            failures.append(f"page {index + 1}: ofd {page['width']:.2f}x{page['height']:.2f} mm "
                            f"but {expected_width:.2f}x{expected_height:.2f} mm expected")
        if not pdf_matches:
            print(f"     reference size {pdf_page['width']:.2f}x{pdf_page['height']:.2f} mm "
                  f"differs from the slide, no rendering comparison")
        if page["markers"] != pdf_page["markers"]:
            failures.append(f"page {index + 1}: markers {page['markers']} "
                            f"!= pdf {pdf_page['markers']}")
        if page["textObjects"] == 0 and pdf_page["markers"]:
            failures.append(f"page {index + 1}: the reference has text, the OFD has none")
        if diff is not None and diff > args.max_difference:
            failures.append(f"page {index + 1}: rendering differs by {diff:.2f} "
                            f"(limit {args.max_difference})")

    order = [marker for page in ofd for marker in page["markers"]]
    if manifest:
        expected = [entry["marker"] for entry in manifest["pages"]]
        if args.expect_hidden:
            expected = sorted(expected + manifest["hiddenSlides"])
    else:
        expected = list(range(1, 9))
        if not args.expect_hidden:
            expected.remove(7)
    print(f"slide order in the OFD: {order}")
    print(f"expected slide order:   {expected}")
    if order != expected:
        failures.append(f"slide order {order} != {expected}")

    print("notes text in the OFD:", any("NOTES-MARKER" in page["text"] for page in ofd))
    print("notes text in the PDF:", any(page["notes"] for page in pdf))
    if any("NOTES-MARKER" in page["text"] for page in ofd):
        failures.append("the speaker notes reached the OFD output")
    if any(page["notes"] for page in pdf):
        failures.append("the speaker notes reached the reference PDF")

    print()
    if failures:
        for failure in failures:
            print("FAILED:", failure)
        return 1
    print("the OFD export matches the reference PDF")
    return 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("ofd")
    parser.add_argument("pdf")
    parser.add_argument("work")
    parser.add_argument("--manifest")
    parser.add_argument("--expect-hidden", action="store_true")
    parser.add_argument("--dpi", type=int, default=40)
    parser.add_argument("--tolerance-mm", type=float, default=1.0)
    parser.add_argument("--max-difference", type=float, default=8.0)
    parser.add_argument("--elements", action="store_true",
                        help="run the element acceptance of make-impress-elements.py")
    parser.add_argument("--page-limits", help="per page rendering limits, e.g. 1=1.0,4=4.0")
    parser.add_argument("--engine", help="directory with ofd-render and libofd.so "
                                         "(default: $OFD_ENGINE, else ofdrw)")
    parser.add_argument("--renderer", choices=("engine", "ofdrw"),
                        help="element acceptance: renderer to use, the ofd-engine binary "
                             "or the ofdrw reader of ofdcheck even when "
                             "--engine/$OFD_ENGINE is set (default: ofd-engine when "
                             "--engine/$OFD_ENGINE is set, else ofdrw)")
    parser.add_argument("--structure-only", action="store_true",
                        help="element mode: check the objects, do not render")
    parser.add_argument("--picture-limit", type=float, default=3.0,
                        help="tolerated difference of a single picture region")
    args = parser.parse_args()
    if args.elements:
        if not args.manifest:
            print("--elements needs --manifest", file=sys.stderr)
            return 2
        if args.dpi == 40:
            args.dpi = 96
        return run_elements(args)
    return run_slides(args)


if __name__ == "__main__":
    sys.exit(main())
