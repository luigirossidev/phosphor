#ifdef BOARD_TOUCH349

#include "Assistant.h"
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <WebSocketsClient.h>
#include <WiFi.h>
#include <cJSON.h>
#include <esp_aec.h>
#include <esp_heap_caps.h>
#include <esp_ns.h>
#include <esp_random.h>
#include <esp_vad.h>
#include <freertos/semphr.h>
#include <math.h>
#include <opus.h>
#include "Mic.h"
#include "Radio.h"
#include "Settings.h"
#include "Wake.h"

#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif

// The Mozilla roots the core already carries (the radio verifies its HTTPS streams with the same bundle).
extern const uint8_t crt_bundle_start[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t crt_bundle_end[] asm("_binary_x509_crt_bundle_end");

static constexpr int FRAME_MS = 60;
static constexpr int FRAME = MIC_RATE * FRAME_MS / 1000;  // 960 samples up
static constexpr int OUT_MAX = 48000 * 120 / 1000;       // a 120 ms frame down, decoded at 48 kHz
static constexpr int MIC_GAIN_DB = 30, SOFT_GAIN = 2;  // 36 dB made a 3D printer's fan sound like a voice
static constexpr int REF_GAIN_DB = 0;     // MIC3, the speaker's own signal: line level, ~ the digital level at 0 dB
static constexpr uint32_t DX_IDLE_MS = 5000;  // the duplex gives I2S0 back to the radio after this long with nothing to do
static constexpr uint32_t CONNECT_MS = 10000, ANSWER_MS = 30000, LISTEN_MAX_MS = 30000;
static constexpr uint32_t AWAY_CLOSE_MS = 30000, ACTIVATE_POLL_MS = 5000;
// talk=chat: the turn the server ends by itself (auto) closes the chat when nobody speaks for this long; and the
// pause after the answer before the mic opens again (the voice's last DMA buffers, the room's echo)
static constexpr uint32_t AUTO_IDLE_MS = 20000, RELISTEN_GAP_MS = 250;
// The device hears the end of a question itself (press=tap, talk=chat): it follows the room's noise floor (a fan, a
// 3D printer) and takes a frame VAD_RISE_DB above it as voice. VAD_START loud frames in a row are speech; after
// speech, VAD_END quiet frames in a row end the question. The first VAD_SKIP frames (the ADC waking) are not judged.
static constexpr float VAD_RISE_DB = 9, VAD_MIN_DB = -62;
static constexpr int VAD_SKIP = 2, VAD_START = 3, VAD_END = 13;  // 60 ms frames: 180 ms of voice, 780 ms of quiet

// ---------------------------------------------------------------------------------------------------------------
// Shared state (UI thread <-> assistant task)

static SemaphoreHandle_t mx = nullptr;
static volatile AssistState st = AssistState::Off;
static volatile uint32_t st_ms = 0;
static volatile float level_v = 0;
static volatile bool active = false, want_press = false, want_release = false, want_tap = false, want_leave = false;
static volatile bool want_wake = false;  // the wake word was heard: listen as soon as the connection is ready
static volatile uint32_t wake_ms = 0;
static volatile bool connecting = false;
static volatile bool chat_open = false;  // talk=chat: the mic opens again after every answer until it is closed
static String heard, said, act_code, err_text;
static String client_id, device_id;
static char ota_url[208] = "";
static char lang_tag[8] = "en-US";
static TaskHandle_t task = nullptr;

static void lock() { xSemaphoreTake(mx, portMAX_DELAY); }
static void unlock() { xSemaphoreGive(mx); }
static volatile uint32_t text_ms = 0;  // when heard or said last changed: the face pages long text from there
static void put(String &dst, const String &v)
{
  lock();
  if (dst != v) text_ms = millis();
  dst = v;
  unlock();
}
static String get(const String &src)
{
  lock();
  String s = src;
  unlock();
  return s;
}
static void setState(AssistState s)
{
  st = s;
  st_ms = millis();
}
static void fail(const String &why)
{
  Serial.printf("assistant: %s\n", why.c_str());
  put(err_text, why);
  chat_open = false;
  setState(AssistState::Error);
}

// ---------------------------------------------------------------------------------------------------------------
// Task-only state

static String ws_url, ws_token, session_id;
static bool have_conn = false;
static WebSocketsClient *ws = nullptr;
static bool ws_wanted = false, ws_open = false, session = false, listen_sent = false, stop_pending = false, drop_audio = false;
static bool auto_listen = false;   // this turn is ended by the device hearing a pause (see VAD_RISE_DB), not by letting go
static bool chat_end = false;      // asked to end the chat: done when the answer has been spoken
static bool relisten = false;      // open the mic again (chat)
static uint32_t relisten_ms = 0;
static uint32_t ws_start_ms = 0, last_use_ms = 0, left_ms = 0, act_poll_ms = 0, retry_ms = 0;
static int ws_fails = 0;
static OpusEncoder *enc = nullptr;
static OpusDecoder *dec = nullptr;
static int16_t *pcm_in = nullptr, *pcm_out = nullptr, *ref_in = nullptr;

// encoded frames waiting for the session (recording starts before the connection is up)
struct Pkt {
  uint16_t n;
  uint8_t d[318];
};
static constexpr int QN = 512;  // 30 s
static Pkt *q = nullptr;
static int q_head = 0, q_tail = 0;
static bool q_any = false;

static float rmsDb(const int16_t *s, int n)
{
  if (n <= 0) return -100;
  double sq = 0;
  for (int i = 0; i < n; i++) sq += (double)s[i] * s[i];
  return 10 * log10f((float)(sq / n) / (32768.0f * 32768.0f) + 1e-10f);
}
static float dbLevel(float db) { return constrain((db + 55) / 40, 0.0f, 1.0f); }  // -55 dBFS = 0, -15 dBFS = 1
static float rmsLevel(const int16_t *s, int n) { return dbLevel(rmsDb(s, n)); }

// End of a question (see VAD_RISE_DB)
static volatile float vad_floor = -100, vad_db = -100;
static int vad_n = 0, vad_run = 0, vad_quiet = 0;
static volatile bool vad_speech = false, vad_done = false;
// Cleaning the mic (esp-sr's WebRTC parts, no models): noise suppression before Opus and the ear, and a voice detector
// that a frame must also pass to count as loud: 10 ms blocks for the first, 30 ms for the second. /cmd assist arg=ns0|ns1.
static ns_handle_t ns = nullptr;
static vad_handle_t wvad = nullptr;
static volatile bool clean_on = true, vad_voice = false;
static volatile bool dx_on = true;  // full duplex (Mic_Duplex*): the voice and the mics share I2S0 at 16 kHz
static volatile float ref_db = -99;  // the speaker's signal on MIC3 while listening
static int dec_rate = 0;
static uint32_t dx_idle_ms = 0;
// Echo canceller on the duplex: MIC1 against MIC3 (the speaker's own signal), 32 ms chunks, its memory in PSRAM
// (12.6 KB of internal RAM stay in use while it lives: it is made when the duplex starts and freed when it stops).
static volatile bool aec_on = true;
static aec_handle_t *aec = nullptr;
static int aec_n = 0;
static int16_t *aec_mic = nullptr, *aec_ref = nullptr, *aec_out = nullptr;
static constexpr int CLEAN_N = 960 * 8;  // what the canceller gave, waiting for the encoder (480 ms: a barge-in keeps it)
static int16_t *clean_rb = nullptr;
static uint32_t clean_w = 0, clean_r = 0;
static double erle_in = 0, erle_out = 0;  // mic energy before and after, while the speaker plays
static volatile float erle_db = 0, aec_ms = 0, mic_play_db = -99;
static volatile uint32_t mic_clip = 0, ref_clip = 0;
static volatile bool want_free = false;  // the radio needs memory: close the idle connection
static void freeForRadio() { want_free = true; }
static volatile uint32_t clean_us = 0;

// Barge-in: a voice over the answer stops it and is heard as the next question. Judged on the canceller's output,
// 32 ms at a time: louder than what is left of the echo (bi_res dB under the speaker's signal on MIC3) and the
// room (bi_nf), BI_RISE_DB over both, with the voice detector saying speech; BI_START points of that ends the answer.
static constexpr float BI_RISE_DB = 8;
static constexpr int BI_SKIP = 6, BI_START = 8;  // 32 ms chunks: the first 190 ms not judged, then ~260 ms of voice
static volatile bool bi_on = true, bi_dbg = false, bi_hit = false;
static bool bi_watch = false;
static vad_handle_t bvad = nullptr;
static int bi_n = 0, bi_score = 0;
static float bi_res = 0, bi_nf = -100;
static volatile float bi_out_db = -99;
static volatile uint32_t bi_count = 0;
static void biReset()
{
  bi_n = bi_score = 0;
  bi_res = 0;
  bi_nf = -100;
  bi_hit = false;
}
static float dbAdd(float a, float b) { return 10 * log10f(powf(10, a / 10) + powf(10, b / 10)); }
// one chunk of the answer: mic and reference in, the canceller's output out
static void biChunk(const int16_t *out, int n, float mic_db, float rdb)
{
  float odb = rmsDb(out, n);
  bi_out_db = odb;
  bool voice = bvad && n >= 480 && vad_process(bvad, (int16_t *)out, MIC_RATE, 30) == VAD_SPEECH;
  bool playing = rdb > -60;
  if (++bi_n <= BI_SKIP) {
    if (bi_n == BI_SKIP) bi_nf = odb;
    if (playing) bi_res = odb - rdb;
    return;
  }
  float expect = playing ? dbAdd(bi_nf, rdb + bi_res) : bi_nf;
  bool loud = voice && odb > expect + BI_RISE_DB;
  if (loud) bi_score++;
  else if (bi_score > 0) bi_score--;
  if (!loud) {  // learn the room and the echo left, only from what is not a voice
    if (!playing || rdb + bi_res < bi_nf) bi_nf += (odb - bi_nf) * (odb < bi_nf ? 0.3f : 0.03f);
    if (playing && odb > bi_nf + 3) bi_res += (odb - rdb - bi_res) * (odb - rdb < bi_res ? 0.1f : 0.05f);
  }
  if (bi_dbg)
    Serial.printf("bi %4d mic %6.1f ref %6.1f out %6.1f exp %6.1f res %6.1f nf %6.1f v%d s%d\n", bi_n, mic_db, rdb, odb, expect,
                  bi_res, bi_nf, voice, bi_score);
  if (bi_on && bi_score >= BI_START && !bi_hit) bi_hit = true;
}
static void vadReset()
{
  vad_n = vad_run = vad_quiet = 0;
  vad_speech = vad_done = false;
  vad_floor = vad_db = -100;
}
static void vadFrame(float db, bool voice)
{
  vad_db = db;
  if (++vad_n <= VAD_SKIP) return;
  if (vad_n == VAD_SKIP + 1) vad_floor = db;
  bool loud = db > vad_floor + VAD_RISE_DB && db > VAD_MIN_DB && voice;
  // the floor follows the room: down at once, up within a few seconds when quiet; while loud it creeps up 1.7 dB/s, so
  // a noise that starts meanwhile (the printer's fan) becomes the floor instead of an endless voice
  if (db < vad_floor) vad_floor += (db - vad_floor) * 0.5f;
  else if (!loud) vad_floor += (db - vad_floor) * 0.05f;
  else vad_floor += 0.1f;
  if (loud) {
    vad_quiet = 0;
    if (++vad_run >= VAD_START) vad_speech = true;
  } else {
    vad_run = 0;
    if (vad_speech && ++vad_quiet >= VAD_END) vad_done = true;
  }
}

// ---------------------------------------------------------------------------------------------------------------
// HTTP: OTA address and activation

static void addHeaders(HTTPClient &http)
{
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Device-Id", device_id);
  http.addHeader("Client-Id", client_id);
  http.addHeader("User-Agent", "phosphor/" FW_VERSION);
  http.addHeader("Accept-Language", lang_tag);
  http.addHeader("Activation-Version", "1");
}

static int post(const String &url, const String &body, String &resp)
{
  NetworkClientSecure tls;
  NetworkClient plain;
  HTTPClient http;
  http.setTimeout(8000);
  http.setConnectTimeout(6000);
  bool ok;
  if (url.startsWith("https://")) {
    tls.useBuiltinCACertBundle();
    ok = http.begin(tls, url);
  } else {
    ok = http.begin(plain, url);
  }
  if (!ok) return -1;
  addHeaders(http);
  int code = http.POST(body);
  resp = code > 0 ? http.getString() : HTTPClient::errorToString(code);
  if (code < 0 && url.startsWith("https://")) {  // the TLS side of a failed connection, and the memory it had
    char err[100] = "";
    int e = tls.lastError(err, sizeof(err));
    Serial.printf("assistant: %s: tls %d %s, internal free %u, largest %u\n", resp.c_str(), e, err,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  }
  http.end();
  return code;
}

// Asks the OTA address: the WebSocket and its token, or an activation code. True when it answered.
static bool otaCheck()
{
  char body[640];
  String mac = device_id;
  snprintf(body, sizeof(body),
           "{\"version\":2,\"language\":\"%s\",\"flash_size\":16777216,\"minimum_free_heap_size\":%u,\"mac_address\":\"%s\","
           "\"uuid\":\"%s\",\"chip_model_name\":\"esp32s3\",\"application\":{\"name\":\"phosphor\",\"version\":\"%s\"},"
           "\"board\":{\"type\":\"waveshare-s3-touch-lcd-3.49\",\"name\":\"phosphor\",\"ssid\":\"%s\",\"rssi\":%d,"
           "\"ip\":\"%s\",\"mac\":\"%s\"}}",
           lang_tag, (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL), mac.c_str(), client_id.c_str(),
           FW_VERSION, WiFi.SSID().c_str(), (int)WiFi.RSSI(), WiFi.localIP().toString().c_str(), mac.c_str());
  String resp;
  int code = post(ota_url, body, resp);
  if (code != 200) {
    fail(code < 0 ? "server: " + resp : "server: HTTP " + String(code));
    return false;
  }
  cJSON *root = cJSON_Parse(resp.c_str());
  if (!root) {
    fail("server: bad answer");
    return false;
  }
  have_conn = false;
  cJSON *w = cJSON_GetObjectItem(root, "websocket");
  if (cJSON_IsObject(w)) {
    cJSON *u = cJSON_GetObjectItem(w, "url"), *t = cJSON_GetObjectItem(w, "token");
    if (cJSON_IsString(u)) {
      ws_url = u->valuestring;
      ws_token = cJSON_IsString(t) ? t->valuestring : "";
      have_conn = true;
    }
  }
  cJSON *a = cJSON_GetObjectItem(root, "activation");
  String c;
  if (cJSON_IsObject(a)) {
    cJSON *cd = cJSON_GetObjectItem(a, "code");
    if (cJSON_IsString(cd)) c = cd->valuestring;
  }
  cJSON_Delete(root);
  put(act_code, c);
  if (c.length()) {
    Serial.printf("assistant: activation code %s\n", c.c_str());
    setState(AssistState::Activate);
    act_poll_ms = millis();
    return true;
  }
  if (!have_conn) {
    fail("server: no WebSocket");
    return false;
  }
  Serial.printf("assistant: server %s\n", ws_url.c_str());
  setState(AssistState::Ready);
  return true;
}

// 200 = linked, 202 = not yet.
static void activatePoll()
{
  String resp;
  int code = post(String(ota_url) + "activate", "{}", resp);
  if (code == 200) {
    Serial.println("assistant: activated");
    put(act_code, "");
    otaCheck();
  } else if (code != 202) {
    Serial.printf("assistant: activate HTTP %d\n", code);
  }
}

// ---------------------------------------------------------------------------------------------------------------
// WebSocket

static void sendJson(cJSON *o)
{
  char *s = cJSON_PrintUnformatted(o);
  if (s) {
    if (ws) ws->sendTXT(s);
    cJSON_free(s);
  }
  cJSON_Delete(o);
}

static void sendSimple(const char *type, const char *state = nullptr)
{
  cJSON *o = cJSON_CreateObject();
  cJSON_AddStringToObject(o, "session_id", session_id.c_str());
  cJSON_AddStringToObject(o, "type", type);
  if (state) cJSON_AddStringToObject(o, "state", state);
  // manual: the turn ends with "listen stop", by the finger or by the device's own ear (the server's "auto" never
  // heard the end of a question next to a running 3D printer)
  if (!strcmp(type, "listen")) cJSON_AddStringToObject(o, "mode", "manual");
  sendJson(o);
}

static void sendHello()
{
  cJSON *o = cJSON_CreateObject();
  cJSON_AddStringToObject(o, "type", "hello");
  cJSON_AddNumberToObject(o, "version", 1);
  cJSON_AddStringToObject(o, "transport", "websocket");
  cJSON_AddBoolToObject(cJSON_AddObjectToObject(o, "features"), "mcp", true);
  cJSON *ap = cJSON_AddObjectToObject(o, "audio_params");
  cJSON_AddStringToObject(ap, "format", "opus");
  cJSON_AddNumberToObject(ap, "sample_rate", MIC_RATE);
  cJSON_AddNumberToObject(ap, "channels", 1);
  cJSON_AddNumberToObject(ap, "frame_duration", FRAME_MS);
  sendJson(o);
}


// ---------------------------------------------------------------------------------------------------------------
// Device commands (MCP tools, legacy 2024-11-05 flow: initialize, tools/list, tools/call)

static SemaphoreHandle_t cmd_done_sem = nullptr;
static volatile bool cmd_waiting = false;
static String cmd_name, cmd_arg, cmd_result;
// radio and page changes wait for the answer to end: the radio would stop the voice, a new page would leave this one
static String later_name, later_arg;

static String runCommand(const String &name, const String &arg)
{
  lock();
  cmd_name = name;
  cmd_arg = arg;
  cmd_result = "";
  unlock();
  xSemaphoreTake(cmd_done_sem, 0);
  cmd_waiting = true;
  bool ok = xSemaphoreTake(cmd_done_sem, pdMS_TO_TICKS(2000)) == pdTRUE;
  cmd_waiting = false;
  return ok ? get(cmd_result) : String("{\"error\":\"busy\"}");
}

static void runLater(const char *name, const String &arg)
{
  later_name = name;
  later_arg = arg;
}

static void runLaterNow()
{
  if (!later_name.length()) return;
  String n = later_name, a = later_arg;
  later_name = "";
  runCommand(n, a);
}

static String lower(String s)
{
  s.toLowerCase();
  return s;
}

// A station by (part of) its name or its group's name; -1 if none.
static int findStation(const String &what)
{
  String w = lower(what);
  w.trim();
  if (!w.length()) return -1;
  for (int i = 0; i < settings::stationCount(); i++)
    if (lower(settings::station(i).name).indexOf(w) >= 0) return i;
  for (int g = 0; g < settings::groupCount(); g++) {
    if (lower(settings::group(g).name).indexOf(w) >= 0 || lower(settings::group(g).key) == w) {
      for (int i = 0; i < settings::stationCount(); i++)
        if (settings::station(i).group == g) return i;
    }
  }
  return -1;
}

static String stationList()
{
  String s;
  for (int i = 0; i < settings::stationCount(); i++) {
    const RadioStation &st = settings::station(i);
    if (s.length()) s += ", ";
    s += st.name + " (" + settings::group(st.group).name + ")";
  }
  return s;
}

struct Tool {
  const char *name, *desc, *schema;  // schema: the inputSchema properties and required, as JSON
};
static const Tool TOOLS[] = {
  { "self.get_device_status",
    "Current state of this desk gadget: theme, radio (on/off, station, song), speaker volume 0-100, alarm time, "
    "whether it is on, how often it rings and any snooze, countdown timer, movement reminder. Call it first to answer questions about the device or before changing a value "
    "relative to the current one (e.g. louder).",
    "{\"type\":\"object\",\"properties\":{}}" },
  { "self.audio_speaker.set_volume", "Set the speaker volume (radio and voice), 0-100.",
    "{\"type\":\"object\",\"properties\":{\"volume\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":100}},\"required\":[\"volume\"]}" },
  { "self.radio.list_stations", "The internet radio stations of the device, each with its genre group.",
    "{\"type\":\"object\",\"properties\":{}}" },
  { "self.radio.play",
    "Play the internet radio. station: (part of) a station name or a genre group from self.radio.list_stations; empty = "
    "the last station. It starts when you have finished speaking.",
    "{\"type\":\"object\",\"properties\":{\"station\":{\"type\":\"string\"}}}" },
  { "self.radio.stop", "Stop the radio.", "{\"type\":\"object\",\"properties\":{}}" },
  { "self.alarm.set",
    "Set the alarm clock to a time of day (24 h, HH:MM) and switch it on. repeat: daily, weekdays (Monday to Friday), "
    "days (the days picked on the settings page) or once (off after it rings); left out = unchanged.",
    "{\"type\":\"object\",\"properties\":{\"time\":{\"type\":\"string\",\"description\":\"HH:MM\"},"
    "\"repeat\":{\"type\":\"string\",\"enum\":[\"daily\",\"weekdays\",\"days\",\"once\"]}},\"required\":[\"time\"]}" },
  { "self.alarm.snooze", "Silence the ringing alarm for ten minutes; it rings again after.",
    "{\"type\":\"object\",\"properties\":{}}" },
  { "self.alarm.switch", "Switch the alarm on or off (keeps its time); also stops a ringing alarm when off.",
    "{\"type\":\"object\",\"properties\":{\"on\":{\"type\":\"boolean\"}},\"required\":[\"on\"]}" },
  { "self.conversation.end",
    "End the voice conversation: call it when the user says goodbye, that's enough, stop listening or the like. Say a "
    "short goodbye; the device stops listening when you have finished speaking.",
    "{\"type\":\"object\",\"properties\":{}}" },
  { "self.timer.start", "Start the countdown timer (up to 99 minutes); it beeps when done.",
    "{\"type\":\"object\",\"properties\":{\"minutes\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":99},\"seconds\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":59}}}" },
  { "self.timer.stop", "Stop and reset the countdown timer.", "{\"type\":\"object\",\"properties\":{}}" },
  { "self.screen.set_theme", "Change the look of the whole device: vfd (fluorescent display), c64, amiga or atari (2600).",
    "{\"type\":\"object\",\"properties\":{\"theme\":{\"type\":\"string\",\"enum\":[\"vfd\",\"c64\",\"amiga\",\"atari\"]}},\"required\":[\"theme\"]}" },
  { "self.screen.show_page",
    "Show a page of the device when you have finished speaking: clock, radio, weather, timer, study (focus timer), "
    "move (reminder to get up: 25 min sitting, 5 min walking), hourglass, aquarium, snow, fire (fireplace), sea (lighthouse), wave (ship), lava (lava lamp).",
    "{\"type\":\"object\",\"properties\":{\"page\":{\"type\":\"string\",\"enum\":[\"clock\",\"radio\",\"weather\",\"timer\",\"study\","
    "\"move\",\"hourglass\",\"aquarium\",\"snow\",\"fire\",\"sea\",\"wave\",\"lava\"]}},\"required\":[\"page\"]}" },
};

static const char *argStr(const cJSON *args, const char *key)
{
  const cJSON *v = cJSON_GetObjectItem(args, key);
  return cJSON_IsString(v) ? v->valuestring : "";
}
static int argInt(const cJSON *args, const char *key, int def)
{
  const cJSON *v = cJSON_GetObjectItem(args, key);
  return cJSON_IsNumber(v) ? v->valueint : def;
}

// Runs a tool; false = error (text says why).
static bool callTool(const char *name, const cJSON *args, String &text)
{
  if (!strcmp(name, "self.get_device_status")) {
    text = runCommand("state", "");
  } else if (!strcmp(name, "self.audio_speaker.set_volume")) {
    int v = constrain(argInt(args, "volume", -1), 0, 100);
    runCommand("vol", String(v));
    text = "volume " + String(v);
  } else if (!strcmp(name, "self.radio.list_stations")) {
    text = stationList();
  } else if (!strcmp(name, "self.radio.play")) {
    String what = argStr(args, "station");
    int i = what.length() ? findStation(what) : Radio_Station();
    if (i < 0) {
      text = "no station matches '" + what + "'. Stations: " + stationList();
      return false;
    }
    runLater("radio", String(i));
    text = "playing " + settings::station(i).name + " after you finish speaking";
  } else if (!strcmp(name, "self.radio.stop")) {
    later_name = "";
    runCommand("radio", "stop");
    text = "radio stopped";
  } else if (!strcmp(name, "self.alarm.set")) {
    String t = argStr(args, "time");
    int c = t.indexOf(':');
    if (c < 1) {
      text = "time must be HH:MM";
      return false;
    }
    String repeat = argStr(args, "repeat");
    if (repeat.length()) {
      String r = runCommand("alarm", repeat);
      if (r.indexOf("\"error\"") >= 0) {
        text = r;
        return false;
      }
    }
    runCommand("alarm", t);
    text = "alarm set to " + t + " and on" + (repeat.length() ? ", " + repeat : String(""));
  } else if (!strcmp(name, "self.alarm.switch")) {
    const cJSON *on = cJSON_GetObjectItem(args, "on");
    bool b = cJSON_IsTrue(on);
    if (!b) runCommand("alarm", "stop");
    runCommand("alarm", b ? "on" : "off");
    text = b ? "alarm on" : "alarm off";
  } else if (!strcmp(name, "self.conversation.end")) {
    chat_end = true;
    text = chat_open ? "the device stops listening after your answer" : "the conversation is already one question at a time";
  } else if (!strcmp(name, "self.alarm.snooze")) {
    runCommand("alarm", "snooze");
    text = "alarm snoozed for ten minutes";
  } else if (!strcmp(name, "self.timer.start")) {
    int secs = argInt(args, "minutes", 0) * 60 + argInt(args, "seconds", 0);
    if (secs <= 0) {
      text = "give minutes or seconds";
      return false;
    }
    runCommand("timer", "run" + String(secs));
    text = "timer started: " + String(secs / 60) + " min " + String(secs % 60) + " s";
  } else if (!strcmp(name, "self.timer.stop")) {
    runCommand("timer", "reset");
    text = "timer stopped";
  } else if (!strcmp(name, "self.screen.set_theme")) {
    String t = argStr(args, "theme");
    runCommand("theme", t);
    text = "theme " + t;
  } else if (!strcmp(name, "self.screen.show_page")) {
    runLater("page", argStr(args, "page"));
    text = String("showing ") + argStr(args, "page") + " after you finish speaking";
  } else {
    text = String("unknown tool ") + name;
    return false;
  }
  return true;
}

static void mcpReply(const cJSON *id, cJSON *result, int err_code = 0, const char *err_msg = nullptr)
{
  cJSON *o = cJSON_CreateObject();
  cJSON_AddStringToObject(o, "session_id", session_id.c_str());
  cJSON_AddStringToObject(o, "type", "mcp");
  cJSON *p = cJSON_AddObjectToObject(o, "payload");
  cJSON_AddStringToObject(p, "jsonrpc", "2.0");
  cJSON_AddItemToObject(p, "id", cJSON_Duplicate(id, true));
  if (err_code) {
    cJSON *e = cJSON_AddObjectToObject(p, "error");
    cJSON_AddNumberToObject(e, "code", err_code);
    cJSON_AddStringToObject(e, "message", err_msg ? err_msg : "error");
    if (result) cJSON_Delete(result);
  } else {
    cJSON_AddItemToObject(p, "result", result);
  }
  sendJson(o);
}

static void onMcp(const cJSON *payload)
{
  const cJSON *id = cJSON_GetObjectItem(payload, "id");
  const cJSON *m = cJSON_GetObjectItem(payload, "method");
  if (!id || !cJSON_IsString(m)) return;  // a notification or a reply: nothing to answer
  const char *method = m->valuestring;
  const cJSON *params = cJSON_GetObjectItem(payload, "params");
  if (!strcmp(method, "initialize")) {
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "protocolVersion", "2024-11-05");
    cJSON_AddObjectToObject(cJSON_AddObjectToObject(r, "capabilities"), "tools");
    cJSON *si = cJSON_AddObjectToObject(r, "serverInfo");
    cJSON_AddStringToObject(si, "name", "phosphor");
    cJSON_AddStringToObject(si, "version", FW_VERSION);
    mcpReply(id, r);
  } else if (!strcmp(method, "tools/list")) {
    cJSON *r = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(r, "tools");
    for (const Tool &t : TOOLS) {
      cJSON *x = cJSON_CreateObject();
      cJSON_AddStringToObject(x, "name", t.name);
      cJSON_AddStringToObject(x, "description", t.desc);
      cJSON_AddItemToObject(x, "inputSchema", cJSON_Parse(t.schema));
      cJSON_AddItemToArray(arr, x);
    }
    mcpReply(id, r);
  } else if (!strcmp(method, "tools/call")) {
    const cJSON *n = cJSON_GetObjectItem(params, "name");
    const cJSON *args = cJSON_GetObjectItem(params, "arguments");
    if (!cJSON_IsString(n)) {
      mcpReply(id, nullptr, -32602, "missing tool name");
      return;
    }
    String text;
    bool ok = callTool(n->valuestring, args, text);
    Serial.printf("assistant: tool %s -> %s\n", n->valuestring, text.c_str());
    if (!ok && text.startsWith("unknown tool")) {
      mcpReply(id, nullptr, -32601, text.c_str());
      return;
    }
    cJSON *r = cJSON_CreateObject();
    cJSON *content = cJSON_AddArrayToObject(r, "content");
    cJSON *c = cJSON_CreateObject();
    cJSON_AddStringToObject(c, "type", "text");
    cJSON_AddStringToObject(c, "text", text.c_str());
    cJSON_AddItemToArray(content, c);
    cJSON_AddBoolToObject(r, "isError", !ok);
    mcpReply(id, r);
  } else {
    mcpReply(id, nullptr, -32601, "method not found");  // server/discover included: we speak the 2024-11-05 flow
  }
}

static bool duplex() { return dx_on && Mic_DuplexRunning(); }

// The mics' gain while the voice plays: lower as the volume goes up, so the echo does not clip (a clipped echo is
// not the reference any more and the canceller cannot take it away). 12 dB at full volume, 30 dB from ~30 %.
static int speakGain()
{
  int v = max(Radio_Volume(), 1);
  return constrain((int)lroundf(12 - 40 * log10f(v / 100.0f)), 0, MIC_GAIN_DB);
}

static void speakBegin()
{
  Radio_PcmBegin();  // the amplifier on
  biReset();
  bi_watch = duplex();
  if (duplex()) Mic_SetGain(speakGain());
  erle_in = erle_out = 0;
  mic_clip = ref_clip = 0;
  int r = duplex() ? MIC_RATE : 48000;
  if (r != dec_rate && opus_decoder_init(dec, r, 1) == OPUS_OK) dec_rate = r;
}

// cut: drop what is still queued (an abort); otherwise let the voice finish first
static void aecDown()
{
  if (aec) aec_destroy(aec);
  aec = nullptr;
}

static void aecUp()
{
  if (aec || !aec_on) return;
  aec_config_t c = {};
  c.mic_num = 1;
  c.ref_num = 1;
  c.out_num = 1;
  c.filter_length = 4;
  c.sample_rate = MIC_RATE;
  c.caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  // FD: made for full duplex (xiaozhi's choice on this board): ~13 dB at once, ~45 dB once settled, on a real answer.
  // SR_LOW_COST costs half the time but made the echo louder in the first seconds (-14 dB) and reached only ~11 dB.
  c.mode = AEC_MODE_FD_LOW_COST;  // ~13 ms a 32 ms chunk from PSRAM
  c.nlp_level = AEC_NLP_LEVEL_NORMAL;
  size_t before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  aec = aec_create_from_config(&c);
  if (!aec) {
    Serial.println("assistant: echo canceller not made");
    return;
  }
  aec_n = aec_get_chunksize(aec);
  if (aec_n > 1024) aecDown();
  Serial.printf("assistant: echo canceller on, %d-sample chunks, %u B internal, free %u, min %u\n", aec_n,
                (unsigned)(before - heap_caps_get_free_size(MALLOC_CAP_INTERNAL)), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
}

// Moves what the duplex heard through the echo canceller into clean_rb. Runs all the time the duplex does, also while
// the voice plays: the canceller learns the echo from there.
static void capPump()
{
  if (!Mic_DuplexRunning()) return;
  if (!clean_rb) clean_rb = (int16_t *)heap_caps_malloc(CLEAN_N * 2, MALLOC_CAP_SPIRAM);
  if (!aec_mic) {
    aec_mic = (int16_t *)heap_caps_aligned_calloc(16, 1024 * 3, 2, MALLOC_CAP_SPIRAM);
    aec_ref = aec_mic ? aec_mic + 1024 : nullptr;
    aec_out = aec_mic ? aec_mic + 2048 : nullptr;
  }
  if (!clean_rb || !aec_mic) return;
  // made once the connection is up: a TLS handshake next to it took internal RAM down to 9 KB. Only an answer needs
  // it, and an answer comes over that connection.
  if (!aec && session && !connecting) aecUp();
  int n = aec ? aec_n : 512;
  while (Mic_CapAvail() >= n) {
    if (!Mic_CapRead(aec_mic, aec_ref, n, 10)) return;
    double ri = 0;
    for (int i = 0; i < n; i++) ri += (double)aec_ref[i] * aec_ref[i];
    ref_db = ri > 0 ? 10 * log10(ri / n) - 90.3 : -99;
    if (aec) {
      uint32_t t0 = micros();
      aec_process(aec, aec_mic, aec_ref, aec_out);
      aec_ms = aec_ms * 0.9f + (micros() - t0) / 1000.0f * 0.1f;
    } else {
      memcpy(aec_out, aec_mic, n * 2);
    }
    double mi = 0;
    if (ref_db > -50) {  // the speaker plays: how much of its echo went away
      for (int i = 0; i < n; i++) {
        mi += (double)aec_mic[i] * aec_mic[i];
        if (abs(aec_mic[i]) > 32000) mic_clip++;
        if (abs(aec_ref[i]) > 32000) ref_clip++;
        erle_in += (double)aec_mic[i] * aec_mic[i];
        erle_out += (double)aec_out[i] * aec_out[i];
      }
      if (erle_out > 0) erle_db = 10 * log10(erle_in / erle_out);
      mic_play_db = mi > 0 ? 10 * log10(mi / n) - 90.3 : -99;
    }
    if (bi_watch && aec) biChunk(aec_out, n, ref_db > -50 ? (float)mic_play_db : rmsDb(aec_mic, n), ref_db);
    for (int i = 0; i < n; i++) {
      if (clean_w - clean_r >= (uint32_t)CLEAN_N) clean_r++;  // nobody reads (the voice plays): drop the oldest
      clean_rb[clean_w++ % CLEAN_N] = aec_out[i];
    }
  }
}

static bool cleanRead(int16_t *dst, int n)
{
  if (clean_w - clean_r < (uint32_t)n) return false;
  for (int i = 0; i < n; i++) dst[i] = clean_rb[clean_r++ % CLEAN_N];
  return true;
}

static void speakEnd(bool cut = false)
{
  bi_watch = false;
  if (cut) Mic_PlayFlush();
  for (int i = 0; i < 100 && Mic_PlayPending() > 0; i++) delay(10);
  if (Radio_PcmActive()) Radio_PcmEnd();
  level_v = 0;
}

// An "auto" turn: the server heard the end of the question; the mic stops (it shares the speaker's clock pins).
static void autoTurnEnd()
{
  Mic_Stop();
  level_v = 0;
  q_head = q_tail = 0;
  setState(AssistState::Thinking);
}

// The answer is over: the chat listens again, unless it was asked to end or a radio or page change waits (the mic
// would stop the radio; a new page leaves this one).
static void answerDone()
{
  if (chat_open && (chat_end || later_name.length())) chat_open = false;
  chat_end = false;
  runLaterNow();
  if (chat_open) {
    relisten = true;
    relisten_ms = millis() + RELISTEN_GAP_MS;
  }
}

static void onText(const char *txt)
{
  cJSON *o = cJSON_Parse(txt);
  if (!o) return;
  const cJSON *t = cJSON_GetObjectItem(o, "type");
  const char *type = cJSON_IsString(t) ? t->valuestring : "";
  if (!strcmp(type, "hello")) {
    const cJSON *sid = cJSON_GetObjectItem(o, "session_id");
    session_id = cJSON_IsString(sid) ? sid->valuestring : "";
    session = true;
    connecting = false;
    ws_fails = 0;
  } else if (!strcmp(type, "mcp")) {
    const cJSON *p = cJSON_GetObjectItem(o, "payload");
    if (cJSON_IsObject(p)) onMcp(p);
  } else if (!strcmp(type, "stt")) {
    const cJSON *x = cJSON_GetObjectItem(o, "text");
    if (cJSON_IsString(x)) put(heard, x->valuestring);
    if (st == AssistState::Listening && auto_listen && cJSON_IsString(x) && *x->valuestring) autoTurnEnd();
  } else if (!strcmp(type, "goodbye")) {  // the server ends the session (a "goodbye" said in the chat)
    chat_open = false;
  } else if (!strcmp(type, "tts")) {
    const cJSON *s = cJSON_GetObjectItem(o, "state");
    const char *state = cJSON_IsString(s) ? s->valuestring : "";
    if (!strcmp(state, "start")) {
      if (st == AssistState::Listening && auto_listen) autoTurnEnd();  // the answer to what was just said
      drop_audio = st == AssistState::Listening;  // a new question is being asked: drop the old answer
      if (!drop_audio) {
        put(said, "");
        speakBegin();
        setState(AssistState::Speaking);
      }
    } else if (!strcmp(state, "sentence_start")) {
      const cJSON *x = cJSON_GetObjectItem(o, "text");
      if (cJSON_IsString(x) && !drop_audio) put(said, x->valuestring);
    } else if (!strcmp(state, "stop")) {
      if (st == AssistState::Speaking || (st == AssistState::Thinking && auto_listen)) {
        speakEnd();
        setState(AssistState::Ready);
        answerDone();
      }
      drop_audio = false;
    }
    last_use_ms = millis();
  }
  cJSON_Delete(o);
}

static void onAudio(const uint8_t *data, size_t len)
{
  if (drop_audio || !dec) return;
  if (st == AssistState::Thinking) {  // audio before "tts start"
    speakBegin();
    setState(AssistState::Speaking);
  }
  if (st != AssistState::Speaking) return;
  int n = opus_decode(dec, data, (opus_int32)len, pcm_out, OUT_MAX, 0);
  if (n <= 0) return;
  level_v = rmsLevel(pcm_out, n);
  if (dec_rate == MIC_RATE) Mic_PlayPush(pcm_out, n, Radio_Volume(), 500);  // waits for room: the server's pace
  else Radio_PcmWrite(pcm_out, n);
  last_use_ms = millis();
}

static void wsEvent(WStype_t type, uint8_t *payload, size_t length)
{
  switch (type) {
    case WStype_CONNECTED:
      Serial.printf("assistant: connected, internal free %u, min %u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                    (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
      ws_open = true;
      sendHello();
      break;
    case WStype_DISCONNECTED:
      if (ws_open) Serial.println("assistant: disconnected");
      ws_open = session = false;
      chat_open = false;  // the server closed it (a goodbye) or the line dropped: the chat is over
      break;
    case WStype_TEXT: onText((const char *)payload); break;
    case WStype_BIN: onAudio(payload, length); break;
    default: break;
  }
}

static void wsClose()
{
  ws_wanted = false;
  if (ws) ws->disconnect();
  ws_open = session = false;
  connecting = false;
}

static bool wsOpen()
{
  if (ws_open || connecting) return true;
  String u = ws_url;
  bool tls = u.startsWith("wss://");
  if (!tls && !u.startsWith("ws://")) return false;
  u = u.substring(tls ? 6 : 5);
  int slash = u.indexOf('/');
  String hostport = slash < 0 ? u : u.substring(0, slash), path = slash < 0 ? "/" : u.substring(slash);
  int colon = hostport.indexOf(':');
  String host = colon < 0 ? hostport : hostport.substring(0, colon);
  uint16_t port = colon < 0 ? (tls ? 443 : 80) : hostport.substring(colon + 1).toInt();
  if (!ws) {
    ws = new WebSocketsClient();
    ws->onEvent(wsEvent);
  }
  String hdr = "Authorization: Bearer " + ws_token + "\r\nProtocol-Version: 1\r\nDevice-Id: " + device_id + "\r\nClient-Id: " + client_id;
  ws->setExtraHeaders(hdr.c_str());
  ws->setReconnectInterval(5000);
  if (tls) ws->beginSslWithBundle(host.c_str(), port, path.c_str(), crt_bundle_start, crt_bundle_end - crt_bundle_start, "");
  else ws->begin(host.c_str(), port, path.c_str(), "");
  connecting = true;
  ws_wanted = true;
  ws_start_ms = millis();
  return true;
}

// ---------------------------------------------------------------------------------------------------------------
// The talk

static void flushQueue()
{
  if (!session) return;
  if (!listen_sent) {
    sendSimple("listen", "start");
    listen_sent = true;
  }
  while (q_tail != q_head) {
    ws->sendBIN(q[q_tail].d, q[q_tail].n);
    q_tail = (q_tail + 1) % QN;
  }
  if (stop_pending) {
    sendSimple("listen", "stop");
    stop_pending = false;
  }
}

static void startListening(bool by_ear, bool barge = false)
{
  Wake_Release();
  relisten = false;
  int spoke_gain = speakGain();
  if (st == AssistState::Speaking) {
    if (session) sendSimple("abort");
    speakEnd(true);
    drop_audio = true;
  }
  if (Radio_On() || Radio_State() != RadioState::Off) {
    Radio_Stop();
    for (int i = 0; i < 100 && Radio_State() != RadioState::Off; i++) delay(10);
  }
  String note;
  if (dx_on) {
    if (!Mic_DuplexStart(MIC_GAIN_DB, REF_GAIN_DB, &note)) {
      fail("mic: " + note);
      return;
    }
    Mic_SetGain(MIC_GAIN_DB);  // the voice may have lowered it
    if (barge && clean_rb) {  // the question began over the answer: keep what the canceller has of it, at this gain
      uint32_t keep = min<uint32_t>(clean_w - clean_r, FRAME * 7);
      clean_r = clean_w - keep;
      float k = powf(10, (MIC_GAIN_DB - spoke_gain) / 20.0f);
      for (uint32_t i = clean_r; i != clean_w; i++) {
        int16_t &v = clean_rb[i % CLEAN_N];
        v = (int16_t)constrain(lroundf(v * k), -32768, 32767);
      }
    } else {
      Mic_CapFlush();  // what was heard before the question
      clean_r = clean_w;
    }
  } else if (!Mic_Start(MIC_GAIN_DB, &note)) {
    fail("mic: " + note);
    return;
  }
  opus_encoder_ctl(enc, OPUS_RESET_STATE);
  q_head = q_tail = 0;
  q_any = false;
  listen_sent = stop_pending = false;
  auto_listen = by_ear;
  vadReset();
  if (barge) {  // already speaking: the room's floor from the answer, in the listening scale (+ the soft gain)
    vad_n = VAD_SKIP + 1;
    vad_floor = bi_nf + (MIC_GAIN_DB - spoke_gain) + 20 * log10f(SOFT_GAIN);
    vad_speech = true;
  }
  put(heard, "");
  put(said, "");
  setState(AssistState::Listening);
  wsOpen();
  last_use_ms = millis();
}

static void stopListening(bool send)
{
  Mic_Stop();
  level_v = 0;
  if (!send || !q_any) {
    if (listen_sent && session) sendSimple("listen", "stop");
    setState(AssistState::Ready);
    return;
  }
  stop_pending = true;
  setState(AssistState::Thinking);
  flushQueue();
}

static void recordFrame()
{
  if (dx_on) {
    capPump();
    if (!cleanRead(pcm_in, FRAME)) {
      delay(4);
      return;
    }
    for (int i = 0; i < FRAME; i++) pcm_in[i] = (int16_t)constrain(pcm_in[i] * SOFT_GAIN, -32768, 32767);
  } else if (!Mic_ReadMono(pcm_in, FRAME, SOFT_GAIN, 200)) {
    return;
  }
  bool voice = true;
  if (clean_on && ns && wvad) {
    static constexpr int NS_N = MIC_RATE / 100, VAD_N = MIC_RATE * 30 / 1000;  // 10 ms (all esp_ns takes), 30 ms
    static int16_t clean[NS_N];
    uint32_t t0 = micros();
    voice = false;
    for (int i = 0; i < FRAME; i += NS_N) {
      ns_process(ns, pcm_in + i, clean);
      memcpy(pcm_in + i, clean, sizeof(clean));
    }
    for (int i = 0; i < FRAME; i += VAD_N) voice |= vad_process(wvad, pcm_in + i, MIC_RATE, 30) == VAD_SPEECH;
    clean_us = micros() - t0;
  }
  vad_voice = voice;
  float db = rmsDb(pcm_in, FRAME);
  level_v = dbLevel(db);
  if (auto_listen) vadFrame(db, voice);
  int nh = (q_head + 1) % QN;
  if (nh == q_tail) return;  // full: 30 s of speech without a server
  int n = opus_encode(enc, pcm_in, FRAME, q[q_head].d, sizeof(q[0].d));
  if (n <= 0) return;
  q[q_head].n = n;
  q_head = nh;
  q_any = true;
}

static void assistTask(void *)
{
  enc = (OpusEncoder *)heap_caps_malloc(opus_encoder_get_size(1), MALLOC_CAP_SPIRAM);
  dec = (OpusDecoder *)heap_caps_malloc(opus_decoder_get_size(1), MALLOC_CAP_SPIRAM);
  pcm_in = (int16_t *)heap_caps_malloc(FRAME * 2, MALLOC_CAP_SPIRAM);
  pcm_out = (int16_t *)heap_caps_malloc(OUT_MAX * 2, MALLOC_CAP_SPIRAM);
  ref_in = (int16_t *)heap_caps_malloc(FRAME * 2, MALLOC_CAP_SPIRAM);
  q = (Pkt *)heap_caps_malloc(sizeof(Pkt) * QN, MALLOC_CAP_SPIRAM);
  if (!enc || !dec || !pcm_in || !pcm_out || !ref_in || !q || opus_encoder_init(enc, MIC_RATE, 1, OPUS_APPLICATION_VOIP) != OPUS_OK ||
      opus_decoder_init(dec, dec_rate = 48000, 1) != OPUS_OK) {
    fail("no memory for the voice");
    vTaskDelete(nullptr);
    return;
  }
  opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(0));
  ns = ns_pro_create(10, 2, MIC_RATE);  // 10 ms frames only (it asserts otherwise); mode 2: the strongest
  wvad = vad_create_with_param(VAD_MODE_3, MIC_RATE, 30, 60, 60);
  bvad = vad_create_with_param(VAD_MODE_3, MIC_RATE, 30, 60, 60);
  Serial.printf("assistant: noise suppression %s, voice detector %s\n", ns ? "ok" : "FAILED", wvad ? "ok" : "FAILED");
  opus_encoder_ctl(enc, OPUS_SET_DTX(1));
  for (;;) {
    bool online = WiFi.status() == WL_CONNECTED;
    if (want_leave) {
      want_leave = false;
      want_press = want_release = want_tap = want_wake = false;
      chat_open = relisten = false;
      if (st == AssistState::Listening) stopListening(false);
      if (st == AssistState::Speaking || st == AssistState::Thinking) {
        if (session) sendSimple("abort");
        speakEnd(true);
        drop_audio = true;
        setState(AssistState::Ready);
      }
      Mic_DuplexStop();  // the radio may play again
      left_ms = millis();
    }
    // press=tap: a hold counts as a tap, and letting go does nothing
    bool by_tap = settings::assistTap();
    if (want_press && by_tap) {
      want_press = false;
      want_tap = true;
    }
    if (want_tap) {
      want_tap = false;
      if (st == AssistState::Speaking) {  // stops the answer; the chat listens again
        if (session) sendSimple("abort");
        speakEnd(true);
        drop_audio = true;
        setState(AssistState::Ready);
        if (chat_open) {
          relisten = true;
          relisten_ms = millis() + RELISTEN_GAP_MS;
        }
      } else if (st == AssistState::Thinking && chat_open) {  // ends the chat
        if (session) sendSimple("abort");
        drop_audio = true;
        chat_open = false;
        setState(AssistState::Ready);
      } else if (st == AssistState::Listening && auto_listen) {
        if (chat_open) {  // ends the chat
          chat_open = false;
          stopListening(false);
        } else {
          stopListening(true);  // single turn: send now, without waiting for the pause
        }
      } else if (st == AssistState::Ready && relisten) {  // between two turns: ends the chat
        chat_open = relisten = false;
      } else if (st == AssistState::Ready && by_tap) {
        chat_open = settings::assistChat();
        chat_end = false;
        startListening(true);
      } else if (st == AssistState::Error) {
        setState(have_conn ? AssistState::Ready : AssistState::Off);
      }
    }
    if (want_wake) {  // as a tap would, whatever press= says; waits for the connection on the first visit
      if (Wake_Chiming()) {
        // the chime plays on the speaker: the mic opens after it
      } else if (st == AssistState::Ready && have_conn) {
        want_wake = false;
        chat_open = settings::assistChat();
        chat_end = false;
        startListening(true);
      } else if (st == AssistState::Error && millis() - wake_ms < 1000) {
        setState(have_conn ? AssistState::Ready : AssistState::Off);  // retry, as a tap would
      } else if (st == AssistState::Activate || st == AssistState::Error || st == AssistState::Listening ||
                 millis() - wake_ms > 15000) {
        want_wake = false;
      }
    }
    // connection details from the OTA address
    if (active && online && (st == AssistState::Off || (st == AssistState::Ready && !have_conn))) {
      setState(AssistState::Checking);
      otaCheck();
    }
    if (st == AssistState::Activate && active && online && millis() - act_poll_ms > ACTIVATE_POLL_MS) {
      act_poll_ms = millis();
      activatePoll();
    }
    if (want_press) {  // press=hold
      want_press = false;
      if (st == AssistState::Ready || st == AssistState::Speaking || st == AssistState::Thinking) {
        bool chat = settings::assistChat();  // talk=chat: the hold opens the chat; single: push to talk
        if (chat && !chat_open) chat_end = false;
        chat_open = chat;
        startListening(chat);
      }
    }
    if (want_release) {
      want_release = false;
      if (st == AssistState::Listening && !auto_listen) stopListening(true);
    }
    if (relisten && st == AssistState::Ready && (int32_t)(millis() - relisten_ms) >= 0) {
      relisten = false;
      if (chat_open && active) startListening(true);
    }
    if (want_free) {
      want_free = false;
      bool busy = st == AssistState::Listening || st == AssistState::Speaking || st == AssistState::Thinking || chat_open;
      if (!busy && ws_wanted) {
        Serial.println("assistant: connection closed, the radio needs the memory");
        wsClose();
        retry_ms = millis() + 60000;  // not opened again at once by the page
      }
    }
    if (st != AssistState::Listening) capPump();  // the canceller keeps learning while the voice plays
    if (bi_hit) {
      bi_hit = false;
      if (st == AssistState::Speaking && bi_watch && active) {
        bi_count++;
        Serial.printf("assistant: barge-in, out %.0f dB, floor %.0f dB, echo left %.0f dB\n", (float)bi_out_db, bi_nf, bi_res);
        startListening(true, true);
      }
    }
    if (aec && !Mic_DuplexRunning()) aecDown();  // 12.6 KB of internal RAM back
    if (st == AssistState::Listening && dx_on && !Mic_DuplexRunning()) {  // the radio took I2S0 back
      chat_open = false;
      stopListening(false);
    }
    if (st == AssistState::Listening) {
      recordFrame();
      if (auto_listen && listen_sent && !session) {  // the server closed while we listened
        chat_open = false;
        stopListening(false);
      } else if (auto_listen && vad_done) {  // a pause after the question: send it
        Serial.printf("assistant: end heard, floor %.0f dB, %.1f s\n", (float)vad_floor, (millis() - st_ms) / 1000.0f);
        stopListening(true);
      } else if (auto_listen && millis() - st_ms > AUTO_IDLE_MS) {
        if (vad_speech) {  // spoken, but no pause came (a loud room): send what there is
          stopListening(true);
        } else {  // nobody spoke: the chat closes
          chat_open = false;
          stopListening(false);
        }
      } else if (!auto_listen && millis() - st_ms > LISTEN_MAX_MS) {
        stopListening(true);
      }
    }
    if (ws && ws_wanted) ws->loop();
    // keep the connection open while the page is shown, so a press can talk at once (the TLS handshake blocks ~1 s);
    // not while the radio plays: its stream and a handshake together took internal RAM down to 8 KB. A press stops
    // the radio, then connects.
    if (active && online && have_conn && st == AssistState::Ready && !ws_wanted && Radio_State() == RadioState::Off &&
        (int32_t)(millis() - retry_ms) >= 0)
      wsOpen();
    if (connecting && !session && millis() - ws_start_ms > CONNECT_MS) {
      wsClose();
      retry_ms = millis() + 20000;
      if (++ws_fails >= 2) have_conn = false;  // maybe a stale token: ask the OTA address again
      if (st == AssistState::Listening) Mic_Stop();
      if (st == AssistState::Listening || st == AssistState::Thinking)
        fail(L("server not reachable", "sunucuya ulaşılamadı", "server non raggiungibile", "servidor no disponible"));
    }
    if (session && (listen_sent || st == AssistState::Thinking)) flushQueue();
    if (st == AssistState::Thinking && millis() - st_ms > ANSWER_MS) fail(L("no answer", "cevap yok", "nessuna risposta", "sin respuesta"));
    if (st == AssistState::Thinking && !session && !connecting) fail(L("connection lost", "bağlantı koptu", "connessione persa", "conexión perdida"));
    if (st == AssistState::Speaking && !ws_open) {
      speakEnd();
      setState(AssistState::Ready);
    }
    if (later_name.length() && st == AssistState::Ready) runLaterNow();
    // the duplex keeps I2S0 between the turns of a chat, then hands it back to the radio
    bool dx_busy = st == AssistState::Listening || st == AssistState::Speaking || st == AssistState::Thinking || relisten || chat_open;
    if (!Mic_DuplexRunning() || dx_busy) {
      dx_idle_ms = 0;
    } else if (!dx_idle_ms) {
      dx_idle_ms = millis() | 1;
    } else if (millis() - dx_idle_ms > DX_IDLE_MS) {
      Mic_DuplexStop();
      dx_idle_ms = 0;
    }
    // close the connection a while after the page was left
    if (ws_wanted && !active && st == AssistState::Ready && millis() - left_ms > AWAY_CLOSE_MS) wsClose();
    bool busy = st == AssistState::Listening || st == AssistState::Speaking || connecting;
    if (!busy) delay(st == AssistState::Thinking || ws_open ? 5 : 30);
    else if (st != AssistState::Listening) delay(1);
  }
}

// ---------------------------------------------------------------------------------------------------------------
// UI side

void Assistant_Begin()
{
  mx = xSemaphoreCreateMutex();
  Radio_SetMemoryHelper(freeForRadio);
  cmd_done_sem = xSemaphoreCreateBinary();
  Preferences prefs;
  prefs.begin("assist", false);
  client_id = prefs.getString("uuid", "");
  if (client_id.length() != 36) {
    uint8_t b[16];
    esp_fill_random(b, sizeof(b));
    b[6] = (b[6] & 0x0F) | 0x40;  // version 4
    b[8] = (b[8] & 0x3F) | 0x80;
    char s[40];
    snprintf(s, sizeof(s), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2], b[3],
             b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
    client_id = s;
    prefs.putString("uuid", client_id);
  }
  prefs.end();
}

static constexpr int TASK_STACK = 48 * 1024;

void Assistant_Enter()
{
  device_id = WiFi.macAddress();
  device_id.toLowerCase();
  String url = settings::assistOta();
  if (strcmp(url.c_str(), ota_url)) {  // a new server: start over
    strlcpy(ota_url, url.c_str(), sizeof(ota_url));
    if (st != AssistState::Off && st != AssistState::Listening && st != AssistState::Speaking) st = AssistState::Off;
  }
  strlcpy(lang_tag, L("en-US", "tr-TR", "it-IT", "es-ES"), sizeof(lang_tag));
  active = true;
  if (!task) {
    // libopus works on the stack: 48 KB in PSRAM keeps internal RAM for TLS (the TCB stays internal)
    StackType_t *stack = (StackType_t *)heap_caps_malloc(TASK_STACK, MALLOC_CAP_SPIRAM);
    static StaticTask_t tcb;
    if (stack) task = xTaskCreateStaticPinnedToCore(assistTask, "assist", TASK_STACK, nullptr, 2, stack, &tcb, 0);
  }
}

void Assistant_Leave()
{
  if (!active) return;
  active = false;
  want_leave = true;
}

void Assistant_PressStart() { want_press = true; }
void Assistant_PressEnd() { want_release = true; }
void Assistant_Tap() { want_tap = true; }
void Assistant_Wake()
{
  wake_ms = millis();
  want_wake = true;
}

AssistState Assistant_State() { return st; }
uint32_t Assistant_StateMs() { return st_ms; }
float Assistant_Level() { return level_v; }
bool Assistant_Connecting() { return connecting; }
bool Assistant_Chat() { return chat_open; }
void Assistant_SetClean(bool on) { clean_on = on; }

void Assistant_SetDuplex(bool on) { dx_on = on; }

void Assistant_SetAec(bool on) { aec_on = on; }
void Assistant_SetBargeIn(bool on) { bi_on = on; }
void Assistant_SetBargeDebug(bool on) { bi_dbg = on; }


String Assistant_Heard() { return mx ? get(heard) : String(); }
String Assistant_Said() { return mx ? get(said) : String(); }
uint32_t Assistant_TextMs() { return text_ms; }
String Assistant_Code() { return mx ? get(act_code) : String(); }
String Assistant_Error() { return mx ? get(err_text) : String(); }

String Assistant_Json()
{
  static const char *const NAMES[] = { "off", "checking", "activate", "ready", "listening", "thinking", "speaking", "error" };
  cJSON *o = cJSON_CreateObject();
  cJSON_AddStringToObject(o, "state", NAMES[(int)st]);
  cJSON_AddStringToObject(o, "server", ota_url);
  cJSON_AddStringToObject(o, "code", Assistant_Code().c_str());
  cJSON_AddStringToObject(o, "heard", Assistant_Heard().c_str());
  cJSON_AddStringToObject(o, "said", Assistant_Said().c_str());
  cJSON_AddStringToObject(o, "error", Assistant_Error().c_str());
  cJSON_AddBoolToObject(o, "connected", session);
  cJSON_AddBoolToObject(o, "chat", chat_open);
  cJSON_AddNumberToObject(o, "mic_db", roundf(vad_db * 10) / 10);  // the ear: this frame, the room's floor, voice heard
  cJSON_AddNumberToObject(o, "floor_db", roundf(vad_floor * 10) / 10);
  cJSON_AddBoolToObject(o, "speech", vad_speech);
  cJSON_AddBoolToObject(o, "voice", vad_voice);
  cJSON_AddBoolToObject(o, "clean", clean_on && ns && wvad);
  cJSON_AddNumberToObject(o, "clean_us", clean_us);
  cJSON_AddBoolToObject(o, "duplex", dx_on);
  cJSON_AddBoolToObject(o, "duplex_running", Mic_DuplexRunning());
  cJSON_AddNumberToObject(o, "ref_db", round(ref_db * 10) / 10);
  cJSON_AddNumberToObject(o, "cap_lost", Mic_CapLost());
  cJSON_AddBoolToObject(o, "aec", aec != nullptr);
  cJSON_AddNumberToObject(o, "mic_play_db", round(mic_play_db * 10) / 10);
  cJSON_AddNumberToObject(o, "mic_clip", mic_clip);
  cJSON_AddNumberToObject(o, "ref_clip", ref_clip);
  cJSON_AddNumberToObject(o, "erle_db", round(erle_db * 10) / 10);
  cJSON_AddNumberToObject(o, "aec_ms", round(aec_ms * 100) / 100);
  cJSON_AddBoolToObject(o, "barge_in", bi_on);
  cJSON_AddNumberToObject(o, "barge_ins", bi_count);
  cJSON_AddStringToObject(o, "talk", settings::assistChat() ? "chat" : "single");
  cJSON_AddStringToObject(o, "press", settings::assistTap() ? "tap" : "hold");
  cJSON_AddStringToObject(o, "client_id", client_id.c_str());
  char *s = cJSON_PrintUnformatted(o);
  String out = s ? s : "{}";
  if (s) cJSON_free(s);
  cJSON_Delete(o);
  return out;
}

#endif

#ifdef BOARD_TOUCH349
bool Assistant_TakeCommand(String &name, String &arg)
{
  if (!cmd_waiting || !mx) return false;
  lock();
  bool have = cmd_name.length() > 0;
  name = cmd_name;
  arg = cmd_arg;
  cmd_name = "";
  unlock();
  return have;
}

void Assistant_CommandDone(const String &result)
{
  put(cmd_result, result);
  xSemaphoreGive(cmd_done_sem);
}
#endif
