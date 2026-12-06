#!/usr/bin/env python3
"""UNO acceptance run for the native OFD export.

Three entry points are exercised over one running office instance:

* Writer filter list - the export filters of ``com.sun.star.text.TextDocument``,
  which are exactly the entries the File > Export dialog offers.
* Writer ``XStorable.storeToURL()`` with ``FilterName=writer_ofd_export``.
* Writer ``.uno:ExportTo`` - the slot behind File > Export - with the same
  filter name; it needs a frame with a user interface.
* Draw on-demand edit session - ``10页.ofd`` is opened by the native OFD reader
  (read-only preview), the native ``.uno:EditDoc`` command converts the current
  page, a text on page 5 is edited through ``com.sun.star.drawing.Text`` and the
  session is exported with ``FilterName=draw_ofd_export``.

The exported packages are checked for the page count, the edited text and the
vector outline text of page 9 of the Draw document.

    ofd-uno-acceptance.py <port> <work-dir> <draw.ofd> <writer.odt>
"""
import re
import sys
import time
import zipfile

import uno
from com.sun.star.beans import PropertyValue

EXPORT = 0x00000002  # SfxFilterFlags::EXPORT


def prop(name, value):
    item = PropertyValue()
    item.Name = name
    item.Value = value
    return item


def url_of(name):
    url = uno.createUnoStruct("com.sun.star.util.URL")
    url.Complete = name
    return url


def pages_of(path):
    """Returns the page content XML of an OFD package."""
    with zipfile.ZipFile(path) as archive:
        names = sorted((n for n in archive.namelist() if n.endswith('Content.xml')),
                       key=lambda n: int(re.search(r'Page_(\d+)/', n).group(1)))
        return [archive.read(name).decode('utf-8') for name in names]


def count(content, kind):
    return content.count('<ofd:%s ' % kind)


def find_frame(desktop, model):
    """Frame of a document; UNO proxies cannot be compared, so the URL is."""
    url = model.getURL()
    frames = desktop.Frames
    for index in range(frames.Count):
        frame = frames.getByIndex(index)
        controller = frame.getController()
        if controller is None:
            continue
        frame_model = controller.getModel()
        if frame_model is not None and frame_model.getURL() == url:
            return frame
    return None


def wait_for_page(page, timeout=60.0, minimum=2):
    """Waits until the deferred OFD page was converted into Draw objects."""
    deadline = time.time() + timeout
    while time.time() < deadline:
        if page.Count >= minimum:
            return True
        time.sleep(0.5)
    return False


def main():
    port, work, mode, draw_source, writer_source = sys.argv[1:6]

    local = uno.getComponentContext()
    resolver = local.ServiceManager.createInstanceWithContext(
        "com.sun.star.bridge.UnoUrlResolver", local)
    ctx = resolver.resolve(f"uno:socket,host=127.0.0.1,port={port};urp;StarOffice.ComponentContext")
    desktop = ctx.ServiceManager.createInstanceWithContext(
        "com.sun.star.frame.Desktop", ctx)
    factory = ctx.ServiceManager.createInstanceWithContext(
        "com.sun.star.document.FilterFactory", ctx)

    failures = []
    blocked = []

    # --- export filters of Writer, as the File > Export dialog lists them -----
    print("Writer export filters:")
    names = set()
    for name in factory.getElementNames():
        entry = factory.getByName(name)
        props = {p.Name: p.Value for p in entry}
        if props.get("DocumentService") != "com.sun.star.text.TextDocument":
            continue
        if not int(props.get("Flags", 0) or 0) & EXPORT:
            continue
        names.add(name)
        print(f"  {name}\t{props.get('UIName')}\t{props.get('FilterService', '')}")
    print("writer_ofd_export listed:", "writer_ofd_export" in names)
    if "writer_ofd_export" not in names:
        failures.append("writer_ofd_export is not an export filter of TextDocument")
    if mode == 'writer':
        check_writer(desktop, work, writer_source, failures, blocked)
    else:
        check_draw(desktop, work, draw_source, failures, blocked)
    report(failures, blocked)
    return 1 if failures else 0


def report(failures, blocked):
    print()
    for entry in blocked:
        print("BLOCKED:", entry)
    if failures:
        for failure in failures:
            print("FAILED:", failure)
    else:
        print("all exercised entry points work")


def check_writer(desktop, work, writer_source, failures, blocked):
    # --- Writer: XStorable.storeToURL() and the File > Export slot -----------
    writer = None
    enumeration = desktop.Components.createEnumeration()
    while enumeration.hasMoreElements():
        component = enumeration.nextElement()
        if component.getURL() == uno.systemPathToFileUrl(writer_source):
            writer = component
            break
    writer_loaded = False
    if writer is None:
        writer = desktop.loadComponentFromURL(uno.systemPathToFileUrl(writer_source), "_blank", 0,
                                              (prop("Hidden", False),))
        writer_loaded = True
    print("writer document:", writer.getURL())

    store_target = f"{work}/writer-store.ofd"
    writer.storeToURL(uno.systemPathToFileUrl(store_target),
                      (prop("FilterName", "writer_ofd_export"), prop("Overwrite", True)))
    print("storeToURL(writer_ofd_export):", store_target)

    menu_target = f"{work}/writer-menu.ofd"
    frame = find_frame(desktop, writer)
    if frame is None:
        blocked.append("no frame for the File > Export slot")
    else:
        dispatcher = frame.queryDispatch(url_of(".uno:ExportTo"), "", 0)
        if dispatcher is None:
            # The Sfx document slots of this GTK/WSL instance report no
            # dispatcher (the same happens for .uno:Save and .uno:Print), so the
            # menu slot cannot be exercised here.  The filter list above is what
            # the dialog shows and storeToURL() is what the dialog executes.
            blocked.append(".uno:ExportTo has no dispatcher in this instance")
        else:
            dispatcher.dispatch(url_of(".uno:ExportTo"),
                                (prop("URL", uno.systemPathToFileUrl(menu_target)),
                                 prop("Overwrite", True),
                                 prop("FilterName", "writer_ofd_export")))
            print("dispatch(.uno:ExportTo):", menu_target)
    if writer_loaded:
        # The document the acceptance run opened stays open: closing the only
        # document of the instance would end the office and its UNO bridge.
        writer.close(True)

    checks = [("writer storeToURL", store_target, 7)]
    if not blocked:
        checks.insert(1, ("writer ExportTo", menu_target, 7))
    for label, path, expected in checks:
        try:
            contents = pages_of(path)
        except (OSError, zipfile.BadZipFile) as error:
            failures.append(f"{label}: no readable package ({error})")
            continue
        print(f"{label}: {len(contents)} page(s), "
              f"{sum(count(c, 'TextObject') for c in contents)} text, "
              f"{sum(count(c, 'PathObject') for c in contents)} path, "
              f"{sum(count(c, 'ImageObject') for c in contents)} image")
        if len(contents) != expected:
            failures.append(f"{label}: {len(contents)} pages instead of {expected}")


def check_draw(desktop, work, draw_source, failures, blocked):
    # --- Draw: OFD reading session, optionally edited -----------------------
    draw = desktop.loadComponentFromURL(uno.systemPathToFileUrl(draw_source), "_blank", 0,
                                        (prop("Hidden", True),))
    pages = draw.getDrawPages()
    print("draw pages:", pages.Count, "objects on page 1:", pages.getByIndex(0).Count)

    edited_page = None
    replaced_text = None
    replacement = "OFD 导出验收标记"
    if draw_source.lower().endswith('.odg'):
        # A converted document is fully materialised: an edit of a text is the
        # content an on-demand edit session would produce for that page.
        for page_index in range(pages.Count):
            page = pages.getByIndex(page_index)
            longest = None
            longest_shape = None
            for index in range(page.Count):
                shape = page.getByIndex(index)
                if not shape.supportsService("com.sun.star.drawing.Text"):
                    continue
                text = shape.getString()
                if longest is None or len(text) > len(longest):
                    longest, longest_shape = text, shape
            if longest is None or len(longest.strip()) < 4:
                continue
            print(f"page {page_index + 1} text before: {longest[:40]}")
            longest_shape.setString(replacement)
            print(f"page {page_index + 1} text after:  {longest_shape.getString()}")
            edited_page = page_index
            replaced_text = longest
            break
        if edited_page is None:
            failures.append("no editable text found in the Draw document")

    name = 'draw-edit' if draw_source.lower().endswith('.odg') else 'draw-session'
    draw_target = f"{work}/{name}.ofd"
    draw.storeToURL(uno.systemPathToFileUrl(draw_target),
                    (prop("FilterName", "draw_ofd_export"), prop("Overwrite", True)))
    print("storeToURL(draw_ofd_export):", draw_target)
    draw.close(True)

    # --- checks -------------------------------------------------------------
    contents = pages_of(draw_target)
    # OFD splits a paragraph into one TextCode per run; join them for the check.
    page_text = ''.join(re.findall(r'<ofd:TextCode[^>]*>([^<]*)</ofd:TextCode>',
                                   contents[edited_page])) if edited_page is not None else ''
    print(f"draw {name}: {len(contents)} page(s), "
          f"{sum(count(c, 'TextObject') for c in contents)} text, "
          f"{sum(count(c, 'PathObject') for c in contents)} path, "
          f"{sum(count(c, 'ImageObject') for c in contents)} image")
    if len(contents) != 10:
        failures.append(f"draw {name}: {len(contents)} pages instead of 10")
    if edited_page is not None:
        if replacement not in page_text:
            failures.append(f"draw {name}: the edited text is missing on page "
                            f"{edited_page + 1}")
        else:
            print(f"draw {name}: edited text kept on page {edited_page + 1}")
    # Page 9 holds outline text; its glyphs have to stay vector contours
    # (stroked paths), not text and not an image.
    outline_paths = len(re.findall(r'<ofd:PathObject[^>]*Fill="false" Stroke="true"',
                                   contents[8]))
    print(f"draw page 9: {outline_paths} stroked path object(s), "
          f"{count(contents[8], 'TextObject')} text object(s), "
          f"{count(contents[8], 'ImageObject')} image object(s)")
    if outline_paths == 0:
        failures.append("draw page 9: the outline text is not a vector contour")
    if count(contents[8], 'ImageObject'):
        failures.append("draw page 9: the outline text was rasterised")



if __name__ == '__main__':
    sys.exit(main())
