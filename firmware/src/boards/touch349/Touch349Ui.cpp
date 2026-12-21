#ifdef BOARD_TOUCH349

// Pages drawn on the 640x172 strip itself with U8g2: clock, system info, text message, setup, notices, and the
// brightness overlay. Pushed images are full RGB565 pictures and go to the panel untouched (the overlay
// is drawn over a copy).

#include "Touch349Board.h"
#include "../../core/net.h"

#include "gadget/Settings.h"
#include "gadget/Vfd.h"
#include "gadget/BootLogo.h"
#include "gadget/Px.h"

static constexpr int W = Touch349Board::WIDTH;
static constexpr int H = Touch349Board::HEIGHT;
static constexpr int MARGIN = 20;

// Set by each public entry point; the drawing helpers below share it.
static U8G2 *u8g2 = nullptr;

static const char *WEEKDAYS_EN[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char *MONTHS_EN[] = { "January", "February", "March", "April", "May", "June",
                                   "July", "August", "September", "October", "November", "December" };
static const char *WEEKDAYS_TR[] = { "Pazar", "Pazartesi", "Salı", "Çarşamba", "Perşembe", "Cuma", "Cumartesi" };
static const char *MONTHS_TR[] = { "Ocak", "Şubat", "Mart", "Nisan", "Mayıs", "Haziran",
                                "Temmuz", "Ağustos", "Eylül", "Ekim", "Kasım", "Aralık" };
static const char *WEEKDAYS_IT[] = { "Domenica", "Lunedì", "Martedì", "Mercoledì", "Giovedì", "Venerdì", "Sabato" };
static const char *WEEKDAYS_ES[] = { "Domingo", "Lunes", "Martes", "Miércoles", "Jueves", "Viernes", "Sábado" };
static const char *MONTHS_IT[] = { "gennaio", "febbraio", "marzo", "aprile", "maggio", "giugno",
                                "luglio", "agosto", "settembre", "ottobre", "novembre", "dicembre" };
static const char *MONTHS_ES[] = { "enero", "febrero", "marzo", "abril", "mayo", "junio", "julio", "agosto", "septiembre", "octubre", "noviembre", "diciembre" };

static int weekday(int y, int m, int d)
{
  static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
  if (m < 3) {
    y -= 1;
  }
  return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}

static void drawCentered(int y, const char *text)
{
  int x = (W - u8g2->getUTF8Width(text)) / 2;
  u8g2->drawUTF8(x < 0 ? 0 : x, y, text);
}

static void drawBattery(int x, int y)
{
  int level = max(state.batt_pct, 0);
  u8g2->drawFrame(x, y, 34, 16);
  u8g2->drawBox(x + 34, y + 4, 3, 8);
  u8g2->drawBox(x + 2, y + 2, (30 * level) / 100, 12);
  char text[8];
  snprintf(text, sizeof(text), "%d%%", level);
  u8g2->setFont(u8g2_font_helvB12_te);
  u8g2->drawUTF8(x - u8g2->getUTF8Width(text) - 6, y + 14, text);
  if (state.charging) {  // a small bolt over the cell, in the background colour so it cuts out of the fill
    u8g2->setDrawColor(2);
    u8g2->drawTriangle(x + 18, y + 2, x + 12, y + 9, x + 18, y + 9);
    u8g2->drawTriangle(x + 16, y + 7, x + 22, y + 7, x + 16, y + 14);
    u8g2->setDrawColor(1);
  }
}

// Three bars by signal strength; a crossed box when offline. Returns the left edge.
static int drawWifi(int right, int y)
{
  int x = right - 20;
  if (!Net_Connected()) {
    u8g2->drawFrame(x, y + 2, 14, 14);
    u8g2->drawLine(x, y + 2, x + 13, y + 15);
    u8g2->drawLine(x, y + 15, x + 13, y + 2);
    return x;
  }
  int rssi = Net_Rssi();
  int bars = rssi > -60 ? 3 : rssi > -70 ? 2 : 1;
  for (int i = 0; i < 3; i++) {
    int h = 6 + i * 5;
    int bx = x + i * 7;
    if (i < bars) {
      u8g2->drawBox(bx, y + 16 - h, 5, h);
    } else {
      u8g2->drawFrame(bx, y + 16 - h, 5, h);
    }
  }
  return x;
}

// Battery and Wi-Fi status at the right edge, starting at y.
static void drawStatus(int y)
{
  drawBattery(W - MARGIN - 38, y);
  u8g2->setFont(u8g2_font_helvB12_te);
  char pct[8];
  snprintf(pct, sizeof(pct), "%d%%", max(state.batt_pct, 0));
  int battery_left = W - MARGIN - 38 - u8g2->getUTF8Width(pct) - 6;
  drawWifi(battery_left - 12, y - 1);
}

static void drawHeader(const char *title)
{
  u8g2->setFont(u8g2_font_helvB14_te);
  u8g2->drawUTF8(MARGIN, 28, title);
  drawStatus(12);
  u8g2->drawHLine(MARGIN, 38, W - 2 * MARGIN);
}

static void drawClockPage(const DateTime &now)
{
  char text[48];

  u8g2->setFont(u8g2_font_logisoso92_tn);
  snprintf(text, sizeof(text), "%02d:%02d", now.hour, now.minute);
  u8g2->drawStr(MARGIN, 128, text);
  int right_x = MARGIN + u8g2->getStrWidth(text) + 44;

  drawStatus(12);

  u8g2->setFont(u8g2_font_helvB24_te);
  u8g2->drawUTF8(right_x, 86, L(WEEKDAYS_EN, WEEKDAYS_TR, WEEKDAYS_IT, WEEKDAYS_ES)[weekday(now.year, now.month, now.day)]);
  u8g2->setFont(u8g2_font_helvB18_te);
  snprintf(text, sizeof(text), "%d %s %d", now.day, L(MONTHS_EN, MONTHS_TR, MONTHS_IT, MONTHS_ES)[now.month - 1], now.year);
  u8g2->drawUTF8(right_x, 116, text);

  int bar_w = W - 2 * MARGIN;
  u8g2->drawFrame(MARGIN, 150, bar_w, 6);
  u8g2->drawBox(MARGIN, 150, (bar_w * now.second) / 59, 6);
}

static void drawInfoPage(const DateTime &now)
{
  char text[80];

  drawHeader("Sistem");
  u8g2->setFont(u8g2_font_6x13_te);

  int y = 62;
  int x = MARGIN;
  const int step = 20;
  const int value_dx = 82;
  auto row = [&](const char *label, const char *value) {
    u8g2->drawUTF8(x, y, label);
    u8g2->drawUTF8(x + value_dx, y, value);
    y += step;
  };

  snprintf(text, sizeof(text), "%s.local", state.name.c_str());
  row(L("Name", "Ad", "Nome", "Nombre"), text);
  if (Net_Connected()) {
    snprintf(text, sizeof(text), "%s  (%d dBm)", Net_Ip().c_str(), Net_Rssi());
  } else {
    snprintf(text, sizeof(text), "%s", L("not connected", "bağlı değil", "non connesso", "sin conexión"));
  }
  row("Wi-Fi", text);
  row(L("Firmware", "Yazılım", "Firmware", "Firmware"), FW_VERSION);
  snprintf(text, sizeof(text), "ESP32-S3 rev %d, %lu MHz", ESP.getChipRevision(), (unsigned long)ESP.getCpuFreqMHz());
  row(L("Chip", "Çip", "Chip", "Chip"), text);
  snprintf(text, sizeof(text), "%04d-%02d-%02d %02d:%02d:%02d", now.year, now.month, now.day, now.hour, now.minute, now.second);
  row(L("Time", "Saat", "Ora", "Hora"), text);

  y = 62;
  x = W / 2 + 10;
  snprintf(text, sizeof(text), L("%u / %u KB free", "%u / %u KB boş", "%u / %u KB liberi", "%u / %u KB libres"), (unsigned)(ESP.getFreePsram() / 1024), (unsigned)(ESP.getPsramSize() / 1024));
  row("PSRAM", text);
  snprintf(text, sizeof(text), L("%u KB free", "%u KB boş", "%u KB liberi", "%u KB libres"), (unsigned)(ESP.getFreeHeap() / 1024));
  row("Heap", text);
  snprintf(text, sizeof(text), "%.2f V (%%%d)", state.batt_v, state.batt_pct);
  row(L("Battery", "Pil", "Batteria", "Batería"), text);
  snprintf(text, sizeof(text), L("%lu min", "%lu dk", "%lu min", "%lu min"), (unsigned long)(millis() / 60000));
  row(L("Uptime", "Açık süre", "Acceso da", "Encendido"), text);

  u8g2->drawUTF8(MARGIN, 160, L("Tap: next page · PWR: screen on/off · BOOT: brightness, hold 5 s: reset Wi-Fi", "Dokun: sonraki sayfa · PWR: ekran aç/kapa · BOOT: parlaklık, 5 sn: Wi-Fi sıfırla", "Tocca: pagina succ. · PWR: schermo on/off · BOOT: luminosità, 5 s: reset Wi-Fi", "Toca: pág. siguiente · PWR: pantalla sí/no · BOOT: brillo, 5 s: borrar Wi-Fi"));
}

void Touch349Board::render(const DateTime &now)
{
  if (Gadget_Draws(state.mode)) {
    Gadget_Render(now);
    pushCanvas();
    return;
  }
  if (state.mode == Mode::Image) {
    show((const uint16_t *)state.image);
    return;
  }
  u8g2 = page_.u8g2();
  u8g2->clearBuffer();
  u8g2->setDrawColor(1);
  switch (state.mode) {
    case Mode::Clock: drawClockPage(now); break;
    case Mode::Info: drawInfoPage(now); break;
    default: break;
  }
  u8g2->sendBuffer();
  pushCanvas();
}

// Brightness overlay, in a lamp language: the picture sinks into the bar's ground (a trace of it stays),
// then one line across the middle: the label, five segments (lit ones amber up to the level, the rest dark slots) and
// the level. Each color is a U8g2 layer painted onto the copy.
void Touch349Board::drawLevelOverlay(const uint16_t *under)
{
  const int n = W * H;
  for (int i = 0; i < n; i++) {
    scratch_[i] = mix565(under[i], BG, 236);
  }

  const int seg_w = 60, seg_h = 26, gap = 8, value_gap = 28;
  const int meter_w = LEVEL_COUNT * seg_w + (LEVEL_COUNT - 1) * gap;
  u8g2 = page_.u8g2();
  u8g2->setFont(u8g2_font_helvB24_te);
  const int value_w = u8g2->getUTF8Width("%100");  // a fixed slot, so the meter never shifts between levels
  const int left = (W - (meter_w + value_gap + value_w)) / 2;
  const int top = 84;
  int lit = 0;
  for (int v : LEVELS) {
    lit += brightness_pct_ >= v;
  }
  lit = max(lit, 1);

  u8g2->clearBuffer();
  for (int k = lit; k < LEVEL_COUNT; k++) {
    u8g2->drawRFrame(left + k * (seg_w + gap), top, seg_w, seg_h, 3);
  }
  page_.paint(scratch_, RULE);

  u8g2->clearBuffer();
  for (int k = 0; k < lit; k++) {
    u8g2->drawRBox(left + k * (seg_w + gap), top, seg_w, seg_h, 3);
  }
  page_.paint(scratch_, AMBER);

  u8g2->clearBuffer();
  u8g2->setFont(u8g2_font_helvB10_te);
  u8g2->drawUTF8(left, top - 14, "PARLAKLIK");
  page_.paint(scratch_, DIM);

  char value[8];
  snprintf(value, sizeof(value), "%%%d", brightness_pct_);
  u8g2->clearBuffer();
  u8g2->setFont(u8g2_font_helvB24_te);
  u8g2->drawUTF8(left + meter_w + value_gap, top + seg_h - 1, value);  // baseline on the segments' bottom edge
  page_.paint(scratch_, INK);
}

void Touch349Board::setOverlayNotice(const char *title, const char *line, bool hold, uint32_t show_ms)
{
  strlcpy(notice_title_, title, sizeof(notice_title_));
  strlcpy(notice_line_, line, sizeof(notice_line_));
  notice_hold_ = hold;
  notice_until_ms_ = hold ? 1 : millis() + show_ms;
  if (display_on_) render(now());  // on screen now; the page's own frames keep it there
}

// The notice in the current theme's look: the picture sinks into the theme's ground, then the title in the main ink
// and the line under it in the secondary one, in the theme's font (VFD dots and glow, or the retro machines' type),
// as large as fits. Drawn with the page kit into scratch_, the page's canvas stays as it is.
void Touch349Board::drawNoticeOverlay(const uint16_t *under)
{
  const int n = W * H;
  for (int i = 0; i < n; i++) scratch_[i] = mix565(under[i], vfd::BG, 248);  // a trace of the page stays
  vfd::begin(scratch_);
  auto fit = [](const char *s, int p) {
    while (p > 1 && vfd::textWidth(s, p) > vfd::W - 24) p--;
    return p;
  };
  int pt = fit(notice_title_, 3), pl = fit(notice_line_, 2);
  const int fh = vfd::style().font->h;  // 7 rows in the VFD font, 8 in the retro ones
  int th = fh * pt, lh = fh * pl, gap = 18, top = (vfd::H - th - gap - lh) / 2;
  vfd::text(notice_title_, (vfd::W - vfd::textWidth(notice_title_, pt)) / 2, top, pt, max(1, pt - 1), vfd::LIT_INK);
  vfd::text(notice_line_, (vfd::W - vfd::textWidth(notice_line_, pl)) / 2, top + th + gap, pl, pl, vfd::DIM_INK);  // full dots: small text, as on the pages
  vfd::begin(canvas_);
}

void Touch349Board::showSetup(const char *ble_name, uint32_t pin, const char *wifi_line)
{
  setDisplayOn(true);  // the setup needs someone to read it
  u8g2 = page_.u8g2();
  u8g2->clearBuffer();
  u8g2->setDrawColor(1);
  u8g2->setFont(u8g2_font_helvB18_te);
  u8g2->drawUTF8(MARGIN, 30, L("FreeClock Wave setup", "FreeClock Wave kurulumu", "Configura FreeClock Wave", "Configura FreeClock Wave"));
  u8g2->drawHLine(MARGIN, 40, W - 2 * MARGIN);

  u8g2->setFont(u8g2_font_helvR10_te);
  int y = 64;
  u8g2->drawUTF8(MARGIN, y, L("1. Open the FreeClock app and add a device", "1. FreeClock uygulamasını aç, cihaz ekle", "1. Apri l'app FreeClock e aggiungi un dispositivo", "1. Abre la app FreeClock y añade un dispositivo"));
  y += 24;
  int x = MARGIN + u8g2->drawUTF8(MARGIN, y, L("2. Pick ", "2. Seç: ", "2. Scegli ", "2. Elige "));
  u8g2->setFont(u8g2_font_helvB12_te);
  u8g2->drawUTF8(x, y, ble_name);
  u8g2->setFont(u8g2_font_helvR10_te);
  y += 24;
  u8g2->drawUTF8(MARGIN, y, L("3. Enter the PIN, then pick your Wi-Fi", "3. PIN'i gir, sonra Wi-Fi ağını seç", "3. Inserisci il PIN, poi scegli la rete Wi-Fi", "3. Introduce el PIN y elige tu red Wi-Fi"));

  // The PIN, large, on the right
  char digits[8];
  snprintf(digits, sizeof(digits), "%03u %03u", (unsigned)(pin / 1000), (unsigned)(pin % 1000));
  u8g2->setFont(u8g2_font_helvB24_te);
  int pw = u8g2->getUTF8Width(digits);
  int px = W - MARGIN - pw;
  u8g2->setFont(u8g2_font_helvR10_te);
  u8g2->drawUTF8(px, 66, "PIN");
  u8g2->setFont(u8g2_font_helvB24_te);
  u8g2->drawUTF8(px, 100, digits);

  // The Wi-Fi, at the bottom: "" none saved, "> name" joining, "~ name" saved but not reached, else "name  ip"
  char line[96];
  if (!wifi_line[0]) {
    snprintf(line, sizeof(line), "%s", L("Or set the Wi-Fi from the web installer, over USB", "Ya da Wi-Fi'yi USB ile web yükleyiciden ayarla", "Oppure imposta il Wi-Fi dall'installer web, via USB", "O configura el Wi-Fi desde el instalador web, por USB"));
  } else if (wifi_line[0] == '>') {
    snprintf(line, sizeof(line), "%s %s...", L("Joining", "Bağlanıyor:", "Connessione a", "Conectando a"), wifi_line + 2);
  } else if (wifi_line[0] == '~') {
    snprintf(line, sizeof(line), "Wi-Fi %s: %s", L("not reached", "bulunamadı", "non raggiunto", "no se alcanza"), wifi_line + 2);
  } else {
    snprintf(line, sizeof(line), "Wi-Fi: %s", wifi_line);
  }
  u8g2->setFont(u8g2_font_6x13_te);
  u8g2->drawUTF8(MARGIN, 162, line);

  u8g2->sendBuffer();
  pushCanvas();
}

void Touch349Board::showNotice(const char *title, const char *line)
{
  u8g2 = page_.u8g2();
  u8g2->clearBuffer();
  u8g2->setDrawColor(1);
  u8g2->setFont(u8g2_font_helvB24_te);
  drawCentered(84, title);
  u8g2->setFont(u8g2_font_helvR12_te);
  drawCentered(118, line);
  u8g2->sendBuffer();
  pushCanvas();
}

// FreeClock Wave in VFD dots, the Matese Makers logo in its own colors, and the Wi-Fi line. Always in the VFD look,
// whatever the theme: the palette and the style are set here and put back after.
void Touch349Board::showBoot()
{
  if (!canvas_) return;  // begin() ran out of memory
  const vfd::Style saved = vfd::style();
  vfd::setStyle(vfd::Style{});
  const uint16_t BG = 0x0041, GHOST = 0x0904, HALO = 0x0248, LIT = 0x77BC, DIM = 0x44B1;  // vfd.cpp, VFD theme
  vfd::clear(BG);

  const char *title = "FREECLOCK WAVE";
  vfd::Ink lit = { LIT, HALO, GHOST };
  vfd::text(title, (vfd::W - vfd::textWidth(title, 4)) / 2, 22, 4, 3, lit);

  const int lx = (vfd::W - BOOT_LOGO_W) / 2, ly = 72;
  uint16_t *dst = vfd::canvas();
  for (int y = 0; y < BOOT_LOGO_H; y++) {
    memcpy(dst + (ly + y) * vfd::W + lx, BOOT_LOGO + y * BOOT_LOGO_W, BOOT_LOGO_W * sizeof(uint16_t));
  }

  const char *line = L("Connecting to Wi-Fi...", "Wi-Fi'ye bağlanılıyor...", "Connessione al wifi in corso...", "Conectando al Wi-Fi...");
  vfd::text(line, (vfd::W - vfd::textWidth(line, 2)) / 2, 142, 2, 2, vfd::Ink{ DIM });

  vfd::setStyle(saved);
  pushCanvas();
}

// Red in every theme, with a one-pixel outline in the theme's ground so it reads on any picture (the lava, the sea).
// Listening: the microphone and a line under it. Paused: a dark microphone struck through.
void Touch349Board::setMicIndicator(int state)
{
  if (state == mic_state_ && vfd::BG == mic_bg_) return;
  static const char *const MIC[] = { ".###.", ".###.", ".###.", ".###.", "#.#.#", "#...#", ".###.", "..#..", ".###." };
  const uint16_t RED = px::rgb(255, 40, 30), DARK = px::rgb(110, 12, 8);
  uint16_t ink[MIC_H][MIC_W] = {};
  bool on[MIC_H][MIC_W] = {};
  auto dot = [&](int x, int y, uint16_t c) {
    if (x < 1 || y < 1 || x >= MIC_W - 1 || y >= MIC_H - 1) return;
    ink[y][x] = c;
    on[y][x] = true;
  };
  for (int j = 0; j < 9; j++)
    for (int i = 0; i < 5; i++)
      if (MIC[j][i] == '#') dot(3 + i, 2 + j, state == 1 ? RED : DARK);
  if (state == 1) {
    for (int i = 0; i < 3; i++) dot(4 + i, 13, RED);
  } else {
    for (int k = 0; k <= 9; k++) dot(2 + k * 7 / 9, 2 + k, RED);  // the stroke, top left to bottom right
  }
  memset(mic_mask_, 0, sizeof(mic_mask_));
  for (int y = 0; y < MIC_H; y++)
    for (int x = 0; x < MIC_W; x++) {
      bool edge = false;
      for (int b = -1; b <= 1 && !edge; b++)
        for (int a = -1; a <= 1 && !edge; a++) {
          int xx = x + a, yy = y + b;
          edge = xx >= 0 && yy >= 0 && xx < MIC_W && yy < MIC_H && on[yy][xx];
        }
      if (!edge) continue;
      mic_px_[y][x] = on[y][x] ? ink[y][x] : vfd::BG;
      mic_mask_[y] |= 1 << x;
    }
  mic_bg_ = vfd::BG;
  mic_state_ = state;
}

#endif  // BOARD_TOUCH349
