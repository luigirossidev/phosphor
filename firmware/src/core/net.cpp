// Wi-Fi (joined from the saved network; set up over Bluetooth by the FreeClock app, see BleSetup, or over USB by the
// web installer, see Improv), mDNS name, NTP time and the HTTP API.
//
//   GET  /         control page (send text or an image from any browser)
//   GET  /status   JSON status
//   GET  /screen   what is on screen now, local pages too, in the board's format (RGB565)
//   POST /text     text=..., title=..., ttl=seconds
//   POST /image    multipart file in the board's frame format (RGB565 640x172), ttl=seconds
//   POST /clock    back to the clock page
//   POST /page     name=clock|radio|weather|timer|aquarium|...: show that page
//   POST /cmd      name=..., arg=...: board commands (radio, vol, alarm, timer, state)
//   GET  /settings      settings page for boards that have one (city, language, radio list...)
//   GET  /api/settings  the settings as text, one key=value per line
//   POST /api/settings  the same text in the body (needs header X-Phosphor: 1); saved and applied at once
//   POST /beep     f=Hz, ms=duration, vol=0-100: test tone on the speaker
//   POST /update   multipart firmware .bin            (X-Token header)
//   POST /assets   multipart asset pack (build/assets.bin), restarts (X-Token header)
//   POST /name     name=phosphor-desk, restarts          (X-Token header)
//   POST /wifi-reset  forget Wi-Fi, restarts into the Bluetooth setup (X-Token header)

#include <WiFi.h>
#include <ESPmDNS.h>
#include <WebServer.h>
#include <Update.h>
#include <Preferences.h>
#include <esp_mac.h>
#include <esp_wifi.h>
#include <esp_sntp.h>
#include <atomic>
#include "net.h"
#include "Board.h"
#include "Assets.h"
#include "Audio.h"
#include "Improv.h"
#include "Ota.h"
#include "BleSetup.h"
#include "Watchdog.h"
#include "state.h"
#ifdef BOARD_TOUCH349
#include "../boards/touch349/gadget/Motion.h"
#include "../boards/touch349/gadget/Diag.h"
#endif
#if __has_include("../../secrets.h")
#include "../../secrets.h"
#endif
#ifndef OTA_TOKEN
#define OTA_TOKEN ""  // no secrets.h: OTA and the admin endpoints stay disabled
#endif

#define TZ_ISTANBUL "<+03>-3"
#define WIFI_RETRY_MS 30000

static WebServer server(80);
static Preferences prefs;
static bool services_started = false;
static uint32_t time_synced_ms = 0;  // when the RTC last got NTP time; 0 before the first answer
// Why the RTC should get the system time again, as bits: set by the SNTP callback (lwIP's task) or a new time zone,
// taken all at once by syncTime() in the main loop with exchange(), so no request is lost or taken twice.
enum : uint32_t { SYNC_NTP = 1, SYNC_ZONE = 2 };
static std::atomic<uint32_t> sync_wanted{ 0 };
// The core builds with -mdisable-hardware-atomics, so exchange() and fetch_or() are calls to __atomic_*_4 in IDF's
// newlib. For a variable in internal RAM, as this one, they are an S32C1I compare-and-swap loop without a lock.
static uint32_t last_retry_ms = 0;

static bool ota_authorized = false;
static bool assets_ok = false;  // the asset pack upload so far
static uint8_t *upload_buf = nullptr;
static size_t upload_len = 0;
static bool upload_overflow = false;

static String macSuffix()
{
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  char text[8];
  snprintf(text, sizeof(text), "%02x%02x", mac[4], mac[5]);
  return text;
}

static String defaultName()
{
  return "phosphor-" + macSuffix();
}

// Lowercase a-z, 0-9 and '-' only, as mDNS names need.
static String sanitizeName(String raw)
{
  raw.trim();
  raw.toLowerCase();
  String out;
  for (size_t i = 0; i < raw.length() && out.length() < 31; i++) {
    char c = raw[i];
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
      out += c;
    } else if ((c == '-' || c == '_' || c == ' ') && out.length() && !out.endsWith("-")) {
      out += '-';
    }
  }
  while (out.endsWith("-")) {
    out.remove(out.length() - 1);
  }
  return out.length() ? out : defaultName();
}

static bool authorized()
{
  return strlen(OTA_TOKEN) > 0 && server.header("X-Token") == OTA_TOKEN;
}

static void setTimeout()
{
  uint32_t ttl = server.arg("ttl").toInt();
  state.mode_until_ms = ttl ? millis() + ttl * 1000 : 0;
}

static const char CONTROL_PAGE[] PROGMEM = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Phosphor</title>
<style>
:root { --bg: #07100f; --panel: #0d1a19; --line: #1c302e; --ghost: #2a4643;
  --text: #cfe9e5; --dim: #7fa29d; --lit: #6ff3e0; --hot: #ff3ea5; --r: 10px; }
* { box-sizing: border-box; }
body { margin: 0; background: var(--bg); color: var(--text); font: 15px/1.45 system-ui, -apple-system, "Segoe UI", sans-serif; }
main { max-width: 640px; margin: 0 auto; padding: 20px 16px 60px; }
h1 { font: 600 13px/1 ui-monospace, Menlo, monospace; letter-spacing: .18em; color: var(--lit); margin: 8px 0 4px; text-transform: uppercase; }
.sub { color: var(--dim); margin: 0 0 24px; font-size: 13px; min-height: 1.45em; }
section { border-top: 1px solid var(--line); padding: 22px 0 10px; }
h2 { font: 600 12px/1 ui-monospace, Menlo, monospace; letter-spacing: .14em; text-transform: uppercase; color: var(--dim); margin: 0 0 14px; }
label { display: block; color: var(--dim); font-size: 13px; margin: 0 0 6px; }
input, textarea, button { font: inherit; color: inherit; }
input[type=text], textarea { width: 100%; background: var(--panel); border: 1px solid var(--line); border-radius: var(--r); padding: 10px 12px; outline: none; margin-bottom: 12px; }
textarea { resize: vertical; }
input:focus, textarea:focus { border-color: var(--lit); }
button { background: var(--panel); border: 1px solid var(--ghost); border-radius: var(--r); padding: 9px 14px; cursor: pointer; }
button:hover { border-color: var(--lit); }
button.primary { background: var(--lit); color: #04201c; border-color: var(--lit); font-weight: 600; }
.row { display: flex; gap: 10px; align-items: center; flex-wrap: wrap; }
.hint { color: var(--dim); font-size: 13px; margin: 8px 0 0; }
a { color: var(--lit); }
#msg { color: var(--dim); font-size: 13px; }
#msg.ok { color: var(--lit); } #msg.err { color: var(--hot); }
</style></head><body><main>
<h1 id="name">Phosphor</h1>
<p class="sub" id="info"></p>
<section><h2 id="t-send">Send text</h2>
<label for="title" id="t-title">Title (optional)</label>
<input type="text" id="title" maxlength="40">
<label for="text" id="t-text">Message</label>
<textarea id="text" rows="4"></textarea>
<div class="row"><button class="primary" id="send">Send</button><button id="clock">Back to the clock</button><span id="msg"></span></div>
<p class="hint" id="t-hint">It stays on the screen until you tap it.</p></section>
<section><h2 id="t-set">Settings</h2>
<p class="hint" id="t-set-hint" style="margin:0 0 10px">City, language, clock, alarm, timers, radio stations, assistant, pages</p>
<a href="/settings" id="t-open">Open the settings page</a></section>
</main>
<script>
const $ = id => document.getElementById(id);
const T = {
  en: { send: 'Send text', title: 'Title (optional)', text: 'Message', ph: 'What should the screen say?', go: 'Send', clock: 'Back to the clock',
    hint: 'It stays on the screen until you tap it.', set: 'Settings', sethint: 'City, language, clock, alarm, timers, radio stations, assistant, pages',
    open: 'Open the settings page', sent: 'Sent', err: 'Error: ', empty: 'Write a message first', batt: 'battery', chg: 'charging', fw: 'firmware' },
  tr: { send: 'Yazı gönder', title: 'Başlık (isteğe bağlı)', text: 'Mesaj', ph: 'Ekranda ne yazsın?', go: 'Gönder', clock: 'Saate dön',
    hint: 'Dokunana kadar ekranda kalır.', set: 'Ayarlar', sethint: 'Şehir, dil, saat, alarm, sayaçlar, radyo istasyonları, asistan, sayfalar',
    open: 'Ayarlar sayfasını aç', sent: 'Gönderildi', err: 'Hata: ', empty: 'Önce bir mesaj yaz', batt: 'pil', chg: 'şarj oluyor', fw: 'yazılım' },
  it: { send: 'Invia un testo', title: 'Titolo (facoltativo)', text: 'Messaggio', ph: 'Cosa deve dire lo schermo?', go: 'Invia', clock: "Torna all'ora",
    hint: 'Resta sullo schermo finché non lo tocchi.', set: 'Impostazioni', sethint: 'Città, lingua, orologio, sveglia, timer, stazioni radio, assistente, pagine',
    open: 'Apri la pagina impostazioni', sent: 'Inviato', err: 'Errore: ', empty: 'Scrivi prima un messaggio', batt: 'batteria', chg: 'in carica', fw: 'firmware' },
  es: { send: 'Enviar un texto', title: 'Título (opcional)', text: 'Mensaje', ph: '¿Qué debe decir la pantalla?', go: 'Enviar', clock: 'Volver al reloj',
    hint: 'Se queda en la pantalla hasta que la toques.', set: 'Ajustes', sethint: 'Ciudad, idioma, reloj, alarma, timers, emisoras de radio, asistente, páginas',
    open: 'Abrir la página de ajustes', sent: 'Enviado', err: 'Error: ', empty: 'Escribe antes un mensaje', batt: 'batería', chg: 'cargando', fw: 'firmware' },
};
let w = T.en, st = null;
function say(t, cls) { $('msg').textContent = t; $('msg').className = cls || ''; }
function info() {
  if (!st) return;
  const b = st.battery_pct >= 0 ? `${w.batt} ${st.battery_pct}%${st.charging ? ' · ' + w.chg : ''}` : '';
  $('info').textContent = [st.ip, b, `${w.fw} ${st.fw}`].filter(Boolean).join(' · ');
}
function apply(lang) {
  w = T[lang] || T.en;
  document.documentElement.lang = T[lang] ? lang : 'en';
  $('t-send').textContent = w.send; $('t-title').textContent = w.title; $('t-text').textContent = w.text; $('text').placeholder = w.ph;
  $('send').textContent = w.go; $('clock').textContent = w.clock; $('t-hint').textContent = w.hint; $('t-set').textContent = w.set;
  $('t-set-hint').textContent = w.sethint; $('t-open').textContent = w.open;
  info();
}
async function post(url, body) {
  try { const r = await fetch(url, { method: 'POST', body }); say(r.ok ? w.sent : w.err + (await r.text()).trim(), r.ok ? 'ok' : 'err'); }
  catch (e) { say(w.err + e.message, 'err'); }
}
$('send').onclick = () => {
  if (!$('text').value.trim()) { say(w.empty, 'err'); return; }
  post('/text', new URLSearchParams({ text: $('text').value, title: $('title').value }));
};
$('clock').onclick = () => post('/clock');
apply((navigator.language || 'en').slice(0, 2));
fetch('/api/settings').then(r => r.text()).then(t => { const m = t.match(/^lang=(\w+)/m); if (m) apply(m[1]); }).catch(() => {});
fetch('/status').then(r => r.json()).then(s => { st = s; $('name').textContent = s.name + '.local'; document.title = s.name; info(); });
</script></body></html>)HTML";

static void sendStatus()
{
  char json[1280];
  static const char *MODE_NAMES[] = { "clock", "info", "message", "image", "aquarium", "aquarium-night", "radio", "weather", "timer", "snow", "fire", "sea", "study", "wave", "lava", "hourglass", "settings", "tools", "play", "app", "move", "assistant" };
  const char *mode = MODE_NAMES[(int)state.mode];
  char knock[64] = "";
#ifdef BOARD_TOUCH349
  // knock diagnostics: knocks since boot, and the biggest jump off the baseline (g) in the last ~4 s
  snprintf(knock, sizeof(knock), ",\"knock_n\":%lu,\"knock_peak\":%.3f", (unsigned long)Motion_KnockCount(), Motion_KnockPeak());
#endif
  snprintf(json, sizeof(json),
           "{\"name\":\"%s\",\"device\":\"" OTA_DEVICE "\",\"fw\":\"%s\",\"update\":%s,\"ip\":\"%s\",\"rssi\":%d,\"mode\":\"%s\","
           "\"temp_c\":%.2f,\"humidity\":%.1f,\"battery_v\":%.2f,\"battery_pct\":%d,\"charging\":%s,\"uptime_s\":%lu,"
           "\"heap_free\":%u,\"psram_free\":%u,"
           "\"model\":\"%s\",\"width\":%d,\"height\":%d,\"format\":\"%s\",\"speaker\":%s,\"volume\":%d,\"inverted\":%s,\"display\":%d,\"brightness\":%d,\"dim\":%d,\"reset\":\"%s\",\"board_rev\":\"%s\"%s}",
           state.name.c_str(), FW_VERSION, Ota_Json().c_str(), Net_Ip().c_str(), Net_Rssi(), mode,
           isnan(state.temp_c) ? 0.0 : state.temp_c, isnan(state.humi) ? 0.0 : state.humi, state.batt_v, state.batt_pct,
           state.charging ? "true" : "false",
           (unsigned long)(millis() / 1000), (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram(),
           board().model(), board().width(), board().height(), board().frameFormat(),
           Audio_Ready() ? "true" : "false", Audio_Volume(), state.inverted ? "true" : "false", board().displayOn(), board().brightness(), board().dimLevel(),
           Watchdog_ResetReason(), board().boardRevision(), knock);
  server.send(200, "application/json", json);
}

static void restartSoon(const char *reply)
{
  server.send(200, "text/plain", reply);
  delay(300);
  ESP.restart();
}

static void setupRoutes()
{
  static const char *header_keys[] = { "X-Token", "X-Phosphor" };
  server.collectHeaders(header_keys, 2);

  server.on("/", HTTP_GET, []() {
    server.send_P(200, "text/html; charset=utf-8", CONTROL_PAGE);
  });

  server.on("/status", HTTP_GET, sendStatus);
#ifdef BOARD_TOUCH349
  // Memory in detail and the I2C bus; ?mic=1 (&ms=1000) also records from the microphone (radio off)
  server.on("/diag", HTTP_GET, []() {
    if (server.arg("duplex") == "rec") {  // &mic=&ref=&vol=&ms=&mode=: a WAV (mic, ref) of noise played; X-Aec: the canceller's result
      int16_t *p = nullptr;
      int n = 0;
      String r = Diag_DuplexRecord(server.arg("mic").toInt(), server.arg("ref").toInt(), server.hasArg("vol") ? server.arg("vol").toInt() : 40,
                                   server.hasArg("ms") ? server.arg("ms").toInt() : 3000, server.arg("mode").toInt(), &p, &n);
      if (!p) {
        server.send(500, "text/plain", r + "\n");
        return;
      }
      uint32_t bytes = n * 4;
      uint8_t h[44] = { 'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 2, 0,
                        0x80, 0x3E, 0, 0, 0x00, 0xFA, 0, 0, 4, 0, 16, 0, 'd', 'a', 't', 'a', 0, 0, 0, 0 };
      uint32_t riff = bytes + 36;
      memcpy(h + 4, &riff, 4);
      memcpy(h + 40, &bytes, 4);
      server.sendHeader("X-Aec", r);
      server.setContentLength(bytes + 44);
      server.send(200, "audio/wav", "");
      server.sendContent((const char *)h, 44);
      for (uint32_t o = 0; o < bytes; o += 4096) server.sendContent((const char *)p + o, min<uint32_t>(4096, bytes - o));
      free(p);
      return;
    }
    if (server.arg("duplex") == "1") {  // ?duplex=1&mic=30&ref=0&vol=40: speaker and mics at once (radio off)
      server.send(200, "application/json",
                  Diag_Duplex(server.hasArg("mic") ? server.arg("mic").toInt() : 30, server.hasArg("ref") ? server.arg("ref").toInt() : 0,
                              server.hasArg("vol") ? server.arg("vol").toInt() : 40, server.arg("w")) + "\n");
      return;
    }
    server.send(200, "application/json", Diag_Report(server.arg("mic") == "1", server.hasArg("ms") ? server.arg("ms").toInt() : 1000,
                                                     server.hasArg("opus") ? server.arg("opus").toInt() : -1, server.arg("stack") != "internal") + "\n");
  });
#endif

  server.on("/screen", HTTP_GET, []() {
    const uint8_t *buf = state.mode == Mode::Image ? state.image : nullptr;
    static uint8_t *shot = nullptr;
    if (!buf) {
      if (!shot) {
        shot = (uint8_t *)ps_malloc(board().frameBytes());
      }
      if (shot && board().snapshot(shot)) {
        buf = shot;
      }
    }
    if (!buf) {
      server.send(404, "text/plain", "local page on screen, no frame\n");
      return;
    }
    server.setContentLength(board().frameBytes());
    server.send(200, "application/octet-stream", "");
    server.sendContent((const char *)buf, board().frameBytes());
  });

  server.on("/text", HTTP_POST, []() {
    String text = server.hasArg("text") ? server.arg("text") : server.arg("plain");
    text.trim();
    if (!text.length()) {
      server.send(400, "text/plain", "text missing\n");
      return;
    }
    state.message = text;
    state.message_title = server.arg("title");
    setTimeout();
    state.mode = Mode::Message;
    state.dirty = true;
    server.send(200, "text/plain", "OK\n");
  });

  server.on(
    "/image", HTTP_POST,
    []() {
      bool ok = !upload_overflow && upload_buf && state.image && board().acceptFrame(upload_buf, upload_len, state.image);
      if (!ok) {
        server.send(400, "text/plain", "not a frame for this board\n");
        return;
      }
      setTimeout();
      state.mode = Mode::Image;
      state.dirty = true;
      server.send(200, "text/plain", "OK\n");
    },
    []() {
      HTTPUpload &up = server.upload();
      const size_t cap = board().frameBytes() + 512;
      if (up.status == UPLOAD_FILE_START) {
        if (!upload_buf) {
          upload_buf = (uint8_t *)ps_malloc(cap);
        }
        upload_len = 0;
        upload_overflow = false;
      } else if (up.status == UPLOAD_FILE_WRITE && upload_buf) {
        if (upload_len + up.currentSize > cap) {
          upload_overflow = true;
        } else {
          memcpy(upload_buf + upload_len, up.buf, up.currentSize);
          upload_len += up.currentSize;
        }
      }
    });

  // Backlight: POST /brightness?pct=5..100; GET reads it. Boards without a backlight answer 501.
  server.on("/brightness", HTTP_ANY, []() {
    if (board().brightness() < 0) {
      server.send(501, "text/plain", "no backlight\n");
      return;
    }
    if (server.hasArg("pct")) {
      board().setBrightness(server.arg("pct").toInt());
    }
    server.send(200, "text/plain", String(board().brightness()) + "\n");
  });

  // Screen off/on (the board keeps running): POST /display?on=0|1; GET reads it. 501 where the board cannot.
  server.on("/display", HTTP_ANY, []() {
    if (board().displayOn() < 0) {
      server.send(501, "text/plain", "no display control\n");
      return;
    }
    if (server.hasArg("on")) {
      board().setDisplayOn(server.arg("on").toInt() != 0);
    }
    server.send(200, "text/plain", String(board().displayOn()) + "\n");
  });

  server.on("/beep", HTTP_POST, []() {
    if (!Audio_Ready()) {
      server.send(501, "text/plain", "no speaker\n");
      return;
    }
    if (server.hasArg("vol")) {
      Audio_SetVolume(server.arg("vol").toInt());
    }
    Audio_Beep(server.hasArg("f") ? server.arg("f").toInt() : 880, server.hasArg("ms") ? server.arg("ms").toInt() : 300);
    server.send(200, "text/plain", "OK\n");
  });

  // Any page by name (see MODE_NAMES); the board's own pages included.
  server.on("/page", HTTP_POST, []() {
    static const char *NAMES[] = { "clock", "info", "message", "image", "aquarium", "aquarium-night", "radio", "weather", "timer", "snow", "fire", "sea", "study", "wave", "lava", "hourglass", "settings", "tools", "play", "app", "move", "assistant" };
    String name = server.arg("name");
    for (int i = 0; i < (int)(sizeof(NAMES) / sizeof(NAMES[0])); i++) {
      if (name == NAMES[i]) {
        state.mode = (Mode)i;
        state.mode_until_ms = 0;
        state.dirty = true;
        server.send(200, "text/plain", "OK\n");
        return;
      }
    }
    server.send(400, "text/plain", "unknown page\n");
  });

  // Board commands (the bar gadget: radio, vol, alarm, timer); the board answers with JSON or an error line.
  server.on("/settings", HTTP_GET, []() {
    const char *page = board().settingsPage();
    if (!page) {
      server.send(404, "text/plain", "no settings on this board\n");
      return;
    }
    server.send_P(200, "text/html; charset=utf-8", page);
  });

  server.on("/api/settings", HTTP_GET, []() {
    server.send(200, "text/plain; charset=utf-8", board().settingsText());
  });

  server.on("/api/settings", HTTP_POST, []() {
    // A custom header cannot be sent cross-site without a CORS preflight (which this server never approves), so a web
    // page on some other site cannot rewrite the settings through the visitor's browser.
    if (!server.hasHeader("X-Phosphor")) {
      server.send(403, "text/plain", "missing X-Phosphor header\n");
      return;
    }
    String err;
    if (board().applySettings(server.arg("plain"), err)) {
      state.dirty = true;
      server.send(200, "text/plain; charset=utf-8", "OK\n");
    } else {
      server.send(400, "text/plain; charset=utf-8", (err.length() ? err : String("not supported")) + "\n");
    }
  });

  server.on("/cmd", HTTP_POST, []() {
    String reply = board().command(server.arg("name"), server.arg("arg"));
    if (reply.length()) {
      server.send(200, "application/json", reply + "\n");
    } else {
      server.send(400, "text/plain", "unknown command\n");
    }
  });

  server.on("/clock", HTTP_POST, []() {
    state.mode = state.home;
    state.mode_until_ms = 0;
    state.dirty = true;
    server.send(200, "text/plain", "OK\n");
  });

  server.on(
    "/update", HTTP_POST,
    []() {
      if (!ota_authorized) {
        server.send(401, "text/plain", "unauthorized\n");
        return;
      }
      if (Update.hasError()) {
        server.send(500, "text/plain", String(Update.errorString()) + "\n");
        state.dirty = true;
        return;
      }
      restartSoon("OK, restarting\n");
    },
    []() {
      HTTPUpload &up = server.upload();
      if (up.status == UPLOAD_FILE_START) {
        ota_authorized = authorized();
        if (ota_authorized) {
          board().showNotice("Updating", "Installing new firmware...");
          Update.begin(UPDATE_SIZE_UNKNOWN);
        }
      } else if (up.status == UPLOAD_FILE_WRITE && ota_authorized) {
        Watchdog_Feed();  // a firmware upload keeps loop() inside the handler for many seconds
        Update.write(up.buf, up.currentSize);
      } else if (up.status == UPLOAD_FILE_END && ota_authorized) {
        Update.end(true);
      }
    });

  server.on(
    "/assets", HTTP_POST,
    []() {
      if (!ota_authorized) {
        server.send(401, "text/plain", "unauthorized\n");
        return;
      }
      if (!assets_ok) {
        server.send(500, "text/plain", "asset pack not written (no assets partition, or the pack is invalid)\n");
        state.dirty = true;
        return;
      }
      restartSoon("OK, restarting\n");
    },
    []() {
      HTTPUpload &up = server.upload();
      if (up.status == UPLOAD_FILE_START) {
        ota_authorized = authorized();
        assets_ok = false;
        if (ota_authorized) {
          board().showNotice("Updating", "Installing pictures...");
          assets_ok = assets::writeBegin();
        }
      } else if (up.status == UPLOAD_FILE_WRITE && ota_authorized) {
        Watchdog_Feed();
        if (assets_ok) assets_ok = assets::write(up.buf, up.currentSize);
      } else if (up.status == UPLOAD_FILE_END && ota_authorized) {
        assets_ok = assets_ok && assets::writeEnd();
      }
    });

  server.on("/name", HTTP_POST, []() {
    if (!authorized()) {
      server.send(401, "text/plain", "unauthorized\n");
      return;
    }
    String name = sanitizeName(server.arg("name"));
    prefs.putString("name", name);
    restartSoon(("OK, new name " + name + ".local, restarting\n").c_str());
  });

  server.on("/wifi-reset", HTTP_POST, []() {
    if (!authorized()) {
      server.send(401, "text/plain", "unauthorized\n");
      return;
    }
    server.send(200, "text/plain", "OK, opening the Bluetooth setup\n");
    delay(300);
    Net_ResetWifi();
  });

  server.onNotFound([]() {
    server.send(404, "text/plain", "not found\n");
  });
}

static void startServices()
{
  MDNS.begin(state.name.c_str());
  MDNS.addService("http", "tcp", 80);
  MDNS.addServiceTxt("http", "tcp", "device", "phosphor");
  // The core's first hostByName after an address arrives clears lwIP's DNS cache without lwIP's lock; a DNS query SNTP
  // has pending then gets its answer callback in the wrong context and lwIP asserts (seen once at boot: the weather's
  // first fetch against SNTP's lookup). One lookup here, before SNTP starts, takes that first clear while nothing waits.
  {
    IPAddress ip;
    Network.hostByName("pool.ntp.org", ip);
  }
  sntp_set_time_sync_notification_cb([](struct timeval *) {  // lwIP's task: no I2C, no printing, no waiting
    sync_wanted.fetch_or(SYNC_NTP);
  });
  configTzTime(prefs.getString("tz", TZ_ISTANBUL).c_str(), "pool.ntp.org", "time.google.com");
  setupRoutes();
  server.begin();
  services_started = true;
  Serial.printf("Online: http://%s.local  (%s)\n", state.name.c_str(), Net_Ip().c_str());
}

// Copies NTP time into the RTC so the clock stays right offline. Only after an answer from the server: after a software
// restart (OTA, settings) the system clock still runs, but on the internal RC oscillator over the restart, so it may be
// minutes off until SNTP sets it; copied then, the RTC kept that error until the next copy.
static void syncTime()
{
  if (!sync_wanted.exchange(0)) {
    return;
  }
  struct tm t;
  if (!getLocalTime(&t, 0) || t.tm_year < 124) {
    return;
  }
  board().setTime({ t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec });
  time_synced_ms = millis() | 1;
  Serial.printf("RTC synced from NTP: %02d:%02d:%02d\n", t.tm_hour, t.tm_min, t.tm_sec);
}

// A setup boot (BleSetup): Bluetooth is up, the app (or the web installer over USB) sets the Wi-Fi. The rest of the
// firmware does not start: the loop serves the app, Improv and, once online, the HTTP API. Never returns: when the
// setup is over the board restarts into the normal mode.
static void runSetup()
{
  if (Net_SavedSsid().length()) WiFi.begin();
  for (;;) {
    Improv_Poll();
    if (WiFi.status() == WL_CONNECTED) {
      if (!services_started) startServices();
      syncTime();
    }
    if (services_started) server.handleClient();
    if (BleSetup_Loop()) {
      board().showNotice("FreeClock Wave", Net_Connected() ? Net_Ip().c_str() : "");
      delay(1500);
      ESP.restart();
    }
    delay(5);
  }
}

String Net_SavedSsid()
{
  wifi_config_t c = {};
  if (esp_wifi_get_config(WIFI_IF_STA, &c) != ESP_OK) return "";
  return String((const char *)c.sta.ssid).substring(0, 32);
}

void Net_Begin()
{
  prefs.begin("rlcd", false);
  state.name = prefs.getString("name", defaultName());
  state.home = Mode::Clock;
  state.mode = Mode::Clock;
  state.image = (uint8_t *)ps_calloc(1, board().frameBytes());

  WiFi.mode(WIFI_STA);
  WiFi.setHostname(state.name.c_str());
  WiFi.setAutoReconnect(true);

  if (BleSetup_Active()) runSetup();
  if (!Net_SavedSsid().length()) BleSetup_Restart(false);  // never set up: the next boot is a setup boot

  // The saved network: up to 20 s here (the pages that follow want the time and the weather), then Net_Loop retries
  // every 30 s. A network that stays down does not open the setup: hold BOOT 5 s for that.
  WiFi.begin();
  for (uint32_t t0 = millis(); !Net_Connected() && millis() - t0 < 20000;) {
    Improv_Poll();
    delay(20);
  }
  last_retry_ms = millis();
  if (Net_Connected()) {
    startServices();
  }
  state.dirty = true;
}

void Net_Loop()
{
  Improv_Poll();
  if (WiFi.status() == WL_CONNECTED) {
    if (!services_started) {
      startServices();
    }
    syncTime();
  } else if (!Improv_Busy() && millis() - last_retry_ms > WIFI_RETRY_MS) {
    last_retry_ms = millis();
    WiFi.begin();  // retries the saved network
  }
  if (services_started) {
    server.handleClient();
  }
}

bool Net_Connected()
{
  return WiFi.status() == WL_CONNECTED;
}

String Net_Ip()
{
  return WiFi.localIP().toString();
}

int Net_Rssi()
{
  return WiFi.RSSI();
}

void Net_ResetWifi()
{
  BleSetup_Restart(true);
}

void Net_SetTimezone(const char *posix_tz)
{
  if (prefs.getString("tz", "") != posix_tz) prefs.putString("tz", posix_tz);
  setenv("TZ", posix_tz, 1);
  tzset();
  if (time_synced_ms) sync_wanted.fetch_or(SYNC_ZONE);  // the system clock has NTP time: copy it again, in the new zone
  Serial.printf("time zone: %s\n", posix_tz);
}
