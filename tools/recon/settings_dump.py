"""Decompress a COTW settings_adf copy (SAVE/COMP + zlib) and dump it.
Usage: py -3.12 settings_dump.py <copy of settings_adf>"""
import re, struct, sys, zlib

d = open(sys.argv[1], 'rb').read()
u = zlib.decompress(d[0x20:])
print('raw size', len(u))
print('strings', [m.group().decode() for m in re.finditer(rb'[\x20-\x7e]{4,}', u)][:60])
for i in range(0, min(len(u), 0x100), 16):
    print('%04x %s' % (i, u[i:i + 16].hex(' ')))
# Settings A[int32]: array header at instance+0 (offset u32, flags u32, count u64); instance at raw+0x75
# element index = setting enum index (EFirstSettingType = 0), same as the runtime int array
inst = 0x75
off, _, cnt = struct.unpack_from('<IIQ', u, inst)
print('array offset', hex(off), 'count', cnt)
vals = struct.unpack_from('<%di' % cnt, u, inst + off)
named = {50: 'EGraphicsAA', 167: 'EGraphicsFSRSetting', 197: 'EGraphicsTAASharpness',
         1: 'EGraphicsMotionBlur', 168: 'ESubtitleFontSize', 235: 'EDisplayFullscreenWidth'}
for k, v in named.items():
    if k < cnt:
        print(k, v, vals[k])
