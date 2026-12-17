# Positive and look-alike samples, 16 kHz mono WAV.
#   pos_hey:  "Hey KITT", ~900 English voices (piper-sample-generator, libritts_r)
#   pos_ciao: "Ciao KITT" (spelled "Ciao Kittt", which the Italian voices say best): the Mac's 9 Italian voices and
#             Piper's Serena, each at several speeds, pitches and pauses
#   neg_adv:  phrases close to the wake words, which must NOT wake it
import os, glob, shutil, subprocess, random, wave, itertools
import numpy as np, soundfile as sf
from scipy.signal import resample_poly

W = '/Volumes/1TB_Samsung/wakeword-kitt'
S = f'{W}/samples'
PY = f'{W}/venv/bin/python'
GEN = f'{W}/piper-sample-generator/generate_samples.py'
MAC = ['Alice', 'Eddy', 'Flo', 'Reed', 'Rocko', 'Sandy', 'Shelley', 'Grandma', 'Grandpa']
random.seed(7)

def english(text, n, out):
    """n clips of text from the multi-speaker English model, appended to out with a prefix."""
    tmp = f'{S}/_tmp'
    shutil.rmtree(tmp, ignore_errors=True)
    subprocess.run([PY, GEN, text, '--max-samples', str(n), '--batch-size', '50', '--output-dir', tmp],
                   check=True, stderr=subprocess.DEVNULL)
    os.makedirs(out, exist_ok=True)
    tag = text.replace(' ', '_').replace("'", '')
    for f in glob.glob(f'{tmp}/*.wav'):
        shutil.move(f, f'{out}/en_{tag}_{os.path.basename(f)}')

def write(path, a):
    sf.write(path, np.clip(a, -1, 1), 16000, subtype='PCM_16')

def warp(a, f):
    """Speed and pitch together by f (resampling), as a different voice size."""
    if f == 1.0: return a
    up, down = int(round(1000 / f)), 1000
    return resample_poly(a, up, down)

def mac(text, voice, rate):
    p = f'{S}/_say.wav'
    subprocess.run(['say', '-v', voice, '-r', str(rate), '-o', p, '--data-format=LEI16@16000', text], check=True)
    a, _ = sf.read(p, dtype='float32')
    return a

def italian(texts, out, rates, warps, serena_n):
    os.makedirs(out, exist_ok=True)
    k = 0
    for v, r, t, f in itertools.product(MAC, rates, texts, warps):
        write(f'{out}/mac_{k:05d}.wav', warp(mac(t, v, r), f)); k += 1
    from piper_tts import PiperVoice, SynthesisConfig
    voice = PiperVoice.load(f'{W}/voices/it_IT-serena-medium.onnx')
    for i in range(serena_n):
        cfg = SynthesisConfig(length_scale=random.uniform(0.75, 1.35), noise_scale=random.uniform(0.4, 1.0),
                              noise_w_scale=random.uniform(0.5, 1.1))
        p = f'{S}/_serena.wav'
        with wave.open(p, 'wb') as wf:
            voice.synthesize_wav(random.choice(texts), wf, syn_config=cfg)
        a, sr = sf.read(p, dtype='float32')
        a = resample_poly(a, 16000, sr) if sr != 16000 else a
        write(f'{out}/serena_{i:05d}.wav', warp(a, random.choice(warps)))
    print(out, k, '+', serena_n, flush=True)

if __name__ == '__main__':
    # Hey KITT
    for t in ['hey kit', 'hey kitt']:
        english(t, 1500, f'{S}/pos_hey')
    print('pos_hey', len(os.listdir(f'{S}/pos_hey')), flush=True)
    # Ciao KITT: 9 voices x 5 speeds x 3 phrasings x 5 sizes = 675, + 900 Serena
    italian(['Ciao Kittt', 'Ciao, Kittt', 'Ciao Kittt!'], f'{S}/pos_ciao', [150, 175, 200, 225, 255],
            [0.9, 0.95, 1.0, 1.05, 1.1], 900)
    # Look-alikes that must not wake it
    for t in ['hey kid', 'hey kate', 'hey cat', 'hey keith', 'hey kim', 'hey kitty', 'okay kit', 'hey ken', 'hey',
              'kit', 'a kit', 'hey jarvis', 'hey there', 'pay it', 'hey quick', 'hey chip', 'hey cap', 'hey kids']:
        english(t, 150, f'{S}/neg_adv')
    italian(['Ciao', 'Ciao Chiara', 'Ciao Kevin', 'Ciao a tutti', 'Ciao bella', 'Chi c\'è', 'Cioè', 'Ciao Kim',
             'Ciao Gigi', 'Ciao Mario', 'Kittt', 'Ciao ciao', 'Ciao caro', 'Ciao Kate', 'Ciao Cristina',
             'Gatto', 'Ciao zio', 'Ehi tu', 'Dai Kittt', 'Va bene'], f'{S}/neg_adv', [170, 220], [0.95, 1.05], 400)
    print('neg_adv', len(os.listdir(f'{S}/neg_adv')), flush=True)
