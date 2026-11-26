"""Disassemble DXBC blobs with the system d3dcompiler_47.dll (D3DDisassemble).
Usage: py -3.12 disasm.py file.dxbc [...]   -> writes file.asm next to each blob
"""
import ctypes, sys

d3dc = ctypes.WinDLL('d3dcompiler_47.dll')


def blob_bytes(p):
    vt = ctypes.cast(p, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
    get_ptr = ctypes.WINFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)(vt[3])
    get_size = ctypes.WINFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p)(vt[4])
    return ctypes.string_at(get_ptr(p), get_size(p))


for path in sys.argv[1:]:
    src = open(path, 'rb').read()
    out = ctypes.c_void_p()
    hr = d3dc.D3DDisassemble(src, len(src), 0, None, ctypes.byref(out))
    if hr != 0:
        print(path, 'hr=%08x' % (hr & 0xffffffff))
        continue
    text = blob_bytes(out).rstrip(b'\0').decode('ascii', 'replace')
    open(path[:-5] + '.asm', 'w').write(text)
    print(path, len(text))
