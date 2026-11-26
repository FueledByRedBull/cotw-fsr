"""Find RIP-relative references (disp32 ending an instruction) to target VAs in .text,
and map each to its containing function via .pdata.
Usage: py -3.12 xref.py exe  <hexVA|"str:Literal"> [...]
"str:X" resolves every exact NUL-terminated occurrence of X in the image.
"""
import bisect, sys
import numpy as np
import pefile

pe = pefile.PE(sys.argv[1], fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
img = pe.get_memory_mapped_image()
text = next(s for s in pe.sections if s.Name.rstrip(b'\0') == b'.text')
t0 = text.VirtualAddress
tb = np.frombuffer(img[t0:t0 + text.Misc_VirtualSize], dtype=np.uint8)

# .pdata function starts
pd = next(s for s in pe.sections if s.Name.rstrip(b'\0') == b'.pdata')
arr = np.frombuffer(img[pd.VirtualAddress:pd.VirtualAddress + pd.Misc_VirtualSize], dtype='<u4')
arr = arr[: len(arr) // 3 * 3].reshape(-1, 3)
arr = arr[arr[:, 0] != 0]
starts_l = np.sort(arr[:, 0]).tolist()

# disp32 at every offset
n = len(tb) - 4
disp = (tb[0:n].astype(np.int64) | (tb[1:n + 1].astype(np.int64) << 8) |
        (tb[2:n + 2].astype(np.int64) << 16) | (tb[3:n + 3].astype(np.int64) << 24))
disp = np.where(disp >= 2**31, disp - 2**32, disp)
rva_next = np.arange(n, dtype=np.int64) + t0 + 4
tgt_all = rva_next + disp


def func_of(rva):
    i = bisect.bisect_right(starts_l, rva) - 1
    return starts_l[i] if i >= 0 else None


targets = []
for a in sys.argv[2:]:
    if a.startswith('str:'):
        s = a[4:].encode() + b'\0'
        p = 0
        while True:
            p = img.find(s, p)
            if p < 0:
                break
            if p == 0 or img[p - 1] == 0:
                targets.append((a, p))
            p += 1
    else:
        targets.append((a, int(a, 16) - base))

for name, rva in targets:
    # allow imm8/imm32 after disp: check +0, +1, +4 trailing bytes
    hits = set()
    for extra in (0, 1, 4):
        idx = np.nonzero(tgt_all + extra == rva)[0]
        hits.update(int(i) for i in idx)
    print('%s @ %x: %d refs' % (name, base + rva, len(hits)))
    for i in sorted(hits):
        r = i + t0
        f = func_of(r)
        print('   ref %x  in func %x' % (base + r, base + f if f is not None else 0))
