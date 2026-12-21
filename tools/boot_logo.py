#!/usr/bin/env python3
"""Turns design/boot/matese_makers_logo.png into BootLogo.h and InfoLogo.h (firmware/src/boards/touch349/gadget/).

The logo is scaled (area average) to WIDTH pixels and blended onto the VFD glass color, as RGB565 in the order the
canvas uses. The boot screen always draws in the VFD look, so the background is fixed. The small one of the settings'
ABOUT view is drawn on any theme, so it is kept as coverage (0-255) of the logo's two inks. Plain Python, no packages:
    python3 tools/boot_logo.py
"""
import os
import struct
import zlib

WIDTH = 420
INFO_WIDTH = 170
BG = 0x0041  # vfd::BG of the VFD theme
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "design", "boot", "matese_makers_logo.png")
DST = os.path.join(ROOT, "firmware", "src", "boards", "touch349", "gadget", "BootLogo.h")
INFO_DST = os.path.join(os.path.dirname(DST), "InfoLogo.h")


def read_png(path):
    data = open(path, "rb").read()
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    pos, idat = 8, b""
    while pos < len(data):
        n, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + n]
        if kind == b"IHDR":
            w, h, depth, ctype, _, _, interlace = struct.unpack(">IIBBBBB", body)
            assert depth == 8 and ctype == 6 and interlace == 0, "8-bit RGBA, not interlaced"
        elif kind == b"IDAT":
            idat += body
        pos += 12 + n
    raw, bpp, stride = zlib.decompress(idat), 4, w * 4
    rows, prev, i = [], bytearray(stride), 0
    for _ in range(h):
        f, line = raw[i], bytearray(raw[i + 1:i + 1 + stride])
        i += 1 + stride
        for x in range(stride):
            a = line[x - bpp] if x >= bpp else 0
            b = prev[x]
            c = prev[x - bpp] if x >= bpp else 0
            if f == 1:
                line[x] = (line[x] + a) & 255
            elif f == 2:
                line[x] = (line[x] + b) & 255
            elif f == 3:
                line[x] = (line[x] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(line)
        prev = line
    return w, h, rows


def scale(w, h, rows, width):
    """Area average: the output height and, per pixel, the alpha-weighted r, g, b and the alpha (0-1)."""
    s = w / width
    out_h = round(h / s)
    out = []
    for oy in range(out_h):
        y0, y1 = oy * s, min((oy + 1) * s, h)
        for ox in range(width):
            x0, x1 = ox * s, min((ox + 1) * s, w)
            acc, area = [0.0, 0.0, 0.0, 0.0], 0.0
            for y in range(int(y0), min(int(y1 + 0.999), h)):
                wy = min(y + 1, y1) - max(y, y0)
                for x in range(int(x0), min(int(x1 + 0.999), w)):
                    wgt = wy * (min(x + 1, x1) - max(x, x0))
                    r, g, b, a = rows[y][x * 4:x * 4 + 4]
                    al = a / 255 * wgt
                    acc[0] += r * al; acc[1] += g * al; acc[2] += b * al; acc[3] += al
                    area += wgt
            out.append([v / area for v in acc])
    return out_h, out


def rgb565(r, g, b):
    return (round(r * 31 / 255) << 11) | (round(g * 63 / 255) << 5) | round(b * 31 / 255)


def info_logo(w, h, rows):
    out_h, out = scale(w, h, rows, INFO_WIDTH)
    dot = [i % INFO_WIDTH for i, (r, g, b, a) in enumerate(out) if a > 0.05 and b > r]  # the blue dot's columns
    solid = [[c for c in out if c[3] > 0.99 and (c[2] > c[0]) == blue] for blue in (False, True)]
    red, blue = [rgb565(*(sum(c[k] for c in s) / len(s) for k in range(3))) for s in solid]
    with open(INFO_DST, "w") as f:
        f.write("#pragma once\n// Small Matese Makers logo for the settings, made by tools/boot_logo.py: do not edit.\n")
        f.write("#include <stdint.h>\n\n")
        f.write(f"constexpr int INFO_LOGO_W = {INFO_WIDTH};\nconstexpr int INFO_LOGO_H = {out_h};\n")
        f.write(f"constexpr uint16_t INFO_LOGO_RED = 0x{red:04X}, INFO_LOGO_BLUE = 0x{blue:04X};\n")
        f.write(f"constexpr int INFO_LOGO_DOT0 = {min(dot)}, INFO_LOGO_DOT1 = {max(dot)};  // columns of the blue dot\n")
        f.write("static const uint8_t INFO_LOGO[INFO_LOGO_W * INFO_LOGO_H] = {  // coverage, 0-255\n")
        for i in range(0, len(out), 24):
            f.write("  " + ",".join(str(round(c[3] * 255)) for c in out[i:i + 24]) + ",\n")
        f.write("};\n")
    print(f"{INFO_DST}: {INFO_WIDTH}x{out_h}")


def main():
    w, h, rows = read_png(SRC)
    out_h, out = scale(w, h, rows, WIDTH)
    bg = ((BG >> 11 & 31) * 255 / 31, (BG >> 5 & 63) * 255 / 63, (BG & 31) * 255 / 31)
    px = [rgb565(*(c[k] + bg[k] * (1 - c[3]) for k in range(3))) for c in out]
    with open(DST, "w") as f:
        f.write("#pragma once\n// Matese Makers logo for the boot screen, made by tools/boot_logo.py: do not edit.\n")
        f.write("#include <stdint.h>\n\n")
        f.write(f"constexpr int BOOT_LOGO_W = {WIDTH};\nconstexpr int BOOT_LOGO_H = {out_h};\n")
        f.write("static const uint16_t BOOT_LOGO[BOOT_LOGO_W * BOOT_LOGO_H] = {\n")
        for i in range(0, len(px), 16):
            f.write("  " + ",".join(f"0x{v:04X}" for v in px[i:i + 16]) + ",\n")
        f.write("};\n")
    print(f"{DST}: {WIDTH}x{out_h}")
    info_logo(w, h, rows)


if __name__ == "__main__":
    main()
