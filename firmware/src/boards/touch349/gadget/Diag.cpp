#ifdef BOARD_TOUCH349

#include "Diag.h"
#include "Mic.h"
#include "Radio.h"
#include "Wake.h"
#include <driver/i2c_master.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <opus.h>
#include <freertos/semphr.h>

static I2cMasterBus *bus = nullptr;

void Diag_Begin(I2cMasterBus *b) { bus = b; }

static String memJson()
{
  auto block = [](const char *name, uint32_t caps) {
    char s[160];
    snprintf(s, sizeof(s), "\"%s\":{\"free\":%u,\"largest\":%u,\"min_free\":%u,\"total\":%u}", name,
             (unsigned)heap_caps_get_free_size(caps), (unsigned)heap_caps_get_largest_free_block(caps),
             (unsigned)heap_caps_get_minimum_free_size(caps), (unsigned)heap_caps_get_total_size(caps));
    return String(s);
  };
  return "\"mem\":{" + block("internal", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) + "," +
         block("dma", MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL) + "," + block("psram", MALLOC_CAP_SPIRAM) + "}";
}

static const char *knownName(uint8_t a)
{
  switch (a) {
    case 0x18: return "ES8311 (speaker DAC)";
    case 0x20: return "TCA9554 (IO expander)";
    case 0x40: case 0x41: case 0x42: case 0x43: return "ES7210? (microphone ADC)";
    case 0x51: return "RTC";
    case 0x6A: case 0x6B: return "IMU";
    default: return "";
  }
}

static String scanJson(int &es7210)
{
  es7210 = -1;
  if (!bus) return "\"i2c\":null";
  String s = "\"i2c\":[";
  bool first = true;
  for (uint8_t a = 0x08; a < 0x78; a++) {
    if (i2c_master_probe(bus->Get_I2cBusHandle(), a, 50) != ESP_OK) continue;
    if (a >= 0x40 && a <= 0x43 && es7210 < 0) es7210 = a;
    char e[80];
    snprintf(e, sizeof(e), "%s{\"addr\":\"0x%02X\",\"name\":\"%s\"}", first ? "" : ",", a, knownName(a));
    s += e;
    first = false;
  }
  return s + "]";
}

struct Level {
  int64_t sum = 0;
  uint64_t sq = 0;
  int peak = 0;
  int16_t lo = 32767, hi = -32768;
  void add(int16_t v)
  {
    sum += v;
    sq += (int32_t)v * v;
    if (abs(v) > peak) peak = abs(v);
    if (v < lo) lo = v;
    if (v > hi) hi = v;
  }
  String json(const char *name, uint32_t n) const
  {
    double mean = n ? (double)sum / n : 0, rms = n ? sqrt((double)sq / n - mean * mean) : 0;
    char s[160];
    snprintf(s, sizeof(s), "\"%s\":{\"mean\":%.1f,\"rms\":%.1f,\"rms_dbfs\":%.1f,\"peak\":%d,\"min\":%d,\"max\":%d}", name,
             mean, rms, rms > 0 ? 20 * log10(rms / 32768.0) : -999.0, peak, lo, hi);
    return String(s);
  }
};

static String micJson(int addr, int ms)
{
  if (addr < 0) return "\"mic\":{\"error\":\"no ES7210 on the I2C bus\"}";
  ms = constrain(ms, 200, 5000);
  String note;
  Wake_Release();
  if (!Mic_Start(30, &note)) return "\"mic\":{\"error\":\"" + note + "\"}";
  Level left, right;
  uint32_t frames = 0, zero_frames = 0;
  // MIC1 against MIC2: correlation at lags of -LAG..LAG samples (one sample = 21 mm of sound at 16 kHz). A snap at
  // one end of the board gives the delay, so the spacing; the correlation says how alike the two mics hear the room.
  static constexpr int LAG = 8;
  double xc[2 * LAG + 1] = {}, el = 0, er = 0;
  int16_t hist_l[LAG + 1] = {}, hist_r[LAG + 1] = {};  // the last LAG+1 samples of each
  static int16_t buf[256 * 2];
  uint32_t t0 = millis(), settle = 150;  // skip the ADC's start-up
  while (millis() - t0 < (uint32_t)ms + settle) {
    int got = Mic_ReadStereo(buf, 256, 100);
    if (millis() - t0 < settle) continue;
    for (int i = 0; i < got; i++) {
      left.add(buf[i * 2]);
      right.add(buf[i * 2 + 1]);
      memmove(hist_l + 1, hist_l, LAG * sizeof(int16_t));
      memmove(hist_r + 1, hist_r, LAG * sizeof(int16_t));
      hist_l[0] = buf[i * 2];
      hist_r[0] = buf[i * 2 + 1];
      // lag k > 0: MIC2 hears it k samples after MIC1, i.e. L[n-k] with R[n]
      xc[LAG] += (double)hist_l[0] * hist_r[0];
      for (int k = 1; k <= LAG; k++) {
        xc[LAG + k] += (double)hist_l[k] * hist_r[0];
        xc[LAG - k] += (double)hist_l[0] * hist_r[k];
      }
      el += (double)buf[i * 2] * buf[i * 2];
      er += (double)buf[i * 2 + 1] * buf[i * 2 + 1];
      if (!buf[i * 2] && !buf[i * 2 + 1]) zero_frames++;
      frames++;
    }
  }
  Mic_Stop();
  String s = "\"mic\":{\"addr\":\"0x" + String(addr, HEX) + "\",\"note\":\"" + note + "\"";
  s += ",\"rate\":" + String(MIC_RATE) + ",\"ms\":" + String(ms) + ",\"frames\":" + String(frames) +
       ",\"zero_frames\":" + String(zero_frames) + "," + left.json("left_mic1", frames) + "," +
       right.json("right_mic2", frames);
  double norm = sqrt(el * er);
  int best = 0;
  for (int k = -LAG; k <= LAG; k++)
    if (fabs(xc[LAG + k]) > fabs(xc[LAG + best])) best = k;
  char c[96];
  snprintf(c, sizeof(c), ",\"corr0\":%.3f,\"best_lag\":%d,\"corr_best\":%.3f,\"lags\":[", norm > 0 ? xc[LAG] / norm : 0.0,
           best, norm > 0 ? xc[LAG + best] / norm : 0.0);
  s += c;
  for (int k = -LAG; k <= LAG; k++) s += String(norm > 0 ? xc[LAG + k] / norm : 0.0, 2) + (k < LAG ? "," : "]");
  return s + "}";
}

// ---------------------------------------------------------------------------------------------------------------
// Opus as xiaozhi uses it: 16 kHz mono, 60 ms frames up; decode the same packets back. Runs in its own task, with its
// stack in PSRAM or internal RAM, and reports the time per frame and the stack used (libopus allocates on the stack).

struct OpusBench {
  int complexity;
  bool psram_stack;
  uint32_t enc_us_avg, enc_us_max, dec_us_avg, dec_us_max, bytes, frames;
  int enc_size, dec_size, err;
  uint32_t stack_used;
  SemaphoreHandle_t done;
};

static constexpr int OB_STACK = 48 * 1024;

static void opusBenchTask(void *arg)
{
  OpusBench &b = *(OpusBench *)arg;
  const int N = 960;  // 60 ms at 16 kHz
  int16_t *pcm = (int16_t *)heap_caps_malloc(N * 2, MALLOC_CAP_SPIRAM);
  int16_t *out = (int16_t *)heap_caps_malloc(N * 2 * 2, MALLOC_CAP_SPIRAM);
  uint8_t pkt[400];
  b.enc_size = opus_encoder_get_size(1);
  b.dec_size = opus_decoder_get_size(1);
  OpusEncoder *enc = (OpusEncoder *)heap_caps_malloc(b.enc_size, MALLOC_CAP_SPIRAM);
  OpusDecoder *dec = (OpusDecoder *)heap_caps_malloc(b.dec_size, MALLOC_CAP_SPIRAM);
  b.err = opus_encoder_init(enc, 16000, 1, OPUS_APPLICATION_VOIP);
  if (!b.err) b.err = opus_decoder_init(dec, 16000, 1);
  if (!b.err) {
    opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(b.complexity));
    opus_encoder_ctl(enc, OPUS_SET_DTX(1));
    uint64_t et = 0, dt = 0;
    uint32_t seed = 1;
    for (int f = 0; f < 50; f++) {  // 3 s of a voice-like signal: two tones with a wobble and some noise
      for (int i = 0; i < N; i++) {
        float t = (f * N + i) / 16000.0f;
        seed = seed * 1103515245 + 12345;
        pcm[i] = (int16_t)(4000 * sinf(2 * PI * (180 + 40 * sinf(3 * t)) * t) + 2000 * sinf(2 * PI * 900 * t) +
                           ((int)(seed >> 16) % 600) - 300);
      }
      uint32_t t0 = micros();
      int n = opus_encode(enc, pcm, N, pkt, sizeof(pkt));
      uint32_t t1 = micros();
      if (n < 0) { b.err = n; break; }
      int m = opus_decode(dec, pkt, n, out, N * 2, 0);
      uint32_t t2 = micros();
      if (m < 0) { b.err = m; break; }
      et += t1 - t0;
      dt += t2 - t1;
      b.enc_us_max = max(b.enc_us_max, t1 - t0);
      b.dec_us_max = max(b.dec_us_max, t2 - t1);
      b.bytes += n;
      b.frames++;
    }
    if (b.frames) {
      b.enc_us_avg = et / b.frames;
      b.dec_us_avg = dt / b.frames;
    }
  }
  free(enc);
  free(dec);
  free(pcm);
  free(out);
  b.stack_used = OB_STACK - uxTaskGetStackHighWaterMark(nullptr);
  xSemaphoreGive(b.done);
  vTaskDelete(nullptr);
}

static String opusJson(int complexity, bool psram_stack)
{
  OpusBench b = {};
  b.complexity = constrain(complexity, 0, 10);
  b.psram_stack = psram_stack;
  b.done = xSemaphoreCreateBinary();
  StackType_t *stack = (StackType_t *)heap_caps_malloc(OB_STACK, psram_stack ? MALLOC_CAP_SPIRAM : (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  static StaticTask_t tcb;  // the TCB stays in internal RAM
  if (!stack) return "\"opus\":{\"error\":\"no memory for the stack\"}";
  xTaskCreateStaticPinnedToCore(opusBenchTask, "opusbench", OB_STACK, &b, 2, stack, &tcb, 1);
  xSemaphoreTake(b.done, portMAX_DELAY);
  delay(20);  // let the task finish deleting itself before its stack goes
  free(stack);
  vSemaphoreDelete(b.done);
  char s[400];
  snprintf(s, sizeof(s),
           "\"opus\":{\"complexity\":%d,\"stack\":\"%s\",\"err\":%d,\"frames\":%u,\"frame_ms\":60,\"enc_us_avg\":%u,"
           "\"enc_us_max\":%u,\"dec_us_avg\":%u,\"dec_us_max\":%u,\"kbit_s\":%.1f,\"encoder_bytes\":%d,"
           "\"decoder_bytes\":%d,\"stack_used\":%u}",
           b.complexity, psram_stack ? "psram" : "internal", b.err, (unsigned)b.frames, (unsigned)b.enc_us_avg,
           (unsigned)b.enc_us_max, (unsigned)b.dec_us_avg, (unsigned)b.dec_us_max,
           b.frames ? b.bytes * 8.0 / (b.frames * 60.0) : 0.0, b.enc_size, b.dec_size, (unsigned)b.stack_used);
  return String(s);
}

// Full duplex check: 0.5 s of quiet, then white noise on the speaker for 1 s. Slot 2 (MIC3) should carry the speaker's
// own signal; MIC1 hears it through the air a little later (the lag of the best correlation).
bool Mic_AdcPoke(uint8_t reg, uint8_t val);
String Diag_Duplex(int mic_db, int ref_db, int vol, const String &pokes)
{
  size_t heap0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  String note;
  if (!Mic_DuplexStart(mic_db, ref_db, &note)) return "{\"duplex\":{\"error\":\"" + note + "\"}}";
  size_t heap1 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  for (int i = 0; i + 4 <= (int)pokes.length(); i += 5) {  // "RRVV,RRVV": ES7210 registers after the start
    Mic_AdcPoke(strtol(pokes.substring(i, i + 2).c_str(), nullptr, 16), strtol(pokes.substring(i + 2, i + 4).c_str(), nullptr, 16));
  }
  if (pokes.length()) delay(50);
  Radio_PcmBegin();  // the amplifier on
  static int16_t out[240], mic[240], ref[240];
  const int LAGS = 48;  // 3 ms
  static int16_t ref_hist[LAGS];
  static double xc[LAGS];
  for (int i = 0; i < LAGS; i++) xc[i] = 0;
  memset(ref_hist, 0, sizeof(ref_hist));
  double ee = 0, mm = 0;
  Level quiet[2], loud[2];
  uint32_t got_q = 0, got_l = 0, seed = 1;
  // the speaker queue runs ahead of the mics by what is queued: count the blocks in, not the time
  Mic_CapFlush();
  for (int blk = 0; blk < 100; blk++) {  // 1.5 s: 0.5 s quiet, 1 s noise
    bool on_out = blk >= 33;
    for (int i = 0; i < 240; i++) {
      seed = seed * 1664525 + 1013904223;
      out[i] = on_out ? (int16_t)((int32_t)(seed >> 16) - 32768) / 4 : 0;
    }
    Mic_PlayPush(out, 240, vol, 500);
    if (!Mic_CapRead(mic, ref, 240, 200)) break;
    bool on = blk >= 40;  // past the queue's delay
    if (blk >= 33 && blk < 40) continue;
    for (int i = 0; i < 240; i++) {
      (on ? loud : quiet)[0].add(mic[i]);
      (on ? loud : quiet)[1].add(ref[i]);
      memmove(ref_hist + 1, ref_hist, (LAGS - 1) * 2);
      ref_hist[0] = ref[i];
      if (on) {
        double m = mic[i];
        for (int l = 0; l < LAGS; l++) xc[l] += m * ref_hist[l];  // mic1 now against the reference l samples ago
        ee += (double)ref_hist[0] * ref_hist[0];
        mm += m * m;
      }
    }
    (on ? got_l : got_q) += 240;
  }
  String raw = "lost " + String(Mic_CapLost());
  Radio_PcmEnd();
  Mic_DuplexStop();
  String s = "{\"duplex\":{\"raw\":\"" + raw + "\",\"note\":\"" + note + "\",\"internal_before\":" + String(heap0) + ",\"internal_duplex\":" + String(heap1) +
             ",\"internal_after\":" + String(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)) + ",\"frames_quiet\":" + String(got_q) +
             ",\"frames_tone\":" + String(got_l);
  static const char *const NAMES[] = { "mic1", "mic3_ref" };
  for (int c = 0; c < 2; c++) {
    s += ",\"" + String(NAMES[c]) + "\":{" + quiet[c].json("quiet", got_q) + "," + loud[c].json("tone", got_l) + "}";
  }
  int best = 0;
  for (int l = 1; l < LAGS; l++)
    if (fabs(xc[l]) > fabs(xc[best])) best = l;
  char c[96];
  snprintf(c, sizeof(c), ",\"mic1_ref_lag\":%d,\"mic1_ref_corr\":%.3f}}", best, ee > 0 && mm > 0 ? xc[best] / sqrt(ee * mm) : 0.0);
  return s + c;
}

// Records mic and reference (stereo pairs) while the speaker plays noise (0.5 s quiet first), then runs the echo
// canceller over the recording on the device. *pairs: PSRAM, caller frees.
#include <esp_aec.h>
String Diag_AecOver(int16_t *buf, int got, int mode)
{
  aec_config_t c = {};
  c.mic_num = 1; c.ref_num = 1; c.out_num = 1; c.filter_length = 4; c.sample_rate = MIC_RATE;
  c.caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT; c.mode = (aec_mode_t)mode; c.nlp_level = AEC_NLP_LEVEL_NORMAL;
  aec_handle_t *aec = aec_create_from_config(&c);
  String r = "aec " + String(aec ? "made" : "FAILED");
  if (aec) {
    int n = aec_get_chunksize(aec);
    int16_t *m = (int16_t *)heap_caps_aligned_calloc(16, n * 3, 2, MALLOC_CAP_SPIRAM);
    double ei = 0, eo = 0, ei2 = 0, eo2 = 0;
    for (int p = 0; p + n <= got; p += n) {
      for (int i = 0; i < n; i++) { m[i] = buf[(p + i) * 2]; m[n + i] = buf[(p + i) * 2 + 1]; }
      aec_process(aec, m, m + n, m + 2 * n);
      if (p > MIC_RATE * 6 / 10) {
        bool late = p > got / 2;
        for (int i = 0; i < n; i++) {
          (late ? ei2 : ei) += (double)m[i] * m[i];
          (late ? eo2 : eo) += (double)m[2 * n + i] * m[2 * n + i];
        }
      }
    }
    r += ", chunk " + String(n) + ", erle first half " + String(eo > 0 ? 10 * log10(ei / eo) : 0, 1) + " dB, second half " +
         String(eo2 > 0 ? 10 * log10(ei2 / eo2) : 0, 1) + " dB, mode " + String(aec_get_mode_string(c.mode));
    free(m);
    aec_destroy(aec);
  }
  return r;
}

String Diag_DuplexRecord(int mic_db, int ref_db, int vol, int ms, int mode, int16_t **pairs, int *frames)
{
  *pairs = nullptr;
  *frames = 0;
  int total = MIC_RATE * ms / 1000;
  int16_t *buf = (int16_t *)heap_caps_malloc(total * 4, MALLOC_CAP_SPIRAM);
  if (!buf) return "no memory";
  String note;
  if (!Mic_DuplexStart(mic_db, ref_db, &note)) {
    free(buf);
    return note;
  }
  Radio_PcmBegin();
  static int16_t out[240], mic[240], ref[240];
  uint32_t seed = 1;
  int got = 0, blk = 0;
  Mic_CapFlush();
  while (got < total) {
    bool on = blk++ >= 33;
    for (int i = 0; i < 240; i++) {
      seed = seed * 1664525 + 1013904223;
      out[i] = on ? (int16_t)((int32_t)(seed >> 16) - 32768) / 4 : 0;
    }
    Mic_PlayPush(out, 240, vol, 500);
    if (!Mic_CapRead(mic, ref, 240, 200)) break;
    for (int i = 0; i < 240 && got < total; i++, got++) {
      buf[got * 2] = mic[i];
      buf[got * 2 + 1] = ref[i];
    }
  }
  Radio_PcmEnd();
  Mic_DuplexStop();
  String r = Diag_AecOver(buf, got, mode);
  *pairs = buf;
  *frames = got;
  return r;
}

String Diag_Report(bool mic_test, int mic_ms, int opus_complexity, bool opus_psram)
{
  int es7210 = -1;
  String s = "{" + memJson() + "," + scanJson(es7210);
  if (mic_test) s += "," + micJson(es7210, mic_ms);
  if (opus_complexity >= 0) s += "," + opusJson(opus_complexity, opus_psram);
  return s + "}";
}

#endif
