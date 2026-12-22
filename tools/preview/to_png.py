"""Usage: to_png.py out.png screen.txt...   (0/1 text screens side by side, scaled up)"""
import struct
import sys
import zlib

SCALE = 4
screens = [open(p).read().split() for p in sys.argv[2:]]
rows = []
for y in range(-2, 162):
    row = []
    for s in screens:
        for x in range(-2, 74):
            if 0 <= x < 68 and 0 <= y < 160:
                row.append(0 if s[y][x] == "1" else 255)
            else:
                row.append(170 if x <= 69 and (x in (-2, 69) or y in (-2, 161)) else 255)
    rows.append(row)
raw = b"".join((b"\0" + b"".join(bytes([v]) * SCALE for v in r)) * SCALE for r in rows)


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


header = struct.pack(">IIBBBBB", len(rows[0]) * SCALE, len(rows) * SCALE, 8, 0, 0, 0, 0)
with open(sys.argv[1], "wb") as f:
    f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(raw))
            + chunk(b"IEND", b""))
