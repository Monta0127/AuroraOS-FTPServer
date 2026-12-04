#!/usr/bin/env python3
"""Draws store/icon.png, the 48 x 48 icon for aShop (up to 16 KB), with the Python
standard library only: a dark rounded square with an aurora glow and a stack of
three server units. Drawn at 4x and averaged down, for smooth edges.

    python3 store/make_icon.py
"""
import math
import os
import struct
import zlib

SIZE = 48
SS = 4                   # supersampling
W = SIZE * SS

GREEN = (100, 232, 200)  # the OS's aurora accent
BLUE = (70, 160, 230)
NAVY_TOP = (30, 40, 62)
NAVY_BOTTOM = (14, 16, 26)


def rr_dist(x, y, x0, y0, x1, y1, r):
    """Signed distance to a rounded rectangle (negative inside)."""
    cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
    hx, hy = (x1 - x0) / 2 - r, (y1 - y0) / 2 - r
    dx, dy = abs(x - cx) - hx, abs(y - cy) - hy
    outside = math.hypot(max(dx, 0), max(dy, 0))
    inside = min(max(dx, dy), 0)
    return outside + inside - r


def mix(a, b, t):
    return tuple(a[i] + (b[i] - a[i]) * t for i in range(3))


def pixel(x, y):
    """RGBA (premultiplied later) of one supersampled point."""
    # the tile
    d = rr_dist(x, y, 0, 0, W, W, 44)
    if d > 0:
        return (0, 0, 0, 0.0)
    t = y / W
    col = mix(NAVY_TOP, NAVY_BOTTOM, t)
    # an aurora glow at the top left
    g = math.exp(-(((x - 40) ** 2 + (y - 10) ** 2) / (2 * 70.0 ** 2)))
    col = mix(col, GREEN, 0.28 * g)
    # three server units
    bx0, bx1, bh, gap = 36, 156, 32, 12
    top = (W - (3 * bh + 2 * gap)) // 2 + 2
    for i in range(3):
        y0 = top + i * (bh + gap)
        y1 = y0 + bh
        if rr_dist(x, y, bx0, y0, bx1, y1, 10) <= 0:
            col = mix(GREEN, BLUE, (x - bx0) / (bx1 - bx0))
            # a light edge along the top
            if y - y0 < 3:
                col = mix(col, (255, 255, 255), 0.35)
            # two status lights
            for lx in (bx0 + 20, bx0 + 38):
                if math.hypot(x - lx, y - (y0 + bh / 2)) <= 5.5:
                    col = (18, 22, 34)
            # vents
            for vx in (bx1 - 56, bx1 - 42, bx1 - 28):
                if vx <= x <= vx + 5 and y0 + 8 <= y <= y1 - 8:
                    col = mix(col, (18, 22, 34), 0.78)
    return (col[0], col[1], col[2], 1.0)


def main():
    rows = []
    for py in range(SIZE):
        row = bytearray([0])  # PNG filter: none
        for px in range(SIZE):
            r = g = b = a = 0.0
            for sy in range(SS):
                for sx in range(SS):
                    cr, cg, cb, ca = pixel(px * SS + sx + 0.5, py * SS + sy + 0.5)
                    r += cr * ca
                    g += cg * ca
                    b += cb * ca
                    a += ca
            n = SS * SS
            if a > 0:
                row += bytes((round(r / a), round(g / a), round(b / a), round(255 * a / n)))
            else:
                row += bytes((0, 0, 0, 0))
        rows.append(bytes(row))

    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    png = (b"\x89PNG\r\n\x1a\n"
           + chunk(b"IHDR", struct.pack(">IIBBBBB", SIZE, SIZE, 8, 6, 0, 0, 0))
           + chunk(b"IDAT", zlib.compress(b"".join(rows), 9))
           + chunk(b"IEND", b""))
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "icon.png")
    with open(out, "wb") as f:
        f.write(png)
    print("wrote %s (%d bytes, %d x %d)" % (out, len(png), SIZE, SIZE))


if __name__ == "__main__":
    main()
