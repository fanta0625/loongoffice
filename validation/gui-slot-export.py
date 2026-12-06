import time, sys
import uno
from com.sun.star.beans import PropertyValue

port = sys.argv[1]; odg = sys.argv[2]; out = sys.argv[3]

def prop(n, v):
    p = PropertyValue(); p.Name = n; p.Value = v; return p

local = uno.getComponentContext()
r = local.ServiceManager.createInstanceWithContext("com.sun.star.bridge.UnoUrlResolver", local)
ctx = r.resolve(f"uno:socket,host=127.0.0.1,port={port};urp;StarOffice.ComponentContext")
d = ctx.ServiceManager.createInstanceWithContext("com.sun.star.frame.Desktop", ctx)
url = uno.systemPathToFileUrl(odg)
print("loading", url, flush=True)
m = d.loadComponentFromURL(url, "_blank", 0, (prop("Hidden", False),))
print("loaded", m.getURL(), flush=True)
frame = None
frames = d.Frames
for i in range(frames.Count):
    f = frames.getByIndex(i)
    c = f.getController()
    if c is None:
        continue
    cm = c.getModel()
    if cm is not None and cm.getURL() == url:
        frame = f
        break
print("frame", frame, flush=True)
pages = m.getDrawPages()
shape = None
for i in range(pages.getByIndex(0).Count):
    s = pages.getByIndex(0).getByIndex(i)
    if s.supportsService("com.sun.star.drawing.Text"):
        shape = s
        break
print("text before:", shape.getString(), flush=True)
shape.setString("Page edited through the GUI export slot")
tgt = uno.systemPathToFileUrl(out)
u = uno.createUnoStruct("com.sun.star.util.URL"); u.Complete = ".uno:ExportTo"
parser = frame.queryDispatch(u, "", 0)
print("dispatcher", parser, flush=True)
parser.dispatch(u, (prop("URL", tgt), prop("Overwrite", True), prop("FilterName", "draw_ofd_export")))
time.sleep(2)
print("done", flush=True)
