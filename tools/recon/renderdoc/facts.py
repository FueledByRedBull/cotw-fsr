"""Answers the open renderer questions from one capture. Raw texture dumps go next to OUT."""
import os, struct, traceback
import renderdoc as rd

CAP = os.environ["RD_CAP"]
OUT = os.environ["RD_OUT"]
SUMS = os.environ["RD_SUMS"]
DUMP = os.path.splitext(OUT)[0] + "_"
S = rd.ShaderStage

names = {}
for line in open(SUMS):
    s, k, n = line.rstrip("\n").split("\t")
    names.setdefault(s, []).append(n)


def shname(r):
    if r is None:
        return "-"
    return "/".join(names.get(bytes(r.rawBytes[4:20]).hex(), ["?" + bytes(r.rawBytes[4:20]).hex()[:8]]))


def val(o, depth=0):
    n = o.NumChildren()
    if n == 0 or depth > 2:
        b = o.type.basetype
        try:
            if b == rd.SDBasic.Resource:
                return "R%d" % int(o.AsResourceId())
            if b in (rd.SDBasic.UnsignedInteger, rd.SDBasic.Enum, rd.SDBasic.SignedInteger):
                return str(o.AsInt())
            if b == rd.SDBasic.Float:
                return "%g" % o.AsFloat()
            if b == rd.SDBasic.Boolean:
                return str(o.AsBool())
            return o.AsString()
        except Exception:
            return "?"
    return "{" + ", ".join("%s=%s" % (o.GetChild(i).name, val(o.GetChild(i), depth + 1)) for i in range(min(n, 16))) + "}"


def main(f):
    cap = rd.OpenCaptureFile()
    cap.OpenFile(CAP, "", None)
    st, ctl = cap.OpenCapture(rd.ReplayOptions(), None)
    if st != rd.ResultCode.Succeeded:
        f.write("replay failed %s\n" % st); return
    sf = ctl.GetStructuredFile()
    tex = {int(t.resourceId): t for t in ctl.GetTextures()}

    def tdesc(rid):
        t = tex.get(int(rid))
        return ("T%d %dx%d %s" % (int(rid), t.width, t.height, t.format.Name())) if t else "R%d" % int(rid)

    acts = []

    def walk(lst):
        for a in lst:
            acts.append(a)
            walk(a.children)
    walk(ctl.GetRootActions())

    # a) every shader the frame binds, by name, with first and last use
    f.write("== shaders bound\n")
    seen = {}
    for a in acts:
        for e in a.events:
            c = sf.chunks[e.chunkIndex]
            if c.name.endswith("SetShader") and c.NumChildren() > 1:
                rid = c.GetChild(1).AsResourceId()
                k = (c.name.split("::")[-1][:2], int(rid))
                if k[1] == 0:
                    continue
                if k not in seen:
                    seen[k] = [e.eventId, e.eventId, rid]
                seen[k][1] = e.eventId
    for (stg, i), (lo, hi, rid) in sorted(seen.items(), key=lambda kv: kv[1][0]):
        try:
            r = ctl.GetShader(rd.ResourceId(), rid, ctl.GetShaderEntryPoints(rid)[0])
        except Exception:
            r = None
        f.write("%s sh%d %s first %d last %d\n" % (stg, i, shname(r), lo, hi))

    # b) clears
    f.write("== clears\n")
    for a in acts:
        for e in a.events:
            c = sf.chunks[e.chunkIndex]
            if "Clear" in c.name:
                f.write("%d %s %s\n" % (e.eventId, c.name.split("::")[-1], val(c)))

    # c) find key passes by pixel shader name
    key = {}
    for a in acts:
        if not (a.flags & rd.ActionFlags.Drawcall) or (a.flags & rd.ActionFlags.Indexed) or (a.flags & rd.ActionFlags.Indirect):
            continue
        ctl.SetFrameEvent(a.eventId, False)
        n = shname(ctl.GetPipelineState().GetShaderReflection(S.Pixel))
        for want in ("taaresolve", "fidelityfxsuperresolution_easu", "fidelityfxsuperresolution_rcas", "compositehighprecisionvelocityfilter"):
            if want in n.split("/"):
                key[want] = a.eventId
    f.write("== key passes %s\n" % key)

    for want, eid in sorted(key.items(), key=lambda kv: kv[1]):
        ctl.SetFrameEvent(eid, False)
        p = ctl.GetPipelineState()
        f.write("== %s at %d\n" % (want, eid))
        for u in p.GetReadOnlyResources(S.Pixel, True):
            f.write("  t%d %s view %s\n" % (u.access.index, tdesc(u.descriptor.resource), u.descriptor.format.Name()))
        for u in p.GetSamplers(S.Pixel, True):
            s = u.sampler
            f.write("  s%d filter %s addr %s/%s bias %g\n" % (u.access.index, s.filter, s.addressU, s.addressV, s.mipBias))
        for i, d in enumerate(p.GetOutputTargets()):
            if int(d.resource):
                f.write("  RT%d %s view %s\n" % (i, tdesc(d.resource), d.format.Name()))
        refl = p.GetShaderReflection(S.Pixel)
        for u in p.GetConstantBlocks(S.Pixel, True):
            d = u.descriptor
            raw = ctl.GetBufferData(d.resource, d.byteOffset, min(d.byteSize or 256, 256))
            fl = struct.unpack("<%df" % (len(raw) // 4), raw[: len(raw) // 4 * 4])
            ui = struct.unpack("<%dI" % (len(raw) // 4), raw[: len(raw) // 4 * 4])
            f.write("  cb%d size %d\n    f %s\n    u %s\n" % (u.access.index, d.byteSize, " ".join("%.6g" % x for x in fl[:16]), " ".join("%08x" % x for x in ui[:16])))
            try:
                blk = refl.constantBlocks[u.access.index] if u.access.index < len(refl.constantBlocks) else None
                if blk:
                    f.write("    vars %s\n" % ", ".join("%s@%d" % (v.name, v.byteOffset) for v in blk.variables))
            except Exception as e:
                f.write("    vars? %s\n" % e)
        # dump the textures this pass reads (and writes) for offline checks
        if want in ("taaresolve", "compositehighprecisionvelocityfilter"):
            for u in p.GetReadOnlyResources(S.Pixel, True):
                t = tex.get(int(u.descriptor.resource))
                if t is None:
                    continue
                data = ctl.GetTextureData(u.descriptor.resource, rd.Subresource(0, 0, 0))
                fn = "%s%s_t%d_%dx%d_%s.raw" % (DUMP, want, u.access.index, t.width, t.height, t.format.Name())
                open(fn, "wb").write(bytes(data))

    # d) depth state and sampler bias on main-scene draws
    f.write("== scene draws\n")
    n = 0
    biases = {}
    for a in acts:
        if not (a.flags & rd.ActionFlags.Drawcall) or not (a.flags & rd.ActionFlags.Indexed):
            continue
        n += 1
        if n % 40:
            continue
        ctl.SetFrameEvent(a.eventId, False)
        d11 = ctl.GetD3D11PipelineState()
        p = ctl.GetPipelineState()
        ds = d11.outputMerger.depthStencilState
        dt = p.GetDepthTarget()
        for u in p.GetSamplers(S.Pixel, True):
            biases[round(u.sampler.mipBias, 3)] = biases.get(round(u.sampler.mipBias, 3), 0) + 1
        f.write("%d depth %s func %s write %s DS %s PS %s\n" % (a.eventId, ds.depthEnable, ds.depthFunction, ds.depthWrites,
                                                         tdesc(dt.resource) if int(dt.resource) else "-",
                                                         shname(p.GetShaderReflection(S.Pixel))))
    f.write("== sampler mip bias counts %s\n" % biases)
    ctl.Shutdown()
    cap.Shutdown()


with open(OUT, "w", encoding="utf-8") as f:
    try:
        main(f)
    except Exception:
        f.write(traceback.format_exc())
    f.write("DONE\n")
os._exit(0)
