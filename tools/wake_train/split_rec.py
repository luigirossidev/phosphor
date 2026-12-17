# Cuts the user's recordings into one clip per phrase: frames louder than the printer noise floor by 10 dB, joined over
# gaps < 0.35 s, kept if 0.3..2.0 s long, padded with 0.15 s of the recording each side.
import sys, glob, os
import numpy as np, soundfile as sf
R = '/Volumes/1TB_Samsung/wakeword-kitt/recordings'
noise, _ = sf.read(f'{R}/raw/rumore.wav', dtype='float32')
def db(x): return 10 * np.log10(np.mean(x * x) + 1e-12)
F = 160  # 10 ms
nf = np.percentile([db(noise[i:i + F]) for i in range(0, len(noise) - F, F)], 90)
print('printer noise floor', round(nf, 1), 'dB')
for kind in ['hey', 'ciao']:
    out = f'{R}/{kind}'; os.makedirs(out, exist_ok=True); n = 0
    for f in sorted(glob.glob(f'{R}/raw/*_{kind}.wav')):
        a, _ = sf.read(f, dtype='float32')
        loud = np.array([db(a[i:i + F]) > nf + 10 for i in range(0, len(a) - F, F)])
        segs, start, gap = [], None, 0
        for i, l in enumerate(loud):
            if l:
                if start is None: start = i
                gap = 0; end = i
            elif start is not None:
                gap += 1
                if gap > 35: segs.append((start, end)); start = None
        if start is not None: segs.append((start, end))
        for s, e in segs:
            d = (e - s + 1) * F / 16000
            if not 0.3 <= d <= 2.0: print('  skip', os.path.basename(f), round(s * .01, 2), round(d, 2)); continue
            clip = a[max(0, s * F - 2400):(e + 1) * F + 2400]
            sf.write(f'{out}/{os.path.basename(f)[:-4]}_{n:03d}.wav', clip, 16000, subtype='PCM_16'); n += 1
    print(kind, n)
