#ifdef BOARD_TOUCH349
#include "Wake.h"

#include <WiFi.h>
#include <esp_heap_caps.h>
#include <frontend.h>
#include <frontend_util.h>
#include <tensorflow/lite/micro/micro_allocator.h>
#include <tensorflow/lite/micro/micro_interpreter.h>
#include <tensorflow/lite/micro/micro_mutable_op_resolver.h>
#include <tensorflow/lite/micro/micro_resource_variable.h>
#include <tensorflow/lite/schema/schema_generated.h>

#include "Mic.h"
#include "Radio.h"
#include "Settings.h"
#include "WakeChime.h"
#include "WakeModel.h"

// Features as microWakeWord was trained on (the TFLite Micro audio frontend): 40 channels from 30 ms windows every
// WAKE_STEP_MS, 125..7500 Hz, noise reduction, PCAN and log scale. The model is a streaming one: every slice of
// features goes in once and its state variables keep the past.
static constexpr int FEATURES = 40;
static constexpr int CHUNK = 160;             // 10 ms read from the mic per turn
static constexpr int MIC_DB = 30;             // the assistant's gain
static constexpr uint32_t HOLD_MS = 2000;     // off after a release, before the mic is taken again
static constexpr int COOL_SLICES = 100;       // ~1 s after a start or a hit before a hit counts
static constexpr int VAR_ARENA = 1024;        // the model's state variables
static constexpr int TASK_STACK = 8192;
// Not before the network has settled: taken during the boot, the mic's DMA buffers split internal RAM so that the
// assistant's first TLS connection failed (64 KB free, largest block 31.7 KB: "SSL - Memory allocation failed").
static constexpr uint32_t SETTLE_MS = 20000;

static TaskHandle_t task = nullptr;
static volatile bool busy = false, hit = false, listening = false, log_on = false, sim = false, chiming = false;
static volatile uint32_t hold_until = 0;
static volatile int soft_gain = 4;  // 2 missed more of the Mac's voices at a metre
static volatile float cutoff = WAKE_CUTOFF;

// state for /cmd wake
static volatile uint32_t hits = 0, invokes = 0, invoke_us_sum = 0, invoke_us_max = 0, lost = 0;
static volatile uint8_t peak = 0;     // highest window average since the last /cmd wake
static volatile int last_error = 0;   // 0 = fine
static const char *why = "starting";  // why it is not listening
static uint32_t int_free_before = 0, int_free_after = 0;

static FrontendState fe;
static tflite::MicroInterpreter *interp = nullptr;
static uint8_t probs[WAKE_WINDOW];
static int prob_i = 0, slice = 0, cool = COOL_SLICES;

static bool modelUp()
{
  if (interp) return true;
  int_free_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  FrontendConfig cfg;
  cfg.window.size_ms = 30;
  cfg.window.step_size_ms = WAKE_STEP_MS;
  cfg.filterbank.num_channels = FEATURES;
  cfg.filterbank.lower_band_limit = 125.0f;
  cfg.filterbank.upper_band_limit = 7500.0f;
  cfg.noise_reduction.smoothing_bits = 10;
  cfg.noise_reduction.even_smoothing = 0.025f;
  cfg.noise_reduction.odd_smoothing = 0.06f;
  cfg.noise_reduction.min_signal_remaining = 0.05f;
  cfg.pcan_gain_control.enable_pcan = 1;
  cfg.pcan_gain_control.strength = 0.95f;
  cfg.pcan_gain_control.offset = 80.0f;
  cfg.pcan_gain_control.gain_bits = 21;
  cfg.log_scale.enable_log = 1;
  cfg.log_scale.scale_shift = 6;
  if (!FrontendPopulateState(&cfg, &fe, MIC_RATE)) {
    last_error = 1;
    return false;
  }
  static tflite::MicroMutableOpResolver<20> ops;
  static bool ops_ok = false;
  if (!ops_ok) {
    ops.AddCallOnce();
    ops.AddVarHandle();
    ops.AddReshape();
    ops.AddReadVariable();
    ops.AddStridedSlice();
    ops.AddConcatenation();
    ops.AddAssignVariable();
    ops.AddConv2D();
    ops.AddMul();
    ops.AddAdd();
    ops.AddMean();
    ops.AddFullyConnected();
    ops.AddLogistic();
    ops.AddQuantize();
    ops.AddDepthwiseConv2D();
    ops.AddAveragePool2D();
    ops.AddMaxPool2D();
    ops.AddPad();
    ops.AddPack();
    ops.AddSplitV();
    ops_ok = true;
  }
  // Both arenas in PSRAM: internal RAM is kept for TLS.
  uint8_t *var_arena = (uint8_t *)heap_caps_malloc(VAR_ARENA, MALLOC_CAP_SPIRAM);
  uint8_t *arena = (uint8_t *)heap_caps_aligned_alloc(16, WAKE_ARENA, MALLOC_CAP_SPIRAM);
  if (!var_arena || !arena) {
    last_error = 2;
    return false;
  }
  tflite::MicroAllocator *ma = tflite::MicroAllocator::Create(var_arena, VAR_ARENA);
  tflite::MicroResourceVariables *vars = tflite::MicroResourceVariables::Create(ma, 20);
  void *mem = heap_caps_malloc(sizeof(tflite::MicroInterpreter), MALLOC_CAP_SPIRAM);
  interp = new (mem) tflite::MicroInterpreter(tflite::GetModel(WAKE_MODEL), ops, arena, WAKE_ARENA, vars);
  if (interp->AllocateTensors() != kTfLiteOk) {
    last_error = 3;
    Serial.println("wake: AllocateTensors failed");
    return false;
  }
  TfLiteTensor *in = interp->input(0);
  if (in->dims->size != 3 || in->dims->data[2] != FEATURES || in->type != kTfLiteInt8) {
    last_error = 4;
    Serial.println("wake: unexpected model input");
    return false;
  }
  int_free_after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  Serial.printf("wake: \"%s\" ready, stride %d, arena used %u of %d, internal RAM %u -> %u\n", WAKE_WORD,
                (int)in->dims->data[1], (unsigned)interp->arena_used_bytes(), WAKE_ARENA, (unsigned)int_free_before,
                (unsigned)int_free_after);
  return true;
}

static void resetScores()
{
  memset(probs, 0, sizeof(probs));
  cool = COOL_SLICES;
  slice = 0;
  FrontendReset(&fe);
}

// One slice of features through the model; true when the wake word was heard.
static bool feed(const uint16_t *v)
{
  TfLiteTensor *in = interp->input(0);
  int stride = in->dims->data[1];
  int8_t *dst = in->data.int8 + FEATURES * slice;
  for (int i = 0; i < FEATURES; i++) {
    // frontend 0..~670 -> the int8 the model was quantized for: (v / 25.6 / 26) * 256 - 128
    int32_t x = ((int32_t)v[i] * 256 + 333) / 666 - 128;
    dst[i] = (int8_t)constrain(x, -128, 127);
  }
  if (cool > 0) cool--;
  if (++slice < stride) return false;
  slice = 0;
  uint32_t t0 = micros();
  if (interp->Invoke() != kTfLiteOk) {
    last_error = 5;
    return false;
  }
  uint32_t us = micros() - t0;
  invokes++;
  invoke_us_sum += us;
  if (us > invoke_us_max) invoke_us_max = us;
  probs[prob_i] = interp->output(0)->data.uint8[0];
  prob_i = (prob_i + 1) % WAKE_WINDOW;
  int sum = 0;
  for (uint8_t p : probs) sum += p;
  uint8_t avg = sum / WAKE_WINDOW;
  if (avg > peak) peak = avg;
  if (log_on && avg > 64) Serial.printf("wake: %.2f\n", avg / 255.0f);
  return cool == 0 && sum > cutoff * 255 * WAKE_WINDOW;
}

// The chime (WakeChime.h): 8 kHz IMA ADPCM, decoded whole into PSRAM, then 2x up through the interpolation filter to
// the duplex the assistant listens on (16 kHz, speaker and mics on I2S0), at the radio's volume. The duplex stays on
// for the assistant, which flushes what the mics heard of the chime. Not through the radio's own channel: building its
// 32 KB of internal DMA buffers again while the assistant's TLS connected took internal RAM down to 8.5 KB.
// Blocks for its length (~1.1 s).
static void playChime(bool keep_duplex)
{
  int16_t *x = (int16_t *)heap_caps_malloc((CHIME_SAMPLES + CHIME_TAPS) * sizeof(int16_t), MALLOC_CAP_SPIRAM);
  if (!x) return;
  static const int8_t INDEX[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };
  static const uint16_t STEPS[89] = { 7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50,
    55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494,
    544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
    3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818,
    18500, 20350, 22385, 24623, 27086, 29794, 32767 };
  const int pad = CHIME_TAPS / 2 - 1;  // the filter looks this many samples back, and one more ahead
  int pred = 0, idx = 0;
  for (int i = 0; i < pad; i++) x[i] = 0;
  for (int i = 0; i < CHIME_SAMPLES; i++) {
    int code = (CHIME_ADPCM[i / 2] >> (4 * (i & 1))) & 15, step = STEPS[idx], d = step >> 3;
    if (code & 4) d += step;
    if (code & 2) d += step >> 1;
    if (code & 1) d += step >> 2;
    pred = constrain(code & 8 ? pred - d : pred + d, -32768, 32767);
    idx = constrain(idx + INDEX[code & 7], 0, 88);
    x[pad + i] = pred;
  }
  for (int i = pad + CHIME_SAMPLES; i < CHIME_SAMPLES + CHIME_TAPS; i++) x[i] = 0;
  chiming = true;
  if (Mic_DuplexStart(MIC_DB, 0)) {  // the assistant's gains (MIC_GAIN_DB, REF_GAIN_DB)
    Radio_PcmBegin();  // the speaker amplifier on, as the assistant's voice does (the radio's channel stays released)
    static int16_t out[80 * CHIME_UP];
    for (int i0 = 0; i0 < CHIME_SAMPLES; i0 += 80) {
      int n = min(80, CHIME_SAMPLES - i0);
      for (int i = 0; i < n; i++) {
        const int16_t *h = x + i0 + i;  // x[i - pad .. i + TAPS - 1 - pad]
        for (int p = 0; p < CHIME_UP; p++) {
          int32_t acc = 0;
          for (int t = 0; t < CHIME_TAPS; t++) acc += (int32_t)CHIME_FIR[p][t] * h[t];
          out[i * CHIME_UP + p] = (int16_t)constrain(acc >> 15, -32768, 32767);
        }
      }
      Mic_PlayPush(out, n * CHIME_UP, Radio_Volume(), 500);
    }
    for (int i = 0; i < 150 && Mic_PlayPending() > 0; i++) delay(10);
    Radio_PcmEnd();
    if (!keep_duplex) Mic_DuplexStop();
  }
  chiming = false;
  heap_caps_free(x);
}

// Why the mic may not be taken now, or nullptr.
static const char *blocked()
{
  if (!settings::assistWake()) return "off in settings";
  static uint32_t online_ms = 0;
  if (WiFi.status() != WL_CONNECTED) {
    online_ms = 0;
    if (!listening) return "offline";
  } else if (!online_ms) {
    online_ms = millis() | 1;
  }
  if (!listening && online_ms && millis() - online_ms < SETTLE_MS) return "network settling";
  if (busy) return "assistant page";
  if (Radio_On() || Radio_State() != RadioState::Off) return "radio";
  if (Radio_PcmActive()) return "voice playing";
  if (Mic_DuplexRunning()) return "duplex";
  if ((int32_t)(hold_until - millis()) > 0) return "sound";
  if (!listening && Mic_Running()) return "mic in use";
  return nullptr;
}

static void wakeTask(void *)
{
  static int16_t buf[CHUNK];
  for (;;) {
    const char *b = blocked();
    if (b) {
      why = b;
      if (listening) {
        Mic_Stop();
        listening = false;
      }
      delay(50);
      continue;
    }
    if (!listening) {
      if (!modelUp()) {
        why = "model failed";
        hold_until = millis() + 60000;
        continue;
      }
      String note;
      if (!Mic_Start(MIC_DB, &note, true)) {
        why = "mic failed";
        hold_until = millis() + HOLD_MS;
        Serial.println("wake: mic: " + note);
        continue;
      }
      resetScores();
      listening = true;
      why = "";
    }
    if (!Mic_ReadMono(buf, CHUNK, soft_gain, 100)) {
      lost++;
      continue;
    }
    bool heard = sim;
    sim = false;
    const int16_t *p = buf;
    size_t left = CHUNK;
    while (left > 0) {
      size_t used = 0;
      FrontendOutput out = FrontendProcessSamples(&fe, p, left, &used);
      p += used;
      left -= used;
      if (out.size == FEATURES && feed(out.values)) heard = true;
      if (used == 0) break;
    }
    if (heard) {
      hits++;
      Serial.printf("wake: \"%s\" heard\n", WAKE_WORD);
      Mic_Stop();  // the assistant takes the mic next
      listening = false;
      hold_until = millis() + HOLD_MS;
      chiming = true;  // before the hit: the assistant waits for the chime to end
      hit = true;
      playChime(true);  // the assistant listens on the same duplex
      hold_until = millis() + HOLD_MS;
    }
  }
}

void Wake_Begin()
{
  if (task) return;
  StackType_t *stack = (StackType_t *)heap_caps_malloc(TASK_STACK, MALLOC_CAP_SPIRAM);
  static StaticTask_t tcb;
  if (stack) task = xTaskCreateStaticPinnedToCore(wakeTask, "wake", TASK_STACK, nullptr, 1, stack, &tcb, 0);
}

void Wake_Release()
{
  hold_until = millis() + HOLD_MS;
  if (!task || xTaskGetCurrentTaskHandle() == task) return;
  for (int i = 0; i < 40 && listening; i++) delay(5);
}

void Wake_SetBusy(bool b) { busy = b; }

bool Wake_TakeHit()
{
  if (!hit) return false;
  hit = false;
  return true;
}

bool Wake_Listening() { return listening; }
bool Wake_Chiming() { return chiming; }

bool Wake_Toggle()
{
  String err;
  settings::apply(settings::assistWake() ? "wake=off\n" : "wake=on\n", err);
  return settings::assistWake();
}

String Wake_Command(const String &arg)
{
  if (arg == "sim") {
    if (listening) sim = true;
    else hit = true;
  } else if (arg == "chime") {
    if (!listening && !chiming && !Mic_DuplexRunning()) playChime(false);
  } else if (arg == "log1" || arg == "log0") {
    log_on = arg == "log1";
  } else if (arg.startsWith("gain")) {
    soft_gain = constrain(arg.substring(4).toInt(), 1, 8);
  } else if (arg.startsWith("cut")) {  // cut90 = 0.90
    cutoff = constrain(arg.substring(3).toInt(), 50, 99) / 100.0f;
  }
  uint32_t n = invokes;
  char out[480];
  snprintf(out, sizeof(out),
           "{\"word\":\"%s\",\"on\":%s,\"listening\":%s,\"why\":\"%s\",\"hits\":%u,\"peak\":%.2f,\"cutoff\":%.2f,"
           "\"invokes\":%u,\"invoke_us_avg\":%u,\"invoke_us_max\":%u,\"lost\":%u,\"gain\":%d,\"error\":%d,"
           "\"internal_before\":%u,\"internal_after\":%u,\"internal_free\":%u,\"internal_largest\":%u,\"internal_min\":%u}",
           WAKE_WORD, settings::assistWake() ? "true" : "false", listening ? "true" : "false", why, (unsigned)hits,
           peak / 255.0f, (float)cutoff, (unsigned)n, n ? (unsigned)(invoke_us_sum / n) : 0u, (unsigned)invoke_us_max,
           (unsigned)lost, soft_gain, last_error, (unsigned)int_free_before, (unsigned)int_free_after,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
  peak = 0;
  invoke_us_max = 0;
  return out;
}
#endif
