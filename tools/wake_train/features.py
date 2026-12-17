# Augmented spectrogram features (training / validation / testing) for each sample folder, as in microWakeWord's
# notebook: noise, music, room echo, EQ, distortion, pitch, gain; the wake word ends 0.2 s before the window end.
import os, sys
from mmap_ninja.ragged import RaggedMmap
from microwakeword.audio.augmentation import Augmentation
from microwakeword.audio.clips import Clips
from microwakeword.audio.spectrograms import SpectrogramGeneration

W = '/Volumes/1TB_Samsung/wakeword-kitt'
D = f'{W}/data'

def build(name, rep_train=2, rep_eval=1):
    # name[:rep]: a small set (the user's own voice) is augmented rep times over, each time differently
    clips = Clips(input_directory=f'{W}/samples/{name}', file_pattern='*.wav', max_clip_duration_s=None,
                  remove_silence=False, random_split_seed=10, split_count=0.1)
    aug = Augmentation(augmentation_duration_s=3.2,
                       augmentation_probabilities={"SevenBandParametricEQ": 0.1, "TanhDistortion": 0.1,
                                                   "PitchShift": 0.1, "BandStopFilter": 0.1, "AddColorNoise": 0.1,
                                                   "AddBackgroundNoise": 0.75, "Gain": 1.0, "RIR": 0.5},
                       impulse_paths=[f'{D}/mit_rirs'], background_paths=[f'{D}/fma_16k', f'{D}/audioset_16k', f'{D}/printer_16k'],
                       background_min_snr_db=-5, background_max_snr_db=10, min_jitter_s=0.195, max_jitter_s=0.205)
    out = f'{W}/features/{name}'
    for split, split_name, rep, slide in [('training', 'train', rep_train, 10), ('validation', 'validation', rep_eval, 10),
                                          ('testing', 'test', rep_eval, 1)]:
        d = f'{out}/{split}'
        if os.path.exists(f'{d}/wakeword_mmap'): continue
        os.makedirs(d, exist_ok=True)
        sg = SpectrogramGeneration(clips=clips, augmenter=aug, slide_frames=slide, step_ms=10)
        RaggedMmap.from_generator(out_dir=f'{d}/wakeword_mmap',
                                  sample_generator=sg.spectrogram_generator(split=split_name, repeat=rep),
                                  batch_size=100, verbose=True)
        print(name, split, 'done', flush=True)

if __name__ == '__main__':
    for a in sys.argv[1:]:
        n, _, r = a.partition(':')
        build(n, int(r or 2), max(1, int(r or 1) // 2))
