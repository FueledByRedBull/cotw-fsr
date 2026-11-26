"""Print data at VAs: py -3.12 va.py exe s:<hexVA> (C string) | f:<hexVA>[:n] (floats) | q:<hexVA>[:n] (qwords) | d:<hexVA>[:n] (dwords)"""
import struct, sys
import pefile

pe = pefile.PE(sys.argv[1], fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
img = pe.get_memory_mapped_image()
for a in sys.argv[2:]:
    parts = a.split(':')
    kind, va = parts[0], int(parts[1], 16)
    n = int(parts[2]) if len(parts) > 2 else 1
    r = va - base
    if kind == 's':
        print(a, repr(img[r:img.index(b'\0', r)].decode('latin1')))
    elif kind == 'f':
        print(a, struct.unpack_from('<%df' % n, img, r))
    elif kind == 'q':
        print(a, [hex(x) for x in struct.unpack_from('<%dQ' % n, img, r)])
    elif kind == 'd':
        print(a, [hex(x) for x in struct.unpack_from('<%dI' % n, img, r)])
