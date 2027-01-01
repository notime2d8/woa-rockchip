#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""A small made-up Windows image: image.py <file> [odd|other|linux|big]"""
import random, struct, sys, uuid, zlib
name, kind = sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else ''
n = 45 << 20 if kind == 'odd' else 96 << 20 if kind == 'big' else 48 << 20
r, d = random.Random(3), bytearray(n)
d[64 * 512:3 << 20] = b'RKNS' + r.randbytes((3 << 20) - 64 * 512 - 4)
d[20 << 20:30 << 20] = r.randbytes(10 << 20)
d[30 << 20:33 << 20] = b'packs well ' * 285975 + b'!' * 3
d[(9 << 20) + 512 * 77:(9 << 20) + 512 * 77 + 80] = (b'Another' if kind == 'other' else b'Indiedroid Nova') .ljust(0) + b' Windows TEST image\r\nWindows: x'.ljust(80 - (7 if kind == 'other' else 15))
esp, data = 'C12A7328-F81F-11D2-BA4B-00A0C93EC93B', 'EBD0A0A2-B9E5-4433-87C0-68B6B72699C7'
e = b''
parts = ((data, 8 << 20, 16 << 20, 'NOVA'), (esp, 16 << 20, 20 << 20, 'Nova EFI'), (data, 20 << 20, 40 << 20, 'Linux' if kind == 'linux' else 'Windows'))
if kind == 'big':
    d[60 << 20:80 << 20] = b'old data' * ((20 << 20) // 8)
    parts += ((data, 60 << 20, 80 << 20, 'behind'),)
for t, at, end, p in parts:
    e += uuid.UUID(t).bytes_le + r.randbytes(16) + struct.pack('<QQQ', at // 512, end // 512 - 1, 0) + p.encode('utf-16le').ljust(72, b'\0')
d[446:512] = bytes([0, 0, 2, 0, 0xee, 255, 255, 255]) + struct.pack('<II', 1, n // 512 - 1) + bytes(48) + b'\x55\xaa'
e, last, g = e.ljust(16384, b'\0'), n // 512 - 1, r.randbytes(16)
for me, other, table in ((1, last, 2), (last, 1, last - 32)):
    h = struct.pack('<8sIIIIQQQQ16sQIII', b'EFI PART', 0x10000, 92, 0, 0, me, other, 34, last - 33, g, table, 128, 128, zlib.crc32(e))
    d[me * 512:me * 512 + 92] = h[:16] + struct.pack('<I', zlib.crc32(h)) + h[20:]
    d[table * 512:table * 512 + 16384] = e
open(name, 'wb').write(d)
