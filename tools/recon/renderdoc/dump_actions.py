import os, sys, traceback
import renderdoc as rd

CAP = os.environ["RD_CAP"]
OUT = os.environ["RD_OUT"]

def main(f):
    cap = rd.OpenCaptureFile()
    st = cap.OpenFile(CAP, "", None)
    if st != rd.ResultCode.Succeeded:
        f.write("open failed %s\n" % st); return
    st, ctl = cap.OpenCapture(rd.ReplayOptions(), None)
    if st != rd.ResultCode.Succeeded:
        f.write("replay failed %s\n" % st); return
    sf = ctl.GetStructuredFile()
    names = {}
    for r in ctl.GetResources():
        names[int(r.resourceId)] = r.name
    f.write("== textures\n")
    for t in ctl.GetTextures():
        f.write("%d\t%s\t%dx%d\t%s\tmips %d\n" % (int(t.resourceId), names.get(int(t.resourceId), "?"),
                t.width, t.height, t.format.Name(), t.mips))
    f.write("== actions\n")
    def walk(acts, depth):
        for a in acts:
            f.write("%s%d\t%s\n" % ("  " * depth, a.eventId, a.GetName(sf)))
            walk(a.children, depth + 1)
    walk(ctl.GetRootActions(), 0)
    ctl.Shutdown()
    cap.Shutdown()

with open(OUT, "w", encoding="utf-8") as f:
    try:
        main(f)
    except Exception:
        f.write(traceback.format_exc())
    f.write("DONE\n")
os._exit(0)
