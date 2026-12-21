#!/usr/bin/env python3
"""Turns a short sound (MP3, WAV, anything ffmpeg reads) into a sound clip for the asset pack.

The clip is made as small as it can be: mono, 8 kHz, 4-bit IMA ADPCM (4 KB a second), without the silence around it,
normalized, with a short fade at the end. The board decodes it and plays it through the speaker at 48 kHz (Sfx.cpp).

    python3 tools/sfx.py <input> <name>          writes assets/local/<name>.snd

assets/local/ is not in git: clips you are not free to share (a film or TV sound) stay on your machine, but
build.sh still packs them, so they reach your own board. Names the firmware looks for:
    sfx_laugh    Sette e mezzo: the dealer won the hand
    sfx_woohoo   Sette e mezzo: the dealer lost the hand
Without them the games play their beeps.

Format (little endian): "SFX1", u16 rate, u16 0, u32 samples, then the ADPCM bytes (low nibble first).
Needs ffmpeg on the PATH.
"""
import os
import struct
import subprocess
import sys

RATE = 8000
PEAK = 26000      # normalized peak
QUIET = 400       # below this the start and the end count as silence
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'assets', 'local')

STEPS = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
         107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
         876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428,
         4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350,
         22385, 24623, 27086, 29794, 32767]
INDEX = [-1, -1, -1, -1, 2, 4, 6, 8]


def decode(path):
    """Mono 16-bit samples at RATE; ffmpeg low-passes before it resamples."""
    raw = subprocess.run(['ffmpeg', '-v', 'error', '-i', path, '-ac', '1', '-ar', str(RATE), '-f', 's16le', '-'],
                         check=True, capture_output=True).stdout
    return list(struct.unpack('<%dh' % (len(raw) // 2), raw))


def adpcm(samples):
    pred, idx, nib = 0, 0, []
    for s in samples:
        step = STEPS[idx]
        diff = s - pred
        code = 0
        if diff < 0:
            code = 8
            diff = -diff
        mask, temp = 4, step
        for _ in range(3):
            if diff >= temp:
                code |= mask
                diff -= temp
            mask >>= 1
            temp >>= 1
        d = step >> 3  # the decoder's own reconstruction, so the encoder tracks it exactly
        if code & 4: d += step
        if code & 2: d += step >> 1
        if code & 1: d += step >> 2
        pred = max(-32768, min(32767, pred - d if code & 8 else pred + d))
        idx = max(0, min(88, idx + INDEX[code & 7]))
        nib.append(code)
    if len(nib) % 2:
        nib.append(0)
    return bytes(nib[i] | (nib[i + 1] << 4) for i in range(0, len(nib), 2))


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src, name = sys.argv[1:]
    if len(name.encode()) > 23:
        sys.exit('name longer than 23 bytes')
    x = decode(src)
    loud = [i for i, v in enumerate(x) if abs(v) > QUIET]
    if not loud:
        sys.exit('nothing but silence')
    x = x[max(0, loud[0] - RATE // 200):loud[-1] + 1]
    fade = min(len(x), RATE // 25)
    for i in range(fade):
        x[len(x) - fade + i] *= 1 - i / fade
    k = PEAK / max(abs(v) for v in x)
    y = [max(-32768, min(32767, round(v * k))) for v in x]
    data = adpcm(y)
    os.makedirs(OUT, exist_ok=True)
    dst = os.path.join(OUT, name + '.snd')
    with open(dst, 'wb') as f:
        f.write(b'SFX1' + struct.pack('<HHI', RATE, 0, len(y)) + data)
    print(f'{dst}: {len(y) / RATE:.2f} s, {12 + len(data)} bytes')


if __name__ == '__main__':
    main()
