"""Minimal Xbox disc image (XDVDFS) lister / extractor.

Usage:
  xiso.py list    <iso>
  xiso.py extract <iso> <outdir> [name-filter-substring ...]

Handles both bare XISO images (filesystem at offset 0) and full Redump
images (game partition at 0x18300000 / 0xFD90000 / 0x2080000).
"""
import os
import struct
import sys

SECTOR = 2048
MAGIC = b"MICROSOFT*XBOX*MEDIA"
PARTITION_OFFSETS = (0, 0x18300000, 0xFD90000, 0x2080000)


def find_partition(f):
    for base in PARTITION_OFFSETS:
        f.seek(base + 32 * SECTOR)
        if f.read(20) == MAGIC:
            return base
    raise SystemExit("not an Xbox disc image (no XDVDFS volume descriptor found)")


def walk(f, base, dir_sector, dir_size, prefix=""):
    """Yield (path, sector, size, is_dir) for every entry under a directory."""
    if dir_size == 0:
        return
    f.seek(base + dir_sector * SECTOR)
    table = f.read(dir_size)
    stack = [0]
    seen = set()
    while stack:
        off = stack.pop()
        if off in seen or off + 14 > len(table):
            continue
        seen.add(off)
        left, right, sector, size, attrs, nlen = struct.unpack_from("<HHIIBB", table, off)
        if left == 0xFFFF:
            continue
        name = table[off + 14: off + 14 + nlen].decode("latin-1")
        if right:
            stack.append(right * 4)
        if left:
            stack.append(left * 4)
        is_dir = bool(attrs & 0x10)
        path = prefix + name
        yield path, sector, size, is_dir
        if is_dir:
            yield from walk(f, base, sector, size, path + "/")


def entries(f):
    base = find_partition(f)
    f.seek(base + 32 * SECTOR + 20)
    root_sector, root_size = struct.unpack("<II", f.read(8))
    return base, sorted(walk(f, base, root_sector, root_size), key=lambda e: e[0].lower())


def main(argv):
    if len(argv) < 3 or argv[1] not in ("list", "extract"):
        raise SystemExit(__doc__)
    with open(argv[2], "rb") as f:
        base, ents = entries(f)
        if argv[1] == "list":
            total = 0
            for path, _sector, size, is_dir in ents:
                if is_dir:
                    print(f"{'<DIR>':>12}  {path}/")
                else:
                    total += size
                    print(f"{size:>12}  {path}")
            print(f"-- {sum(1 for e in ents if not e[3])} files, {total:,} bytes")
            return
        if len(argv) < 4:
            raise SystemExit(__doc__)
        out = argv[3]
        filters = [s.lower() for s in argv[4:]]
        for path, sector, size, is_dir in ents:
            if is_dir:
                continue
            if filters and not any(s in path.lower() for s in filters):
                continue
            dest = os.path.join(out, *path.split("/"))
            os.makedirs(os.path.dirname(dest) or ".", exist_ok=True)
            f.seek(base + sector * SECTOR)
            remaining = size
            with open(dest, "wb") as o:
                while remaining:
                    chunk = f.read(min(remaining, 4 << 20))
                    if not chunk:
                        raise SystemExit(f"short read in {path}")
                    o.write(chunk)
                    remaining -= len(chunk)
            print(f"{size:>12}  {path}")


if __name__ == "__main__":
    main(sys.argv)
