#!/bin/bash
# The datasets of microWakeWord's notebook: negative features (speech, dinner party, no speech) and noise for augmentation.
set -e
D=/Volumes/1TB_Samsung/wakeword-kitt/data
cd $D/negative_datasets
for f in dinner_party.zip dinner_party_eval.zip no_speech.zip speech.zip; do
  [ -d "${f%.zip}" ] && continue
  curl -sfL -C - -o $f "https://huggingface.co/datasets/kahrendt/microwakeword/resolve/main/$f"
  unzip -q -o $f && rm $f
  echo "ok $f"
done
cd $D/audioset  # two of the 38 parquet parts of AudioSet's balanced set (FLAC inside; prep_noise.py unpacks them)
for p in 00 09; do [ -f $p.parquet ] || curl -sfL -o $p.parquet "https://huggingface.co/datasets/agkphysics/AudioSet/resolve/main/data/bal_train/$p.parquet"; done
echo "ok audioset"
cd $D/fma
[ -f fma_xs.zip ] || [ -d fma_small ] || { curl -sfL -o fma_xs.zip "https://huggingface.co/datasets/mchl914/fma_xsmall/resolve/main/fma_xs.zip"; unzip -q -o fma_xs.zip && rm fma_xs.zip; echo "ok fma"; }
echo DONE
