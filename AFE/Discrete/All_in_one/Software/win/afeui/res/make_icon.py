#!/usr/bin/env python3
"""make_icon.py - draws afebench.ico, the program icon of afebench.exe (standard library only).

A 16 x 16 pixel picture in the 16-colour style of the skin (skin.cpp DrawIcon): a small
instrument whose screen shows an eye diagram.  Own drawing, no Microsoft asset
(SOFTWARE_PLAN.md 6.2, SR7).  Sizes 16 / 32 / 48 / 64 are 32-bit bitmaps, 256 is a PNG.

  ./make_icon.py            write afebench.ico
  ./make_icon.py --check    fail when afebench.ico differs from this drawing
  ./make_icon.py --png F    write the 256 px picture to F (preview)
"""
import pathlib
import struct
import sys
import zlib

PIX = """
KKKKKKKKKKKKKKKK
KWWWWWWWWWWWWWDK
KWNNNNNNNNNNNNDK
KWNNNNLLLLNNNNDK
KWLNNLNNNNLNNLDK
KWNLLNNYYNNLLNDK
KWNLLNNYYNNLLNDK
KWLNNLNNNNLNNLDK
KWNNNNLLLLNNNNDK
KWNNNNNNNNNNNNDK
KWGGGGGGGGGGGGDK
KWGLGRGGGKKGKKDK
KWGGGGGGGGGGGGDK
KDDDDDDDDDDDDDDK
KKKKKKKKKKKKKKKK
.KKK........KKK.
""".split()
RGBA = {".": (0, 0, 0, 0), "K": (0, 0, 0, 255), "W": (255, 255, 255, 255), "G": (192, 192, 192, 255),
        "D": (128, 128, 128, 255), "N": (0, 0, 128, 255), "L": (0, 255, 0, 255), "R": (255, 0, 0, 255),
        "Y": (255, 255, 0, 255)}


def rows(size):
    k = size // 16
    return [[RGBA[c] for c in line for _ in range(k)] for line in PIX for _ in range(k)]


def bmp(size):
    head = struct.pack("<IiiHHIIiiII", 40, size, 2 * size, 1, 32, 0, 0, 0, 0, 0, 0)
    color = mask = b""
    for row in reversed(rows(size)):   # bottom-up, BGRA, then the 1-bit AND mask (32-bit aligned rows)
        color += b"".join(bytes((b, g, r, a)) for r, g, b, a in row)
        bits = "".join("0" if p[3] else "1" for p in row)
        bits += "0" * (-len(bits) % 32)
        mask += int(bits, 2).to_bytes(len(bits) // 8, "big")
    return head + color + mask


def png(size):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))
    # stored (level 0): the same bytes with every zlib version
    raw = b"".join(b"\0" + b"".join(bytes(p) for p in row) for row in rows(size))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(raw, 0)) + chunk(b"IEND", b""))


def ico():
    images = [(s, bmp(s)) for s in (16, 32, 48, 64)] + [(256, png(256))]
    out = struct.pack("<HHH", 0, 1, len(images))
    pos = 6 + 16 * len(images)
    for s, data in images:
        out += struct.pack("<BBBBHHII", s % 256, s % 256, 0, 0, 1, 32, len(data), pos)
        pos += len(data)
    return out + b"".join(d for _, d in images)


def main():
    assert len(PIX) == 16 and all(len(r) == 16 for r in PIX)
    path = pathlib.Path(__file__).with_name("afebench.ico")
    if sys.argv[1:2] == ["--png"]:
        pathlib.Path(sys.argv[2]).write_bytes(png(256))
    elif sys.argv[1:] == ["--check"]:
        ok = path.exists() and path.read_bytes() == ico()
        print("afebench.ico", "up to date" if ok else "DIFFERS: run make_icon.py")
        return 0 if ok else 1
    else:
        path.write_bytes(ico())
    return 0


if __name__ == "__main__":
    sys.exit(main())
