#ifdef BOARD_TOUCH349

#include "Mic.h"
#include "Radio.h"
#include "Wake.h"
#include <driver/i2c_master.h>
#include <driver/i2s_std.h>
#include <driver/i2s_tdm.h>
#include <freertos/semphr.h>

#define MIC_DIN_PIN 6
#define MIC_MCLK_PIN 7
#define MIC_BCLK_PIN 15
#define MIC_WS_PIN 46
#define SPK_DOUT_PIN 45  // the ES8311 (speaker), for the full-duplex mode

static I2cMasterBus *bus = nullptr;
static i2c_master_dev_handle_t adc = nullptr;
static int adc_addr = -2;  // -2 = not probed yet
static i2s_chan_handle_t rx = nullptr;

void Mic_Begin(I2cMasterBus *b) { bus = b; }

int Mic_Address()
{
  if (adc_addr != -2 || !bus) return adc_addr == -2 ? -1 : adc_addr;
  adc_addr = -1;
  for (uint8_t a = 0x40; a <= 0x43; a++) {
    if (i2c_master_probe(bus->Get_I2cBusHandle(), a, 50) == ESP_OK) {
      adc_addr = a;
      break;
    }
  }
  return adc_addr;
}

// ---------------------------------------------------------------------------------------------------------------
// ES7210: a minimal setup after Espressif's esp_codec_dev driver. Slave, standard I2S, 16 bit, MIC1 and MIC2 on the
// left and right slots, MCLK = 256 fs at 16 kHz.

static bool adcWrite(uint8_t reg, uint8_t val)
{
  uint8_t b[2] = { reg, val };
  return i2c_master_transmit(adc, b, 2, 50) == ESP_OK;
}

static bool adcRead(uint8_t reg, uint8_t &val) { return i2c_master_transmit_receive(adc, &reg, 1, &val, 1, 50) == ESP_OK; }

// gain register: 0..10 = 0..30 dB in 3 dB steps, then 33, 34.5, 36, 37.5 dB
static uint8_t gainCode(int db)
{
  if (db <= 30) return (uint8_t)(max(0, db) / 3);
  if (db < 34) return 0x0B;
  if (db < 36) return 0x0C;
  if (db < 37) return 0x0D;
  return 0x0E;
}

// tdm: the four inputs on one line (MIC1, MIC2, MIC3, MIC4 in the frame); ref_gain_db: MIC3/MIC4, or -1 = gain_db
static bool adcBegin(int gain_db, String *note, bool tdm = false, int ref_gain_db = -1)
{
  if (!adc) {
    i2c_device_config_t cfg = {};
    cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    cfg.device_address = (uint16_t)adc_addr;
    cfg.scl_speed_hz = 300000;
    if (i2c_master_bus_add_device(bus->Get_I2cBusHandle(), &cfg, &adc) != ESP_OK) {
      adc = nullptr;
      if (note) *note = "add device failed";
      return false;
    }
  }
  bool ok = adcWrite(0x00, 0xFF);  // reset
  delay(10);
  ok &= adcWrite(0x00, 0x32);
  ok &= adcWrite(0x01, 0x3F);  // clocks off while configuring
  ok &= adcWrite(0x09, 0x30);  // power-up timing
  ok &= adcWrite(0x0A, 0x30);
  ok &= adcWrite(0x23, 0x2A);  // high-pass filters
  ok &= adcWrite(0x22, 0x0A);
  ok &= adcWrite(0x21, 0x2A);
  ok &= adcWrite(0x20, 0x0A);
  uint8_t mode = 0;
  ok &= adcRead(0x08, mode);
  ok &= adcWrite(0x08, mode & ~0x01);  // slave
  ok &= adcWrite(0x40, 0x43);  // analog power, VDDM 3.3 V
  ok &= adcWrite(0x41, 0x70);  // mic bias 2.87 V
  ok &= adcWrite(0x42, 0x70);
  ok &= adcWrite(0x02, 0xC1);  // 4.096 MHz / 16 kHz: adc_div 1, doubler and dll on (without the doubler it samples at 8 kHz)
  ok &= adcWrite(0x07, 0x20);  // OSR
  ok &= adcWrite(0x04, 0x01);  // LRCK = MCLK / 256
  ok &= adcWrite(0x05, 0x00);
  ok &= adcWrite(0x11, 0x60);  // 16 bit, standard I2S
  // TDM: 0x01 puts MIC1..MIC4 one after the other from the frame start (0x02, the "I2S" TDM of Espressif's driver, gave
  // MIC1 and MIC2 only with this bus setup); 0x00 plain stereo
  ok &= adcWrite(0x12, tdm ? 0x01 : 0x00);
  uint8_t g = 0x10 | gainCode(gain_db), gr = 0x10 | gainCode(ref_gain_db < 0 ? gain_db : ref_gain_db);
  ok &= adcWrite(0x43, g);  // MIC1 on, gain
  ok &= adcWrite(0x44, g);  // MIC2
  ok &= adcWrite(0x45, gr);  // MIC3: on this board the speaker's own signal (the echo reference)
  ok &= adcWrite(0x46, gr);  // MIC4 (not wired)
  for (uint8_t r = 0x47; r <= 0x4A; r++) ok &= adcWrite(r, 0x08);  // mic power
  ok &= adcWrite(0x4B, 0x00);  // MIC1/2 powered
  ok &= adcWrite(0x4C, 0x00);  // MIC3/4 powered
  ok &= adcWrite(0x06, 0x00);  // out of power down
  ok &= adcWrite(0x01, 0x00);  // all clocks on
  ok &= adcWrite(0x00, 0x71);  // release the state machine (the driver's last step; without it the data stays 0)
  ok &= adcWrite(0x00, 0x41);
  if (note) {
    uint8_t id1 = 0, id2 = 0;
    adcRead(0x3D, id1);
    adcRead(0x3E, id2);
    char s[48];
    snprintf(s, sizeof(s), "chip id 0x%02X%02X, regs", id1, id2);
    *note = s;
    static const uint8_t dump[] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x11, 0x12, 0x14, 0x15, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x4B, 0x4C };
    for (uint8_t r : dump) {
      uint8_t v = 0;
      adcRead(r, v);
      snprintf(s, sizeof(s), " %02X=%02X", r, v);
      *note += s;
    }
    if (!ok) *note += ", some writes failed";
  }
  return ok;
}

static void adcSleep()
{
  if (!adc) return;
  adcWrite(0x4B, 0xFF);
  adcWrite(0x4C, 0xFF);
  adcWrite(0x06, 0x07);
  adcWrite(0x01, 0x3F);
}

bool Mic_Start(int gain_db, String *note, bool small_dma)
{
  if (rx) return true;
  if (!bus || Mic_Address() < 0) {
    if (note) *note = "no ES7210 on the I2C bus";
    return false;
  }
  if (Radio_On() || Radio_State() != RadioState::Off) {
    if (note) *note = "the radio is on";
    return false;
  }
  i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
  chan.dma_desc_num = small_dma ? 4 : 10;
  chan.dma_frame_num = small_dma ? 160 : 240;  // 10 x 15 ms of headroom (a WebSocket write can stall a moment)
  if (i2s_new_channel(&chan, nullptr, &rx) != ESP_OK) {
    rx = nullptr;
    if (note) *note = "i2s_new_channel failed";
    return false;
  }
  i2s_std_config_t std = {
    .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(MIC_RATE),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
    .gpio_cfg = {
      .mclk = (gpio_num_t)MIC_MCLK_PIN,
      .bclk = (gpio_num_t)MIC_BCLK_PIN,
      .ws = (gpio_num_t)MIC_WS_PIN,
      .dout = I2S_GPIO_UNUSED,
      .din = (gpio_num_t)MIC_DIN_PIN,
      .invert_flags = {},
    },
  };
  std.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
  if (i2s_channel_init_std_mode(rx, &std) != ESP_OK || i2s_channel_enable(rx) != ESP_OK) {
    i2s_del_channel(rx);
    rx = nullptr;
    Radio_ReclaimPins();
    if (note) *note = "i2s init failed";
    return false;
  }
  adcBegin(gain_db, note);  // the ADC wants MCLK running while it starts
  return true;
}

bool Mic_Running() { return rx != nullptr; }

int Mic_ReadStereo(int16_t *lr, int frames, uint32_t timeout_ms)
{
  if (!rx) return 0;
  size_t got = 0;
  i2s_channel_read(rx, lr, frames * 4, &got, timeout_ms);
  return got / 4;
}

bool Mic_ReadMono(int16_t *out, int n, int gain, uint32_t timeout_ms)
{
  static int16_t lr[240 * 2];
  int done = 0;
  uint32_t t0 = millis();
  while (done < n) {
    int want = min(n - done, 240);
    int got = Mic_ReadStereo(lr, want, timeout_ms);
    for (int i = 0; i < got; i++) {
      int v = lr[i * 2] * gain;
      out[done + i] = (int16_t)constrain(v, -32768, 32767);
    }
    done += got;
    if (millis() - t0 > timeout_ms) return done >= n;
  }
  return true;
}

void Mic_Stop()
{
  if (!rx) return;
  i2s_channel_disable(rx);
  adcSleep();
  i2s_del_channel(rx);
  rx = nullptr;
  Radio_ReclaimPins();  // MCLK, BCLK and WS back to the speaker
}

// ---------------------------------------------------------------------------------------------------------------
// Full duplex: speaker and mics at once on I2S0, as Waveshare's and xiaozhi's code do on this board. The radio hands
// its channel over (Radio_I2sRelease). TX: standard I2S, 16 bit in 32-bit slots (64 BCLK a frame) to the ES8311.
// RX: TDM, four 16-bit slots in the same 64 BCLK, from the ES7210. Everything at MIC_RATE.
// A pump task moves one 15 ms block each way per turn: what goes out and what comes in stay in step, so the
// reference (MIC3) and the mic line up sample by sample for the echo canceller.

static constexpr int DX_BLOCK = 240;                 // 15 ms
static constexpr int PLAY_N = MIC_RATE / 2;          // 0.5 s queued for the speaker
static constexpr int CAP_N = MIC_RATE;               // 1 s of mic and reference pairs
static constexpr int PUMP_STACK = 4096;
static i2s_chan_handle_t dx_tx = nullptr, dx_rx = nullptr;
static SemaphoreHandle_t dx_mx = nullptr;
static TaskHandle_t dx_task = nullptr;
static volatile bool dx_run = false, dx_parked = true;
static int16_t *play_rb = nullptr, *cap_rb = nullptr;  // PSRAM; cap_rb holds pairs (mic1, ref)
static volatile uint32_t play_w = 0, play_r = 0, cap_w = 0, cap_r = 0;  // free-running counters, one writer each
static volatile uint32_t cap_lost = 0, dx_blocks = 0;
static volatile bool play_flush = false;

// Made once and never deleted (its stack is static and reused): while the duplex is off it sleeps on a notification.
static void dxPump(void *)
{
  static int16_t st[DX_BLOCK * 2], fr[DX_BLOCK * 4];
  for (;;) {
    dx_parked = false;  // before the check: a stop that saw "parked" knows the channels are not touched
    if (!dx_run) {
      dx_parked = true;
      ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
      continue;
    }
    if (play_flush) {
      play_r = play_w;
      play_flush = false;
    }
    uint32_t have = play_w - play_r;
    int m = min<uint32_t>(have, DX_BLOCK);
    for (int i = 0; i < DX_BLOCK; i++) {
      int16_t v = i < m ? play_rb[(play_r + i) % PLAY_N] : 0;
      st[i * 2] = st[i * 2 + 1] = v;
    }
    __atomic_store_n(&play_r, play_r + m, __ATOMIC_RELEASE);
    size_t done = 0;
    i2s_channel_write(dx_tx, st, sizeof(st), &done, 100);  // paces the loop: one block every 15 ms
    done = 0;
    i2s_channel_read(dx_rx, fr, sizeof(fr), &done, 100);
    int n = done / 8;
    for (int i = 0; i < n; i++) {
      if (cap_w - cap_r >= (uint32_t)CAP_N) {  // nobody reads: drop the oldest
        __atomic_store_n(&cap_r, cap_r + 1, __ATOMIC_RELEASE);
        cap_lost++;
      }
      uint32_t k = cap_w % CAP_N;
      cap_rb[k * 2] = fr[i * 4];          // MIC1
      cap_rb[k * 2 + 1] = fr[i * 4 + 2];  // MIC3: the speaker's own signal
      __atomic_store_n(&cap_w, cap_w + 1, __ATOMIC_RELEASE);
    }
    dx_blocks++;
  }
}

static void dxFree()
{
  if (dx_rx) {
    i2s_channel_disable(dx_rx);
    adcSleep();
  }
  if (dx_tx) i2s_channel_disable(dx_tx);
  if (dx_rx) i2s_del_channel(dx_rx);
  if (dx_tx) i2s_del_channel(dx_tx);
  dx_rx = dx_tx = nullptr;
}

bool Mic_DuplexStart(int gain_db, int ref_gain_db, String *note)
{
  Wake_Release();
  if (!dx_mx) dx_mx = xSemaphoreCreateMutex();
  xSemaphoreTake(dx_mx, portMAX_DELAY);
  if (dx_tx) {
    xSemaphoreGive(dx_mx);
    return true;
  }
  auto bail = [&](const String &why) {
    dxFree();
    Radio_I2sReturn();
    if (note) *note = why;
    xSemaphoreGive(dx_mx);
    return false;
  };
  if (rx) Mic_Stop();
  if (!bus || Mic_Address() < 0) {
    if (note) *note = "no ES7210 on the I2C bus";
    xSemaphoreGive(dx_mx);
    return false;
  }
  if (!play_rb) play_rb = (int16_t *)heap_caps_malloc(PLAY_N * 2, MALLOC_CAP_SPIRAM);
  if (!cap_rb) cap_rb = (int16_t *)heap_caps_malloc(CAP_N * 4, MALLOC_CAP_SPIRAM);
  if (!play_rb || !cap_rb) {
    if (note) *note = "no memory for the rings";
    xSemaphoreGive(dx_mx);
    return false;
  }
  if (!Radio_I2sRelease()) {
    if (note) *note = "the radio did not let go of I2S0";
    xSemaphoreGive(dx_mx);
    return false;
  }
  i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  chan.dma_desc_num = 4;  // 60 ms each way; internal RAM is short while the assistant's TLS is open
  chan.dma_frame_num = DX_BLOCK;
  chan.auto_clear = true;  // silence if the pump is late
  if (i2s_new_channel(&chan, &dx_tx, &dx_rx) != ESP_OK) {
    dx_tx = dx_rx = nullptr;
    return bail("i2s_new_channel (duplex) failed");
  }
  i2s_std_config_t std = {
    .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(MIC_RATE),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
    .gpio_cfg = {
      .mclk = (gpio_num_t)MIC_MCLK_PIN,
      .bclk = (gpio_num_t)MIC_BCLK_PIN,
      .ws = (gpio_num_t)MIC_WS_PIN,
      .dout = (gpio_num_t)SPK_DOUT_PIN,
      .din = I2S_GPIO_UNUSED,
      .invert_flags = {},
    },
  };
  std.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
  std.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;  // 64 BCLK a frame, room for the four TDM slots coming in
  i2s_tdm_config_t tdm = {
    .clk_cfg = I2S_TDM_CLK_DEFAULT_CONFIG(MIC_RATE),
    .slot_cfg = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO,
                                                    (i2s_tdm_slot_mask_t)(I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3)),
    .gpio_cfg = {
      .mclk = (gpio_num_t)MIC_MCLK_PIN,
      .bclk = (gpio_num_t)MIC_BCLK_PIN,
      .ws = (gpio_num_t)MIC_WS_PIN,
      .dout = I2S_GPIO_UNUSED,
      .din = (gpio_num_t)MIC_DIN_PIN,
      .invert_flags = {},
    },
  };
  tdm.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
  tdm.clk_cfg.bclk_div = 4;  // 256 fs / 64 BCLK
  esp_err_t e1 = i2s_channel_init_std_mode(dx_tx, &std);
  esp_err_t e2 = i2s_channel_init_tdm_mode(dx_rx, &tdm);
  esp_err_t e3 = e1 == ESP_OK ? i2s_channel_enable(dx_tx) : e1;
  esp_err_t e4 = e2 == ESP_OK ? i2s_channel_enable(dx_rx) : e2;
  if (e1 != ESP_OK || e2 != ESP_OK || e3 != ESP_OK || e4 != ESP_OK)
    return bail(String("duplex init: tx ") + esp_err_to_name(e1) + "/" + esp_err_to_name(e3) + ", rx " + esp_err_to_name(e2) + "/" +
                esp_err_to_name(e4));
  adcBegin(gain_db, note, true, ref_gain_db);  // the ADC wants MCLK running while it starts
  play_w = play_r = cap_w = cap_r = 0;
  play_flush = false;
  cap_lost = dx_blocks = 0;
  dx_run = true;
  // the stack in PSRAM (internal RAM is short); the pump only moves samples and calls the I2S driver
  if (!dx_task) {
    static StaticTask_t tcb;
    StackType_t *stack = (StackType_t *)heap_caps_malloc(PUMP_STACK, MALLOC_CAP_SPIRAM);
    if (stack) dx_task = xTaskCreateStaticPinnedToCore(dxPump, "dxpump", PUMP_STACK, nullptr, 6, stack, &tcb, 1);
    if (!dx_task) {
      dx_run = false;
      return bail("no pump task");
    }
  }
  xTaskNotifyGive(dx_task);
  xSemaphoreGive(dx_mx);
  return true;
}

bool Mic_DuplexRunning() { return dx_run; }

void Mic_DuplexStop()
{
  if (!dx_mx) return;
  xSemaphoreTake(dx_mx, portMAX_DELAY);
  if (dx_tx) {
    dx_run = false;
    for (int i = 0; i < 50 && !dx_parked; i++) delay(5);  // the pump ends its block (<= 15 ms, 100 ms at worst)
    dxFree();
    Radio_I2sReturn();
    Serial.printf("mic: duplex off, internal free %u, min %u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
  }
  xSemaphoreGive(dx_mx);
}

int Mic_PlayPush(const int16_t *mono, int n, int volume_pct, uint32_t timeout_ms)
{
  if (!dx_run) return 0;
  // the same square law as the radio, 2 dB lower: at full volume the reference (MIC3, at its lowest gain) clipped
  int32_t k = volume_pct * volume_pct * 26000 / 10000;
  uint32_t t0 = millis();
  int done = 0;
  while (done < n && dx_run) {
    uint32_t room = PLAY_N - (play_w - __atomic_load_n(&play_r, __ATOMIC_ACQUIRE));
    if (!room) {
      if (millis() - t0 > timeout_ms) break;
      delay(5);
      continue;
    }
    int m = min<uint32_t>(room, n - done);
    for (int i = 0; i < m; i++) play_rb[(play_w + i) % PLAY_N] = (int16_t)((mono[done + i] * k) >> 15);
    __atomic_store_n(&play_w, play_w + m, __ATOMIC_RELEASE);
    done += m;
  }
  return done;
}

int Mic_PlayPending() { return dx_run ? (int)(play_w - play_r) : 0; }

void Mic_PlayFlush()
{
  if (!dx_run) return;
  play_flush = true;
  for (int i = 0; i < 10 && play_flush; i++) delay(5);
}

void Mic_CapFlush() { __atomic_store_n(&cap_r, __atomic_load_n(&cap_w, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE); }

bool Mic_CapRead(int16_t *mic, int16_t *ref, int n, uint32_t timeout_ms)
{
  uint32_t t0 = millis();
  int done = 0;
  while (done < n) {
    if (!dx_run) return false;
    uint32_t have = __atomic_load_n(&cap_w, __ATOMIC_ACQUIRE) - cap_r;
    if (!have) {
      if (millis() - t0 > timeout_ms) return false;
      delay(2);
      continue;
    }
    int m = min<uint32_t>(have, n - done);
    for (int i = 0; i < m; i++) {
      uint32_t k = (cap_r + i) % CAP_N;
      mic[done + i] = cap_rb[k * 2];
      if (ref) ref[done + i] = cap_rb[k * 2 + 1];
    }
    __atomic_store_n(&cap_r, cap_r + m, __ATOMIC_RELEASE);
    done += m;
  }
  return true;
}

uint32_t Mic_CapLost() { return cap_lost; }

int Mic_CapAvail() { return dx_run ? (int)(__atomic_load_n(&cap_w, __ATOMIC_ACQUIRE) - cap_r) : 0; }

bool Mic_SetGain(int db)  // MIC1 and MIC2, live
{
  uint8_t g = 0x10 | gainCode(db);
  return adc && adcWrite(0x43, g) && adcWrite(0x44, g);
}

bool Mic_AdcPoke(uint8_t reg, uint8_t val) { return adc && adcWrite(reg, val); }  // /diag?duplex=1&w=RRVV: tries on the ES7210

#endif
