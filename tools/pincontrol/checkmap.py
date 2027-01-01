#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compare a board's header map (pins.cpp) with the header GPIO table inside a
built firmware image, and with the pins the firmware switches to GPIO.

    python3 -I checkmap.py <image> <the board's .dsc> [table output file]
"""
import lzma, os, re, struct, sys, uuid
LZMA = uuid.UUID("EE4E5898-3914-4259-9D6E-DC7BD79403CF").bytes_le
here = os.path.dirname(os.path.abspath(__file__))
data = open(sys.argv[1], "rb").read()
vols, i = [data], data.find(LZMA)
while i != -1:
    try:
        vols.append(lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(data[i - 4 + struct.unpack_from("<H", data, i + 16)[0]:][:16 << 20]))
    except lzma.LZMAError:
        pass
    i = data.find(LZMA, i + 1)
tables = []
for v in vols:
    i = v.find(b"RKCP  RKRHPX  ")
    while i != -1:
        t = v[i - 10:]
        if t[:4] == b"SSDT":
            tables.append(t[:struct.unpack_from("<I", t, 4)[0]])
        i = v.find(b"RKCP  RKRHPX  ", i + 1)
assert len(tables) == 1, f"{len(tables)} header GPIO tables in the image"
t = tables[0]
if len(sys.argv) > 3:
    open(sys.argv[3], "wb").write(t)

# GPIO descriptors: 8C, length, revision, kind (0 interrupt, 1 I/O), flags, ...
descs, i = [], 36
while i < len(t):
    if t[i] == 0x8C and t[i + 3] == 1 and t[i + 4] in (0, 1):
        ln = struct.unpack_from("<H", t, i + 1)[0]
        kind, general, flags, pull = struct.unpack_from("<BHHB", t, i + 4)
        pins, _, name = struct.unpack_from("<HBH", t, i + 14)
        if 20 < ln < 64 and t[i + name:i + name + 10] == b"\\_SB.GPI" + t[i + name + 8:i + name + 10]:
            descs.append((kind, flags, pull, struct.unpack_from("<H", t, i + pins)[0], int(chr(t[i + name + 8]))))
            i += ln + 3
            continue
    i += 1
assert len(descs) % 2 == 0
fw = []
for io, irq in zip(descs[::2], descs[1::2]):
    assert io[0] == 1 and irq[0] == 0 and io[2:] == irq[2:], (io, irq)
    assert io[1] & 3 == 3, "I/O restriction is not NoneAndPreserve"
    assert io[1] & 8 and irq[1] & 8, "not shared"
    assert irq[1] & 7 == 5, "not edge, both edges"      # edge 1, active both 2 << 1
    fw.append((io[4], io[3], {1: "Up", 2: "Down", 3: "None"}[io[2]]))

# The I2C buses: 8E ... type 1, each once, exclusive, 7-bit, in the board's order.
dsc = open(sys.argv[2]).read()
src = open(here + "/pins.cpp").read()
board = "OdroidM2" if "ODROID-M2" in dsc else "Nova"
src = src[src.index(f"HeaderPin k{board.replace('Odroid', '')}Header"):]
src = src[:src.index("\n", src.index(f"const Board k{board} "))]
bus, select = re.search(r'L"(SPI\d)", (\d+) \};$', src).groups()
names = re.findall(r'L"(I2C\d)", (\d+), (\d+)', src)
assert [m[1].decode() for m in re.finditer(rb"\x8E..(?=.{2}\x01).{6,40}?\\_SB\.(I2C\d)\0", t, re.S)] == [n[0] for n in names], "I2C buses differ"
assert all(t.count(b"bus-I2C-" + n[0].encode() + b"\0") == 4 for n in names), "bus names differ"
# The SPI bus: type 2, its chip select (CS1 of SPI1, CS0 of SPI0), and the pins the firmware gives it.
spi = [m.start() for m in re.finditer(rb"\x8E..(?=.{2}\x02)", t, re.S)]
assert len(spi) == 1 and struct.unpack_from("<IBBBH", t, spi[0] + 12) == (4000000, 8, 0, 0, int(bus == "SPI1")) and b"\\_SB." + bus.encode() + b"\0" in t[spi[0]:spi[0] + 40], "SPI bus differs"
assert t.count(b"bus-SPI-" + bus.encode() + b"\0") == 4, "SPI bus name differs"

app = {}
for m in re.finditer(r"\{\s*(\d+), Kind::Gpio,\s+(\d+), L\"GPIO(\d)_([A-D])(\d)\",\s*(true|false),\s*Pull::(\w+),\s*(true|false)", src):
    app[int(m[2])] = (int(m[3]), "ABCD".index(m[4]) * 8 + int(m[5]), m[7])
assert sorted(app) == list(range(len(app)))
bad = [(n, app[n], fw[n] if n < len(fw) else None) for n in app if n >= len(fw) or app[n] != fw[n]]
assert not bad and len(fw) == len(app), bad
gpio = {int(m[1]): int(m[2]) * 32 + "ABCD".index(m[3]) * 8 + int(m[4]) for m in re.finditer(r'\{\s*(\d+), Kind::Gpio,\s+\d+, L"GPIO(\d)_([A-D])(\d)"', src)}
pairs = [int(x, 16) for x in re.search(r"PcdHeaderI2cPairs\|\{([^}]*)\}", dsc)[1].split(",")]
assert pairs == [gpio[int(p)] for n in names for p in n[1:]], "PcdHeaderI2cPairs differs"
order = [int(re.search(r"\b" + n + r" = (\d+)", open(here + "/spi.h").read())[1]) for n in ("kSpiClock", "kSpiMiso", "kSpiMosi")] + [int(select)]
assert [int(x, 16) for x in re.search(r"PcdHeaderSpiPins\|\{([^}]*)\}", dsc)[1].split(",")] == [gpio[p] for p in order], "PcdHeaderSpiPins differs"
pwm = re.findall(r'\{ (\d+), L"(PWM\d+)" \}', src)
assert [int(x, 16) for x in re.search(r"PcdHeaderPwmPins\|\{([^}]*)\}", dsc)[1].split(",")] == [gpio[int(p)] for p, _ in pwm], "PcdHeaderPwmPins differs"
assert re.findall(rb"PNAM\x0D(PWM\d+)\0", t) == [n.encode() for _, n in pwm], "PWM names differ"
mux = [int(x, 16) for x in re.search(r"PcdHeaderGpioPins\|\{([^}]*)\}", dsc)[1].split(",")]
fan = re.search(r"PcdHeaderGpioFanPin\|(0x\w+)", dsc)
mux += [int(fan[1], 16)] if fan else []
assert [(m >> 5, m & 31) for m in mux] == [(a, b) for a, b, _ in fw], "PcdHeaderGpioPins differs"
print(f"PASS  {os.path.basename(sys.argv[1])}: {len(fw)} pins the same in app, table and firmware setup; all shared, both edges, kept as they are on close; I2C buses {[n[0] for n in names]} and {bus} on the same pins; PWM {[n for _, n in pwm]}")
