#!/usr/bin/env python3
"""Probes the dispatch state of a running LoongOffice instance.

    probe-writer-dispatch.py <uno-port>

Prints the active frame, the frames with their controller and model and, for the
commands the Writer export acceptance needs, which queryDispatch target names
return a dispatcher.
"""
import sys

import uno

COMMANDS = (".uno:ExportTo", ".uno:Save", ".uno:Print", ".uno:PDFExport",
            ".uno:ExportDirectToPDF")


def url_of(name):
    url = uno.createUnoStruct("com.sun.star.util.URL")
    url.Complete = name
    return url


def main():
    port = sys.argv[1]
    local = uno.getComponentContext()
    resolver = local.ServiceManager.createInstanceWithContext(
        "com.sun.star.bridge.UnoUrlResolver", local)
    ctx = resolver.resolve(
        f"uno:socket,host=127.0.0.1,port={port};urp;StarOffice.ComponentContext")
    desktop = ctx.ServiceManager.createInstanceWithContext(
        "com.sun.star.frame.Desktop", ctx)

    active = desktop.ActiveFrame
    print("active frame:", active.Name if active is not None else None)
    window = desktop.CurrentComponent
    print("current component:", window.getURL() if window else None)
    if window is not None:
        try:
            print("current component service:", window.getSupportedServiceNames()[0])
        except Exception:  # noqa: BLE001
            pass
    frames = desktop.Frames
    print("frames:", frames.Count)
    for index in range(frames.Count):
        frame = frames.getByIndex(index)
        controller = frame.getController()
        model = controller.getModel() if controller is not None else None
        print(f"  frame {index}: name={frame.Name!r} "
              f"controller={controller is not None} "
              f"model={model.getURL() if model else None} "
              f"active={frame is active}")
        if controller is None:
            continue
        for command in COMMANDS:
            found = []
            for target in ("", "_self", "_top", "_blank", frame.Name):
                try:
                    dispatcher = controller.queryDispatch(url_of(command), target, 0)
                except Exception as error:  # noqa: BLE001
                    found.append(f"{target or '(empty)'}:error({error})")
                    continue
                if dispatcher is not None:
                    found.append(f"{target or '(empty)'}:yes")
            print(f"    {command}: {' '.join(found) if found else 'no dispatcher'}")
    return 0


if __name__ == '__main__':
    sys.exit(main())
