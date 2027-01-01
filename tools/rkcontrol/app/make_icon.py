# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Draw rkcontrol.ico: a chip with a speed dial (needs Pillow)."""
import math
from PIL import Image, ImageDraw
b = Image.new("RGBA", (256, 256), (0, 0, 0, 0))
d = ImageDraw.Draw(b)
for i in range(4):
    p = 66 + i * 36
    for box in ((p, 6, p + 16, 250), (6, p, 250, p + 16)):
        d.rounded_rectangle(box, 6, fill=(120, 132, 146, 255))
d.rounded_rectangle((28, 28, 228, 228), 36, fill=(24, 44, 72, 255))
d.arc((60, 66, 196, 202), 150, 330, fill=(70, 190, 150, 255), width=20)
d.arc((60, 66, 196, 202), 330, 390, fill=(240, 120, 60, 255), width=20)
a = math.radians(315)
d.line((128, 134, 128 + 58 * math.cos(a), 134 + 58 * math.sin(a)), fill=(255, 255, 255, 255), width=14)
d.ellipse((112, 118, 144, 150), fill=(255, 255, 255, 255))
b.save("rkcontrol.ico", sizes=[(s, s) for s in (16, 20, 24, 32, 48, 64, 256)])
