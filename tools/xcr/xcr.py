# Starbreeze compiled registry (.xcr): read into a tree, write back.
# node: u16 children << 4 | low bits, u16 name string, u16 value string, u16 first child; strings: u16 tag, text, 0, padded to even
import struct, sys

class Node:
    def __init__(s, name, value, low=0, kids=None):
        s.name, s.value, s.low, s.kids = name, value, low, kids or []
    def find(s, name, value=None):
        return [k for k in s.kids if k.name.upper() == name.upper() and (value is None or k.value.upper() == value.upper())]
    def get(s, name, default=None):
        f = s.find(name)
        return f[0].value if f else default

def read(path):
    d = open(path, 'rb').read()
    so = struct.unpack_from('<I', d, 0x50)[0]
    oo, osz, on = struct.unpack_from('<III', d, 0x80)
    no, nsz, nn = struct.unpack_from('<III', d, 0xB0)
    offs = struct.unpack_from('<%dI' % on, d, oo)
    strs = []
    for o in offs:
        o += so
        e = d.index(b'\0', o + 2)
        strs.append((struct.unpack_from('<H', d, o)[0], d[o + 2:e].decode('latin1')))
    raw = [struct.unpack_from('<HHHH', d, no + i * 8) for i in range(nn)]
    def build(i):
        f, n, v, c = raw[i]
        return Node(strs[n][1], strs[v][1], f & 15, [build(c + k) for k in range(f >> 4)])
    return build(0), d, strs, raw

def dump(n, depth=0, out=sys.stdout):
    out.write('%s%s = %r%s\n' % ('  ' * depth, n.name, n.value, ' [%d]' % n.low if n.low else ''))
    for k in n.kids: dump(k, depth + 1, out)

if __name__ == '__main__':
    root, d, strs, raw = read(sys.argv[1])
    print('tags', sorted(set(t for t, _ in strs)), 'lows', sorted(set(f & 15 for f, *_ in raw)), file=sys.stderr)
    dump(root)
