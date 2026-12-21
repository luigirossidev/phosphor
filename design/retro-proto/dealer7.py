#!/usr/bin/env python3
"""The Sette e mezzo dealer: the 21's dealer (assets/art/dealer_<pose>_<machine>.img, see dealer.py) holding Neapolitan
cards instead of the fan of red French card backs. Writes assets/art/dealer7_<pose>_<machine>.img.

The Codex pictures behind dealer.py are not in the repository, so this works on the finished sprites: inside the box of
the fan, the card-back colors become the white of a card face, the light edges that touch them become a dark outline,
and small pips in the four Neapolitan suit colors (denari gold, coppe red, spade blue, bastoni green) are stamped where
a card face has room. The poses only change the face, so the fan and its pips are the same in all six.

usage: python3 dealer7.py [machine ...]     (default: all four)
"""
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ART = os.path.join(HERE, '..', '..', 'assets', 'art')
OUT = os.path.join(HERE, 'out')
POSES = ['idle', 'blink', 'talk', 'smug', 'sad', 'shock']

# Per machine: the fan's box in cells (x0, x1, y0, y1); the palette indices of the card backs and of their light edges;
# the face, outline and pip colors (RGB, added to the palette when missing); the pip in cells (w, h).
MACHINES = {
    'amiga': dict(box=(52, 75, 38, 66), backs={12, 17, 20, 21}, edges={19, 23, 25}, face=(248, 248, 240), line=(16, 0, 16),
                  pips=[(248, 184, 0), (216, 48, 48), (32, 72, 200), (0, 136, 56)], pip=(2, 2)),
    'vfd': dict(box=(52, 75, 38, 66), backs={4}, edges=set(), face=(0, 72, 64), line=(64, 148, 136),
                pips=[(112, 244, 224), (248, 64, 176), (112, 244, 224), (248, 64, 176)], pip=(2, 2)),
    'c64': dict(box=(25, 37, 38, 66), backs={3}, edges={2}, face=(248, 252, 248), line=(0, 0, 0),
                pips=[(184, 199, 111), (136, 57, 57), (64, 49, 141), (88, 141, 67)], pip=(1, 2)),
    'atari': dict(box=(25, 37, 38, 66), backs={14}, edges={5}, face=(232, 236, 232), line=(0, 0, 0),
                  pips=[(232, 176, 64), (200, 72, 48), (42, 60, 176), (44, 140, 60)], pip=(1, 2)),
}


def rgb565(c):
    r, g, b = c
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def from565(v):
    return ((v >> 11) << 3, ((v >> 5) & 63) << 2, (v & 31) << 3)


def read_img(path):
    b = open(path, 'rb').read()
    w, h, sx, sy, n, flags, ln = struct.unpack_from('<HHBBBBI', b, 0)
    pal = list(struct.unpack_from(f'<{n}H', b, 12))
    data = b[12 + 2 * n:12 + 2 * n + ln]
    idx = []
    for i in range(0, len(data), 2):
        idx += [data[i + 1]] * data[i]
    return w, h, sx, sy, flags, pal, idx[:w * h]


def rle(data):
    out, i, n = bytearray(), 0, len(data)
    while i < n:
        j = i
        while j < n and j - i < 255 and data[j] == data[i]:
            j += 1
        out += bytes((j - i, data[i]))
        i = j
    return out


def write_img(path, w, h, sx, sy, flags, pal, idx):
    data = rle(idx)
    with open(path, 'wb') as f:
        f.write(struct.pack('<HHBBBBI', w, h, sx, sy, len(pal), flags, len(data)))
        f.write(struct.pack(f'<{len(pal)}H', *pal))
        f.write(data)
    return len(data)


def color(pal, c):
    """Index of c in the palette, appended when missing (index 0 stays the transparent one)."""
    v = rgb565(c)
    for i in range(1, len(pal)):
        if pal[i] == v:
            return i
    pal.append(v)
    return len(pal) - 1


def neapolitan(m, w, h, pal, idx):
    cfg = MACHINES[m]
    x0, x1, y0, y1 = cfg['box']
    x1 = min(x1, w)
    face, line = color(pal, cfg['face']), color(pal, cfg['line'])
    pips = [color(pal, c) for c in cfg['pips']]
    out = list(idx)
    back = {(x, y) for y in range(y0, y1) for x in range(x0, x1) if idx[y * w + x] in cfg['backs']}
    for x, y in back:
        out[y * w + x] = face
    for y in range(y0, y1):  # edges of the backs: an outline between the cards
        for x in range(x0, x1):
            if idx[y * w + x] in cfg['edges'] and any(n in back for n in ((x - 1, y), (x + 1, y), (x, y - 1), (x, y + 1))):
                out[y * w + x] = line
    # pips: greedily, top to bottom, where a pip sits inside the card faces
    pw, ph = cfg['pip']
    placed = []
    for y in range(y0, y1):
        for x in range(x0, x1):
            cells = [(x + i, y + j) for j in range(ph) for i in range(pw)]
            if not all(c in back for c in cells):
                continue
            if any(abs(x - px) < pw + 2 and abs(y - py) < ph + 3 for px, py in placed):
                continue
            k = pips[len(placed) % len(pips)]
            for j in range(ph):
                for i in range(pw):
                    out[(y + j) * w + x + i] = k
            placed.append((x, y))
    return out, len(placed)


def machine(m):
    sheet = []
    for pose in POSES:
        src = os.path.join(ART, f'dealer_{pose}_{m}.img')
        w, h, sx, sy, flags, pal, idx = read_img(src)
        out, n = neapolitan(m, w, h, pal, idx)
        size = write_img(os.path.join(ART, f'dealer7_{pose}_{m}.img'), w, h, sx, sy, flags, pal, out)
        print(f'  dealer7_{pose}_{m}: {n} pips, {len(pal)} colors, {size} bytes')
        sheet.append((w, h, sx, sy, pal, out))
    try:  # a contact sheet to look at (out/ is gitignored)
        from PIL import Image
        w, h, sx, sy = sheet[0][:4]
        im = Image.new('RGB', (len(sheet) * (w * sx + 8), h * sy), (20, 60, 40))
        for k, (w, h, sx, sy, pal, idx) in enumerate(sheet):
            for i, v in enumerate(idx):
                if v:
                    x, y = i % w, i // w
                    for dy in range(sy):
                        for dx in range(sx):
                            im.putpixel((k * (w * sx + 8) + x * sx + dx, y * sy + dy), from565(pal[v]))
        os.makedirs(OUT, exist_ok=True)
        im.save(os.path.join(OUT, f'dealer7_sheet_{m}.png'))
    except ImportError:
        pass


if __name__ == '__main__':
    for m in sys.argv[1:] or list(MACHINES):
        machine(m)
