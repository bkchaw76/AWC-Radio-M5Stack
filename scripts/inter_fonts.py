from pathlib import Path
from urllib.request import urlretrieve
from PIL import ImageFont
import struct

root = Path(__file__).resolve().parents[1]
font = root / "Inter.ttf"
base = "https://raw.githubusercontent.com/google/fonts/main/ofl/inter/"
urlretrieve(base + "Inter%5Bopsz%2Cwght%5D.ttf", font)
urlretrieve(base + "OFL.txt", root / "Inter-OFL.txt")
out = ["#pragma once", "#include <stdint.h>"]
for size in (10, 13, 16):
    f = ImageFont.truetype(str(font), size)
    ascent, descent = f.getmetrics()
    records, pixels = [], []
    for cp in sorted(set(range(32, 127)) | set(range(160, 256)) | set(range(0x100, 0x180)) | {0x2013,0x2014,0x2018,0x2019,0x201c,0x201d,0x2026}):
        ch = chr(cp)
        mask, (x,y) = f.getmask2(ch, mode="L", anchor="ls")
        w,h = mask.size
        records.append(struct.pack(">7i",cp,h,w,round(f.getlength(ch)),-y,x,0))
        pixels.append(bytes(mask))
    data = struct.pack(">6i",len(records),11,size,0,ascent,descent)+b"".join(records)+b"".join(pixels)
    out.append(f"static const uint8_t inter{size}[] = {{")
    out.extend(",".join(str(v) for v in data[i:i+32])+"," for i in range(0,len(data),32))
    out.append("};")
(root / "src" / "InterFonts.generated.h").write_text("\n".join(out)+"\n")
