#!/usr/bin/env python3
"""Turns design/wake/chime.wav into firmware/src/boards/touch349/gadget/WakeChime.h.

The chime sounds when the wake word is heard. Its energy is all below 2 kHz, so it is kept at 8 kHz, 4-bit IMA ADPCM
(about 4 KB), a little faster (SPEED), without the silence before it and with a short fade at the end. The board
plays it at 16 kHz (the duplex the assistant listens on) through a 2-phase interpolation filter written here too. Plain Python, no packages:
    python3 tools/wake_chime.py
"""
import math
import os
import struct
import wave

SPEED = 1.1
RATE = 8000
UP = 2            # 8 kHz -> 16 kHz, the duplex rate
TAPS = 8          # per phase
PEAK = 26000      # normalized peak
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "design", "wake", "chime.wav")
DST = os.path.join(ROOT, "firmware", "src", "boards", "touch349", "gadget", "WakeChime.h")

STEPS = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
         107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
         876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428,
         4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350,
         22385, 24623, 27086, 29794, 32767]
INDEX = [-1, -1, -1, -1, 2, 4, 6, 8]


def read_mono(path):
    w = wave.open(path)
    ch, width, rate, n = w.getnchannels(), w.getsampwidth(), w.getframerate(), w.getnframes()
    assert width == 2, "16-bit WAV"
    s = struct.unpack("<%dh" % (n * ch), w.readframes(n))
    return [sum(s[i * ch:(i + 1) * ch]) / ch for i in range(n)], rate


def sinc(x):
    return 1.0 if x == 0 else math.sin(math.pi * x) / (math.pi * x)


def resample(x, rate_in, rate_out, half=24):
    """Windowed-sinc resampling with a low-pass at 0.45 of the lower rate."""
    cut = 0.45 * min(rate_in, rate_out) / rate_in * 2  # of the input Nyquist
    n_out = int(len(x) * rate_out / rate_in)
    out = []
    for j in range(n_out):
        t = j * rate_in / rate_out
        c = int(t)
        acc = 0.0
        for i in range(c - half, c + half + 1):
            if 0 <= i < len(x):
                d = t - i
                win = 0.5 + 0.5 * math.cos(math.pi * d / (half + 1)) if abs(d) < half + 1 else 0
                acc += x[i] * cut * sinc(cut * d) * win
        out.append(acc)
    return out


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
        # the decoder's own reconstruction, so the encoder tracks it exactly
        d = step >> 3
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
    x, rate = read_mono(SRC)
    start = next(i for i, v in enumerate(x) if abs(v) > 300)  # the silence before the chime
    x = x[max(0, start - int(rate * 0.005)):]
    y = resample(x, rate * SPEED, RATE)  # played SPEED times faster
    end = max(i for i, v in enumerate(y) if abs(v) > 150) + 1
    y = y[:end]
    fade = int(RATE * 0.04)
    for i in range(fade):
        y[end - fade + i] *= 1 - i / fade
    k = PEAK / max(abs(v) for v in y)
    y = [max(-32768, min(32767, round(v * k))) for v in y]
    data = adpcm(y)
    # interpolation filter, UP phases of TAPS taps, gain 1 per phase (Q15)
    phases = []
    for p in range(UP):
        h = []
        for t in range(TAPS):
            d = (t - TAPS // 2 + 1) - p / UP
            win = 0.5 + 0.5 * math.cos(math.pi * d / (TAPS // 2 + 0.5))
            h.append(sinc(d * 0.9) * win)
        g = sum(h)
        phases.append([round(v / g * 32768) for v in h])
    with open(DST, "w") as f:
        f.write("#pragma once\n// Wake word chime, made by tools/wake_chime.py from design/wake/chime.wav: do not edit.\n")
        f.write("#include <stdint.h>\n\n")
        f.write(f"constexpr int CHIME_RATE = {RATE};\nconstexpr int CHIME_SAMPLES = {len(y)};  // {len(y) / RATE:.2f} s\n")
        f.write(f"constexpr int CHIME_UP = {UP}, CHIME_TAPS = {TAPS};\n")
        f.write("static const int16_t CHIME_FIR[CHIME_UP][CHIME_TAPS] = {\n")
        for h in phases:
            f.write("  { " + ", ".join(str(v) for v in h) + " },\n")
        f.write("};\n")
        f.write(f"static const uint8_t CHIME_ADPCM[{len(data)}] = {{  // IMA ADPCM, low nibble first\n")
        for i in range(0, len(data), 24):
            f.write("  " + ",".join(f"0x{b:02X}" for b in data[i:i + 24]) + ",\n")
        f.write("};\n")
    print(f"{DST}: {len(y)} samples, {len(y) / RATE:.2f} s, {len(data)} bytes")


if __name__ == "__main__":
    main()
