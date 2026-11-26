"""At the TAA draw, prints the vertical field of view of ViewProj and PrevViewProj (float4 rows 29..36) in the buffer
still bound to VS cb0, in both matrix layouts, then the same rows of PS cb0 for comparison. RD_ALL=1 also searches
every bound constant buffer for perspective matrices. Inputs: RD_CAP, RD_OUT, RD_SUMS (the checksum tsv from
bundle_sums.py)."""
import math, os, struct, traceback
import renderdoc as rd

CAP = os.environ["RD_CAP"]
OUT = os.environ["RD_OUT"]
SUMS = os.environ["RD_SUMS"]
S = rd.ShaderStage

taa = {l.split("\t")[0] for l in open(SUMS) if l.rstrip("\n").split("\t")[2] == "taaresolve"}


def norm3(v):
    return math.sqrt(v[0] ** 2 + v[1] ** 2 + v[2] ** 2)


def fov(m, aspect, cols):
    get = (lambda i: [m[j * 4 + i] for j in range(4)]) if cols else (lambda i: m[i * 4:i * 4 + 4])
    sx, sy, sw = norm3(get(0)), norm3(get(1)), norm3(get(3))
    if sy == 0:
        return None
    return math.degrees(2 * math.atan(sw / sy)), (sx / sy) * aspect


def main(f):
    cap = rd.OpenCaptureFile()
    cap.OpenFile(CAP, "", None)
    st, ctl = cap.OpenCapture(rd.ReplayOptions(), None)
    acts = []

    def walk(lst):
        for a in lst:
            acts.append(a)
            walk(a.children)
    walk(ctl.GetRootActions())
    for a in acts:
        if not (a.flags & rd.ActionFlags.Drawcall):
            continue
        ctl.SetFrameEvent(a.eventId, False)
        p = ctl.GetPipelineState()
        sh = p.GetShaderReflection(S.Pixel)
        if sh is None or bytes(sh.rawBytes[4:20]).hex() not in taa:
            continue
        tgt = [t for t in p.GetOutputTargets() if int(t.resource)]
        tex = {int(t.resourceId): t for t in ctl.GetTextures()}
        t = tex[int(tgt[0].resource)]
        aspect = t.width / t.height
        for u in p.GetConstantBlocks(S.Pixel, True):
            if u.access.index != 0:
                continue
            d = u.descriptor
            f.write("taa at %d, target %dx%d\n" % (a.eventId, t.width, t.height))
            # the buffer last bound to VS cb0 before this draw (the full-screen VS does not declare it)
            sf = ctl.GetStructuredFile()
            vs_cb0 = None
            for b in acts:
                if b.eventId > a.eventId:
                    break
                for e in b.events:
                    c = sf.chunks[e.chunkIndex]
                    if c.name.endswith("VSSetConstantBuffers"):
                        kids = {c.GetChild(i).name: c.GetChild(i) for i in range(c.NumChildren())}
                        if kids["StartSlot"].AsInt() == 0:
                            vs_cb0 = kids["ppConstantBuffers"].GetChild(0).AsResourceId()
            vraw = ctl.GetBufferData(vs_cb0, 29 * 16, 8 * 16) if vs_cb0 is not None else b""
            if len(vraw) == 128:
                vm = struct.unpack("<32f", vraw)
                for name, mm in (("VS cb0 R%d ViewProj" % int(vs_cb0), vm[:16]), ("VS cb0 PrevViewProj", vm[16:])):
                    for cols in (False, True):
                        res = fov(mm, aspect, cols)
                        if res:
                            f.write("  %s as %s: fov %.3f deg, aspect check %.4f\n" % (name, "columns" if cols else "rows", res[0], res[1]))
            if os.environ.get("RD_ALL"):
                for stage in (S.Vertex, S.Pixel):
                    for b in p.GetConstantBlocks(stage, False):
                        if not int(b.descriptor.resource):
                            continue
                        bd = b.descriptor
                        raw = ctl.GetBufferData(bd.resource, bd.byteOffset, min(bd.byteSize or 4096, 4096))
                        n = len(raw) // 16
                        g = struct.unpack("<%df" % (n * 4), raw[:n * 16])
                        for base in range(0, n - 3):
                            mm = g[base * 4:base * 4 + 16]
                            for cols in (False, True):
                                res = fov(mm, aspect, cols)
                                if res and 5 < res[0] < 150 and abs(res[1] - 1) < 0.05:
                                    f.write("  %s cb%d R%d [%d] as %s: fov %.3f deg, aspect check %.4f\n" % (
                                        stage, b.access.index, int(bd.resource), base, "columns" if cols else "rows", res[0], res[1]))
                g = struct.unpack("<396f", ctl.GetBufferData(d.resource, d.byteOffset, 99 * 16))
                for i in range(99):
                    f.write("  [%2d] %s\n" % (i, " ".join("%12.6g" % x for x in g[i * 4:i * 4 + 4])))
                for base in range(0, 96):
                    mm = g[base * 4:base * 4 + 16]
                    for cols in (False, True):
                        res = fov(mm, aspect, cols)
                        if res and 5 < res[0] < 150 and abs(res[1] - 1) < 0.05:
                            f.write("  matrix at [%d] as %s: fov %.3f deg, aspect check %.4f\n" % (base, "columns" if cols else "rows", res[0], res[1]))
            raw = ctl.GetBufferData(d.resource, d.byteOffset + 29 * 16, 8 * 16)
            m = struct.unpack("<32f", raw)
            for name, mm in (("ViewProj", m[:16]), ("PrevViewProj", m[16:])):
                f.write("  %s\n" % name)
                for r in range(4):
                    f.write("    %s\n" % " ".join("%12.6f" % x for x in mm[r * 4:r * 4 + 4]))
                for cols in (False, True):
                    res = fov(mm, aspect, cols)
                    f.write("    as %s: fov %.3f deg, (sx/sy)*aspect %.4f\n" % ("columns" if cols else "rows", res[0], res[1]) if res else "    none\n")
        return


with open(OUT, "w") as f:
    try:
        main(f)
    except Exception:
        f.write(traceback.format_exc())
    f.write("DONE\n")
os._exit(0)
