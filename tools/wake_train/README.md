# Training the wake word ("Hey KITT" / "Ciao KITT")

One microWakeWord model for both phrases, trained on a Mac (Apple silicon, Python 3.12, about 35 GB of disk: keep the
folder `W` in the scripts on an external disk). Steps, each a script here:

1. Environment: a venv with `torch torchaudio piper-phonemize-cross==1.2.1 piper-tts webrtcvad-wheels audiomentations
   pyarrow soundfile tensorboard 'datasets<4' pymicro-features`, then `pip install -e` of
   [microWakeWord](https://github.com/kahrendt/microWakeWord), and the `mps-support` branch of
   [piper-sample-generator](https://github.com/kahrendt/piper-sample-generator) with its `en_US-libritts_r-medium.pt`
   (its `torch.load` needs `weights_only=False` with torch 2.6+). Piper's Italian voice `it_IT-serena-medium` in
   `W/voices/`.
2. `download.sh`, then `prep_noise.py`: negative features (speech, dinner party, no speech), AudioSet, FMA music and
   MIT room echoes, as 16 kHz WAV.
3. `gen_samples.py`: 3000 "Hey KITT" from ~900 English voices; "Ciao KITT" (spelled "Ciao Kittt", which the Italian
   voices say best) from the Mac's Italian voices and Serena at several speeds and pitches; look-alike phrases that
   must not wake it.
4. Your own voice (what helps most): record ~30 of each phrase with pauses, and ~15 s of the room alone, put them as
   16 kHz WAV in `W/recordings/raw/` (`1_hey.wav`, `1_ciao.wav`, ..., `rumore.wav`), run `split_rec.py`, copy the clips
   to `W/samples/pos_user/` and cut the room into `W/samples/neg_printer/`.
5. `features.py pos_hey pos_ciao neg_adv pos_user:25 neg_printer:10`, `config.py`, `train.sh` (30000 steps, ~30 min
   on an M4 Pro CPU).
6. Copy `trained/kitt/tflite_stream_state_internal_quant/stream_state_internal_quant.tflite` to
   `design/wake/hey_kitt.tflite`, set the cutoff in `hey_kitt.json` from the table the training prints, run
   `python3 tools/wake_model.py`.

The training data has mixed licenses: the model is for personal, non-commercial use.
