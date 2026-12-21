#ifdef BOARD_TOUCH349

#include "SettingsUi.h"
#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFi.h>
#include <ricmoo_qrcode.h>
#include "ClockFaces.h"
#include "../../../core/BleSetup.h"
#include "../../../core/net.h"
#include "../../../core/Ota.h"
#include "../../../core/Board.h"
#include "../../../core/state.h"
#include "Gadget.h"
#include "InfoLogo.h"
#include "Settings.h"
#include "Theme.h"
#include "Vfd.h"

using namespace vfd;

// ---------------------------------------------------------------------------------------------------------------------
// Items and texts
// ---------------------------------------------------------------------------------------------------------------------

enum Item : uint8_t { THEME, CLOCK, UNITS, LANG, BRIGHT, CITY, CYCLE, HOLIDAYS, NIGHT, SAVER, CARDS, PAGES, HELP, WIFI, PAIR, ABOUT, ITEM_COUNT };

struct ItemText {
  const char *en, *tr, *it, *es;           // in the list
  const char *what_en, *what_tr, *what_it, *what_es;  // above the value
};

static const ItemText ITEMS[ITEM_COUNT] = {
  { "THEME", "TEMA", "TEMA", "TEMA", "LOOK OF EVERY PAGE", "TÜM SAYFALARIN GÖRÜNÜMÜ", "ASPETTO DI OGNI PAGINA", "ASPECTO DE CADA PÁGINA" },
  { "CLOCK", "SAAT", "OROLOGIO", "RELOJ", "CLOCK STYLE", "SAAT BİÇİMİ", "FORMATO ORA", "FORMATO DE HORA" },
  { "UNITS", "BİRİM", "UNITÀ", "UNIDADES", "TEMPERATURE", "SICAKLIK", "TEMPERATURA", "TEMPERATURA" },
  { "LANGUAGE", "DİL", "LINGUA", "IDIOMA", "TEXT ON SCREEN", "EKRANDAKİ YAZILAR", "LINGUA DEI TESTI", "TEXTOS EN PANTALLA" },
  { "BRIGHTNESS", "PARLAKLIK", "LUMINOSITÀ", "BRILLO", "SCREEN LIGHT", "EKRAN IŞIĞI", "LUCE SCHERMO", "LUZ DE PANTALLA" },
  { "CITY", "ŞEHİR", "CITTÀ", "CIUDAD", "WEATHER AND TIME ZONE", "HAVA DURUMU VE SAAT DİLİMİ", "METEO E FUSO ORARIO", "TIEMPO Y ZONA HORARIA" },
  { "AUTO PAGE", "OTO SAYFA", "PAGINA AUTO", "PÁGINA AUTO", "AMBIENT PAGES TURN BY THEMSELVES", "SAHNELER KENDİLİĞİNDEN DÖNER", "LE SCENE CAMBIANO DA SOLE", "LAS ESCENAS CAMBIAN SOLAS" },
  { "HOLIDAYS", "YILBAŞI", "FESTE", "FIESTAS", "WINTER LIGHTS ON THE SNOW PAGE", "KAR SAYFASINDA YILBAŞI IŞIKLARI", "LUCI DI FESTA NELLA PAGINA NEVE", "LUCES DE FIESTA EN LA NIEVE" },
  { "NIGHT DIM", "GECE KISMA", "NOTTURNO", "NOCHE", "SCREEN DIMS AT NIGHT", "EKRAN GECE KISILIR", "SCHERMO PIÙ SCURO DI NOTTE", "PANTALLA MÁS OSCURA DE NOCHE" },
  { "BATTERY", "PİL", "BATTERIA", "BATERÍA", "SAVER: LESS LIGHT, SLOWER SCENES", "TASARRUF: AZ IŞIK, YAVAŞ SAHNE", "RISPARMIO: MENO LUCE, SCENE LENTE", "AHORRO: MENOS LUZ, ESCENAS LENTAS" },
  { "CARD GAME", "KART OYUNU", "CARTE", "CARTAS", "CARD GAME ON THE PLAY PAGE", "OYUN SAYFASINDAKİ KART OYUNU", "GIOCO DI CARTE IN GIOCHI", "JUEGO DE CARTAS EN JUEGOS" },
  { "PAGES", "SAYFALAR", "PAGINE", "PÁGINAS", "TAP THE NAME: SHOW OR HIDE", "İSME DOKUN: GÖSTER YA DA GİZLE", "TOCCA IL NOME: MOSTRA/NASCONDI", "TOCA EL NOMBRE: MOSTRAR/OCULTAR" },
  { "HELP", "YARDIM", "AIUTO", "AYUDA", nullptr, nullptr, nullptr, nullptr },
  { "WI-FI", "WI-FI", "WI-FI", "WI-FI", nullptr, nullptr, nullptr, nullptr },
  { "PAIR APP", "EŞLEŞTİR", "ABBINA APP", "VINCULAR APP", nullptr, nullptr, nullptr, nullptr },
  { "ABOUT", "HAKKINDA", "INFO", "INFO", nullptr, nullptr, nullptr, nullptr },
};

// The tutorial, one screen per page of it. Lines fit the panel (33 glyphs at size 2).
struct HelpPage {
  const char *title_en, *title_tr, *title_it, *title_es;
  const char *en[4], *tr[4], *it[4], *es[4];
};

static const HelpPage HELP_PAGES[] = {
  { "GESTURES", "HAREKETLER", "GESTI", "GESTOS",
    { "SWIPE LEFT/RIGHT: NEXT PAGE", "SWIPE UP/DOWN: VOLUME", "TAP OR HOLD THINGS ON SCREEN", "IN AN APP: SWIPE SIDEWAYS = BACK" },
    { "SAĞA/SOLA KAYDIR: SAYFA", "YUKARI/AŞAĞI KAYDIR: SES", "EKRANDAKİLERE DOKUN, BASILI TUT", "UYGULAMADA: YANA KAYDIR = GERİ" },
    { "SCORRI SX/DX: ALTRA PAGINA", "SCORRI SU/GIÙ: VOLUME", "TOCCA O TIENI GLI ELEMENTI", "IN APP: SCORRI DI LATO = ESCI" },
    { "DESLIZA IZQ/DER: OTRA PÁGINA", "DESLIZA ARRIBA/ABAJO: VOLUMEN", "TOCA O MANTÉN LOS ELEMENTOS", "EN APP: DESLIZA DE LADO = SALIR" } },
  { "CLOCK", "SAAT", "OROLOGIO", "RELOJ",
    { "BELL: DAILY, WEEKDAYS, ONCE, OFF", "TAP ALARM HOURS +1, MINUTES +5", "HOLD: ALARM ON/OFF", "RINGING: TAP +10 MIN, HOLD OFF" },
    { "ZİL: HER GÜN/HAFTA İÇİ/TEK/KAPALI", "ALARM SAATİNE DOKUN +1, DAKİKA +5", "BASILI TUT: ALARM AÇ/KAPA", "ÇALARKEN: DOKUN +10 DK, TUT KAPAT" },
    { "CAMPANA: SEMPRE/FERIALI/1 VOLTA", "TOCCA ORE SVEGLIA +1, MINUTI +5", "TIENI PREMUTO: SVEGLIA ON/OFF", "SUONA: TOCCA +10 MIN, TIENI OFF" },
    { "CAMPANA: CADA DÍA/LAB./1 VEZ/NO", "TOCA HORAS ALARMA +1, MINUTOS +5", "MANTÉN PULSADO: ALARMA SÍ/NO", "SUENA: TOCA +10 MIN, MANTÉN NO" } },
  { "RADIO", "RADYO", "RADIO", "RADIO",
    { "TAP: PLAY / STOP", "GENRE KEY: PLAY, AGAIN: NEXT", "HOLD THE EQUALIZER: NEW LOOK", "HOLD THE DANCERS: CHANGE" },
    { "DOKUN: ÇAL / DURDUR", "TÜR: ÇAL, TEKRAR: SONRAKİ", "EKOLAYZIRA BASILI TUT: DEĞİŞ", "DANSÇILARA BASILI TUT: DEĞİŞ" },
    { "TOCCA: SUONA / FERMA", "GENERE: SUONA, ANCORA: PROSSIMA", "TIENI L'EQUALIZZATORE: CAMBIA", "TIENI I BALLERINI: CAMBIA" },
    { "TOCA: SUENA / PARA", "GÉNERO: SUENA, OTRA: SIGUIENTE", "MANTÉN EL ECUALIZADOR: CAMBIA", "MANTÉN LOS BAILARINES: CAMBIA" } },
  { "TIMERS", "SAYAÇLAR", "TIMER", "TIMERS",
    { "TAP: START / PAUSE", "HOLD: RESET", "TIMER KEYS: ADD MINUTES", "HOURGLASS: TILT TO POUR" },
    { "DOKUN: BAŞLAT / DURAKLAT", "BASILI TUT: SIFIRLA", "SAYAÇ TUŞLARI: DAKİKA EKLE", "KUM SAATİ: EĞ, KUM AKSIN" },
    { "TOCCA: AVVIA / PAUSA", "TIENI PREMUTO: AZZERA", "TASTI TIMER: AGGIUNGI MINUTI", "CLESSIDRA: INCLINALA" },
    { "TOCA: INICIO / PAUSA", "MANTÉN PULSADO: A CERO", "BOTONES TIMER: AÑADE MINUTOS", "RELOJ DE ARENA: INCLÍNALO" } },
  { "MOVE", "HAREKET", "MOVIMENTO", "MOVIMIENTO",
    { "25 MIN SITTING, 5 MIN MOVING", "TAP: START / PAUSE", "HOLD: RESET", "RUNS ON UNDER THE OTHER PAGES" },
    { "25 DK OTUR, 5 DK HAREKET ET", "DOKUN: BAŞLAT / DURAKLAT", "BASILI TUT: SIFIRLA", "BAŞKA SAYFADAYKEN DE ÇALIŞIR" },
    { "25 MIN SEDUTI, 5 MIN IN MOTO", "TOCCA: AVVIA / PAUSA", "TIENI PREMUTO: AZZERA", "VA AVANTI ANCHE SU ALTRE PAGINE" },
    { "25 MIN SENTADO, 5 MIN EN PIE", "TOCA: INICIO / PAUSA", "MANTÉN PULSADO: A CERO", "SIGUE TAMBIÉN EN OTRAS PÁGINAS" } },
  { "SCENES", "SAHNELER", "SCENE", "ESCENAS",
    { "FISH TANK: TAP TO FEED", "FIREPLACE: TAP, CAT WAKES", "LIGHTHOUSE: TAP, BIG WAVE", "LAVA LAMP: TAP, NEW COLORS" },
    { "AKVARYUM: DOKUN, YEM AT", "ŞÖMİNE: DOKUN, KEDİ UYANSIN", "FENER: DOKUN, BÜYÜK DALGA", "LAV LAMBASI: DOKUN, YENİ RENK" },
    { "ACQUARIO: TOCCA PER NUTRIRE", "CAMINO: TOCCA, SVEGLI IL GATTO", "FARO: TOCCA, ONDA GRANDE", "LAMPADA LAVA: TOCCA, NUOVI COLORI" },
    { "ACUARIO: TOCA PARA ALIMENTAR", "CHIMENEA: TOCA, DESPIERTA EL GATO", "FARO: TOCA, OLA GRANDE", "LÁMPARA LAVA: TOCA, OTRO COLOR" } },
  { "MORE SCENES", "DAHA FAZLA", "ALTRE SCENE", "MÁS ESCENAS",
    { "SNOW: TAP OR SHAKE TO STIR", "SNOW: HOLD FOR THE GLOBE", "SHIP: TAP THE WATER", "TILT: WATER AND SAND MOVE" },
    { "KAR: DOKUN YA DA SALLA", "KAR: BASILI TUT, KAR KÜRESİ", "GEMİ: SUYA DOKUN", "EĞ: SU VE KUM AKAR" },
    { "NEVE: TOCCA O SCUOTI", "NEVE: TIENI PER LA SFERA", "NAVE: TOCCA L'ACQUA", "INCLINA: MUOVI ACQUA E SABBIA" },
    { "NIEVE: TOCA O AGITA", "NIEVE: MANTÉN PARA LA BOLA", "BARCO: TOCA EL AGUA", "INCLINA: MUEVE AGUA Y ARENA" } },
  { "TOOLS", "ARAÇLAR", "STRUMENTI", "UTILIDADES",
    { "TAP A TILE: OPEN THE APP", "SWIPE LEFT/RIGHT: BACK TO TILES", "LEVEL: TAP SETS ZERO, HOLD CLEARS", "COIN: TAP OR SHAKE TO FLIP" },
    { "KUTUYA DOKUN: UYGULAMA AÇILIR", "SAĞA/SOLA KAYDIR: KUTULARA DÖN", "TERAZİ: DOKUN SIFIR, BASILI SİL", "YAZI-TURA: DOKUN YA DA SALLA" },
    { "TOCCA UN RIQUADRO: APRI L'APP", "SCORRI SX/DX: TORNA AI RIQUADRI", "LIVELLA: TOCCA ZERO, TIENI AZZERA", "MONETA: TOCCA O SCUOTI" },
    { "TOCA UN RECUADRO: ABRE LA APP", "DESLIZA IZQ/DER: VOLVER", "NIVEL: TOCA CERO, MANTÉN BORRA", "MONEDA: TOCA O AGITA" } },
  { "MORE TOOLS", "DAHA FAZLA ARAÇ", "ALTRI STRUMENTI", "MÁS UTILIDADES",
    { "BREATHE: TAP START, HOLD BEEP", "SCORE: TAP +1, HOLD -1", "LAMP: TAP COLOR, UP/DOWN LIGHT", "SETTINGS > PAGES: HIDE PAGES" },
    { "NEFES: DOKUN BAŞLAT, BASILI BİP", "SKOR: DOKUN +1, BASILI TUT -1", "LAMBA: DOKUN RENK, KAYDIR IŞIK", "AYARLAR > SAYFALAR: GİZLE" },
    { "RESPIRO: TOCCA AVVIA, TIENI BIP", "PUNTI: TOCCA +1, TIENI -1", "LAMPADA: TOCCA=TINTA, SU/GIÙ=LUCE", "IMPOSTAZIONI > PAGINE: NASCONDI" },
    { "RESPIRA: TOCA INICIA, MANTÉN BIP", "PUNTOS: TOCA +1, MANTÉN -1", "LÁMPARA: TOCA=COLOR, DESLIZA=LUZ", "AJUSTES > PÁGINAS: OCULTAR" } },
  { "PLAY", "OYUN", "GIOCHI", "JUEGOS",
    { "KEEPER: TAP A LANE, SAVE SHIPS", "TAP LIGHTS THAT LANE AT ONCE", "HOLD: PAUSE. NO SWIPES IN PLAY", "PAUSE/TITLE: SWIPE SIDEWAYS=BACK" },
    { "FENER: ŞERİDE DOKUN, GEMİ KURTAR", "DOKUN: O ŞERİT HEMEN YANAR", "BASILI TUT: DURAKLAT", "DURAK/BAŞLIK: YANA KAYDIR=GERİ" },
    { "GUARDIANO: TOCCA UNA CORSIA", "IL TOCCO ACCENDE SUBITO LA CORSIA", "TIENI: PAUSA. NIENTE SCORRIMENTI", "PAUSA/TITOLO: DI LATO = INDIETRO" },
    { "GUARDIÁN: TOCA UN CARRIL", "EL TOQUE ILUMINA EL CARRIL", "MANTÉN: PAUSA. SIN DESLIZAR", "PAUSA/TÍTULO: DE LADO = VOLVER" } },
  { "MORE PLAY", "DAHA FAZLA OYUN", "ALTRI GIOCHI", "MÁS JUEGOS",
    { "21: 10 HANDS, MOST WINS TAKES IT", "KNOCK ONCE: STAND, TWICE: HIT", "RUNNER: TOP JUMPS, BOTTOM DUCKS", "SWIPE SIDEWAYS: BACK TO TILES" },
    { "21: 10 EL, EN ÇOK KAZANAN ALIR", "1 VURUŞ: DUR, 2 VURUŞ: KART", "KOŞU: ÜST ZIPLAR, ALT EĞİLİR", "YANA KAYDIR: KUTULARA DÖN" },
    { "21: 10 MANI, VINCE IL MIGLIORE", "BUSSA 1 VOLTA: STAI, 2: CARTA", "CORSA: SU SALTA, GIÙ SI ABBASSA", "SCORRI DI LATO: TORNA AI RIQUADRI" },
    { "21: 10 MANOS, GANA EL MEJOR", "GOLPEA 1 VEZ: PLANTO, 2: CARTA", "CARRERA: ARRIBA SALTA, ABAJO BAJA", "DESLIZA DE LADO: VOLVER" } },
  { "BUTTONS", "TUŞLAR", "TASTI", "BOTONES",
    { "BOOT: BRIGHTNESS", "HOLD BOOT 5 S: NEW WI-FI", "PWR: SCREEN ON/OFF", "WI-FI VIEW: HOLD = NEW WI-FI" },
    { "BOOT: PARLAKLIK", "BOOT 5 SN BASILI: YENİ WI-FI", "PWR: EKRAN AÇ/KAPA", "WI-FI: BASILI TUT = YENİ AĞ" },
    { "BOOT: LUMINOSITÀ", "TIENI BOOT 5 S: NUOVO WI-FI", "PWR: SCHERMO ON/OFF", "VISTA WI-FI: TIENI = NUOVO WI-FI" },
    { "BOOT: BRILLO", "MANTÉN BOOT 5 S: NUEVO WI-FI", "PWR: PANTALLA SÍ/NO", "VISTA WI-FI: MANTÉN = NUEVO WI-FI" } },
};
static constexpr int HELP_COUNT = sizeof(HELP_PAGES) / sizeof(HELP_PAGES[0]);

// Cities for the list, west to east, so stepping through them walks the time zones.
struct City {
  const char *name;
  float lat, lon;
};

static const City CITIES[] = {
  { "Honolulu", 21.31f, -157.86f },     { "Anchorage", 61.22f, -149.90f },   { "Vancouver", 49.28f, -123.12f },
  { "San Francisco", 37.77f, -122.42f }, { "Seattle", 47.61f, -122.33f },     { "Los Angeles", 34.05f, -118.24f },
  { "Phoenix", 33.45f, -112.07f },      { "Denver", 39.74f, -104.99f },      { "Mexico City", 19.43f, -99.13f },
  { "Dallas", 32.78f, -96.80f },        { "Houston", 29.76f, -95.37f },      { "Chicago", 41.88f, -87.63f },
  { "Miami", 25.76f, -80.19f },         { "Toronto", 43.65f, -79.38f },      { "Lima", -12.05f, -77.04f },
  { "Bogota", 4.71f, -74.07f },         { "New York", 40.71f, -74.01f },     { "Boston", 42.36f, -71.06f },
  { "Santiago", -33.45f, -70.67f },     { "Buenos Aires", -34.60f, -58.38f }, { "Sao Paulo", -23.55f, -46.63f },
  { "Rio de Janeiro", -22.91f, -43.17f }, { "Reykjavik", 64.15f, -21.94f },  { "Lisbon", 38.72f, -9.14f },
  { "Dublin", 53.35f, -6.26f },         { "Madrid", 40.42f, -3.70f },        { "London", 51.51f, -0.13f },
  { "Paris", 48.86f, 2.35f },           { "Lagos", 6.52f, 3.38f },           { "Brussels", 50.85f, 4.35f },
  { "Amsterdam", 52.37f, 4.90f },       { "Rome", 41.90f, 12.50f },          { "Berlin", 52.52f, 13.40f },
  { "Vienna", 48.21f, 16.37f },         { "Stockholm", 59.33f, 18.07f },     { "Warsaw", 52.23f, 21.01f },
  { "Athens", 37.98f, 23.73f },         { "Helsinki", 60.17f, 24.94f },      { "Johannesburg", -26.20f, 28.05f },
  { "Istanbul", 41.01f, 28.98f },       { "Kyiv", 50.45f, 30.52f },          { "Cairo", 30.04f, 31.24f },
  { "Ankara", 39.93f, 32.86f },         { "Nairobi", -1.29f, 36.82f },       { "Moscow", 55.76f, 37.62f },
  { "Riyadh", 24.71f, 46.68f },         { "Tehran", 35.69f, 51.39f },        { "Dubai", 25.20f, 55.27f },
  { "Karachi", 24.86f, 67.01f },        { "Mumbai", 19.08f, 72.88f },        { "Delhi", 28.61f, 77.21f },
  { "Bangalore", 12.97f, 77.59f },      { "Dhaka", 23.81f, 90.41f },         { "Bangkok", 13.76f, 100.50f },
  { "Singapore", 1.35f, 103.82f },      { "Jakarta", -6.21f, 106.85f },      { "Hong Kong", 22.32f, 114.17f },
  { "Perth", -31.95f, 115.86f },        { "Beijing", 39.90f, 116.41f },      { "Manila", 14.60f, 120.98f },
  { "Shanghai", 31.23f, 121.47f },      { "Taipei", 25.03f, 121.57f },       { "Seoul", 37.57f, 126.98f },
  { "Tokyo", 35.68f, 139.69f },         { "Melbourne", -37.81f, 144.96f },   { "Sydney", -33.87f, 151.21f },
  { "Auckland", -36.85f, 174.76f },
};
static constexpr int CITY_COUNT = sizeof(CITIES) / sizeof(CITIES[0]);

static const uint8_t CYCLES[] = { 0, 1, 5, 15 };  // auto page, minutes

// ---------------------------------------------------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------------------------------------------------

static Preferences prefs;
static bool prefs_open = false;
static int sel = 0;       // selected item
static int help_page = 0;
static int page_sel = 1;  // PAGES item: the page the arrows picked (index in Gadget_Page*, 0 = the clock)
static int cycle_min = -1;  // -1 = not read yet
static int xmas = -1;       // holidays: 0 = by the date, 1 = always, 2 = never; -1 = not read yet

static int city_idx = -1;          // city picked from the list, -1 = the saved one
static uint32_t wifi_confirm_until = 0;  // "hold again to forget Wi-Fi" is waiting for the second hold until then
static bool about_asked = false;         // the last look for updates was asked for here: say how it went
static uint32_t city_save_at = 0;  // when to save it (stepping stopped), 0 = nothing pending

enum class Look : uint8_t { Idle, Running, Found, Failed };
static volatile Look look = Look::Idle;
static uint32_t look_done_ms = 0;
static bool look_saved = false;
static String look_city;
static float look_lat = 0, look_lon = 0;
static constexpr uint32_t NOTE_MS = 4000;  // "found" / "not found" stays this long

static void openPrefs()
{
  if (prefs_open) return;
  prefs.begin("ui", false);
  prefs_open = true;
}

int SettingsUi_CycleMin()
{
  if (cycle_min < 0) {
    openPrefs();
    cycle_min = prefs.getUChar("cycle", 0);
  }
  return cycle_min;
}

static int xmasMode()
{
  if (xmas < 0) {
    openPrefs();
    xmas = prefs.getUChar("xmas", 0);
  }
  return xmas;
}

void SettingsUi_SetHolidays(int mode)
{
  xmas = constrain(mode, 0, 2);
  openPrefs();
  prefs.putUChar("xmas", xmas);
}

bool SettingsUi_Holidays()
{
  int m = xmasMode();
  if (m) return m == 1;
  time_t t = time(nullptr);
  if (t < 1700000000) return false;  // clock not set yet
  struct tm tm;
  localtime_r(&t, &tm);
  return tm.tm_mon == 11 || (tm.tm_mon == 0 && tm.tm_mday <= 6);  // Dec 1 - Jan 6
}

static void apply(const String &lines)
{
  String err;
  if (!settings::apply(lines, err)) Serial.printf("settings: %s\n", err.c_str());
}

// ---------------------------------------------------------------------------------------------------------------------
// City: from the list, or found by the IP address (ip-api.com, plain HTTP, no key)
// ---------------------------------------------------------------------------------------------------------------------

static bool jsonText(const String &b, const char *key, String &out)
{
  String k = String("\"") + key + "\":\"";
  int i = b.indexOf(k);
  if (i < 0) return false;
  i += k.length();
  int j = b.indexOf('"', i);
  if (j < 0) return false;
  out = b.substring(i, j);
  return out.length() > 0;
}

static bool jsonNumber(const String &b, const char *key, float &out)
{
  String k = String("\"") + key + "\":";
  int i = b.indexOf(k);
  if (i < 0) return false;
  out = b.substring(i + k.length()).toFloat();
  return true;
}

static void lookupTask(void *)
{
  bool ok = false;
  HTTPClient http;
  http.setTimeout(6000);
  if (http.begin("http://ip-api.com/json/?fields=status,city,lat,lon")) {
    if (http.GET() == 200) {
      String b = http.getString();
      ok = b.indexOf("\"success\"") >= 0 && jsonText(b, "city", look_city) && jsonNumber(b, "lat", look_lat) &&
           jsonNumber(b, "lon", look_lon);
    }
    http.end();
  }
  look_saved = false;
  look_done_ms = millis();
  look = ok ? Look::Found : Look::Failed;
  state.dirty = true;
  vTaskDelete(nullptr);
}

static void startLookup()
{
  if (look == Look::Running) return;
  if (WiFi.status() != WL_CONNECTED) {
    look = Look::Failed;
    look_done_ms = millis();
    return;
  }
  city_save_at = 0;
  city_idx = -1;
  look = Look::Running;
  if (xTaskCreatePinnedToCore(lookupTask, "iplookup", 6144, nullptr, 1, nullptr, 0) != pdPASS) look = Look::Failed;
}

static int nearestCity()
{
  String cur = settings::city();
  for (int i = 0; i < CITY_COUNT; i++) {
    if (cur.equalsIgnoreCase(CITIES[i].name)) return i;
  }
  float lon = settings::lon(), lat = settings::lat(), best = 1e9;
  int bi = 0;
  for (int i = 0; i < CITY_COUNT; i++) {
    float d = fabsf(CITIES[i].lon - lon) + 0.5f * fabsf(CITIES[i].lat - lat);
    if (d < best) best = d, bi = i;
  }
  return bi;
}

static String cityLine(const char *name, float lat, float lon)
{
  return String("city=") + name + "\nlat=" + String(lat, 4) + "\nlon=" + String(lon, 4) + "\n";
}

void SettingsUi_Tick()
{
  if (city_save_at && (int32_t)(millis() - city_save_at) >= 0) {
    city_save_at = 0;
    const City &c = CITIES[city_idx];
    apply(cityLine(c.name, c.lat, c.lon));
    city_idx = -1;
  }
  if (look == Look::Found && !look_saved) {
    look_saved = true;
    apply(cityLine(look_city.c_str(), look_lat, look_lon));
  }
}

static bool wifiConfirming() { return wifi_confirm_until && (int32_t)(wifi_confirm_until - millis()) > 0; }

bool SettingsUi_Busy()
{
  return wifiConfirming() || Ota_State() != OtaState::Idle || look == Look::Running || ((look == Look::Found || look == Look::Failed) && millis() - look_done_ms < NOTE_MS + 200);
}

// ---------------------------------------------------------------------------------------------------------------------
// Changing values
// ---------------------------------------------------------------------------------------------------------------------

static void change(int dir)
{
  switch (sel) {
    case THEME: theme::set((theme::Id)((theme::current() + dir + theme::COUNT) % theme::COUNT)); break;
    case CLOCK: apply(settings::h24() ? "h24=0\n" : "h24=1\n"); break;
    case UNITS: apply(settings::fahrenheit() ? "unit=c\n" : "unit=f\n"); break;
    case LANG: {
      int l = ((int)settings::lang() + dir + settings::LANG_COUNT) % settings::LANG_COUNT;
      apply(String("lang=") + settings::langCode((settings::Lang)l) + "\n");
      break;
    }
    case BRIGHT: {
      int b = board().brightness();
      if (b < 0) break;
      int to = dir > 0 ? (b / 10 + 1) * 10 : ((b + 9) / 10 - 1) * 10;
      board().setBrightness(constrain(to, 5, 100), false);  // the panel shows the level; no overlay
      break;
    }
    case CITY:
      if (city_idx < 0) city_idx = nearestCity();
      city_idx = (city_idx + dir + CITY_COUNT) % CITY_COUNT;
      city_save_at = millis() + 1500;  // save (and fetch the weather) once the stepping stops
      look = Look::Idle;
      break;
    case CYCLE: {
      int n = sizeof(CYCLES), i = 0;
      while (i < n && CYCLES[i] != SettingsUi_CycleMin()) i++;
      cycle_min = CYCLES[(i + dir + n) % n];
      openPrefs();
      prefs.putUChar("cycle", cycle_min);
      break;
    }
    case HOLIDAYS: SettingsUi_SetHolidays((xmasMode() + dir + 3) % 3); break;
    case NIGHT: apply((String("night=") + (settings::nightMode() + dir + settings::NIGHT_MODES) % settings::NIGHT_MODES + "\n").c_str()); break;
    case SAVER: apply((String("saver=") + ((int)settings::saver() + dir + settings::SAVER_MODES) % settings::SAVER_MODES + "\n").c_str()); break;
    case CARDS: apply(settings::setteMezzo() ? "cards=blackjack\n" : "cards=settemezzo\n"); break;
    case PAGES: page_sel = (page_sel + dir + Gadget_PageCount()) % Gadget_PageCount(); break;
    case HELP: help_page = (help_page + dir + HELP_COUNT) % HELP_COUNT; break;
    default: return;
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------------------------------------------------

static constexpr int LIST_X = 16, ROW_Y = 19, ROW_H = 30, ROWS = 5;
static constexpr int DIV_X = 206;               // line between list and panel
static constexpr int PX0 = 226, PX1 = 626;      // the panel
static constexpr int ZONE_L = 300, ZONE_R = 552;  // tap zones: back left of this, next right of that
static constexpr int VALUE_Y = 58;

static const char *const ARROW[] = { "...#", "..##", ".###", "####", ".###", "..##", "...#" };

static int listTop() { return constrain(sel - ROWS / 2, 0, ITEM_COUNT - ROWS); }

static void drawList()
{
  int top = listTop();
  for (int r = 0; r < ROWS; r++) {
    int i = top + r, y = ROW_Y + r * ROW_H;
    const char *name = L(ITEMS[i].en, ITEMS[i].tr, ITEMS[i].it, ITEMS[i].es);
    if (i == sel) {
      sprite(ARROW, 7, LIST_X, y, 2, HOT, true);
      text(name, LIST_X + 18, y, 2, LIT_INK);
    } else {
      text(name, LIST_X + 18, y, 2, i == ABOUT && Ota_Available() ? HOT_INK : DIM_INK);  // an update waits there
    }
  }
  // where the window is in the list
  rect(DIV_X, 12, 1, H - 24, GHOST);
  int th = (H - 24) * ROWS / ITEM_COUNT, ty = 12 + (H - 24) * top / ITEM_COUNT;
  rect(DIV_X - 1, ty, 3, th, DIM);
}

// A line of text centered in the panel at the biggest size that fits between the arrows.
static void centered(const char *s, int y, int max_p, const Ink &ink)
{
  int room = ZONE_R - ZONE_L + 40;
  int p = max_p;
  while (p > 2 && textWidth(s, p) > room) p--;
  int w = textWidth(s, p);
  text(s, (PX0 + PX1 - w) / 2, y + (4 - p) * 4, p, ink);
}

// A title and up to four lines; the first line bright when it is the answer (network name, version).
static void drawLines(const char *title, const char *const *lines, int n, bool first_lit, const char *corner = nullptr)
{
  text(title, PX0, 14, 2, HOT_INK);
  if (corner) text(corner, PX1 - textWidth(corner, 2), 14, 2, DIM_INK);
  for (int i = 0; i < n; i++) {
    if (lines[i] && *lines[i]) text(lines[i], PX0, 46 + i * 28, 2, i == 0 && first_lit ? LIT_INK : DIM_INK);
  }
}

static void drawValue()
{
  const ItemText &it = ITEMS[sel];
  text(L(it.what_en, it.what_tr, it.what_it, it.what_es), PX0, 14, 2, DIM_INK);
  sprite(ARROW, 7, PX0, VALUE_Y + 3, 3, HOT);
  sprite(ARROW, 7, PX1 - 12, VALUE_Y + 3, 3, HOT, true);

  String value, note;
  bool note_hot = false;
  switch (sel) {
    case THEME: value = theme::def().name; break;
    case CLOCK: value = settings::h24() ? L("24 HOUR", "24 SAAT", "24 ORE", "24 HORAS") : L("12 HOUR", "12 SAAT", "12 ORE", "12 HORAS"); break;
    case UNITS:
      value = settings::fahrenheit() ? "°F" : "°C";
      note = settings::fahrenheit() ? "FAHRENHEIT" : L("CELSIUS", "SANTİGRAT", "CELSIUS", "CELSIUS");
      break;
    case LANG: value = L("ENGLISH", "TÜRKÇE", "ITALIANO", "ESPAÑOL"); break;
    case BRIGHT: {
      int b = board().brightness();
      value = b < 0 ? String("-") : String(b) + "%";
      break;
    }
    case CITY:
      value = city_idx >= 0 ? CITIES[city_idx].name : settings::city().c_str();
      if (look == Look::Running) note = L("LOOKING UP...", "ARANIYOR...", "RICERCA...", "BUSCANDO...");
      else if (look == Look::Found && millis() - look_done_ms < NOTE_MS) note = L("FOUND BY YOUR IP", "IP İLE BULUNDU", "TROVATA DAL TUO IP", "HALLADA POR TU IP");
      else if (look == Look::Failed && millis() - look_done_ms < NOTE_MS) note = L("NOT FOUND, TRY THE LIST", "BULUNAMADI, LİSTEDEN SEÇ", "NON TROVATA, SCEGLI", "NO HALLADA, USA LA LISTA");
      else note = L("TAP THE NAME: FIND ME BY IP", "İSME DOKUN: IP İLE BUL", "TOCCA IL NOME: CERCA PER IP", "TOCA EL NOMBRE: BUSCAR POR IP");
      break;
    case CYCLE: {
      int m = SettingsUi_CycleMin();
      value = m ? String(m) + L(" MIN", " DK", " MIN", " MIN") : String(L("OFF", "KAPALI", "OFF", "NO"));
      break;
    }
    case PAGES: {
      page_sel = constrain(page_sel, 0, Gadget_PageCount() - 1);
      value = Gadget_PageName(page_sel);
      bool shown = Gadget_PageShown(page_sel);
      note_hot = !shown;
      note = !Gadget_PageCanHide(page_sel) ? L("ALWAYS SHOWN", "HEP GÖRÜNÜR", "SEMPRE VISIBILE", "SIEMPRE VISIBLE") : shown ? L("SHOWN", "GÖRÜNÜR", "VISIBILE", "VISIBLE") : L("HIDDEN", "GİZLİ", "NASCOSTA", "OCULTA");
      break;
    }
    case HOLIDAYS: {
      static const char *const EN[] = { "BY DATE", "ALWAYS", "OFF" }, *const TR[] = { "TARİHE GÖRE", "HEP AÇIK", "KAPALI" },
                              *const IT[] = { "PER DATA", "SEMPRE", "OFF" }, *const ES[] = { "POR FECHA", "SIEMPRE", "NO" };
      value = L(EN[xmasMode()], TR[xmasMode()], IT[xmasMode()], ES[xmasMode()]);
      if (xmasMode() == 0) note = L("DEC 1 - JAN 6", "1 ARALIK - 6 OCAK", "1 DIC - 6 GEN", "1 DIC - 6 ENE");
      break;
    }
    case NIGHT: {
      int a, b;
      if (!settings::nightWindow(settings::nightMode(), a, b)) {
        value = L("OFF", "KAPALI", "OFF", "NO");
      } else {
        char w[16];
        snprintf(w, sizeof(w), "%02d:%02d-%02d:%02d", a / 60, a % 60, b / 60, b % 60);
        value = w;
        note = String(L("SCREEN TO ", "EKRAN %", "SCHERMO AL ", "PANTALLA AL ")) + settings::NIGHT_DIM_PCT + L("%", "", "%", "%");
      }
      break;
    }
    case SAVER: {
      static const char *const EN[] = { "BELOW 20%", "ON", "OFF" };
      static const char *const TR[] = { "%20 ALTINDA", "AÇIK", "KAPALI" };
      static const char *const IT[] = { "SOTTO IL 20%", "SEMPRE", "OFF" };
      static const char *const ES[] = { "BAJO EL 20%", "SIEMPRE", "NO" };
      value = L(EN[(int)settings::saver()], TR[(int)settings::saver()], IT[(int)settings::saver()], ES[(int)settings::saver()]);
      if (settings::saver() == settings::Saver::Low) note = L("UNTIL IT IS CHARGED", "ŞARJ OLANA KADAR", "FINCHÉ NON È CARICA", "HASTA QUE SE CARGUE");
      break;
    }
    case CARDS:
      value = settings::setteMezzo() ? "7½" : "21";
      note = settings::setteMezzo() ? L("SETTE E MEZZO, NEAPOLITAN", "YEDİ BUÇUK, NAPOLİ KARTI", "SETTE E MEZZO, NAPOLETANE", "SIETE Y MEDIO, NAPOLITANAS") : "BLACKJACK";
      break;
    default: break;
  }
  centered(value.c_str(), VALUE_Y, 4, LIT_INK);

  if (sel == BRIGHT && board().brightness() >= 0) {
    int b = board().brightness(), x0 = (PX0 + PX1) / 2 - 119;
    for (int i = 0; i < 20; i++) {
      bool on = b >= (i + 1) * 5;
      rect(x0 + i * 12, 120, 8, 14, on ? LIT : GHOST);
    }
  } else if (note.length()) {
    int w = textWidth(note.c_str(), 2);
    text(note.c_str(), (PX0 + PX1 - w) / 2, 124, 2, look == Look::Running || note_hot ? HOT_INK : sel == PAGES ? LIT_INK : DIM_INK);
  }
}

// A QR code of the text at the right end of the panel: dark modules on a light square even in the dark themes, 5 px per
// module (a phone camera reads that off this panel from arm's length), with a quiet zone of the rest of the 172 px.
static void drawQr(const String &url)
{
  QRCode qr;
  static uint8_t modules[160];
  if (qrcode_getBufferSize(3) > sizeof(modules) || qrcode_initText(&qr, modules, 3, ECC_MEDIUM, url.c_str()) != 0) return;
  const int M = 5, SIDE = 172, X0 = PX1 - SIDE, off = (SIDE - qr.size * M) / 2;
  rect(X0, 0, SIDE, SIDE, 0xFFFF);
  for (int y = 0; y < qr.size; y++) {
    for (int x = 0; x < qr.size; x++) {
      if (qrcode_getModule(&qr, x, y)) rect(X0 + off + x * M, off + y * M, M, M, 0x0000);
    }
  }
}

// The Matese Makers logo in its own colors, blended onto the theme's ground.
static void drawLogo(int x0, int y0)
{
  uint16_t *dst = canvas() + y0 * W + x0;
  for (int y = 0; y < INFO_LOGO_H; y++, dst += W) {
    for (int x = 0; x < INFO_LOGO_W; x++) {
      int a = INFO_LOGO[y * INFO_LOGO_W + x];
      if (!a) continue;
      uint16_t c = x >= INFO_LOGO_DOT0 && x <= INFO_LOGO_DOT1 ? INFO_LOGO_BLUE : INFO_LOGO_RED, g = dst[x];
      auto mix = [a](int from, int to) { return from + (to - from) * a / 255; };
      dst[x] = mix(g >> 11, c >> 11) << 11 | mix(g >> 5 & 63, c >> 5 & 63) << 5 | mix(g & 31, c & 31);
    }
  }
}

// "3 MIN", "5 H", "2 D": how long the board has been on.
static String uptime()
{
  uint32_t min = esp_timer_get_time() / 60000000;
  if (min < 60) return String(min) + L(" MIN", " DK", " MIN", " MIN");
  if (min < 48 * 60) return String(min / 60) + L(" H", " SA", " H", " H");
  return String(min / (24 * 60)) + L(" DAYS", " GÜN", " GIORNI", " DÍAS");
}

// The last line of ABOUT: the update when there is something to say about it, else the credit to Phosphor.
static String updateLine(bool &hot)
{
  hot = true;
  if (Ota_State() == OtaState::Checking) return L("LOOKING FOR UPDATES...", "GÜNCELLEME ARANIYOR...", "CERCO AGGIORNAMENTI...", "BUSCANDO ACTUALIZACIONES...");
  bool fresh = Ota_CheckedMs() && about_asked && millis() - Ota_CheckedMs() < NOTE_MS;
  if (Ota_State() == OtaState::Failed || (fresh && *Ota_Error())) {
    String why = Ota_Error();
    if (why == "net") return L("THE PORTAL DOES NOT ANSWER", "SUNUCU YANIT VERMİYOR", "IL PORTALE NON RISPONDE", "EL PORTAL NO RESPONDE");
    if (why == "battery") return L("BATTERY LOW: CHARGE IT FIRST", "PİL AZ: ÖNCE ŞARJ ET", "BATTERIA BASSA: RICARICA PRIMA", "BATERÍA BAJA: CÁRGALA ANTES");
    if (why == "alarm") return L("THE ALARM IS ABOUT TO RING", "ALARM ÇALMAK ÜZERE", "LA SVEGLIA STA PER SUONARE", "LA ALARMA ESTÁ POR SONAR");
    return String(L("UPDATE FAILED: ", "GÜNCELLENEMEDİ: ", "NON RIUSCITO: ", "ERROR AL ACTUALIZAR: ")) + why;
  }
  if (Ota_Available()) return String(L("RELEASE ", "SÜRÜM ", "VERSIONE ", "VERSIÓN ")) + Ota_Latest() + L(": HOLD TO INSTALL", ": BASILI TUT, YÜKLE", ": TIENI E INSTALLA", ": MANTÉN E INSTALA");
  if (fresh) return L("THIS IS THE LATEST VERSION", "EN SON SÜRÜM", "È LA VERSIONE PIÙ RECENTE", "ES LA VERSIÓN MÁS RECIENTE");
  hot = false;
  return L("BASED ON PHOSPHOR BY MELIH KORAY", "TEMEL: PHOSPHOR, MELİH KORAY", "BASATO SU PHOSPHOR DI MELIH KORAY", "BASADO EN PHOSPHOR DE MELIH KORAY");
}

void SettingsUi_DrawUpdate()
{
  clear();
  int pct = Ota_Percent();
  const char *why = Ota_Error();
  String line = *why ? String(L("FAILED, RESTARTING: ", "OLMADI, YENİDEN BAŞLIYOR: ", "NON RIUSCITO, RIAVVIO: ", "ERROR, SE REINICIA: ")) + why
                : pct >= 100 ? String(L("DONE, RESTARTING", "BİTTİ, YENİDEN BAŞLIYOR", "FATTO, SI RIAVVIA", "LISTO, SE REINICIA"))
                             : String(L("DO NOT TURN IT OFF", "KAPATMA", "NON SPEGNERE", "NO LO APAGUES"));
  auto middle = [](const char *s, int y, int p, const Ink &ink) { text(s, (W - textWidth(s, p)) / 2, y, p, ink); };
  middle(L("UPDATING", "GÜNCELLENİYOR", "AGGIORNAMENTO", "ACTUALIZANDO"), 20, 3, HOT_INK);
  middle((String(pct) + "%").c_str(), 54, 4, LIT_INK);
  for (int i = 0; i < 40; i++) rect(82 + i * 12, 98, 8, 14, pct * 40 >= (i + 1) * 100 ? LIT : GHOST);
  middle(line.c_str(), 132, 2, DIM_INK);
}

void SettingsUi_Draw()
{
  clear();
  drawList();
  clip(PX0 - 4, 0, W, H);
  if (sel == HELP) {
    const HelpPage &h = HELP_PAGES[help_page];
    char corner[8];
    snprintf(corner, sizeof(corner), "%d/%d", help_page + 1, HELP_COUNT);
    drawLines(L(h.title_en, h.title_tr, h.title_it, h.title_es), L(h.en, h.tr, h.it, h.es), 4, false, corner);
  } else if (sel == WIFI) {
    String l[4];
    bool up = WiFi.status() == WL_CONNECTED;
    l[0] = up ? WiFi.SSID() : String(L("NOT CONNECTED", "BAĞLI DEĞİL", "NON CONNESSO", "SIN CONEXIÓN"));
    if (up && l[0].length() > 17) l[0] = l[0].substring(0, 17);  // the QR code takes the right side
    l[1] = up ? WiFi.localIP().toString() : String();
    l[2] = up ? String(L("SIGNAL ", "SİNYAL ", "SEGNALE ", "SEÑAL ")) + WiFi.RSSI() + " DBM" : String();
    l[3] = L("HOLD: NEW WI-FI", "TUT: YENİ WI-FI", "TIENI: NUOVO WI-FI", "MANTÉN: NUEVO WI-FI");
    const char *p[4] = { l[0].c_str(), l[1].c_str(), l[2].c_str(), l[3].c_str() };
    drawLines(up ? L("SCAN FOR SETTINGS", "AYARLAR İÇİN OKUT", "INQUADRA IL QR", "ESCANEA EL QR") : L("NETWORK", "AĞ", "RETE", "RED"), p, 4, true);
    if (up) drawQr("http://" + l[1] + "/settings");  // the IP: Android often cannot resolve .local
  } else if (sel == PAIR) {
    String name = BleSetup_Name();
    const char *p[4] = { name.c_str(), L("RESTARTS AND SHOWS THE PIN", "YENİDEN BAŞLAR, PIN GÖSTERİR", "SI RIAVVIA E MOSTRA IL PIN", "SE REINICIA Y MUESTRA EL PIN"),
                         L("THE WI-FI IS KEPT", "WI-FI KORUNUR", "IL WI-FI RESTA SALVATO", "EL WI-FI SE CONSERVA"),
                         L("HOLD: START PAIRING", "BASILI TUT: EŞLEŞTİR", "TIENI PREMUTO: AVVIA", "MANTÉN PULSADO: INICIAR") };
    drawLines(L("PAIR THE FREECLOCK APP", "FREECLOCK UYGULAMASI", "ABBINA L'APP FREECLOCK", "VINCULA LA APP FREECLOCK"), p, 4, true);
  } else if (sel == ABOUT) {
    String version = FW_VERSION;
    int hash = version.lastIndexOf("-g");  // git describe between releases: v2.2.1-36-g2d7a356
    if (hash > 0) version = version.substring(0, hash);
    String l[3];
    l[0] = BleSetup_Name() + " · FIRMWARE " + version;
    l[1] = WiFi.status() == WL_CONNECTED ? "IP " + WiFi.localIP().toString() + " · " + WiFi.RSSI() + " DBM"
                                         : String(L("NOT CONNECTED", "BAĞLI DEĞİL", "NON CONNESSO", "SIN CONEXIÓN"));
    if (state.batt_pct >= 0) l[2] = String(L("BATTERY ", "PİL %", "BATTERIA ", "BATERÍA ")) + state.batt_pct + L("% · ", " · ", "% · ", "% · ");
    l[2] += L("ON FOR ", "AÇIK: ", "ACCESO DA ", "ENCENDIDO: ") + uptime();
    const char *p[3] = { l[0].c_str(), l[1].c_str(), l[2].c_str() };
    drawLines("FREECLOCK WAVE", p, 3, true);
    bool hot;
    String update = updateLine(hot);
    text(update.c_str(), PX0, 46 + 3 * 28, 2, hot ? HOT_INK : DIM_INK);
    drawLogo(PX1 - INFO_LOGO_W, 11);
  } else {
    drawValue();
  }
  noClip();
  if (sel == WIFI && wifiConfirming()) {
    ClockFaces_Banner(L("HOLD AGAIN: FORGET WI-FI + SETUP", "TEKRAR BASILI TUT: WI-FI UNUT + KURULUM", "TIENI DI NUOVO: RESET WI-FI", "MANTÉN OTRA VEZ: BORRAR WI-FI"));
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// Touch
// ---------------------------------------------------------------------------------------------------------------------

void SettingsUi_Step(int dir)
{
  sel = constrain(sel + dir, 0, ITEM_COUNT - 1);
}

// ABOUT: installs the update that waits, else looks for one. PAIR: the Bluetooth setup with the network kept. WIFI: same path as holding BOOT for 5 s (notice, then forget the
// network and open the Bluetooth setup).
void SettingsUi_Hold()
{
  if (sel == ABOUT) {
    about_asked = true;
    if (Ota_Available()) Ota_Install();
    else Ota_Check();
    return;
  }
  if (sel == PAIR) {
    board().setDisplayOn(true);
    board().showNotice(L("Pairing the app", "Uygulama eşleştirme", "Abbinamento app", "Vincular la app"), L("Bluetooth setup will open", "Bluetooth kurulumu açılacak", "Si aprirà la configurazione Bluetooth", "Se abrirá la configuración Bluetooth"));
    delay(1500);
    BleSetup_Restart(false);
  }
  if (sel != WIFI) return;
  if (!wifiConfirming()) {
    wifi_confirm_until = millis() + 5000;
    return;
  }
  wifi_confirm_until = 0;
  board().setDisplayOn(true);
  board().showNotice(L("Resetting Wi-Fi", "Wi-Fi sıfırlanıyor", "Reset del Wi-Fi", "Borrando el Wi-Fi"), L("Bluetooth setup will open", "Bluetooth kurulumu açılacak", "Si aprirà la configurazione Bluetooth", "Se abrirá la configuración Bluetooth"));
  delay(1500);
  Net_ResetWifi();
}

void SettingsUi_Select(int item, int page)
{
  sel = constrain(item, 0, ITEM_COUNT - 1);
  help_page = constrain(page, 0, HELP_COUNT - 1);
}

void SettingsUi_Tap(int x, int y)
{
  if (x < DIV_X + 8) {
    int r = constrain((y - ROW_Y + ROW_H / 4) / ROW_H, 0, ROWS - 1);
    sel = listTop() + r;
    return;
  }
  if (sel == WIFI || sel == PAIR || sel == ABOUT) return;
  if (sel == HELP) {
    change(x < (PX0 + PX1) / 2 ? -1 : 1);
    return;
  }
  if (x < ZONE_L) change(-1);
  else if (x > ZONE_R) change(1);
  else if (sel == CITY) startLookup();
  else if (sel == PAGES) Gadget_PageSetShown(page_sel, !Gadget_PageShown(page_sel));
  else change(1);
}

#endif
