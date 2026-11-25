#!/usr/bin/env python3
"""Compares two builds of libspeedbreaker.so section by section (ELF64, little-endian): the one a phone built and ours.

    python3 compare_libs.py A.so B.so

Prints each section that differs (name, size, how many bytes differ). Two builds of the same code differ only in
.comment (the compilers' and linker's version strings) and .note.gnu.build-id (a hash of everything): the code and
data sections (.text, .rodata, .data, the symbol tables...) have to be the same byte for byte.
"""
import struct
import sys


def sections(path):
    data = open(path, "rb").read()
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        raise SystemExit(f"{path}: not a 64-bit little-endian ELF")
    shoff, = struct.unpack_from("<Q", data, 0x28)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x3A)
    hdrs = []
    for i in range(shnum):
        name, typ, flags, addr, off, size = struct.unpack_from("<IIQQQQ", data, shoff + i * shentsize)
        hdrs.append((name, typ, addr, off, size))
    stroff = hdrs[shstrndx][3]
    out = {}
    for name, typ, addr, off, size in hdrs:
        end = data.index(b"\0", stroff + name)
        n = data[stroff + name:end].decode()
        body = b"" if typ == 8 else data[off:off + size]  # (SHT_NOBITS: .bss has no bytes in the file)
        out[n] = (addr, size, body)
    return data, out


def main():
    a, b = sys.argv[1], sys.argv[2]
    da, sa = sections(a)
    db, sb = sections(b)
    print(f"{a}: {len(da)} bytes; {b}: {len(db)} bytes")
    same = True
    for n in sorted(set(sa) | set(sb), key=lambda k: (sa.get(k, sb.get(k))[0], k)):
        if n not in sa or n not in sb:
            print(f"  {n}: only in {'A' if n in sa else 'B'}")
            same = False
            continue
        (aa, za, ba), (ab, zb, bb) = sa[n], sb[n]
        if aa != ab or za != zb:
            print(f"  {n}: at {aa:#x} size {za} / at {ab:#x} size {zb}")
            same = False
        elif ba != bb:
            diff = sum(1 for x, y in zip(ba, bb) if x != y)
            expected = n in (".comment", ".note.gnu.build-id")
            if n == ".symtab":  # (only the mapping symbols inside .comment, whose strings the linkers order differently)
                names = list(sa)  # (in the section headers' order: the index a symbol's st_shndx names)
                ci = names.index(".comment") if ".comment" in names else -1
                other = 0
                for k in range(0, len(ba), 24):
                    ea, eb = ba[k:k + 24], bb[k:k + 24]
                    if ea != eb and not (struct.unpack_from("<H", ea, 6)[0] == ci == struct.unpack_from("<H", eb, 6)[0]):
                        other += 1
                expected = other == 0
                print(f"  .symtab: {other} symbols differ outside .comment")
            print(f"  {n}: {za} bytes, {diff} differ{' (expected: versions/hash)' if expected else ''}")
            same = same and expected
    print("the same code and data" if same else "DIFFERENT")
    return 0 if same else 1


if __name__ == "__main__":
    sys.exit(main())
