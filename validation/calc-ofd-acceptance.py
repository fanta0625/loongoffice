#!/usr/bin/env python3
"""UNO side of the Calc OFD export acceptance.

Exercises the entry points that do not need the menu:

* the export filter list of ``com.sun.star.sheet.SpreadsheetDocument``, which is
  exactly what File > Export offers,
* ``XStorable.storeToURL()`` with ``FilterName=calc_ofd_export`` (the call of
  the task description),
* the same call with a ``FilterData`` sequence (the ``storeToURL`` variant of
  the task description),
* an explicit ``Selection`` of a hidden sheet, which is the documented way to
  export a sheet the default pagination leaves out,
* the native ``calc_pdf_Export`` of the same document as the reference,
* a copy of the document whose hidden sheet has a print area (the native PDF
  export prints that sheet, so the OFD export has to as well),
* ``.uno:ExportTo`` - the slot behind File > Export - when the running instance
  has a dispatcher for it.

    calc-ofd-acceptance.py <uno-port> <work-dir> <sample.ods>
"""
import json
import os
import sys
import time

import uno
import unohelper
from com.sun.star.beans import PropertyValue
from com.sun.star.table import CellRangeAddress
from com.sun.star.task import XStatusIndicator

EXPORT = 0x00000002  # SfxFilterFlags::EXPORT
XFILTER = uno.getTypeByName("com.sun.star.document.XFilter")
XEXPORTER = uno.getTypeByName("com.sun.star.document.XExporter")
XSHEETRANGE = uno.getTypeByName("com.sun.star.sheet.XSheetRange")


class CancelAfterPage(unohelper.Base, XStatusIndicator):
    """Progress indicator that cancels the filter after a given page."""

    def __init__(self, cancel_at):
        self.cancel_at = cancel_at
        self.filter = None
        self.values = []

    def start(self, text, range):
        pass

    def end(self):
        pass

    def setValue(self, value):
        self.values.append(value)
        if value >= self.cancel_at and self.filter is not None:
            self.filter.cancel()

    def reset(self):
        pass


def prop(name, value):
    item = PropertyValue()
    item.Name = name
    item.Value = value
    return item


def url_of(name):
    url = uno.createUnoStruct("com.sun.star.util.URL")
    url.Complete = name
    return url


def connect(port):
    local = uno.getComponentContext()
    resolver = local.ServiceManager.createInstanceWithContext(
        "com.sun.star.bridge.UnoUrlResolver", local)
    return resolver.resolve(
        f"uno:socket,host=127.0.0.1,port={port};urp;StarOffice.ComponentContext")


def frame_of(desktop, model):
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


def main():
    port, work, source = sys.argv[1:4]
    ctx = connect(port)
    desktop = ctx.ServiceManager.createInstanceWithContext(
        "com.sun.star.frame.Desktop", ctx)
    factory = ctx.ServiceManager.createInstanceWithContext(
        "com.sun.star.document.FilterFactory", ctx)

    failures = []
    blocked = []
    report = {}

    # --- the filter list the File > Export dialog shows ----------------------
    print("Calc export filters:")
    names = set()
    for name in factory.getElementNames():
        entry = factory.getByName(name)
        props = {p.Name: p.Value for p in entry}
        if props.get("DocumentService") != "com.sun.star.sheet.SpreadsheetDocument":
            continue
        if not int(props.get("Flags", 0) or 0) & EXPORT:
            continue
        names.add(name)
        print(f"  {name}\t{props.get('UIName')}\t{props.get('Type')}")
    print("calc_ofd_export listed:", "calc_ofd_export" in names)
    report["filters"] = sorted(names)
    if "calc_ofd_export" not in names:
        failures.append("calc_ofd_export is not an export filter of SpreadsheetDocument")

    model = desktop.loadComponentFromURL(uno.systemPathToFileUrl(source), "_blank", 0,
                                         (prop("Hidden", True),))
    print("document:", model.getURL())
    sheet_names = list(model.Sheets.ElementNames)
    print("sheets:", sheet_names)
    report["sheets"] = sheet_names

    # --- storeToURL: the call of the task description -----------------------
    plain = f"{work}/calc-store.ofd"
    model.storeToURL(uno.systemPathToFileUrl(plain),
                     (prop("FilterName", "calc_ofd_export"), prop("Overwrite", True)))
    print("storeToURL(calc_ofd_export):", plain)
    report["store"] = plain

    # --- storeToURL with a FilterData sequence ------------------------------
    # The filter flattens FilterData, exactly like the command line hands the
    # same values over as individual arguments.
    filtered = f"{work}/calc-store-filterdata.ofd"
    model.storeToURL(uno.systemPathToFileUrl(filtered),
                     (prop("FilterName", "calc_ofd_export"), prop("Overwrite", True),
                      prop("FilterData", (prop("ExportHiddenSlides", False),))))
    print("storeToURL(calc_ofd_export, FilterData):", filtered)
    report["storeFilterData"] = filtered

    # --- an explicit hidden sheet selection ---------------------------------
    hidden = model.Sheets.getByName("Hidden")
    selection = hidden.getCellRangeByName("A1:B2")
    hidden_target = f"{work}/calc-hidden.ofd"
    model.storeToURL(uno.systemPathToFileUrl(hidden_target),
                     (prop("FilterName", "calc_ofd_export"), prop("Overwrite", True),
                      prop("FilterData", (prop("Selection", selection),))))
    print("storeToURL(calc_ofd_export, Selection=Hidden.A1:B2):", hidden_target)
    report["hiddenSelection"] = hidden_target

    # --- the native PDF export of the same document -------------------------
    reference = f"{work}/calc-reference.pdf"
    model.storeToURL(uno.systemPathToFileUrl(reference),
                     (prop("FilterName", "calc_pdf_Export"), prop("Overwrite", True)))
    print("storeToURL(calc_pdf_Export):", reference)
    report["pdf"] = reference

    # --- the hidden sheet with a print area ---------------------------------
    # Calc prints a hidden sheet that has a print area, in the PDF export as
    # well as in the OFD export.  The copy keeps the main document untouched.
    area = CellRangeAddress()
    area.Sheet = hidden.RangeAddress.Sheet
    area.StartColumn = 0
    area.StartRow = 0
    area.EndColumn = 1
    area.EndRow = 1
    hidden.PrintAreas = (area,)
    copy = f"{work}/calc-hiddenarea.ods"
    model.storeAsURL(uno.systemPathToFileUrl(copy),
                     (prop("FilterName", "calc8"), prop("Overwrite", True)))
    print("stored copy with a print area on the hidden sheet:", copy)
    report["hiddenAreaDocument"] = copy

    hidden_model = desktop.loadComponentFromURL(uno.systemPathToFileUrl(copy),
                                                "_blank", 0, (prop("Hidden", True),))
    for suffix, filter_name in ((".ofd", "calc_ofd_export"),
                                (".pdf", "calc_pdf_Export")):
        target = f"{work}/calc-hiddenarea{suffix}"
        hidden_model.storeToURL(uno.systemPathToFileUrl(target),
                                (prop("FilterName", filter_name),
                                 prop("Overwrite", True)))
        print(f"storeToURL({filter_name}, hidden sheet with print area):", target)
        report[f"hiddenArea{suffix.lstrip('.')}"] = target
    hidden_model.close(True)

    # --- print options of the Calc print dialog -----------------------------
    # PageRange and SinglePageSheets are the two options the PDF export reads
    # from its FilterData as well, so the same FilterData has to produce the same
    # page set on both sides.  The sequence is typed here because the PDF filter
    # only accepts a sequence<PropertyValue> (the OFD filter flattens both).
    # A copy of the input document is used, so that the print area of the hidden
    # sheet below cannot change the page set of the print options.
    def filter_data(*items):
        return uno.Any("[]com.sun.star.beans.PropertyValue", items)

    option_model = desktop.loadComponentFromURL(uno.systemPathToFileUrl(source),
                                                "_blank", 0, (prop("Hidden", True),))

    def store(prefix, filter_name, data):
        suffix = ".pdf" if "pdf" in filter_name else ".ofd"
        target = f"{work}/{prefix}{suffix}"
        option_model.storeToURL(uno.systemPathToFileUrl(target),
                                (prop("FilterName", filter_name),
                                 prop("Overwrite", True), prop("FilterData", data)))
        print(f"storeToURL({filter_name}, {prefix}):", target)
        return target

    page_range = filter_data(prop("PageRange", "2-3"))
    report["pageRangeOfd"] = store("calc-pagerange", "calc_ofd_export", page_range)
    report["pageRangePdf"] = store("calc-pagerange", "calc_pdf_Export", page_range)

    one_page_per_sheet = filter_data(prop("SinglePageSheets", True))
    report["singlePageOfd"] = store("calc-singlepage", "calc_ofd_export",
                                    one_page_per_sheet)
    report["singlePagePdf"] = store("calc-singlepage", "calc_pdf_Export",
                                    one_page_per_sheet)

    # EvenOdd (1: odd pages) and PrintContent are options of the print dialog
    # that the PDF export does not read; Calc reads them from the render options
    # of XRenderable, so the OFD export can honour them.  Their page set is
    # compared with the matching pages of the default PDF export.
    report["evenOddOfd"] = store("calc-evenodd", "calc_ofd_export",
                                 filter_data(prop("EvenOdd", 1)))

    cells = option_model.Sheets.getByName("Data").getCellRangeByName("A1:E12")
    report["printCellsOfd"] = store(
        "calc-printcells", "calc_ofd_export",
        filter_data(prop("PrintContent", 2), prop("Selection", cells)))
    report["printCellsPdf"] = store("calc-printcells", "calc_pdf_Export",
                                    filter_data(prop("Selection", cells)))

    # "Print the selected sheets" reads the tab selection of a view, so the
    # controller is handed over as the "View" render option ("Grid" is active).
    option_controller = option_model.getCurrentController()
    option_controller.setActiveSheet(option_model.Sheets.getByName("Grid"))
    report["printSheetsOfd"] = store(
        "calc-printsheets", "calc_ofd_export",
        filter_data(prop("PrintContent", 1), prop("View", option_controller)))
    option_model.close(True)

    # --- a print area on a visible sheet ------------------------------------
    # table:print-ranges of a sheet limits its printed pages, in the PDF export
    # and in the OFD export, without any FilterData.  The copy starts from the
    # input file so that it has no print area of the hidden sheet.
    area_model = desktop.loadComponentFromURL(uno.systemPathToFileUrl(source),
                                              "_blank", 0, (prop("Hidden", True),))
    grid = area_model.Sheets.getByName("Grid")
    grid_area = CellRangeAddress()
    grid_area.Sheet = grid.RangeAddress.Sheet
    grid_area.StartColumn = 0
    grid_area.StartRow = 0
    grid_area.EndColumn = 2
    grid_area.EndRow = 9
    grid.PrintAreas = (grid_area,)
    area_copy = f"{work}/calc-printarea.ods"
    area_model.storeAsURL(uno.systemPathToFileUrl(area_copy),
                          (prop("FilterName", "calc8"), prop("Overwrite", True)))
    print("stored copy with a print area on the Grid sheet:", area_copy)
    report["printAreaDocument"] = area_copy
    for suffix, filter_name in ((".ofd", "calc_ofd_export"),
                                (".pdf", "calc_pdf_Export")):
        target = f"{work}/calc-printarea{suffix}"
        area_model.storeToURL(uno.systemPathToFileUrl(target),
                              (prop("FilterName", filter_name), prop("Overwrite", True)))
        print(f"storeToURL({filter_name}, print area on Grid):", target)
        report[f"printArea{suffix.lstrip('.')}"] = target
    area_model.close(True)

    # --- zero pages and cancellation, on a filter instance of its own -------
    # Both are failure paths of the export filter: nothing may be written.
    filter_component = ctx.ServiceManager.createInstanceWithContext(
        "com.sun.star.document.OFDFilter", ctx)
    xfilter = filter_component.queryInterface(XFILTER)
    filter_component.queryInterface(XEXPORTER).setSourceDocument(model)

    # A selection object that Calc does not accept makes the pagination report
    # no page; the export has to fail in the page-count stage.
    controller = model.getCurrentController()
    rejected = controller.queryInterface(XSHEETRANGE).getSelectionFromString("Data.A1:H10")
    zero = f"{work}/calc-zero.ofd"
    result = xfilter.filter((prop("FileName", uno.systemPathToFileUrl(zero)),
                             prop("FilterData", (prop("Selection", rejected),))))
    print("selection the pagination rejects:", result, zero)
    if result or os.path.exists(zero):
        failures.append("a selection without pages did not stop the export")

    # Cancellation after the first page: the export stops before the package is
    # delivered, the target is not created.
    cancel = CancelAfterPage(2)
    cancel.filter = xfilter
    cancelled = f"{work}/calc-cancelled.ofd"
    result = xfilter.filter((prop("FileName", uno.systemPathToFileUrl(cancelled)),
                             prop("StatusIndicator", cancel)))
    print("cancelled after page", len(cancel.values), ":", result, cancelled)
    if result or os.path.exists(cancelled):
        failures.append("a cancelled export wrote a target")
    if len(cancel.values) < 2:
        failures.append("the status indicator did not report the rendered pages")
    report["cancelValues"] = len(cancel.values)

    # --- .uno:ExportTo, the slot behind File > Export -----------------------
    # A headless instance has no window and usually no dispatcher for the Sfx
    # slots, so a failure here is reported as blocked, not as a defect.
    menu = f"{work}/calc-menu.ofd"
    try:
        frame = frame_of(desktop, model)
        if frame is None:
            blocked.append("no frame for the File > Export slot")
        else:
            dispatcher = frame.queryDispatch(url_of(".uno:ExportTo"), "", 0)
            if dispatcher is None:
                blocked.append(".uno:ExportTo has no dispatcher in this instance")
            else:
                dispatcher.dispatch(url_of(".uno:ExportTo"),
                                    (prop("URL", uno.systemPathToFileUrl(menu)),
                                     prop("Overwrite", True),
                                     prop("FilterName", "calc_ofd_export")))
                time.sleep(1.0)
                print("dispatch(.uno:ExportTo):", menu)
                report["menu"] = menu
    except Exception as error:  # noqa: BLE001 - reported as blocked
        blocked.append(f"the export slot is not usable here: {error}")

    for label, path in (("store", plain), ("store with FilterData", filtered),
                        ("hidden sheet selection", hidden_target),
                        ("page range", report.get("pageRangeOfd")),
                        ("one page per sheet", report.get("singlePageOfd")),
                        ("odd pages", report.get("evenOddOfd")),
                        ("selected cells", report.get("printCellsOfd")),
                        ("selected sheets", report.get("printSheetsOfd")),
                        ("print area", report.get("printAreaofd"))):
        if not path or not os.path.exists(path):
            failures.append(f"{label}: no package was written")
    if report.get("menu") and not os.path.exists(menu):
        failures.append("File > Export slot: no package was written")

    try:
        model.close(True)
    except Exception:  # noqa: BLE001 - closing is best effort
        pass
    report["failures"] = failures
    report["blocked"] = blocked
    with open(f"{work}/calc-uno-report.json", "w", encoding="utf-8") as handle:
        json.dump(report, handle, ensure_ascii=False, indent=2)

    print()
    for entry in blocked:
        print("BLOCKED:", entry)
    for failure in failures:
        print("FAILED:", failure)
    if not failures:
        print("all UNO entry points produced a package")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
