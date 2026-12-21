#ifdef BOARD_TOUCH349

#include "Sfx.h"
#include "../../../core/Assets.h"
#include "Radio.h"

// A clip: "SFX1", u16 rate, u16 0, u32 samples, then IMA ADPCM, low nibble first (tools/sfx.py). It is decoded on the
// fly, 80 samples at a time, and raised to the 48 kHz of Radio_PcmWrite by linear interpolation (6x from 8 kHz): the
// clips are lo-fi on purpose, the speaker is small.

namespace {

constexpr int OUT_RATE = 48000;
constexpr int BLOCK = 80;  // input samples per write

struct Clip {
  const uint8_t *adpcm;
  uint32_t samples;
  uint16_t rate;
};

bool clip(const char *name, Clip &c)
{
  uint32_t size = 0;
  const uint8_t *b = assets::find(name, &size);
  if (!b || size < 12 || memcmp(b, "SFX1", 4)) return false;
  c.rate = b[4] | b[5] << 8;
  c.samples = b[8] | b[9] << 8 | b[10] << 16 | (uint32_t)b[11] << 24;
  c.adpcm = b + 12;
  return c.rate >= 4000 && c.rate <= OUT_RATE && c.samples && 12 + (c.samples + 1) / 2 <= size;
}

volatile bool playing = false, stop_req = false;
Clip cur;

void task(void *)
{
  static const int8_t INDEX[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };
  static const uint16_t STEPS[89] = { 7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50,
    55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494,
    544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
    3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818,
    18500, 20350, 22385, 24623, 27086, 29794, 32767 };
  static int16_t out[BLOCK * (OUT_RATE / 4000)];
  const int up = OUT_RATE / cur.rate;
  if (Radio_PcmBegin()) {
    int pred = 0, idx = 0, prev = 0;
    for (uint32_t i0 = 0; i0 < cur.samples && !stop_req; i0 += BLOCK) {
      int n = (int)min<uint32_t>(BLOCK, cur.samples - i0), m = 0;
      for (int i = 0; i < n; i++) {
        uint32_t k = i0 + i;
        int code = (cur.adpcm[k / 2] >> (4 * (k & 1))) & 15, step = STEPS[idx], d = step >> 3;
        if (code & 4) d += step;
        if (code & 2) d += step >> 1;
        if (code & 1) d += step >> 2;
        pred = constrain(code & 8 ? pred - d : pred + d, -32768, 32767);
        idx = constrain(idx + INDEX[code & 7], 0, 88);
        for (int p = 1; p <= up; p++) out[m++] = (int16_t)(prev + (pred - prev) * p / up);
        prev = pred;
      }
      Radio_PcmWrite(out, m);
    }
    Radio_PcmEnd();
  }
  playing = false;
  vTaskDelete(nullptr);
}

}  // namespace

bool Sfx_Has(const char *name)
{
  Clip c;
  return clip(name, c);
}

uint32_t Sfx_Ms(const char *name)
{
  Clip c;
  return clip(name, c) ? c.samples * 1000 / c.rate : 0;
}

bool Sfx_Play(const char *name)
{
  if (playing) return false;
  Clip c;
  if (!clip(name, c)) return false;
  cur = c;
  stop_req = false;
  playing = true;
  if (xTaskCreatePinnedToCore(task, "sfx", 4096, nullptr, 3, nullptr, 1) != pdPASS) {
    playing = false;
    return false;
  }
  return true;
}

bool Sfx_Playing() { return playing; }

void Sfx_Stop()
{
  if (!playing) return;
  stop_req = true;
  for (int i = 0; i < 60 && playing; i++) delay(10);
}

#endif
