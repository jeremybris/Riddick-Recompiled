import struct, sys
d = open(sys.argv[1], 'rb').read()
so, ss = 0xC0, 0x74C4
oo, osz, on = struct.unpack_from('<III', d, 0x80)
no, nsz, nn = struct.unpack_from('<III', d, 0xB0)
print(hex(oo), hex(osz), on, hex(no), hex(nsz), nn)
offs = struct.unpack_from('<%dI' % on, d, oo)
print(offs[:12])
def S(i):
    o = so + offs[i]
    e = d.index(b'\0', o + 2)
    return d[o:o+2].hex(), d[o+2:e].decode('latin1')
for i in range(12): print(i, S(i))
for i in range(24): print(i, d[no + i*8: no + i*8 + 8].hex(), struct.unpack_from('<HHHH', d, no + i*8))
