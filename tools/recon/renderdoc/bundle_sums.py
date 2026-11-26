"""Map DXBC header checksum -> kind/name for every shader in the bundle."""
import struct, sys

data = open(sys.argv[1], 'rb').read()
inst_tab = struct.unpack_from('<I', data, 0x0C)[0]
_, _, base, size = struct.unpack_from('<IIII', data, inst_tab)


def cstr(off):
    return data[off:data.index(b'\0', off)].decode('ascii', 'replace')


with open(sys.argv[2], 'w') as f:
    for i, k in enumerate(['vs', 'ps', 'cs', 'gs', 'hs', 'ds']):
        aoff, _, cnt = struct.unpack_from('<IIQ', data, base + 0x10 + i * 0x10)
        for j in range(cnt):
            r = base + aoff + j * 0x28
            noff = struct.unpack_from('<I', data, r + 8)[0]
            doff, _, dsz = struct.unpack_from('<IIQ', data, r + 0x18)
            blob = data[base + doff: base + doff + dsz]
            f.write('%s\t%s\t%s\n' % (blob[4:20].hex(), k, cstr(base + noff)))
