"""Dump the header, certificate, sections, library versions and kernel imports of an XBE.

Usage: xbeinfo.py <default.xbe>
"""
import struct
import sys
import time

ENTRY_KEYS = {"retail": 0xA8FC57AB, "debug": 0x94859D4B}
THUNK_KEYS = {"retail": 0x5B6D40B6, "debug": 0xEFB1F152}
SECTION_FLAGS = [(1, "W"), (2, "PRELOAD"), (4, "X"), (8, "INSERTED_FILE"),
                 (0x10, "HEAD_RO"), (0x20, "TAIL_RO")]


def main(path):
    d = open(path, "rb").read()
    if d[:4] != b"XBEH":
        raise SystemExit("not an XBE")
    u32 = lambda o: struct.unpack_from("<I", d, o)[0]
    base = u32(0x104)
    f = lambda va: va - base  # header-relative VA -> file offset

    def cstr(off, wide=False):
        if wide:
            end = off
            while d[end:end + 2] != b"\0\0":
                end += 2
            return d[off:end].decode("utf-16le", "replace")
        return d[off:d.index(b"\0", off)].decode("latin-1")

    print(f"file size        {len(d):,}")
    print(f"base address     {base:#010x}")
    print(f"size of headers  {u32(0x108):#x}")
    print(f"size of image    {u32(0x10C):#x}")
    print(f"timestamp        {time.strftime('%Y-%m-%d %H:%M:%S', time.gmtime(u32(0x114)))} UTC")
    nsec, sec_va = u32(0x11C), u32(0x120)
    init_flags = u32(0x124)
    entry_x, thunk_x = u32(0x128), u32(0x158)
    image_end = base + u32(0x10C)
    kind = next((k for k, key in ENTRY_KEYS.items() if base <= entry_x ^ key < image_end), "retail")
    entry, thunk = entry_x ^ ENTRY_KEYS[kind], thunk_x ^ THUNK_KEYS[kind]
    print(f"build kind       {kind}")
    print(f"entry point      {entry:#010x}")
    print(f"kernel thunk     {thunk:#010x}")
    print(f"init flags       {init_flags:#x}")
    print(f"PE stack commit  {u32(0x130):#x}  heap reserve {u32(0x134):#x}")
    dbg = u32(0x14C)
    if dbg:
        print(f"debug path       {cstr(f(dbg))}")

    cert = f(u32(0x118))
    tls = u32(0x12C)
    print(f"TLS directory    {tls:#010x}")
    title_id = struct.unpack_from("<I", d, cert + 8)[0]
    title = d[cert + 0xC: cert + 0xC + 80].decode("utf-16le", "replace").rstrip("\0")
    region = struct.unpack_from("<I", d, cert + 0xA0)[0]
    version = struct.unpack_from("<I", d, cert + 0xAC)[0]
    print(f"title            {title!r}")
    print(f"title id         {title_id:08X} ({chr(title_id >> 24)}{chr((title_id >> 16) & 255)}-{title_id & 0xFFFF:03d})")
    print(f"region flags     {region:#x}   cert version {version:#x}")

    print("\nsections:")
    print(f"  {'name':<12} {'vaddr':>10} {'vsize':>9} {'raw off':>9} {'raw size':>9}  flags")
    for i in range(nsec):
        o = f(sec_va) + i * 0x38
        flags, va, vsz, raw, rsz, name_va = struct.unpack_from("<6I", d, o)
        fl = "|".join(n for b, n in SECTION_FLAGS if flags & b)
        print(f"  {cstr(f(name_va)):<12} {va:#010x} {vsz:#9x} {raw:#9x} {rsz:#9x}  {fl}")

    nlib, lib_va = u32(0x160), u32(0x164)
    print("\nlibraries:")
    for i in range(nlib):
        o = f(lib_va) + i * 0x10
        name = d[o:o + 8].rstrip(b"\0").decode("latin-1")
        major, minor, build, flags = struct.unpack_from("<4H", d, o + 8)
        print(f"  {name:<10} {major}.{minor}.{build}  qfe={flags & 0x1FFF} approved={(flags >> 13) & 3} debug={flags >> 15}")

    # kernel thunk table: VA inside some section
    def va2off(va):
        for i in range(nsec):
            o = f(sec_va) + i * 0x38
            _fl, sva, vsz, raw, rsz, _n = struct.unpack_from("<6I", d, o)
            if sva <= va < sva + rsz:
                return raw + (va - sva)
        return None

    o = va2off(thunk)
    ords = []
    while o is not None:
        v = u32(o)
        if v == 0:
            break
        ords.append(v & 0x1FF)
        o += 4
    print(f"\nkernel imports: {len(ords)} ordinals")
    print("  " + " ".join(str(x) for x in sorted(ords)))


if __name__ == "__main__":
    main(sys.argv[1])
