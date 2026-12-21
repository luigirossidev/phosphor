#include "Ota.h"
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_ota_ops.h>
#include <mbedtls/sha256.h>
#include "Assets.h"
#include "state.h"
#if __has_include("../../secrets.h")
#include "../../secrets.h"
#endif
#ifndef OTA_SERVER  // secrets.h can name a bench server
#define OTA_SERVER "https://freeclock.matesemakers.it"
#endif

static constexpr uint32_t FIRST_CHECK_MS = 60000;       // after boot, once Wi-Fi and the first page have settled
static constexpr uint32_t BUSY_RETRY_MS = 60000;
static constexpr uint32_t FAIL_RETRY_MS = 3600000;
static constexpr uint32_t CHECK_EVERY_MS = 24 * 3600000;
static constexpr uint32_t FAILED_SHOW_MS = 6000;        // the reason stays on the screen this long
static constexpr int MIN_BATTERY_PCT = 20;
static constexpr int TASK_STACK = 8192;                 // internal RAM: it writes flash; freed when the task ends

struct __attribute__((packed)) OtaHeader {
  char magic[4];
  uint16_t format;
  uint16_t reserved;
  uint32_t release;
  uint32_t app_size;
  uint32_t pack_size;
  char device[16];
  uint8_t app_sha[32];
  uint8_t pack_digest[32];
};
static_assert(sizeof(OtaHeader) == 100, "tools/pack_ota.py writes this layout");

static volatile OtaState st = OtaState::Idle;
static volatile int latest = 0, percent = 0;
static volatile uint32_t checked_ms = 0;
static const char *volatile error = "";
static volatile bool want_check = false, want_install = false;
static uint32_t next_check_ms = FIRST_CHECK_MS;

OtaState Ota_State() { return st; }
bool Ota_Installing() { return st == OtaState::Installing; }
int Ota_Latest() { return latest; }
bool Ota_Available() { return latest > FW_CODE; }
int Ota_Percent() { return percent; }
uint32_t Ota_CheckedMs() { return checked_ms; }
const char *Ota_Error() { return error; }
void Ota_Check() { want_check = true; }
void Ota_Install() { want_install = true; }

static bool beginRequest(HTTPClient &http, NetworkClientSecure &tls, NetworkClient &plain, const char *path)
{
  String url = String(OTA_SERVER) + path + "?device=" OTA_DEVICE;
  http.setTimeout(15000);
  http.setConnectTimeout(8000);
  if (!url.startsWith("https://")) return http.begin(plain, url);
  tls.useBuiltinCACertBundle();  // the file is trusted because the portal is: its certificate must be good
  return http.begin(tls, url);
}

// The newest release; false when the portal did not answer. "No firmware found" is an answer: nothing for this device.
static bool readLatest()
{
  NetworkClientSecure tls;
  NetworkClient plain;
  HTTPClient http;
  if (!beginRequest(http, tls, plain, "/api/fw/ver")) return false;
  int code = http.GET();
  String body = code == 200 && http.getSize() <= 1024 ? http.getString() : String();
  http.end();
  if (code != 200) {
    Serial.printf("ota: version: HTTP %d\n", code);
    return false;
  }
  body.trim();
  latest = body.toInt();  // 0 for a text
  Serial.printf("ota: newest release %d, this is %d\n", (int)latest, FW_CODE);
  return true;
}

// Takes the file as it arrives: header, app, pack.
class OtaSink : public Stream {
 public:
  ~OtaSink()
  {
    if (ota_) esp_ota_abort(ota_);
    mbedtls_sha256_free(&sha_);
  }
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t *data, size_t len) override
  {
    size_t used = 0;
    while (used < len && !done_ && !*fail) {
      size_t n = take(data + used, len - used);
      used += n;
      got_ += n;
    }
    // 0 ends the download: a failure, or the rest of the file is not needed
    return *fail || done_ ? 0 : len;
  }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }

  bool complete() const { return done_ && !*fail; }
  const esp_partition_t *slot() const { return slot_; }

  const char *fail = "";
  bool pack_touched = false;  // the old pack is gone

 private:
  size_t take(const uint8_t *data, size_t len)
  {
    if (got_ < sizeof(h_)) {
      size_t n = min(len, sizeof(h_) - got_);
      memcpy((uint8_t *)&h_ + got_, data, n);
      if (got_ + n == sizeof(h_)) start();
      return n;
    }
    size_t at = got_ - sizeof(h_);
    if (at < h_.app_size) {
      size_t n = min(len, (size_t)h_.app_size - at);
      mbedtls_sha256_update(&sha_, data, n);
      if (esp_ota_write(ota_, data, n) != ESP_OK) fail = "flash";
      else if (at + n == h_.app_size) appDone();
      progress(at + n);
      return n;
    }
    size_t n = min(len, (size_t)(h_.app_size + h_.pack_size) - at);
    if (!pack_touched) {
      pack_touched = true;
      if (!assets::writeBegin()) fail = "flash";
    }
    if (!*fail && !assets::write(data, n)) fail = "flash";
    if (!*fail && at + n == h_.app_size + h_.pack_size) packDone();
    progress(at + n);
    return n;
  }

  void start()
  {
    slot_ = esp_ota_get_next_update_partition(nullptr);
    if (memcmp(h_.magic, "FCWO", 4) || h_.format != 1 || strncmp(h_.device, OTA_DEVICE, sizeof(h_.device)) || !h_.app_size || !h_.pack_size) {
      fail = "file";
    } else if ((int)h_.release != latest) {
      // published under another number: installing it would offer the same update again for ever
      Serial.printf("ota: the file is release %u, the portal says %d\n", (unsigned)h_.release, (int)latest);
      fail = "release";
    } else if (!slot_ || h_.app_size > slot_->size || esp_ota_begin(slot_, OTA_WITH_SEQUENTIAL_WRITES, &ota_) != ESP_OK) {
      fail = "flash";
    }
    uint8_t mine[32];
    keep_pack_ = assets::digest(mine) && !memcmp(mine, h_.pack_digest, 32);
    mbedtls_sha256_init(&sha_);
    mbedtls_sha256_starts(&sha_, 0);
    Serial.printf("ota: app %u bytes, pack %u bytes%s\n", (unsigned)h_.app_size, (unsigned)h_.pack_size, keep_pack_ ? " (already here)" : "");
  }

  void appDone()
  {
    uint8_t sum[32];
    mbedtls_sha256_finish(&sha_, sum);
    if (memcmp(sum, h_.app_sha, 32)) {
      fail = "file";
      return;
    }
    esp_err_t e = esp_ota_end(ota_);  // checks the image; the slot is not chosen for boot yet
    ota_ = 0;
    if (e != ESP_OK) fail = "file";
    else if (keep_pack_) done_ = true;
  }

  void packDone()
  {
    uint8_t sum[32];
    if (assets::writeEnd() && assets::begin() && assets::digest(sum) && !memcmp(sum, h_.pack_digest, 32)) {
      done_ = true;
    } else {
      assets::drop();
      fail = "file";
    }
  }

  void progress(size_t at)
  {
    uint32_t total = h_.app_size + (keep_pack_ ? 0 : h_.pack_size);
    percent = total ? (int)((uint64_t)at * 100 / total) : 0;
  }

  OtaHeader h_ = {};
  size_t got_ = 0;
  const esp_partition_t *slot_ = nullptr;
  esp_ota_handle_t ota_ = 0;
  mbedtls_sha256_context sha_ = {};
  bool keep_pack_ = false, done_ = false;
};

// "" when the new version is in place, else why not. pack_lost: the old pack was already overwritten.
static const char *download(bool &pack_lost)
{
  NetworkClientSecure tls;
  NetworkClient plain;
  HTTPClient http;
  if (!beginRequest(http, tls, plain, "/api/fw/dl")) return "net";
  int code = http.GET();
  if (code != 200) {
    Serial.printf("ota: download: HTTP %d\n", code);
    return "net";
  }
  OtaSink sink;
  int r = http.writeToStream(&sink);
  pack_lost = sink.pack_touched;
  if (*sink.fail) return sink.fail;
  if (!sink.complete()) {
    Serial.printf("ota: download ended early: %s\n", HTTPClient::errorToString(r).c_str());
    return "net";
  }
  return esp_ota_set_boot_partition(sink.slot()) == ESP_OK ? "" : "flash";
}

static void finish(OtaState s, const char *why)
{
  error = why;
  checked_ms = millis() | 1;
  next_check_ms = millis() + (*why ? FAIL_RETRY_MS : CHECK_EVERY_MS);
  st = s;
  state.dirty = true;
}

static void checkTask(void *)
{
  bool ok = readLatest();
  finish(OtaState::Idle, ok ? "" : "net");
  vTaskDelete(nullptr);
}

static void installTask(void *)
{
  uint32_t t0 = millis();
  bool pack_lost = false;
  const char *why = "";
  bool newer = false;
  if (!readLatest()) why = "net";
  else newer = Ota_Available();
  if (newer) why = download(pack_lost);
  Serial.printf("ota: %s after %lu s, stack left %u, internal free %u (lowest %u)\n",
                *why ? why : newer ? "installed" : "nothing newer", (unsigned long)(millis() - t0) / 1000,
                (unsigned)uxTaskGetStackHighWaterMark(nullptr), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
  if (newer && !*why) {
    percent = 100;
    state.dirty = true;
    delay(2500);  // the app and the screen see the 100%
    ESP.restart();
  }
  if (pack_lost) {  // the pages hold pointers into the old pack: only a restart is safe
    error = why;
    state.dirty = true;
    delay(FAILED_SHOW_MS);
    ESP.restart();
  }
  finish(*why ? OtaState::Failed : OtaState::Idle, why);
  vTaskDelete(nullptr);
}

static void run(OtaState s, TaskFunction_t task)
{
  error = "";
  percent = 0;
  st = s;
  state.dirty = true;
  if (xTaskCreatePinnedToCore(task, "ota", TASK_STACK, nullptr, 1, nullptr, 0) != pdPASS) {
    finish(s == OtaState::Installing ? OtaState::Failed : OtaState::Idle, "memory");
  }
}

void Ota_Tick(bool busy, bool alarm_soon)
{
  if (st == OtaState::Checking || st == OtaState::Installing) return;
  if (st == OtaState::Failed && millis() - checked_ms > FAILED_SHOW_MS) {
    st = OtaState::Idle;
    state.dirty = true;
  }
  if (want_install) {
    want_install = want_check = false;
    const char *why = WiFi.status() != WL_CONNECTED ? "net"
                      : alarm_soon                  ? "alarm"
                      : state.batt_pct >= 0 && state.batt_pct < MIN_BATTERY_PCT && !state.charging ? "battery"
                                                                                                  : "";
    if (*why) finish(OtaState::Failed, why);
    else run(OtaState::Installing, installTask);
    return;
  }
  if (want_check) {
    want_check = false;
    run(OtaState::Checking, checkTask);
    return;
  }
  if ((int32_t)(millis() - next_check_ms) < 0) return;
  if (busy || WiFi.status() != WL_CONNECTED) next_check_ms = millis() + BUSY_RETRY_MS;
  else run(OtaState::Checking, checkTask);
}

String Ota_Json()
{
  static const char *const NAMES[] = { "idle", "checking", "installing", "failed" };
  char out[160];
  snprintf(out, sizeof(out), "{\"release\":%d,\"latest\":%d,\"state\":\"%s\",\"percent\":%d,\"reason\":\"%s\"}", FW_CODE,
           (int)latest, NAMES[(int)st], (int)percent, error);
  return out;
}
