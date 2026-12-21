// Bluetooth setup mode for the FreeClock app (see BleSetup.h). The protocol is FreeClock's (freeclock-esp32,
// workers/BLEConfig.h), limited to what a first setup needs:
//
//   AUTH        FC0000B0  write {"pin":123456}, read {"auth":true}       (no auth needed)
//   STATUS      FC000090  read / notify the board's state                 (no auth needed)
//   WIFI        FC000010  write {"ssid":..,"pass":..}: joins, saves; read {"ssid":..,"pass":"********"}
//   WIFI_SCAN   FC000011  notify {"n":[{"s":ssid,"r":rssi,"e":enc}],"i":block,"c":blocks}, after {"cmd":"wifi_scan"}
//   GENERAL     FC000020  {"lang":"it"}                                  (en, tr, it, es)
//   TIMEWEATHER FC000030  {"tz":"CET-1CEST,M3.5.0,M10.5.0/3","h24":true}
//   COMMAND     FC0000A0  {"cmd":"wifi_scan" | "wifi_reconnect" | "reboot" | "save" | "factory_reset"}
//
// The callbacks run in the NimBLE host task: they only copy what came in; the Wi-Fi work is done by BleSetup_Loop() in
// the setup loop. After a join the app waits for one STATUS notify saying wifi true or false (15 s), so no periodic
// notify is sent while a join is running.

#include "BleSetup.h"

#include <NimBLEDevice.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_mac.h>
#include <esp_wifi.h>
#include <nvs.h>
#include <vector>
#include "Board.h"
#include "Improv.h"
#include "net.h"
#include "state.h"
#ifdef BOARD_TOUCH349
#include "../boards/touch349/gadget/Settings.h"
#endif

#define UUID(code) code "-1234-5678-9ABC-DEFF0EEC10C0"
#define DEVICE_TYPE "fcWave"
#define NVS_NS "fcwave"
#define JOIN_TIMEOUT_MS 12000    // the app gives up after 15 s
#define STATUS_EVERY_MS 10000    // FreeClock's rhythm
#define RETRY_MS 30000           // the saved network, while nobody is setting a new one
#define LEFT_MS 3000             // the app gone this long, online: the setup is over
#define IDLE_DONE_MS 300000      // online and no app for 5 minutes: the setup is over
#define SCAN_MAX 40

static bool active = false;
static uint32_t pin = 0;
static String name;

static NimBLECharacteristic *status_ch = nullptr, *scan_ch = nullptr;
static volatile bool authed = false;
static volatile int clients = 0;
static volatile uint16_t mtu = 23;
static uint32_t left_ms = 0;     // when the last app left; 0 if none came yet
static bool had_client = false;

// What the app asked for, taken by the loop. Written by the host task, read by the loop task: guarded by a mutex (the
// Strings allocate, so not a critical section).
static SemaphoreHandle_t mx = nullptr;
#define LOCK() xSemaphoreTake(mx, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(mx)
static bool want_join = false, want_scan = false, want_reconnect = false, want_reboot = false, want_forget = false;
static String join_ssid, join_pass, want_lang, want_tz;
static int want_h24 = -1;

static bool joining = false;
static uint32_t join_ms = 0, retry_ms = 0, status_ms = 0, begin_ms = 0;
static String old_ssid, old_pass;  // the network before a join from the app, put back if the new one fails
static String shown;               // the Wi-Fi line on the screen
static bool drawn = false;
static bool saved_at_begin = false;  // a network was saved when the setup began (forced setup, or a failing network)

// --- boot decision -------------------------------------------------------------------------------------------------

// Called by initArduino() before setup(), after nvs_flash_init(): true keeps the Bluetooth controller's memory, false
// lets the core release it for good (~25 KB of internal RAM back).
extern "C" bool bleInUse(void)
{
  nvs_handle_t h;
  uint8_t want = 0;
  if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
    nvs_get_u8(h, "setup", &want);
    nvs_close(h);
  }
  active = want != 0;
  return active;
}

bool BleSetup_Active() { return active; }

String BleSetup_Name()
{
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  char text[16];
  snprintf(text, sizeof(text), "fcWave-%02X%02X", mac[4], mac[5]);
  return text;
}

void BleSetup_Restart(bool forget_wifi)
{
  if (forget_wifi) WiFi.disconnect(true, true);  // off and erased
  Preferences p;
  p.begin(NVS_NS, false);
  p.putUChar("setup", 1);
  p.end();
  delay(200);
  ESP.restart();
}

// --- small JSON helpers (the app sends flat objects) ---------------------------------------------------------------

static void putUtf8(String &out, uint32_t cp)
{
  if (cp < 0x80) {
    out += (char)cp;
  } else if (cp < 0x800) {
    out += (char)(0xC0 | (cp >> 6));
    out += (char)(0x80 | (cp & 0x3F));
  } else {
    out += (char)(0xE0 | (cp >> 12));
    out += (char)(0x80 | ((cp >> 6) & 0x3F));
    out += (char)(0x80 | (cp & 0x3F));
  }
}

// The value of "key" in a flat JSON object: a string (escapes decoded) or a bare literal (number, true, false).
static bool jsonGet(const std::string &j, const char *key, String &out)
{
  std::string k = std::string("\"") + key + "\"";
  size_t p = j.find(k);
  if (p == std::string::npos) return false;
  p = j.find(':', p + k.size());
  if (p == std::string::npos) return false;
  p++;
  while (p < j.size() && isspace((unsigned char)j[p])) p++;
  if (p >= j.size()) return false;
  out = "";
  if (j[p] != '"') {
    while (p < j.size() && j[p] != ',' && j[p] != '}' && !isspace((unsigned char)j[p])) out += j[p++];
    return out.length() > 0;
  }
  for (p++; p < j.size() && j[p] != '"'; p++) {
    char c = j[p];
    if (c != '\\' || p + 1 >= j.size()) {
      out += c;
      continue;
    }
    c = j[++p];
    switch (c) {
      case 'n': out += '\n'; break;
      case 't': out += '\t'; break;
      case 'r': out += '\r'; break;
      case 'b': out += '\b'; break;
      case 'f': out += '\f'; break;
      case 'u':
        if (p + 4 < j.size()) {
          putUtf8(out, strtoul(j.substr(p + 1, 4).c_str(), nullptr, 16));
          p += 4;
        }
        break;
      default: out += c;  // \" \\ \/
    }
  }
  return true;
}

static String jsonEsc(const String &s)
{
  String out = "\"";
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if ((uint8_t)c < 0x20) {
      char u[8];
      snprintf(u, sizeof(u), "\\u%04x", c);
      out += u;
    } else {
      out += c;
    }
  }
  return out + "\"";
}

// --- the board's state ---------------------------------------------------------------------------------------------

static String savedPass()
{
  wifi_config_t c = {};
  if (esp_wifi_get_config(WIFI_IF_STA, &c) != ESP_OK) return "";
  char p[65] = {};
  memcpy(p, c.sta.password, 64);
  return p;
}

static String statusJson()
{
  bool on = WiFi.status() == WL_CONNECTED;
  String s = "{\"fw\":" + jsonEsc(FW_VERSION) + ",\"deviceType\":\"" DEVICE_TYPE "\",\"wifi\":" + (on ? "true" : "false");
  s += ",\"ip\":" + jsonEsc(on ? WiFi.localIP().toString() : String("0.0.0.0"));
  s += ",\"ssid\":" + jsonEsc(Net_SavedSsid());
  s += ",\"host\":" + jsonEsc(state.name + ".local");
  s += ",\"heap\":" + String(ESP.getFreeHeap());
  s += ",\"timeOk\":" + String(time(nullptr) > 1704067200 ? "true" : "false");  // after 2024: NTP answered
  s += ",\"setup\":true}";
  return s;
}

static void notifyStatus()
{
  if (!status_ch) return;
  status_ch->setValue(statusJson().c_str());
  if (clients > 0) status_ch->notify();
  status_ms = millis();
}

// --- characteristics -----------------------------------------------------------------------------------------------

class ServerCb : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer *, NimBLEConnInfo &info) override
  {
    clients = clients + 1;
    mtu = info.getMTU();
    had_client = true;
    Serial.printf("ble: app connected, MTU %u\n", mtu);
  }
  void onMTUChange(uint16_t m, NimBLEConnInfo &) override { mtu = m; }
  void onDisconnect(NimBLEServer *, NimBLEConnInfo &, int reason) override
  {
    if (clients > 0) clients = clients - 1;
    authed = false;
    mtu = 23;
    left_ms = millis() | 1;
    Serial.printf("ble: app left (%d)\n", reason);
    NimBLEDevice::startAdvertising();
  }
};

class AuthCb : public NimBLECharacteristicCallbacks {
  void onRead(NimBLECharacteristic *c, NimBLEConnInfo &) override { c->setValue(authed ? "{\"auth\":true}" : "{\"auth\":false}"); }
  void onWrite(NimBLECharacteristic *c, NimBLEConnInfo &) override
  {
    String v;
    authed = jsonGet(std::string(c->getValue()), "pin", v) && (uint32_t)v.toInt() == pin;
    Serial.printf("ble: PIN %s\n", authed ? "ok" : "rejected");
    c->setValue(authed ? "{\"auth\":true}" : "{\"auth\":false}");
  }
};

class WifiCb : public NimBLECharacteristicCallbacks {
  void onRead(NimBLECharacteristic *c, NimBLEConnInfo &) override
  {
    String v = authed ? String("{\"ssid\":") + jsonEsc(Net_SavedSsid()) + ",\"pass\":\"********\"}" : String("{\"err\":\"auth\"}");
    c->setValue(v.c_str());
  }
  void onWrite(NimBLECharacteristic *c, NimBLEConnInfo &) override
  {
    if (!authed) return;
    String ssid, pass;
    if (!jsonGet(std::string(c->getValue()), "ssid", ssid) || !ssid.length() || ssid.length() > 32) return;
    jsonGet(std::string(c->getValue()), "pass", pass);
    if (pass.length() > 63) return;
    LOCK();
    join_ssid = ssid;
    join_pass = pass;
    want_join = true;
    UNLOCK();
  }
};

class GeneralCb : public NimBLECharacteristicCallbacks {
  void onRead(NimBLECharacteristic *c, NimBLEConnInfo &) override
  {
#ifdef BOARD_TOUCH349
    String v = authed ? String("{\"lang\":\"") + settings::langCode(settings::lang()) + "\"}" : String("{\"err\":\"auth\"}");
    c->setValue(v.c_str());
#else
    c->setValue(authed ? "{}" : "{\"err\":\"auth\"}");
#endif
  }
  void onWrite(NimBLECharacteristic *c, NimBLEConnInfo &) override
  {
    String lang;
    if (!authed || !jsonGet(std::string(c->getValue()), "lang", lang)) return;
    LOCK();
    want_lang = lang;
    UNLOCK();
  }
};

class TimeCb : public NimBLECharacteristicCallbacks {
  void onRead(NimBLECharacteristic *c, NimBLEConnInfo &) override
  {
    if (!authed) {
      c->setValue("{\"err\":\"auth\"}");
      return;
    }
    const char *tz = getenv("TZ");
    String s = "{\"tz\":" + jsonEsc(tz ? tz : "");
#ifdef BOARD_TOUCH349
    s += ",\"h24\":" + String(settings::h24() ? "true" : "false");
#endif
    s += "}";
    c->setValue(s.c_str());
  }
  void onWrite(NimBLECharacteristic *c, NimBLEConnInfo &) override
  {
    if (!authed) return;
    String tz, h24;
    bool has_tz = jsonGet(std::string(c->getValue()), "tz", tz) && tz.length() && tz.length() < 64;
    bool has_h24 = jsonGet(std::string(c->getValue()), "h24", h24);
    LOCK();
    if (has_tz) want_tz = tz;
    if (has_h24) want_h24 = h24 == "true" || h24 == "1";
    UNLOCK();
  }
};

class CommandCb : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic *c, NimBLEConnInfo &) override
  {
    String cmd;
    if (!authed || !jsonGet(std::string(c->getValue()), "cmd", cmd)) return;
    Serial.printf("ble: command %s\n", cmd.c_str());
    LOCK();
    if (cmd == "wifi_scan") want_scan = true;
    else if (cmd == "wifi_reconnect") want_reconnect = true;
    else if (cmd == "reboot") want_reboot = true;
    else if (cmd == "factory_reset") want_forget = true;  // here: forget the Wi-Fi, stay in setup
    UNLOCK();                              // "save": every change is saved as it comes
  }
};

void BleSetup_Begin()
{
  if (!active) return;
  begin_ms = millis();
  mx = xSemaphoreCreateMutex();
  // Once: if this boot never finishes the setup (power cut, crash), the next one decides again (no network: setup).
  Preferences p;
  p.begin(NVS_NS, false);
  p.putUChar("setup", 0);
  pin = p.getULong("pin", 0);
  if (pin < 100000 || pin > 999999) {  // one PIN for the board, kept: the app remembers it
    pin = 100000 + esp_random() % 900000;
    p.putULong("pin", pin);
  }
  p.end();

  name = BleSetup_Name();
  NimBLEDevice::init(name.c_str());
  NimBLEDevice::setMTU(517);
  NimBLEDevice::setPower(9);  // the most: with Wi-Fi on, coexistence thins the advertising out
  NimBLEServer *server = NimBLEDevice::createServer();
  server->setCallbacks(new ServerCb());
  NimBLEService *svc = server->createService(UUID("FC000001"));
  const uint32_t RW = NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE;
  svc->createCharacteristic(UUID("FC0000B0"), RW)->setCallbacks(new AuthCb());
  svc->createCharacteristic(UUID("FC000010"), RW)->setCallbacks(new WifiCb());
  scan_ch = svc->createCharacteristic(UUID("FC000011"), NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  scan_ch->setValue("{\"n\":[],\"i\":0,\"c\":1}");
  svc->createCharacteristic(UUID("FC000020"), RW)->setCallbacks(new GeneralCb());
  svc->createCharacteristic(UUID("FC000030"), RW)->setCallbacks(new TimeCb());
  status_ch = svc->createCharacteristic(UUID("FC000090"), NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  svc->createCharacteristic(UUID("FC0000A0"), NIMBLE_PROPERTY::WRITE)->setCallbacks(new CommandCb());
  svc->start();

  NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
  adv->enableScanResponse(true);  // before setName: the name goes in the scan response (the 128-bit UUID fills the
  adv->addServiceUUID(UUID("FC000001"));  // advertisement), so phones and Macs show it
  adv->setName(name.c_str());
  adv->setMinInterval(0x20);
  adv->setMaxInterval(0x40);
  adv->start();
  Serial.printf("ble: setup mode, %s, PIN %06u\n", name.c_str(), (unsigned)pin);
}

// --- the setup loop ------------------------------------------------------------------------------------------------

static const char *encName(wifi_auth_mode_t m)
{
  switch (m) {
    case WIFI_AUTH_OPEN: return "OPEN";
    case WIFI_AUTH_WEP: return "WEP";
    case WIFI_AUTH_WPA_PSK: return "WPA";
    case WIFI_AUTH_WPA2_PSK: return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK: return "WPA_WPA2";
    case WIFI_AUTH_WPA2_ENTERPRISE: return "WPA2_ENT";
    case WIFI_AUTH_WPA3_PSK: return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA2_WPA3";
    default: return "UNKNOWN";
  }
}

// FreeClock's format: blocks that each fit one notify, the last one first, so the strongest networks (block 0) arrive
// last and an app that does not know "i"/"c" still shows them.
static void scan()
{
  if (WiFi.status() != WL_CONNECTED) WiFi.disconnect(false);  // a running join keeps the radio busy
  int n = WiFi.scanNetworks(false, false);
  std::vector<String> nets;
  for (int i = 0; i < n && (int)nets.size() < SCAN_MAX; i++) {
    String ssid = WiFi.SSID(i);
    if (!ssid.length()) continue;
    bool dup = false;
    for (const String &e : nets) dup = dup || e.startsWith("{\"s\":" + jsonEsc(ssid) + ",");
    if (dup) continue;
    nets.push_back("{\"s\":" + jsonEsc(ssid) + ",\"r\":" + String(WiFi.RSSI(i)) + ",\"e\":\"" + encName(WiFi.encryptionType(i)) + "\"}");
  }
  WiFi.scanDelete();
  size_t budget = min<size_t>(mtu > 3 ? mtu - 3 : 20, 512) - 20;  // room for ,"i":99,"c":99}
  std::vector<String> blocks;
  String cur;
  for (const String &e : nets) {
    if (cur.length() && 6 + cur.length() + 1 + e.length() + 1 > budget) {
      blocks.push_back(cur);
      cur = "";
    }
    if (6 + e.length() + 1 > budget) continue;  // alone it does not fit (smallest MTU)
    if (cur.length()) cur += ",";
    cur += e;
  }
  if (cur.length() || blocks.empty()) blocks.push_back(cur);
  for (int b = blocks.size() - 1; b >= 0; b--) {
    String v = "{\"n\":[" + blocks[b] + "],\"i\":" + String(b) + ",\"c\":" + String(blocks.size()) + "}";
    scan_ch->setValue(v.c_str());
    if (clients > 0) scan_ch->notify();
    if (b > 0) delay(30);  // let the stack's buffers drain
  }
  Serial.printf("ble: scan, %d networks, %u sent in %u blocks\n", n, (unsigned)nets.size(), (unsigned)blocks.size());
  if (WiFi.status() != WL_CONNECTED && Net_SavedSsid().length() && !Improv_Busy()) WiFi.begin();
}

static void showScreen()
{
  String line;
  if (joining) {
    line = "> " + join_ssid;
  } else if (WiFi.status() == WL_CONNECTED) {
    line = WiFi.SSID() + "  " + WiFi.localIP().toString();
  } else {
    line = Net_SavedSsid().length() ? "~ " + Net_SavedSsid() : "";
  }
  if (drawn && line == shown) return;
  drawn = true;
  shown = line;
  board().showSetup(name.c_str(), pin, line.c_str());
}

bool BleSetup_Loop()
{
  LOCK();
  bool join = want_join, do_scan = want_scan, reconnect = want_reconnect, reboot = want_reboot, forget = want_forget;
  String ssid = join_ssid, pass = join_pass, lang = want_lang, tz = want_tz;
  int h24 = want_h24;
  want_join = want_scan = want_reconnect = want_reboot = want_forget = false;
  want_lang = want_tz = "";
  want_h24 = -1;
  UNLOCK();

  if (!begin_ms) begin_ms = millis();
  if (!drawn) saved_at_begin = Net_SavedSsid().length() > 0;

#ifdef BOARD_TOUCH349
  String body, err;
  if (lang == "en" || lang == "tr" || lang == "it" || lang == "es") body += "lang=" + lang + "\n";
  if (h24 >= 0) body += "h24=" + String(h24) + "\n";
  if (body.length() && !settings::apply(body, err)) Serial.printf("ble: settings: %s\n", err.c_str());
  if (body.length()) drawn = false;  // the screen's language may have changed
#endif
  if (tz.length()) Net_SetTimezone(tz.c_str());

  if (forget) {
    joining = false;
    WiFi.disconnect(false, true);
    notifyStatus();
  }
  if (join) {
    old_ssid = Net_SavedSsid();
    old_pass = savedPass();
    join_ssid = ssid;
    WiFi.disconnect(false, false);
    WiFi.begin(ssid.c_str(), pass.length() ? pass.c_str() : nullptr);  // saved by the driver
    joining = true;
    join_ms = millis();
    Serial.printf("ble: joining %s\n", ssid.c_str());
    showScreen();
  }
  if (joining) {
    bool ok = WiFi.status() == WL_CONNECTED;
    if (ok || millis() - join_ms > JOIN_TIMEOUT_MS) {
      joining = false;
      Serial.printf("ble: join %s\n", ok ? "ok" : "failed");
      if (!ok) {  // the network that worked before, if any; else nothing saved
        // The driver is still trying the new one and refuses a new config until it stops ("sta is connecting").
        WiFi.disconnect(false, false);
        delay(100);
        if (old_ssid.length()) WiFi.begin(old_ssid.c_str(), old_pass.length() ? old_pass.c_str() : nullptr);
        else WiFi.disconnect(false, true);
        retry_ms = millis();
      }
      notifyStatus();  // the answer the app waits for
    }
  } else {
    if (do_scan) scan();
    if (reconnect && Net_SavedSsid().length()) WiFi.begin();
    if (WiFi.status() != WL_CONNECTED && Net_SavedSsid().length() && !Improv_Busy() && millis() - retry_ms > RETRY_MS) {
      retry_ms = millis();
      WiFi.begin();
    }
    if (millis() - status_ms > STATUS_EVERY_MS) notifyStatus();
  }
  showScreen();

  bool online = WiFi.status() == WL_CONNECTED && !joining;
  if (reboot) return true;
  if (!online || clients > 0) return false;
  if (had_client) return left_ms && millis() - left_ms > LEFT_MS;  // the app finished and went
  if (!saved_at_begin) return !Improv_Busy() && millis() - begin_ms > LEFT_MS;  // the web installer set it (Improv)
  return millis() - begin_ms > IDLE_DONE_MS;  // online all along and nobody came
}
