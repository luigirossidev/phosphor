# Background noise and room echo for augmentation, all as 16 kHz mono 16-bit WAV:
# MIT room impulse responses, AudioSet clips (from parquet, FLAC inside), FMA music (mp3).
import io, os, subprocess, glob, urllib.request, json
import numpy as np, soundfile as sf, pyarrow.parquet as pq
from scipy.signal import resample_poly

D = '/Volumes/1TB_Samsung/wakeword-kitt/data'

def save16(path, a, sr):
    if a.ndim > 1: a = a.mean(axis=1)
    if sr != 16000: a = resample_poly(a, 16000, sr)
    sf.write(path, np.clip(a, -1, 1), 16000, subtype='PCM_16')

# Room impulse responses
out = f'{D}/mit_rirs'; os.makedirs(out, exist_ok=True)
lst = json.load(urllib.request.urlopen('https://huggingface.co/api/datasets/davidscripka/MIT_environmental_impulse_responses/tree/main/16khz'))
for f in lst:
    p = f'{out}/{os.path.basename(f["path"])}'
    if not os.path.exists(p):
        urllib.request.urlretrieve('https://huggingface.co/datasets/davidscripka/MIT_environmental_impulse_responses/resolve/main/' + f['path'], p)
print('rirs', len(os.listdir(out)), flush=True)

# AudioSet
out = f'{D}/audioset_16k'; os.makedirs(out, exist_ok=True)
for pqf in sorted(glob.glob(f'{D}/audioset/*.parquet')):
    t = pq.read_table(pqf, columns=['audio'])
    for row in t.column('audio').to_pylist():
        p = f'{out}/{os.path.basename(row["path"]).replace(".flac", ".wav")}'
        if os.path.exists(p): continue
        try:
            a, sr = sf.read(io.BytesIO(row['bytes']), dtype='float32'); save16(p, a, sr)
        except Exception as e:
            print('skip', row['path'], e)
print('audioset', len(os.listdir(out)), flush=True)

# FMA
out = f'{D}/fma_16k'; os.makedirs(out, exist_ok=True)
for mp3 in sorted(glob.glob(f'{D}/fma/fma_small/**/*.mp3', recursive=True)):
    p = f'{out}/{os.path.basename(mp3)[:-4]}.wav'
    if not os.path.exists(p):
        subprocess.run(['ffmpeg', '-v', 'quiet', '-y', '-i', mp3, '-ac', '1', '-ar', '16000', '-sample_fmt', 's16', p])
print('fma', len(os.listdir(out)), flush=True)
