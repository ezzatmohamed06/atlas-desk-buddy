"""Draws the Atlas eyes icon (tools/atlas.ico) with the standard library only.
    python tools\\make_icon.py
"""
import os
import struct
import zlib

BG = (16, 22, 34)       # dark navy
EYE = (120, 220, 255)   # cyan, like a glowing OLED


def inside_rrect(x, y, cx, cy, w, h, r):
    dx = max(abs(x - cx) - (w / 2 - r), 0)
    dy = max(abs(y - cy) - (h / 2 - r), 0)
    return dx * dx + dy * dy <= r * r


def render(size: int) -> bytes:
    s = size / 256
    rows = []
    for y in range(size):
        row = bytearray([0])                      # PNG filter: none
        for x in range(size):
            # rounded square background
            if not inside_rrect(x + .5, y + .5, size / 2, size / 2, size, size, 48 * s):
                row += bytes((0, 0, 0, 0)); continue
            px = BG
            for cx in (80, 176):                  # two eyes, like the OLED face
                if inside_rrect(x + .5, y + .5, cx * s, 128 * s, 58 * s, 100 * s, 29 * s):
                    px = EYE
                    gx, gy = (x + .5) / s - (cx + 10), (y + .5) / s - 100
                    if gx * gx + gy * gy <= 10 * 10:   # highlight makes them read as eyes
                        px = (255, 255, 255)
            row += bytes((*px, 255))
        rows.append(bytes(row))
    raw = zlib.compress(b"".join(rows), 9)

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", raw) + chunk(b"IEND", b""))


def main():
    sizes = [16, 32, 48, 256]
    pngs = [render(n) for n in sizes]
    out = struct.pack("<HHH", 0, 1, len(sizes))
    offset = 6 + 16 * len(sizes)
    for n, p in zip(sizes, pngs):
        out += struct.pack("<BBBBHHII", n % 256, n % 256, 0, 0, 1, 32, len(p), offset)
        offset += len(p)
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "atlas.ico")
    with open(path, "wb") as f:
        f.write(out + b"".join(pngs))
    print("wrote", path)


if __name__ == "__main__":
    main()
