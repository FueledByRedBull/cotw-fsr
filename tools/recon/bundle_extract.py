"""List / extract shaders from theHunter COTW Shaders_F.shader_bundle (ADF v4, ShaderLibrary).

Layout (instance base = 0x78):
  ShaderLibrary { Name ptr, BuildTime ptr, VS, FS, CS, GS, HS, DS arrays }
  array = u32 offset, u32 type, u64 count
  Shader record (0x28) = u64 NameHash, ptr Name, u64 DataHash, u32 data offset, u32 type, u64 size
Usage: py -3.12 bundle_extract.py <bundle> <outdir> [name-regex]
"""
import os, re, struct, sys

data = open(sys.argv[1], 'rb').read()
out = sys.argv[2]
pat = re.compile(sys.argv[3]) if len(sys.argv) > 3 else None
# instance table entry: hash, typehash, offset, size
inst_tab = struct.unpack_from('<I', data, 0x0C)[0]
_, _, base, size = struct.unpack_from('<IIII', data, inst_tab)


def cstr(off):
    end = data.index(b'\0', off)
    return data[off:end].decode('ascii', 'replace')


kinds = ['vs', 'ps', 'cs', 'gs', 'hs', 'ds']
os.makedirs(out, exist_ok=True)
listing = []
for i, k in enumerate(kinds):
    aoff, _, cnt = struct.unpack_from('<IIQ', data, base + 0x10 + i * 0x10)
    for j in range(cnt):
        r = base + aoff + j * 0x28
        noff = struct.unpack_from('<I', data, r + 8)[0]
        doff, _, dsz = struct.unpack_from('<IIQ', data, r + 0x18)
        name = cstr(base + noff)
        blob = data[base + doff: base + doff + dsz]
        assert blob[:4] == b'DXBC', (k, name)
        listing.append('%s\t%s\t%d' % (k, name, dsz))
        if pat and pat.search(name):
            open(os.path.join(out, '%s_%s.dxbc' % (name, k)), 'wb').write(blob)
open(os.path.join(out, 'shader_list.tsv'), 'w').write('\n'.join(listing) + '\n')
print(len(listing), 'shaders')
