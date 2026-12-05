#!/usr/bin/env python3
"""GUI acceptance harness for the deferred OFD edit mode.

Drives a running LoongOffice instance through UNO: opens an OFD file with the
native reader, enters the edit mode, converts one page, edits an object,
switches pages, saves an ODG and measures the main-thread stalls during the
conversion. It uses only the commands the UI uses (.uno:EditDoc, page
navigation, StoreAsURL) and reads the SAL log for the controller's timing marks.

Start it through run-gui.sh, which prepares the user profile and starts the
office on the same X display. The modal "convert the remaining pages" question
is answered with xdotool, so the cancel and retry paths are covered too.
"""
import argparse
import json
import os
import re
import subprocess
import sys
import threading
import time

import uno
from com.sun.star.beans import PropertyValue


def prop(name, value):
    item = PropertyValue()
    item.Name = name
    item.Value = value
    return item


def connect(port, timeout=60.0):
    local = uno.getComponentContext()
    resolver = local.ServiceManager.createInstanceWithContext(
        "com.sun.star.bridge.UnoUrlResolver", local)
    url = f"uno:socket,host=127.0.0.1,port={port};urp;StarOffice.ComponentContext"
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        try:
            return resolver.resolve(url)
        except Exception as error:  # noqa: BLE001 - the office may still be starting
            last = error
            time.sleep(0.1)
    raise SystemExit(f"cannot connect to LoongOffice: {last}")


def dispatch(frame, command, arguments=()):
    parsed = query_dispatch(frame, command)
    if parsed is None:
        raise RuntimeError(f"unknown command {command}")
    url = uno.createUnoStruct("com.sun.star.util.URL")
    url.Complete = command
    parsed.dispatch(url, arguments)


def query_dispatch(frame, command):
    url = uno.createUnoStruct("com.sun.star.util.URL")
    url.Complete = command
    return frame.queryDispatch(url, "_self", 0)


class LogTail:
    def __init__(self, path):
        self.path = path
        self.offset = os.path.getsize(path) if os.path.exists(path) else 0
        self.lines = []

    def read(self):
        if not os.path.exists(self.path):
            return []
        with open(self.path, "rb") as handle:
            handle.seek(self.offset)
            data = handle.read()
            self.offset = handle.tell()
        text = data.decode("utf-8", "replace")
        fresh = [line for line in text.splitlines() if line.strip()]
        self.lines.extend(fresh)
        return fresh

    def wait_for(self, pattern, timeout, poll=0.005):
        compiled = re.compile(pattern)
        deadline = time.time() + timeout
        while time.time() < deadline:
            for line in self.read():
                if compiled.search(line):
                    return line
            time.sleep(poll)
        return None

    def collect(self, pattern):
        compiled = re.compile(pattern)
        return [line for line in self.lines if compiled.search(line)]


class Heartbeat:
    """Measures how long the office main thread stops serving UNO calls."""

    def __init__(self, doc, period=0.003):
        self.doc = doc
        self.period = period
        self.stop_flag = threading.Event()
        self.samples = []
        self.failures = 0
        self.thread = threading.Thread(target=self._run, daemon=True)

    def _run(self):
        controller = None
        while not self.stop_flag.is_set():
            started = time.perf_counter()
            try:
                if controller is None:
                    controller = self.doc.getCurrentController()
                controller.getCurrentPage()
            except Exception:  # noqa: BLE001 - shutdown races are not stalls
                self.failures += 1
                time.sleep(self.period)
                continue
            self.samples.append(time.perf_counter() - started)
            time.sleep(self.period)

    def start(self):
        self.thread.start()

    def stop(self):
        self.stop_flag.set()
        self.thread.join(timeout=5)
        gaps = sorted(self.samples)
        return {
            "samples": len(self.samples),
            "failures": self.failures,
            "median_ms": round(1000 * gaps[len(gaps) // 2], 2) if gaps else None,
            "p95_ms": round(1000 * gaps[int(len(gaps) * 0.95)], 2) if gaps else None,
            "max_ms": round(1000 * gaps[-1], 2) if gaps else None,
            "over_50ms": sum(1 for gap in gaps if gap > 0.050),
        }


def ensure_dialog_answer(answer, delay=0.4, presses=6):
    keys = {"yes": "Return", "no": "Escape"}[answer]

    def press():
        time.sleep(delay)
        for _ in range(presses):
            subprocess.run(["xdotool", "key", "--clearmodifiers", keys],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                           env=os.environ)
            time.sleep(0.25)

    thread = threading.Thread(target=press, daemon=True)
    thread.start()
    return thread


def shape_positions(page):
    result = []
    for index in range(page.getCount()):
        shape = page.getByIndex(index)
        try:
            position = shape.getPosition()
            size = shape.getSize()
            result.append({
                "index": index,
                "name": shape.getName(),
                "x": position.X,
                "y": position.Y,
                "w": size.Width,
                "h": size.Height,
                "type": shape.getShapeType(),
                "text": shape.getString() if hasattr(shape, "getString") else "",
            })
        except Exception:  # noqa: BLE001 - some shapes have no position
            continue
    return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--file", required=True)
    parser.add_argument("--page", type=int, default=9, help="1-based page to edit")
    parser.add_argument("--outdir", required=True)
    parser.add_argument("--log", required=True)
    parser.add_argument("--report", required=True)
    parser.add_argument("--settle", type=float, default=2.5,
                        help="wait after a page switch before reading the page")
    parser.add_argument("--cancel-test", action="store_true")
    parser.add_argument("--close-during-conversion", action="store_true")
    parser.add_argument("--flip-test", action="store_true")
    args = parser.parse_args()

    report = {"file": args.file, "page": args.page, "steps": {}}
    context = connect(args.port)
    desktop = context.ServiceManager.createInstanceWithContext(
        "com.sun.star.frame.Desktop", context)
    tail = LogTail(args.log)
    tail.read()

    url = uno.systemPathToFileUrl(os.path.abspath(args.file))
    started = time.perf_counter()
    doc = desktop.loadComponentFromURL(url, "_blank", 0, (
        prop("FilterName", "draw_ofd_import"),
        prop("ReadOnly", False),
        prop("Hidden", False),
    ))
    report["steps"]["open_ms"] = round(1000 * (time.perf_counter() - started), 1)
    if doc is None:
        raise SystemExit("the OFD file was not loaded")

    pages = doc.getDrawPages()
    report["page_count"] = pages.getCount()
    controller = doc.getCurrentController()
    frame = controller.getFrame()
    report["readonly_after_open"] = bool(doc.isReadOnly())
    preview_counts = {}
    for index in range(pages.getCount()):
        preview_counts[index + 1] = pages.getByIndex(index).getCount()
    report["preview_shape_counts"] = preview_counts

    target_index = args.page - 1
    controller.setCurrentPage(pages.getByIndex(target_index))
    time.sleep(0.3)
    before = shape_positions(pages.getByIndex(target_index))
    report["target_shapes_before"] = before

    heartbeat = Heartbeat(doc)
    heartbeat.start()
    started = time.perf_counter()
    dispatch(frame, ".uno:EditDoc")
    dispatch_ms = 1000 * (time.perf_counter() - started)
    ready_line = tail.wait_for(rf"ofd-edit-ready page={args.page}\b", timeout=180)
    ready_ms = 1000 * (time.perf_counter() - started)
    report["steps"]["editdoc_dispatch_ms"] = round(dispatch_ms, 1)
    report["steps"]["page_ready_wall_ms"] = round(ready_ms, 1)
    report["ready_log_line"] = ready_line
    report["readonly_after_edit_request"] = bool(doc.isReadOnly())

    if args.close_during_conversion:
        # Close while the remaining pages are still pending.
        time.sleep(0.2)
        doc.close(False)
        report["steps"]["closed_during_conversion"] = True
        print(json.dumps(report, ensure_ascii=False, indent=2))
        with open(args.report, "w", encoding="utf-8") as handle:
            json.dump(report, handle, ensure_ascii=False, indent=2)
        return 0

    stall = heartbeat.stop()
    report["heartbeat"] = stall
    report["edit_mark_lines"] = [line for line in tail.collect(r"sd\.ofd") if line]

    # The page must now hold editable Draw objects instead of the preview.
    time.sleep(0.2)
    after = shape_positions(pages.getByIndex(target_index))
    report["target_shapes_after"] = after
    report["target_converted"] = len(after) > 1 or pages.getByIndex(target_index).getCount() > 1

    # Modify one object, switch pages, come back and confirm the edit survived.
    edited = None
    if pages.getByIndex(target_index).getCount() > 1:
        shape = pages.getByIndex(target_index).getByIndex(1)
        position = shape.getPosition()
        moved = uno.createUnoStruct("com.sun.star.awt.Point")
        moved.X = position.X + 700
        moved.Y = position.Y + 400
        shape.setPosition(moved)
        edited = {"index": 1, "name": shape.getName(),
                  "x": shape.getPosition().X, "y": shape.getPosition().Y}
    report["edit"] = edited

    if args.flip_test:
        flips = []
        for index in (1, 3, 4, 3, 1, target_index, target_index):
            controller.setCurrentPage(pages.getByIndex(index))
            time.sleep(0.15)
            flips.append(index + 1)
        time.sleep(args.settle)
        report["flipped_pages"] = flips
        if edited:
            shape = pages.getByIndex(target_index).getByIndex(1)
            report["edit_after_flips"] = {
                "x": shape.getPosition().X, "y": shape.getPosition().Y}

    time.sleep(args.settle)
    exit_code = 0
    if args.cancel_test:
        cancelled = os.path.join(args.outdir, "cancelled.odg")
        if os.path.exists(cancelled):
            os.remove(cancelled)
        ensure_dialog_answer("no", delay=0.8)
        started = time.perf_counter()
        try:
            doc.storeAsURL(uno.systemPathToFileUrl(os.path.abspath(cancelled)),
                           (prop("FilterName", "draw8"),))
            report["cancel_save_result"] = "unexpected-success"
        except Exception as error:  # noqa: BLE001 - cancellation is expected
            report["cancel_save_result"] = type(error).__name__
        report["steps"]["cancel_save_ms"] = round(1000 * (time.perf_counter() - started), 1)
        report["cancel_target_exists"] = os.path.exists(cancelled)
        time.sleep(0.5)

    out_path = os.path.join(args.outdir, "async.odg")
    if os.path.exists(out_path):
        os.remove(out_path)
    ensure_dialog_answer("yes", delay=0.8)
    started = time.perf_counter()
    doc.storeAsURL(uno.systemPathToFileUrl(os.path.abspath(out_path)),
                   (prop("FilterName", "draw8"),))
    report["steps"]["save_ms"] = round(1000 * (time.perf_counter() - started), 1)
    time.sleep(0.5)
    report["saved_path"] = out_path
    report["saved_exists"] = os.path.exists(out_path)

    # Reopen the saved ODG and verify page count and the edit.
    saved = desktop.loadComponentFromURL(uno.systemPathToFileUrl(os.path.abspath(out_path)),
                                         "_blank", 0,
                                         (prop("Hidden", True),))
    if saved is None:
        report["reopen_error"] = "load failed"
        exit_code = 1
    else:
        saved_pages = saved.getDrawPages()
        report["reopen_page_count"] = saved_pages.getCount()
        if saved_pages.getCount() == pages.getCount():
            report["reopen_target_shapes"] = shape_positions(
                saved_pages.getByIndex(target_index))
            if edited:
                found = [item for item in report["reopen_target_shapes"]
                         if item["name"] == edited["name"]
                         and abs(item["x"] - edited["x"]) <= 2
                         and abs(item["y"] - edited["y"]) <= 2]
                report["edit_persisted"] = bool(found)
            pending = 0
            for index in range(saved_pages.getCount()):
                if saved_pages.getByIndex(index).getCount() == 1:
                    pending += 1
            report["reopen_single_shape_pages"] = pending
        saved.close(True)

    doc.close(True)
    report["steps"]["total_ms"] = round(1000 * (time.perf_counter() - started), 1)
    text = json.dumps(report, ensure_ascii=False, indent=2)
    print(text)
    with open(args.report, "w", encoding="utf-8") as handle:
        handle.write(text)
    return exit_code


if __name__ == "__main__":
    sys.exit(main())
