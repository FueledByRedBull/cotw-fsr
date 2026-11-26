"""Dump every API call (with parameters) in an event range, to see which context records what."""
import os, traceback
import renderdoc as rd

CAP = os.environ["RD_CAP"]
OUT = os.environ["RD_OUT"]
LO, HI = [int(x) for x in os.environ["RD_RANGE"].split(",")]


def val(o, depth):
    try:
        n = o.NumChildren()
    except Exception:
        n = 0
    if n == 0 or depth > 1:
        b = o.type.basetype
        try:
            if b == rd.SDBasic.Resource:
                return "R%d" % int(o.AsResourceId())
            if b == rd.SDBasic.UnsignedInteger or b == rd.SDBasic.Enum:
                return str(o.AsInt())
            if b == rd.SDBasic.SignedInteger:
                return str(o.AsInt())
            if b == rd.SDBasic.Float:
                return "%g" % o.AsFloat()
            if b == rd.SDBasic.Boolean:
                return str(o.AsBool())
            return o.AsString()
        except Exception as e:
            return "?%s" % b
    return "{" + ", ".join("%s=%s" % (o.GetChild(i).name, val(o.GetChild(i), depth + 1)) for i in range(min(n, 12))) + "}"


def main(f):
    cap = rd.OpenCaptureFile()
    cap.OpenFile(CAP, "", None)
    st, ctl = cap.OpenCapture(rd.ReplayOptions(), None)
    sf = ctl.GetStructuredFile()
    acts = []

    def walk(lst):
        for a in lst:
            acts.append(a)
            walk(a.children)
    walk(ctl.GetRootActions())
    if os.environ.get("RD_MODE") == "ctx":
        run = None
        for a in acts:
            for e in a.events:
                c = sf.chunks[e.chunkIndex]
                ctx = "-"
                for i in range(c.NumChildren()):
                    if c.GetChild(i).name == "Context":
                        ctx = val(c.GetChild(i), 9)
                nm = c.name
                if run and run[0] == ctx:
                    run[2] = e.eventId; run[3] += 1
                else:
                    if run:
                        f.write("ctx %s eid %d..%d (%d calls)\n" % tuple(run))
                    run = [ctx, e.eventId, e.eventId, 1]
                if "CommandList" in nm or "Commandlist" in nm or "Present" in nm:
                    f.write("  %d %s %s\n" % (e.eventId, nm, val(c, 0)))
        f.write("ctx %s eid %d..%d (%d calls)\n" % tuple(run))
        return
    for a in acts:
        if not (LO <= a.eventId <= HI):
            continue
        f.write("== action %d %s\n" % (a.eventId, a.GetName(sf)))
        for e in a.events:
            c = sf.chunks[e.chunkIndex]
            f.write("  %d %s %s\n" % (e.eventId, c.name, val(c, 0)))
    ctl.Shutdown()
    cap.Shutdown()


with open(OUT, "w", encoding="utf-8") as f:
    try:
        main(f)
    except Exception:
        f.write(traceback.format_exc())
    f.write("DONE\n")
os._exit(0)
