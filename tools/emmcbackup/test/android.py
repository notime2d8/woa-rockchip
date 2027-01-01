#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Made-up Rockchip Android eMMCs for android.sh.
  make <file> <seed> [changed|unsigned|backup|unknown|moved|slots|scratch|keepmost|keeptoomuch]   a disk
  saved <disk> <unpacked copy>             the copy leaves out what it must, and nothing else
  restored <before> <after> <unpacked>     the target got the copy and kept its own"""
import hashlib, random, struct, sys, zlib
MB = 1 << 20
SIZE = 96 * MB
BIG = 160 * MB
PARTS = [("security", 4, "keep"), ("uboot", 4, "save"), ("misc", 4, "misc"), ("dtbo", 1, "save"), ("vbmeta", 1, "save"),
         ("boot", 12, "save"), ("recovery", 9, "save"), ("backup", 2, "save"), ("cache", 3, "wipe"), ("metadata", 2, "wipe"),
         ("frp", 1, "keep"), ("baseparameter", 1, "save"), ("super", 20, "save"), ("userdata", 0, "wipe")]


def layout(kind=""):
    SIZE = BIG if kind.startswith("keep") else globals()["SIZE"]
    at, out = 8 * MB, []
    for name, size, what in PARTS:
        if kind == "moved" and name == "frp":
            at += MB
        if kind == "unknown" and name == "cache":
            name = "photos"
        if kind == "slots" and name == "boot":
            name = "boot_a"
        size = size * MB if size else SIZE - 64 * 512 - at
        if name == "security" and kind in ("keepmost", "keeptoomuch"):      # with frp and the vendor storage 64 MB, and one sector more
            size = 63 * MB - 512 * 512 + (512 if kind == "keeptoomuch" else 0)
        out.append((name, at, size, what))
        at += size
    return [("vendor storage", 7168 * 512, 512 * 512, "keep")] + out


def noise(r, n):
    return r.randbytes(n // 2) + bytes([r.randrange(1, 256)]) * (n - n // 2)


def descriptor(name, image, salt):
    body = struct.pack(">Q32sIIII60x", len(image), b"sha256", len(name), len(salt), 32, 0) + name.encode() + salt + hashlib.sha256(salt + image).digest()
    body += bytes(-len(body) % 8)
    return struct.pack(">QQ", 2, len(body)) + body


def chain(name):
    body = struct.pack(">IIII60x", 1, len(name), 0, 0) + name.encode()
    body += bytes(-len(body) % 8)
    return struct.pack(">QQ", 4, len(body)) + body


def vbmeta(descriptors, algorithm=1, flags=0):
    aux = b"".join(descriptors)
    aux += bytes(-len(aux) % 64)
    h = struct.pack(">4sIIQQIQQQQQQQQQQQII", b"AVB0", 1, 0, 64, len(aux), algorithm, 0, 32, 32, 0, 0, 0, 0, 0, 0, len(aux), 0, flags, 0)
    return h + bytes(256 - len(h)) + bytes(64) + aux


def make(path, seed, kind=""):
    SIZE = BIG if kind.startswith("keep") else globals()["SIZE"]
    r = random.Random(int(seed))
    d = bytearray(SIZE)
    d[64 * 512:3 * MB] = noise(r, 3 * MB - 64 * 512)
    d[446:512] = bytes([0, 0, 2, 0, 0xee, 255, 255, 255]) + struct.pack("<II", 1, SIZE // 512 - 1) + bytes(48) + b"\x55\xaa"
    d[0x3F8000:0x3F8000 + 40] = b"serial#=ABC123 cpuid#=0011223344556677  "    # U-Boot's settings
    d[SIZE - 60 * 512:SIZE - 60 * 512 + 9] = b"leftovers"
    parts = {n: (a, s) for n, a, s, _ in layout(kind)}
    for name, (at, size) in parts.items():
        if name == "backup" and kind != "backup":
            continue
        n = min(size, 9 * MB)
        d[at:at + n] = noise(r, n)
    at = parts["super"][0]
    names = [b"system", b"vendor"] + ([b"scratch"] if kind == "scratch" else [])
    d[at:at + 12288 + 4 * 65536] = bytes(12288 + 4 * 65536)
    d[at + 4096:at + 4096 + 52] = struct.pack("<II32sIII", 0x616c4467, 52, b"", 65536, 2, 4096)
    for slot in (0, 2):
        table = b"".join(n.ljust(36, b"\0") + bytes(16) for n in names)
        head = struct.pack("<IHHI32sI32sIII", 0x414c5030, 10, 0, 128, b"", len(table), b"", 0, len(names), 52)
        d[at + 12288 + slot * 65536:at + 12288 + slot * 65536 + 128 + len(table)] = head.ljust(128, b"\0") + table
    if "boot" in parts:
        b, bs = parts["boot"]
        rec, rs = parts["recovery"]
        v = parts["vbmeta"][0]
        n = 5 * MB + 4096
        own = vbmeta([descriptor("recovery", bytes(d[rec:rec + 3 * MB]), b"salt2")])
        d[rec + 3 * MB:rec + 3 * MB + len(own)] = own
        d[rec + rs - 64:rec + rs] = struct.pack(">4sIIQQQ28x", b"AVBf", 1, 0, 3 * MB, 3 * MB, len(own))
        m = vbmeta([descriptor("boot", bytes(d[b:b + n]), b"some salt"), chain("recovery")], 0 if kind == "unsigned" else 1)
        d[v:v + MB] = m + bytes(MB - len(m))
        if kind == "changed":
            d[rec + 2 * MB] ^= 1
    entries = b""
    for i, (name, at, size, _) in enumerate(layout(kind)[1:]):
        entries += r.randbytes(16) + r.randbytes(16) + struct.pack("<QQQ", at // 512, (at + size) // 512 - 1, 0) + name.encode("utf-16le").ljust(72, b"\0")
    entries = entries.ljust(128 * 128, b"\0")
    last, guid = SIZE // 512 - 1, r.randbytes(16)
    for me, other, table in ((1, last, 2), (last, 1, last - 32)):
        h = struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, 0, 0, me, other, 34, last - 33, guid, table, 128, 128, zlib.crc32(entries))
        h = h[:16] + struct.pack("<I", zlib.crc32(h)) + h[20:]
        d[me * 512:me * 512 + 92] = h
        d[table * 512:table * 512 + len(entries)] = entries
    open(path, "wb").write(d)


def command(size):
    m = bytearray(size)
    for at in (0, 0x4000):
        m[at:at + 13] = b"boot-recovery"
        m[at + 0x40:at + 0x40 + 21] = b"recovery\n--wipe_data\n"
    return m


def expect(ok, what):
    if not ok:
        sys.exit("wrong: " + what)


def ids(d, at):
    """The disk's and partitions' IDs of the table whose header is at; checks its sums and blanks them."""
    h = bytearray(d[at:at + 92])
    table = struct.unpack_from("<Q", h, 72)[0] * 512
    crc, = struct.unpack_from("<I", h, 16)
    h[16:20] = bytes(4)
    expect(zlib.crc32(h) == crc and zlib.crc32(d[table:table + 16384]) == struct.unpack_from("<I", h, 88)[0], "sums of the table")
    found = [bytes(h[56:72])] + [bytes(d[i + 16:i + 32]) for i in range(table, table + 16384, 128) if any(d[i:i + 16])]
    d[at + 16:at + 20] = d[at + 88:at + 92] = bytes(4)
    d[at + 56:at + 72] = bytes(16)
    for i in range(table, table + 16384, 128):
        d[i + 16:i + 32] = bytes(16)
    return found


def saved(disk, copy):
    d, c = bytearray(open(disk, "rb").read()), bytearray(open(copy, "rb").read())
    old, new = [ids(d, 512), ids(d, SIZE - 512)], [ids(c, 512), ids(c, SIZE - 512)]
    expect(old[0] == old[1] and new[0] == new[1] and not set(old[0]) & set(new[0]) and len(set(new[0])) == len(old[0]), "new IDs")
    known = [(0, 7168 * 512)] + [(at, at + size) for _, at, size, _ in layout()] + [(SIZE - 33 * 512, SIZE)]
    for (_, end), (start, _) in zip(known, known[1:]):      # between the partitions: nothing
        if end < start:
            d[end:start] = bytes(start - end)
    expect(b"serial#" not in c and b"leftovers" not in c, "what is between the partitions")
    for name, at, size, what in layout():
        if what != "save":
            d[at:at + size] = command(size) if what == "misc" else bytes(size)
            expect(c[at:at + size] == d[at:at + size], name)
    expect(d == c, "the rest")


def restored(before, after, copy):
    b, a, c = open(before, "rb").read(), open(after, "rb").read(), bytearray(open(copy, "rb").read())
    for name, at, size, what in layout():
        if what == "keep":
            expect(any(b[at:at + size]) and a[at:at + size] == b[at:at + size], name)
            c[at:at + size] = b[at:at + size]
    expect(a == c, "the rest")


globals()[sys.argv[1]](*sys.argv[2:])
print("right")
