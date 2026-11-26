"""Velocity and depth stats from raw dumps. usage: vel.py <vel R16G16_FLOAT raw> <depth D32S8 raw> <w> <h>"""
import sys
import numpy as np

w, h = int(sys.argv[3]), int(sys.argv[4])
v = np.fromfile(sys.argv[1], dtype=np.float16).astype(np.float32).reshape(h, w, 2)
d = np.fromfile(sys.argv[2], dtype=np.float32).reshape(h, w, 2)[..., 0]
px = v * np.array([w, h], dtype=np.float32)
print('depth min %.6g max %.6g  sky(d==0) %.3f%%' % (d.min(), d.max(), 100 * (d == 0).mean()))
sentinel = np.abs(v[..., 0] + v[..., 1]) >= 2
print('sentinel pixels %.3f%%' % (100 * sentinel.mean()))
ok = ~sentinel
for name, m in (('all', ok), ('sky', ok & (d == 0)), ('near d>0.001', ok & (d > 0.001)), ('far 0<d<1e-4', ok & (d > 0) & (d < 1e-4))):
    if m.sum() == 0:
        print(name, 'none'); continue
    p = px[m]
    print('%-14s n=%8d  vel px median (%.4f, %.4f)  p5 (%.4f, %.4f)  p95 (%.4f, %.4f)' % (
        name, m.sum(), *np.median(p, 0), *np.percentile(p, 5, 0), *np.percentile(p, 95, 0)))
vals, counts = np.unique(np.round(px[ok], 3), axis=0, return_counts=True)
top = np.argsort(-counts)[:8]
print('most common px values:', [(tuple(vals[i]), int(counts[i])) for i in top])
