"""Finds perspective matrices with the render target's aspect in the vertex-shader constants of the frame's draws.
Prints where they are (event, slot, buffer, register) and the vertical field of view. Inputs: RD_CAP, RD_OUT."""
import math, os, struct, traceback
import renderdoc as rd

CAP = os.environ["RD_CAP"]
OUT = os.environ["RD_OUT"]
S = rd.ShaderStage


def norm3(v):
    return math.sqrt(v[0] ** 2 + v[1] ** 2 + v[2] ** 2)


def fov(m, aspect, cols):
    get = (lambda i: [m[j * 4 + i] for j in range(4)]) if cols else (lambda i: m[i * 4:i * 4 + 4])
    sx, sy, sw = norm3(get(0)), norm3(get(1)), norm3(get(3))
    if sy == 0 or sw == 0:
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
    aspect = 1715.0 / 964.0
    seen = set()
    hits = 0
    draws = [a for a in acts if a.flags & rd.ActionFlags.Drawcall]
    for a in draws[:: max(1, len(draws) // 400)]:
        ctl.SetFrameEvent(a.eventId, False)
        p = ctl.GetPipelineState()
        for b in p.GetConstantBlocks(S.Vertex, False):
            bd = b.descriptor
            if not int(bd.resource):
                continue
            raw = ctl.GetBufferData(bd.resource, bd.byteOffset, min(bd.byteSize or 4096, 4096))
            n = len(raw) // 16
            g = struct.unpack("<%df" % (n * 4), raw[:n * 16])
            for base in range(0, n - 3):
                mm = g[base * 4:base * 4 + 16]
                for cols in (False, True):
                    res = fov(mm, aspect, cols)
                    if res and 5 < res[0] < 150 and abs(res[1] - 1) < 0.03:
                        key = (b.access.index, int(bd.resource), base, cols, round(res[0], 2))
                        if key in seen:
                            continue
                        seen.add(key)
                        hits += 1
                        f.write("eid %d VS cb%d R%d size %d [%d] as %s: fov %.3f deg, aspect check %.4f\n" % (
                            a.eventId, b.access.index, int(bd.resource), bd.byteSize, base,
                            "columns" if cols else "rows", res[0], res[1]))
                        if hits > 40:
                            return


with open(OUT, "w") as f:
    try:
        main(f)
    except Exception:
        f.write(traceback.format_exc())
    f.write("DONE\n")
os._exit(0)
