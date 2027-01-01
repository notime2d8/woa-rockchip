# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Draw pincontrol.ico: a header corner with one pin lit (needs Pillow)."""
from PIL import Image, ImageDraw
b = Image.new("RGBA", (256, 256), (0, 0, 0, 0))
d = ImageDraw.Draw(b)
d.rounded_rectangle((8, 8, 248, 248), 44, fill=(20, 84, 66, 255))
for i, c in enumerate([(240, 196, 0), (206, 44, 44), (22, 128, 60), (255, 214, 92), (118, 60, 176), (34, 34, 34)]):
    x, y = 58 + (i % 2) * 84, 30 + (i // 2) * 68
    d.rounded_rectangle((x, y, x + 58, y + 58), 10 if i == 0 else 29, fill=c + (255,), outline=(255, 255, 255, 255), width=6)
b.save("pincontrol.ico", sizes=[(s, s) for s in (16, 20, 24, 32, 48, 64, 256)])
