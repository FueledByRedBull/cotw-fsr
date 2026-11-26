"""For every non-indexed Draw and direct Dispatch: shader checksums, inputs, outputs."""
import os, traceback
import renderdoc as rd

CAP = os.environ["RD_CAP"]
OUT = os.environ["RD_OUT"]
S = rd.ShaderStage


def main(f):
    cap = rd.OpenCaptureFile()
    if cap.OpenFile(CAP, "", None) != rd.ResultCode.Succeeded:
        f.write("open failed\n"); return
    st, ctl = cap.OpenCapture(rd.ReplayOptions(), None)
    if st != rd.ResultCode.Succeeded:
        f.write("replay failed %s\n" % st); return
    sf = ctl.GetStructuredFile()
    tex = {int(t.resourceId): t for t in ctl.GetTextures()}
    buf = {int(b.resourceId): b for b in ctl.GetBuffers()}

    def desc(rid):
        i = int(rid)
        if i == 0:
            return "-"
        t = tex.get(i)
        if t:
            return "T%d %dx%d %s" % (i, t.width, t.height, t.format.Name())
        b = buf.get(i)
        if b:
            return "B%d %dB" % (i, b.length)
        return "R%d" % i

    def chunk_info(a):
        try:
            c = sf.chunks[a.events[-1].chunkIndex]
            return " ".join("%s=%s" % (ch.name, ch.data.basic.u if ch.type.basetype == rd.SDBasic.UnsignedInteger else (ch.data.str if ch.type.basetype == rd.SDBasic.String else ""))
                            for ch in list(c.data.children)[:4])
        except Exception as e:
            return "chunk? %s" % e

    acts = []

    def walk(lst):
        for a in lst:
            acts.append(a)
            walk(a.children)
    walk(ctl.GetRootActions())

    for a in acts:
        name = a.GetName(sf)
        fl = a.flags
        is_draw = (fl & rd.ActionFlags.Drawcall) and not (fl & rd.ActionFlags.Indexed) and not (fl & rd.ActionFlags.Indirect)
        is_disp = (fl & rd.ActionFlags.Dispatch) and not (fl & rd.ActionFlags.Indirect)
        if not (is_draw or is_disp):
            if any(k in name for k in ("CommandList", "Commandlist", "Clear", "Copy", "Present", "GenerateMips")):
                f.write("%d\t%s\t%s\n" % (a.eventId, name, chunk_info(a)))
            continue
        ctl.SetFrameEvent(a.eventId, False)
        p = ctl.GetPipelineState()
        stages = [S.Compute] if is_disp else [S.Vertex, S.Pixel]
        line = "%d\t%s n=%d" % (a.eventId, name, a.numIndices)
        if is_disp:
            line += " grid=%s" % (tuple(a.dispatchDimension),)
        for stg in stages:
            r = p.GetShaderReflection(stg)
            sid = int(p.GetShader(stg))
            sum_ = bytes(r.rawBytes[4:20]).hex() if r is not None else "-"
            line += "\n    %s sh%d %s" % (str(stg).split(".")[-1], sid, sum_)
            if stg != S.Vertex:
                for u in p.GetReadOnlyResources(stg, True):
                    line += "\n      t%d %s" % (u.access.index, desc(u.descriptor.resource))
                for u in p.GetReadWriteResources(stg, True):
                    line += "\n      u%d %s" % (u.access.index, desc(u.descriptor.resource))
                for u in p.GetConstantBlocks(stg, True):
                    line += "\n      cb%d %s off %d size %d" % (u.access.index, desc(u.descriptor.resource), u.descriptor.byteOffset, u.descriptor.byteSize)
        if is_draw:
            for i, d in enumerate(p.GetOutputTargets()):
                if int(d.resource):
                    line += "\n    RT%d %s" % (i, desc(d.resource))
            dt = p.GetDepthTarget()
            if int(dt.resource):
                line += "\n    DS %s" % desc(dt.resource)
            vp = p.GetViewport(0)
            line += "\n    VP %gx%g" % (vp.width, vp.height)
        f.write(line + "\n")
    ctl.Shutdown()
    cap.Shutdown()


with open(OUT, "w", encoding="utf-8") as f:
    try:
        main(f)
    except Exception:
        f.write(traceback.format_exc())
    f.write("DONE\n")
os._exit(0)
