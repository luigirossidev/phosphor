#ifdef BOARD_TOUCH349

#include "AssistantFace.h"
#include <math.h>
#include "Assistant.h"
#include "Px.h"
#include "Settings.h"
#include "Theme.h"
#include "ThemeFonts.h"
#include "Vfd.h"

using namespace vfd;
using px::rgb;

// ---------------------------------------------------------------------------------------------------------------
// Helpers

static uint16_t mix(uint16_t a, uint16_t b, float t)
{
  t = constrain(t, 0.0f, 1.0f);
  int ar = (a >> 11) & 31, ag = (a >> 5) & 63, ab = a & 31, br = (b >> 11) & 31, bg = (b >> 5) & 63, bb = b & 31;
  return (uint16_t)(((int)(ar + (br - ar) * t) << 11) | ((int)(ag + (bg - ag) * t) << 5) | (int)(ab + (bb - ab) * t));
}

struct Box {
  int x, y, w, h;
};

// speech envelope shown: rises at once, falls over ~300 ms
static float shown_level = 0;
static float level()
{
  float l = Assistant_Level();
  shown_level = l > shown_level ? l : shown_level * 0.82f;
  return shown_level;
}
static float scanPos(uint32_t t, uint32_t period = 1500)
{
  float p = (float)(t % period) / period;
  return p < 0.5f ? p * 2 : 2 - p * 2;
}
static float scanLamp(int i, int n, uint32_t t)
{
  float b = 0;
  for (int k = 0; k < 6; k++) {
    int pos = (int)lroundf(scanPos(t - k * 55) * (n - 1));
    if (pos == i) b = max(b, 1 - k * 0.2f);
  }
  return b;
}
static float breath(uint32_t t) { return 0.5f + 0.5f * sinf(t / 900.0f); }

// Word wrap to at most max_lines lines of max_chars glyphs.
static int wrap(const String &s, int max_chars, String *lines, int max_lines)
{
  int n = 0;
  String line, word;
  auto flushWord = [&]() {
    if (!word.length()) return;
    String cand = line.length() ? line + " " + word : word;
    if (glyphCount(cand.c_str()) <= max_chars || !line.length()) {
      line = cand;
    } else {
      if (n < max_lines) lines[n++] = line;
      line = word;
    }
    while (glyphCount(line.c_str()) > max_chars && n < max_lines) {  // a word longer than a line
      int cut = max_chars;
      const char *p = line.c_str();
      int bytes = 0;
      for (int g = 0; g < cut && p[bytes]; g++) {
        bytes++;
        while ((p[bytes] & 0xC0) == 0x80) bytes++;
      }
      lines[n++] = line.substring(0, bytes);
      line = line.substring(bytes);
    }
    word = "";
  };
  for (unsigned i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == ' ' || c == '\n' || c == '\t') flushWord();
    else word += c;
  }
  flushWord();
  if (line.length() && n < max_lines) lines[n++] = line;
  return n;
}

// ---------------------------------------------------------------------------------------------------------------
// What the page says

static constexpr int MAX_LINES = 18;  // a long sentence: up to six pages
static constexpr int PAGE_LINES = 3;  // lines shown at a time

struct Content {
  const char *label;
  String lines[MAX_LINES];
  int n = 0;
  String foot;
  String code;
  int page = 0;  // which PAGE_LINES lines show
};

static String serverName()
{
  String u = settings::assistOta();
  int a = u.indexOf("://");
  u = a < 0 ? u : u.substring(a + 3);
  int b = u.indexOf('/');
  if (b >= 0) u = u.substring(0, b);
  if (u == "api.tenclass.net") u = "xiaozhi.me";
  return u;
}

static Content content(int max_chars)
{
  Content c;
  AssistState s = Assistant_State();
  uint32_t since = millis() - Assistant_StateMs();
  auto two = [&](const char *a, const char *b) {
    c.lines[0] = a;
    c.lines[1] = b;
    c.n = 2;
  };
  switch (s) {
    case AssistState::Off:
    case AssistState::Checking:
      c.label = L("CONNECTING", "BAĞLANIYOR", "CONNESSIONE", "CONECTANDO");
      two(L("One moment...", "Bir saniye...", "Un momento...", "Un momento..."), "");
      c.foot = serverName();
      break;
    case AssistState::Activate:
      c.label = L("ACTIVATION", "ETKİNLEŞTİRME", "ATTIVAZIONE", "ACTIVACIÓN");
      two((String(L("Go to ", "Şuraya git: ", "Vai su ", "Ve a ")) + serverName()).c_str(), L("and enter:", "kodu gir:", "e inserisci:", "e introduce:"));
      c.code = Assistant_Code();
      c.foot = L("waiting for the link...", "bağlantı bekleniyor...", "aspetto il collegamento...", "esperando el enlace...");
      break;
    case AssistState::Ready:
      c.label = L("READY", "HAZIR", "PRONTO", "LISTO");
      if (settings::assistTap())
        two(L("Tap the screen", "Ekrana dokun", "Tocca lo schermo", "Toca la pantalla"),
            settings::assistChat() ? L("and let's talk.", "ve sohbet edelim.", "e parliamo.", "y hablemos.") : L("and talk.", "ve konuş.", "e parla.", "y habla."));
      else
        two(L("Hold the screen", "Ekrana basılı tut", "Tieni premuto", "Mantén pulsado"),
            settings::assistChat() ? L("and let's talk.", "ve sohbet edelim.", "e parliamo.", "y hablemos.") : L("and talk.", "ve konuş.", "e parla.", "y habla."));
      c.foot = serverName();
      break;
    case AssistState::Listening:
      c.label = Assistant_Chat() ? L("CHAT", "SOHBET", "CHAT", "CHAT") : L("LISTENING", "DİNLİYORUM", "TI ASCOLTO", "TE ESCUCHO");
      if (Assistant_Chat())
        two(L("Go ahead...", "Konuş...", "Parla pure...", "Dime..."), L("Tap to end the chat.", "Bitirmek için dokun.", "Tocca per chiudere.", "Toca para terminar."));
      else if (settings::assistTap())
        two(L("Go ahead...", "Konuş...", "Parla pure...", "Dime..."), L("I answer at a pause.", "Durunca cevaplarım.", "Rispondo alla pausa.", "Respondo en la pausa."));
      else
        two(L("Go ahead...", "Konuş...", "Parla pure...", "Dime..."), L("Let go to send.", "Göndermek için bırak.", "Stacca per inviare.", "Suelta para enviar."));
      c.foot = Assistant_Connecting() ? L("connecting...", "bağlanıyor...", "connessione...", "conectando...") : "16 kHz - opus";
      break;
    case AssistState::Thinking: {
      c.label = L("THINKING", "DÜŞÜNÜYORUM", "PENSO", "PIENSO");
      String h = Assistant_Heard();
      if (h.length()) c.n = wrap("\"" + h + "\"", max_chars, c.lines, MAX_LINES);
      else two("...", "");
      c.foot = serverName();
      break;
    }
    case AssistState::Speaking: {
      c.label = L("ANSWERING", "CEVAPLIYORUM", "RISPONDO", "RESPONDO");
      String t = Assistant_Said();
      c.n = wrap(t.length() ? t : String("..."), max_chars, c.lines, MAX_LINES);
      c.foot = Assistant_Chat() ? L("tap: interrupt", "dokun: kes", "tocca: interrompi", "toca: interrumpir")
                                : L("tap to stop", "durdurmak için dokun", "tocca per interrompere", "toca para parar");
      break;
    }
    case AssistState::Error:
      c.label = L("ERROR", "HATA", "ERRORE", "ERROR");
      c.n = wrap(Assistant_Error(), max_chars, c.lines, PAGE_LINES);
      c.foot = L("tap to retry", "tekrar için dokun", "tocca per riprovare", "toca para reintentar");
      break;
  }
  // longer text: three lines at a time, from when this text came; the last page stays (going round again showed the
  // start of a sentence after its end). While it speaks a page stays as long as the voice takes to read it (~19
  // characters a second, measured on xiaozhi.me's voice); the question shown while it thinks turns every 4 s.
  if (c.n > PAGE_LINES) {
    int pages = (c.n + PAGE_LINES - 1) / PAGE_LINES;
    if (s == AssistState::Speaking) {
      static constexpr uint32_t MS_PER_CHAR = 1000 / 19;
      uint32_t at = millis() - Assistant_TextMs(), end = 0;
      c.page = pages - 1;
      for (int p = 0; p < pages - 1; p++) {
        for (int k = 0; k < PAGE_LINES; k++) end += (glyphCount(c.lines[p * PAGE_LINES + k].c_str()) + 1) * MS_PER_CHAR;
        if (at < end) {
          c.page = p;
          break;
        }
      }
    } else {
      if (s == AssistState::Thinking) since = millis() - Assistant_TextMs();
      c.page = min<uint32_t>(since / 4000, pages - 1);
    }
  }
  return c;
}
static const String &line(const Content &c, int i)
{
  static const String empty;
  int k = c.page * PAGE_LINES + i;
  return k < c.n ? c.lines[k] : empty;
}

// ---------------------------------------------------------------------------------------------------------------
// KITT: the same reds on every theme

static const uint16_t K_CORE = rgb(255, 58, 30), K_HI = rgb(240, 24, 8), K_MID = rgb(184, 8, 0), K_LOW = rgb(120, 0, 0),
                      K_DARK = rgb(64, 0, 0), K_OFF = rgb(38, 4, 4), K_GLOW = rgb(90, 8, 0), K_SHINE = rgb(255, 154, 128);

struct Look {
  bool glow = false;   // VFD halo
  int snap = 0;        // pixel width: 2 on the C64, 4 on the 2600
  bool scan = false;   // 2600 scanlines
  bool bevel = false;  // Amiga highlight
};

static void snap(const Look &lk, int &x, int &w)
{
  if (!lk.snap) return;
  x -= x % lk.snap;
  w -= w % lk.snap;
}

static void kittSeg(const Look &lk, int x, int y, int w, int h, bool on, int k)
{
  snap(lk, x, w);
  uint16_t c = !on ? K_OFF : k <= 1 ? K_CORE : k <= 3 ? K_HI : K_MID;
  if (on && lk.glow) rect(x - 1, y - 1, w + 2, h + 2, K_GLOW);
  rect(x, y, w, h, c);
  if (on && lk.scan)
    for (int j = 1; j < h; j += 2) rect(x, y + j, w, 1, mix(c, 0, 0.3f));
  if (on && lk.bevel) {
    rect(x, y, w, 1, K_SHINE);
    rect(x, y + h - 1, w, 1, K_LOW);
  }
}

static void kittLamp(const Look &lk, int x, int y, int w, int h, float b)
{
  snap(lk, x, w);
  uint16_t c = b > 0.9f ? K_CORE : b > 0.7f ? K_HI : b > 0.5f ? K_MID : b > 0.3f ? K_LOW : b > 0 ? K_DARK : K_OFF;
  if (lk.glow && b > 0.5f) rect(x - 2, y - 2, w + 4, h + 4, mix(K_DARK, K_GLOW, b));
  rect(x, y, w, h, c);
  if (lk.scan && b > 0)
    for (int j = 1; j < h; j += 2) rect(x, y + j, w, 1, mix(c, 0, 0.3f));
  if (lk.bevel && b > 0.7f) rect(x, y, w, 2, K_SHINE);
}

// Three columns of 11 segments lit from the middle row outwards; the side columns reach less far.
static void kitt(const Box &va, AssistState s, uint32_t t, const Look &lk)
{
  if (s == AssistState::Thinking || s == AssistState::Checking || s == AssistState::Off) {  // the front scanner
    const int n = 8, gap = 4, lw = (va.w - (n - 1) * gap) / n, lh = 40;
    int x0 = va.x + (va.w - (n * lw + (n - 1) * gap)) / 2, y0 = va.y + (va.h - lh) / 2;
    for (int i = 0; i < n; i++) kittLamp(lk, x0 + i * (lw + gap), y0, lw, lh, scanLamp(i, n, t));
    return;
  }
  const int rows = 11, half = 5, cols = 3;
  int col_gap = (int)lroundf(va.w * 0.07f), cw = min(54, (va.w - 2 * col_gap) / cols);
  int gap = 3, sh = (va.h - (rows - 1) * gap) / rows;
  int x0 = va.x + (va.w - (cols * cw + 2 * col_gap)) / 2, y0 = va.y + (va.h - (rows * sh + (rows - 1) * gap)) / 2;
  float lvl = (s == AssistState::Listening || s == AssistState::Speaking) ? level() : 0;
  for (int c = 0; c < cols; c++) {
    float jit = c != 1 ? 0.62f + 0.12f * sinf(t / 47.0f + c * 2) : 1;
    int reach = lvl <= 0.02f ? -1 : (int)lroundf(lvl * jit * (half + 0.4f));
    for (int r = 0; r < rows; r++) {
      int k = abs(r - half);
      kittSeg(lk, x0 + c * (cw + col_gap), y0 + r * (sh + gap), cw, sh, k <= reach, k);
    }
  }
  if (s == AssistState::Ready || s == AssistState::Activate || s == AssistState::Error) {  // the middle lamp breathes
    float b = s == AssistState::Error ? (t % 1000 < 500 ? 1.0f : 0.0f) : 0.25f + 0.75f * breath(t);
    kittLamp(lk, x0 + cw + col_gap, y0 + half * (sh + gap), cw, sh, b);
  }
}

// ---------------------------------------------------------------------------------------------------------------
// The bot: one face (24 x 23 units, antenna on row -1), drawn the machine's way. Eyes look side to side while
// thinking, blink when idle; the mouth opens with the voice and smiles when idle; a red dot means the mic is on.

struct BotStyle {
  int uw, uh;
  uint16_t frame, fill, eye, pupil, mouth[6], ant, rec, off;
  bool has_fill;
  void (*paint)(const BotStyle &st, int x, int y, int w, int h, uint16_t c, int role);
};
enum Role { R_FILL, R_FRAME, R_ANT, R_EYE, R_PUPIL, R_MOUTH, R_REC };

static void bot(const Box &va, AssistState s, uint32_t t, const BotStyle &st)
{
  int fw = 24 * st.uw, fh = 24 * st.uh;
  int ox = va.x + (va.w - fw) / 2, oy = va.y + st.uh + (va.h - fh) / 2;
  auto blk = [&](int i, int j, int w, int h, uint16_t c, int role) { st.paint(st, ox + i * st.uw, oy + j * st.uh, w * st.uw, h * st.uh, c, role); };
  if (st.has_fill) blk(1, 1, 22, 21, st.fill, R_FILL);
  blk(1, 0, 22, 1, st.frame, R_FRAME);
  blk(1, 22, 22, 1, st.frame, R_FRAME);
  blk(0, 1, 1, 21, st.frame, R_FRAME);
  blk(23, 1, 1, 21, st.frame, R_FRAME);
  blk(11, -1, 2, 1, st.ant, R_ANT);
  int look = 0;
  bool blink = false;
  if (s == AssistState::Thinking || s == AssistState::Checking || s == AssistState::Off) look = (int)lroundf((scanPos(t, 1800) - 0.5f) * 4);
  if (s == AssistState::Ready || s == AssistState::Activate) blink = t % 3200 < 160;
  for (int cx : { 4, 14 }) {
    if (blink) {
      blk(cx, 7, 6, 1, st.eye, R_EYE);
    } else {
      blk(cx, 4, 6, 6, st.eye, R_EYE);
      blk(cx + 2 + look, 6, 2, 2, st.pupil, R_PUPIL);
    }
  }
  if (s == AssistState::Speaking || s == AssistState::Listening) {
    int mh = s == AssistState::Speaking ? 1 + (int)lroundf(level() * 5) : 1;
    for (int j = 0; j < mh; j++) blk(6, 18 - mh / 2 + j, 12, 1, st.mouth[min(5, j)], R_MOUTH);
  } else if (s == AssistState::Thinking || s == AssistState::Checking || s == AssistState::Off) {
    blk(8, 18, 8, 1, st.mouth[5], R_MOUTH);
  } else if (s == AssistState::Error) {  // a frown
    blk(6, 18, 12, 1, st.mouth[0], R_MOUTH);
    blk(5, 19, 1, 1, st.mouth[0], R_MOUTH);
    blk(18, 19, 1, 1, st.mouth[0], R_MOUTH);
  } else {
    blk(6, 18, 12, 1, st.mouth[0], R_MOUTH);
    blk(5, 17, 1, 1, st.mouth[0], R_MOUTH);
    blk(18, 17, 1, 1, st.mouth[0], R_MOUTH);
  }
  if (s == AssistState::Listening) blk(20, 2, 2, 2, t % 800 < 400 ? st.rec : st.off, R_REC);
}

static void flatPaint(const BotStyle &, int x, int y, int w, int h, uint16_t c, int) { rect(x, y, w, h, c); }


// ---------------------------------------------------------------------------------------------------------------
// Tips and the guide

struct GuidePage {
  const char *k[4];     // category: en, tr, it, es
  const char *l[3][4];  // three phrases, each en, tr, it, es
};
static const GuidePage GUIDE[] = {
  { { "Radio", "Radyo", "Radio", "Radio" },
    { { "Play the radio", "Radyoyu aç", "Metti la radio", "Pon la radio" },
      { "Play jazz radio", "Caz radyosu aç", "Metti radio jazz", "Pon radio jazz" },
      { "Stop the radio", "Radyoyu kapat", "Spegni la radio", "Apaga la radio" } } },
  { { "Volume", "Ses", "Volume", "Volumen" },
    { { "Volume to 30", "Sesi 30 yap", "Volume al 30", "Volumen al 30" },
      { "Turn it up a bit", "Sesi biraz aç", "Alza un po' il volume", "Sube un poco el volumen" },
      { "What's the volume?", "Ses kaç?", "A che volume sei?", "¿Qué volumen hay?" } } },
  { { "Alarm", "Alarm", "Sveglia", "Alarma" },
    { { "Wake me at 7:30", "Beni 7:30'da uyandır", "Svegliami alle 7:30", "Despiértame a las 7:30" },
      { "Turn off the alarm", "Alarmı kapat", "Spegni la sveglia", "Apaga la alarma" },
      { "5 minute timer", "5 dakikalık zamanlayıcı", "Timer di 5 minuti", "Timer de 5 minutos" } } },
  { { "Look", "Görünüm", "Aspetto", "Aspecto" },
    { { "Switch to Amiga theme", "Amiga temasına geç", "Passa al tema Amiga", "Pon el tema Amiga" },
      { "Show me the weather", "Hava durumunu göster", "Fammi vedere il meteo", "Enséñame el tiempo" },
      { "Show the aquarium", "Akvaryumu göster", "Metti l'acquario", "Pon el acuario" } } },
  { { "Questions", "Sorular", "Domande", "Preguntas" },
    { { "Weather tomorrow?", "Yarın hava nasıl?", "Che tempo fa domani?", "¿Lloverá mañana?" },
      { "Tell me a joke", "Bir fıkra anlat", "Raccontami una barzelletta", "Cuéntame un chiste" },
      { "What's 12 times 7?", "12 kere 7 kaç?", "Quanto fa 12 per 7?", "¿Cuánto es 12 por 7?" } } },
};
static const int GUIDE_N = sizeof(GUIDE) / sizeof(GUIDE[0]);
// short enough for every theme's foot line (20 characters)
static const char *const TIPS[][4] = {
  { "Play jazz radio", "Caz radyosu aç", "Metti radio jazz", "Pon radio jazz" },
  { "5 minute timer", "5 dakika sayaç", "Timer di 5 minuti", "Timer de 5 minutos" },
  { "Volume to 30", "Sesi 30 yap", "Volume al 30", "Volumen al 30" },
  { "Switch to Amiga", "Amiga temasına geç", "Passa al tema Amiga", "Pon el tema Amiga" },
  { "Wake me at 7", "Beni 7'de uyandır", "Svegliami alle 7", "Despiértame a las 7" },
  { "Weather tomorrow?", "Yarın hava nasıl?", "Che tempo fa domani?", "¿Lloverá mañana?" },
};

static bool guide_open = false;
static int guide_page = 0;
static uint32_t guide_ms = 0;  // last touch in the guide

static const char *K(const char *const v[4]) { return L(v[0], v[1], v[2], v[3]); }
static String tip(uint32_t t)
{
  const char *const *v = TIPS[(t / 4000) % (sizeof(TIPS) / sizeof(TIPS[0]))];
  return String("\"") + L(v[0], v[1], v[2], v[3]) + "\"";
}
static String phrase(int i) { return String("\"") + K(GUIDE[guide_page].l[i]) + "\""; }
static const char *TRY() { return L("Try:", "Dene:", "Prova:", "Prueba:"); }
static const char *TURN() { return L("tap the sides to turn", "çevirmek için kenarlara dokun", "tocca i lati per sfogliare", "toca los lados para pasar"); }

static bool showsKey(AssistState s) { return s == AssistState::Ready; }

bool AssistantFace_Tap(int x, int y)
{
  bool key = x >= 576 && y >= 124;
  if (guide_open) {
    guide_ms = millis();
    if (key) guide_open = false;
    else guide_page = (guide_page + (x < 320 ? GUIDE_N - 1 : 1)) % GUIDE_N;
    return true;
  }
  if (key && showsKey(Assistant_State())) {
    guide_open = true;
    guide_page = 0;
    guide_ms = millis();
    return true;
  }
  return false;
}

void AssistantFace_Close() { guide_open = false; }

// ---------------------------------------------------------------------------------------------------------------
// VFD

static void vfdKey(bool on)
{
  const int x = 598, y = 140;
  uint16_t c = on ? K_HI : LIT;
  rect(x - 1, y - 1, 34, 28, on ? K_GLOW : HALO);
  rect(x, y, 32, 26, BG);
  rect(x, y, 32, 2, c);
  rect(x, y + 24, 32, 2, c);
  rect(x, y, 2, 26, c);
  rect(x + 30, y, 2, 26, c);
  rect(x + 14, y + 6, 4, 3, c);  // a lower-case i: the dot-matrix font has capitals only
  rect(x + 14, y + 11, 4, 9, c);
}

static void vfdGuide()
{
  clear(BG);
  const Ink red = { K_HI, K_GLOW, NONE };
  int x = 10;
  for (int i = 0; i < GUIDE_N; i++) {
    const char *k = K(GUIDE[i].k);
    int e = text(k, x, 10, 2, 2, i == guide_page ? red : DIM_INK);
    if (i == guide_page) rect(x, 28, e - x, 2, K_HI);
    x = e + 22;
  }
  for (int i = 0; i < 3; i++) {
    text(">", 14, 44 + i * 32, 3, 2, red);
    text(phrase(i).c_str(), 40, 44 + i * 32, 3, 2, Ink{ LIT, HALO, NONE });
  }
  text((String("< ") + TURN() + " >").c_str(), 10, 152, 2, 2, DIM_INK);
  vfdKey(true);
}

static void drawVfd(AssistState s, uint32_t t, const char *hhmm, bool use_bot)
{
  if (guide_open) return vfdGuide();
  clear(BG);
  Box va = { 10, 8, 206, 156 };
  if (!use_bot) {
    Look lk;
    lk.glow = true;
    kitt(va, s, t, lk);
  } else {
    const int p = 6;
    for (int y = va.y; y < va.y + va.h - 4; y += p)
      for (int x = va.x + 1; x < va.x + va.w - 4; x += p) rect(x, y, 4, 4, GHOST);
    BotStyle st = { p, p, LIT, 0, LIT, BG, { K_HI, K_HI, LIT, LIT, LIT, LIT }, K_HI, K_HI, GHOST, false,
                    [](const BotStyle &, int x, int y, int w, int h, uint16_t c, int) {
                      uint16_t halo = c == K_HI ? K_GLOW : c == BG || c == GHOST ? NONE : HALO;
                      for (int j = 0; j < h; j += 6)
                        for (int i = 0; i < w; i += 6) {
                          if (halo != NONE) rect(x + i - 1, y + j - 1, 6, 6, halo);
                          rect(x + i, y + j, 4, 4, c == BG ? GHOST : c);
                        }
                    } };
    bot(va, s, t, st);
  }
  const int X = 236;
  Content c = content(21);
  int x = text(L("ASSISTANT ", "ASİSTAN ", "ASSISTENTE ", "ASISTENTE "), X, 10, 2, 2, DIM_INK);
  const Ink red = { K_HI, K_GLOW, NONE };  // the highlights in KITT's red, not the theme's magenta
  text(c.label, x + 4, 10, 2, 2, red);
  text(hhmm, W - 10 - textWidth(hhmm, 2), 10, 2, 2, LIT_INK);
  if (c.code.length()) {
    text(line(c, 0).c_str(), X, 36, 2, 2, LIT_INK);
    text(line(c, 1).c_str(), X, 58, 2, 2, DIM_INK);
    seg(c.code.c_str(), X, 80, 38, 56, 7, 10, Ink{ K_HI, K_GLOW, GHOST });
  } else {
    Ink ghost = { GHOST, NONE, GHOST };
    static const char BLANK[] = "                     ";
    Ink ink = { LIT, HALO, NONE };
    for (int i = 0; i < PAGE_LINES; i++) {
      text(BLANK, X, 38 + i * 32, 3, 2, ghost);
      text(line(c, i).c_str(), X, 38 + i * 32, 3, 2, ink);
    }
    if (s == AssistState::Listening && (t / 500) % 2) rect(textWidth(line(c, 0).c_str(), 3) + X + 8, 38, 12, 21, K_HI);
  }
  if (showsKey(s) && !c.code.length()) {
    int e = text(TRY(), X, 152, 2, 2, DIM_INK);
    text(tip(t).c_str(), e + 12, 152, 2, 2, LIT_INK);
    vfdKey(false);
  } else {
    text(c.foot.c_str(), X, 152, 2, 2, DIM_INK);
  }
}

// ---------------------------------------------------------------------------------------------------------------
// C64-style: a BASIC screen (the theme draws the border)

static const uint16_t C_BLACK = rgb(0, 0, 0), C_WHITE = rgb(255, 255, 255), C_RED = rgb(136, 57, 50),
                      C_LRED = rgb(184, 105, 98), C_CYAN = rgb(112, 164, 178), C_BLUE = rgb(53, 40, 121),
                      C_YELLOW = rgb(184, 199, 111), C_GREY = rgb(108, 108, 108), C_LGREY = rgb(149, 149, 149),
                      C_LBLUE = rgb(108, 94, 181);

static void c64Key()  // a reversed key, as the C64 showed them
{
  rect(592, 134, 32, 24, C_LBLUE);
  text("i", 600, 138, 2, 2, Ink{ C_BLUE });
}

static void c64Guide(uint32_t t)
{
  clear(C_BLUE);
  setStyle({ &C64_FONT, false, false, false });
  const int X = 20;
  auto row = [&](const String &str, int r, uint16_t col) { return text(str.c_str(), X, 14 + r * 18, 2, 2, Ink{ col }); };
  row(L("WHAT YOU CAN SAY", "NE DİYEBİLİRSİN", "COSA PUOI DIRMI", "QUÉ PUEDES DECIR"), 0, C_LBLUE);
  String pg = String(K(GUIDE[guide_page].k)) + " " + (guide_page + 1) + "/" + GUIDE_N;
  text(pg.c_str(), W - 22 - textWidth(pg.c_str(), 2), 14, 2, 2, Ink{ C_YELLOW });
  row("LIST", 1, C_LBLUE);
  for (int i = 0; i < 3; i++) row(String((i + 1) * 10) + " " + phrase(i), 2 + i, C_WHITE);
  row("READY.", 6, C_LBLUE);
  int e = row(L("< > TURN", "< > ÇEVİR", "< > SFOGLIA", "< > PASAR"), 7, C_LBLUE);
  if ((t / 400) % 2 == 0) rect(e + 4, 14 + 7 * 18, 16, 16, C_LBLUE);
  c64Key();
}

static void drawC64(AssistState s, uint32_t t, const char *hhmm, bool use_bot)
{
  if (guide_open) return c64Guide(t);
  clear(C_BLUE);
  Box va = { 16, 14, 186, 144 };
  if (!use_bot) {
    Look lk;
    lk.snap = 2;
    kitt(va, s, t, lk);
  } else {
    rect(va.x + (va.w - 24 * 8) / 2 - 2, va.y + 6 + (va.h - 24 * 6) / 2 - 2, 24 * 8 + 4, 23 * 6 + 4, C_BLACK);  // outline
    BotStyle st = { 8, 6, C_LGREY, C_GREY, C_CYAN, C_BLACK, { C_LRED, C_RED, C_LRED, C_RED, C_LRED, C_RED }, C_YELLOW, C_LRED,
                    C_GREY, true, flatPaint };
    bot(va, s, t, st);
  }
  setStyle({ &C64_FONT, false, false, false });
  const int X = 218;
  Content c = content(25);
  auto row = [&](const String &str, int r, uint16_t col) { return text(str.c_str(), X, 14 + r * 18, 2, 2, Ink{ col }); };
  int tw = textWidth(hhmm, 2);
  text(L("**** ASSISTANT ****", "**** ASİSTAN ****", "**** ASSISTENTE ****", "**** ASISTENTE ****"), X, 14, 2, 2, Ink{ C_LBLUE });
  text(hhmm, W - 16 - tw, 14, 2, 2, Ink{ C_LBLUE });
  bool cur = (t / 400) % 2 == 0;
  auto cursor = [&](int x, int r) {
    if (cur) rect(x + 4, 14 + r * 18, 16, 16, C_LBLUE);
  };
  const char *cmd = s == AssistState::Listening ? "LISTEN \"MIC\",1"
                    : s == AssistState::Thinking ? nullptr
                    : s == AssistState::Speaking ? "RUN"
                    : s == AssistState::Error    ? "?ERROR"
                    : s == AssistState::Activate ? "LOAD \"LINK\",8"
                    : s == AssistState::Ready    ? "READY."
                                                 : "LOAD \"SERVER\",8";
  if (c.code.length()) {
    row(cmd, 2, C_LBLUE);
    row(line(c, 0), 3, C_WHITE);
    row(line(c, 1), 4, C_LBLUE);
    String code = c.code.substring(0, 3) + " " + c.code.substring(3);
    int e = text(code.c_str(), X, 102, 4, 4, Ink{ C_YELLOW });
    if (cur) rect(e + 8, 102, 32, 32, C_LBLUE);
    return;
  }
  if (s == AssistState::Thinking) {
    row(line(c, 0), 2, C_WHITE);
    row(line(c, 1), 3, C_WHITE);
    row(line(c, 2), 4, C_WHITE);
    row("SEARCHING FOR", 5, C_LBLUE);
    int e = row(L("THE ANSWER", "CEVAP", "LA RISPOSTA", "LA RESPUESTA"), 6, C_LBLUE);
    cursor(e, 6);
    return;
  }
  row(cmd, 2, C_LBLUE);
  row(line(c, 0), 3, C_WHITE);
  int e = row(line(c, 1), 4, s == AssistState::Error ? C_LRED : C_WHITE);
  row(line(c, 2), 5, s == AssistState::Error ? C_LRED : C_WHITE);
  if (s == AssistState::Speaking) row("READY.", 6, C_LBLUE);
  else if (s == AssistState::Listening || s == AssistState::Ready) cursor(e, 4);
  else row(c.foot, 6, C_LGREY);
  if (showsKey(s)) {
    row(L("TRY:", "DENE:", "PROVA:", "PRUEBA:"), 6, C_LBLUE);
    row(tip(t), 7, C_YELLOW);
    c64Key();
  }
}

// ---------------------------------------------------------------------------------------------------------------
// Amiga-style: a Workbench window, 12-bit colors

static uint16_t a12(int r, int g, int b) { return rgb(r * 17, g * 17, b * 17); }
static const uint16_t A_BG = rgb(0, 85, 170), A_DEEP = rgb(0, 68, 136), A_WHITE = rgb(255, 255, 255), A_BLACK = rgb(0, 0, 34),
                      A_OR = rgb(255, 136, 0);

static void bevel(int x, int y, int w, int h, bool inset)
{
  rect(x, y, w, 1, inset ? A_BLACK : A_WHITE);
  rect(x, y, 1, h, inset ? A_BLACK : A_WHITE);
  rect(x, y + h - 1, w, 1, inset ? A_WHITE : A_BLACK);
  rect(x + w - 1, y, 1, h, inset ? A_WHITE : A_BLACK);
}

static void amigaButton(int x, int y, int w, int h, const char *label, bool on)  // a Workbench gadget; pressed = inset
{
  rect(x, y, w, h, on ? A_OR : A_BG);
  bevel(x, y, w, h, on);
  text(label, x + (w - textWidth(label, 2)) / 2, y + (h - 16) / 2, 2, 2, Ink{ on ? A_BLACK : A_WHITE });
}

static void amigaGuide()
{
  clear(A_BG);
  setStyle({ &AMIGA_FONT, false, false, false });
  rect(0, 0, W, 22, A_WHITE);
  for (int y = 4; y < 19; y += 3) rect(280, y, 350, 1, A_BG);
  rect(4, 3, 18, 16, A_BG);
  rect(9, 8, 8, 6, A_WHITE);
  text(L("What you can say", "Ne diyebilirsin", "Cosa puoi dirmi", "Qué puedes decir"), 30, 3, 2, 2, Ink{ A_BLACK });
  int x = 8;
  for (int i = 0; i < GUIDE_N; i++) {
    const char *k = K(GUIDE[i].k);
    int w = textWidth(k, 2) + 12;
    amigaButton(x, 30, w, 26, k, i == guide_page);
    x += w + 4;
  }
  for (int i = 0; i < 3; i++) {
    rect(16, 74 + i * 26, 8, 8, A_OR);
    bevel(16, 74 + i * 26, 8, 8, false);
    text(phrase(i).c_str(), 36, 70 + i * 26, 2, 2, Ink{ A_BLACK });  // shadow
    text(phrase(i).c_str(), 34, 68 + i * 26, 2, 2, Ink{ A_WHITE });
  }
  amigaButton(556, 140, 76, 26, L("Close", "Kapat", "Esci", "Salir"), false);
  text(TURN(), 16, 150, 2, 2, Ink{ A_BLACK });
}

static void drawAmiga(AssistState s, uint32_t t, const char *hhmm, bool use_bot)
{
  if (guide_open) return amigaGuide();
  const uint16_t ORANGES[6] = { a12(15, 15, 6), a12(15, 13, 3), a12(15, 11, 1), a12(15, 9, 0), a12(15, 7, 0), a12(13, 5, 0) };
  clear(A_BG);
  setStyle({ &AMIGA_FONT, false, false, false });
  // window title bar: close gadget, title, drag stripes, depth gadgets
  rect(0, 0, W, 22, A_WHITE);
  for (int y = 4; y < 19; y += 3) rect(220, y, 340, 1, A_BG);
  rect(4, 3, 18, 16, A_BG);
  rect(9, 8, 8, 6, A_WHITE);
  text(L("ASSISTANT", "ASİSTAN", "ASSISTENTE", "ASISTENTE"), 30, 3, 2, 2, Ink{ A_BLACK });
  rect(566, 3, 30, 16, A_BG);
  rect(572, 6, 12, 8, A_WHITE);
  rect(602, 3, 34, 16, A_BG);
  rect(608, 6, 12, 8, A_BLACK);
  rect(614, 9, 14, 8, A_WHITE);
  Box va = { 12, 32, 196, 130 };
  bevel(va.x - 4, va.y - 4, va.w + 8, va.h + 8, true);
  if (!use_bot) {
    Look lk;
    lk.bevel = true;
    kitt(va, s, t, lk);
  } else {
    // a beveled metal head: 12-bit greys shaded top to bottom, lit from the top left, a drop shadow behind
    int ox = va.x + (va.w - 24 * 8) / 2, oy = va.y + 5 + (va.h - 24 * 5) / 2;
    rect(ox + 6, oy + 6, 24 * 8, 23 * 5, A_DEEP);
    BotStyle st = { 8, 5, A_BLACK, 0, A_OR, A_BLACK, { ORANGES[1], ORANGES[0], ORANGES[1], ORANGES[2], ORANGES[3], ORANGES[4] }, A_OR,
                    a12(15, 2, 0), a12(6, 6, 7), true,
                    [](const BotStyle &, int x, int y, int w, int h, uint16_t c, int role) {
                      if (role == R_FILL) {
                        for (int r = 0; r < h; r++) {
                          int v = constrain(12 - (r / 5 + 1) / 3, 5, 12);
                          rect(x, y + r, w, 1, a12(v, v, v + 1));
                        }
                        rect(x, y, w, 2, A_WHITE);
                        rect(x, y, 2, h, A_WHITE);
                        return;
                      }
                      rect(x, y, w, h, c);
                      if (role == R_EYE && h > 5) {
                        rect(x, y, w, 2, a12(15, 15, 6));
                        rect(x + 2, y + 2, 4, 4, A_WHITE);
                        rect(x, y + h - 2, w, 2, a12(13, 5, 0));
                      }
                      if (role == R_MOUTH) rect(x, y, w, 1, mix(c, A_WHITE, 0.4f));
                    } };
    bot(va, s, t, st);
  }
  const int X = 226;
  Content c = content(25);
  text(c.label, X + 2, 36, 2, 2, Ink{ A_BLACK });  // shadow
  text(c.label, X, 34, 2, 2, Ink{ A_OR });
  text(hhmm, W - 12 - textWidth(hhmm, 2), 34, 2, 2, Ink{ A_WHITE });
  if (c.code.length()) {
    text(line(c, 0).c_str(), X, 62, 2, 2, Ink{ A_WHITE });
    text(line(c, 1).c_str(), X, 84, 2, 2, Ink{ A_WHITE });
    String code = c.code.substring(0, 3) + " " + c.code.substring(3);
    int bw = 8 * 4 * 7 + 8;
    rect(X - 2, 108, bw, 40, A_DEEP);
    bevel(X - 2, 108, bw, 40, true);
    text(code.c_str(), X + 7, 116, 4, 4, Ink{ A_BLACK });
    text(code.c_str(), X + 4, 113, 4, 4, Ink{ A_WHITE });
    return;
  }
  for (int i = 0; i < PAGE_LINES; i++) text(line(c, i).c_str(), X, 64 + i * 24, 2, 2, Ink{ A_WHITE });
  if (showsKey(s)) {
    text(TRY(), X, 120, 2, 2, Ink{ A_BLACK });
    text(tip(t).c_str(), X, 144, 2, 2, Ink{ A_BLACK });
    amigaButton(596, 140, 36, 26, "i", false);
  } else {
    text(c.foot.c_str(), X, 144, 2, 2, Ink{ A_BLACK });
  }
}

// ---------------------------------------------------------------------------------------------------------------
// 2600-style: chunky playfield, a color per scanline

static const uint16_t T_PF = rgb(24, 26, 80), T_WHITE = rgb(236, 236, 236), T_DIM = rgb(160, 160, 200),
                      T_OR = rgb(252, 188, 116), T_GREEN = rgb(92, 186, 92);

static const uint16_t T_PFC[4] = { rgb(184, 60, 60), rgb(212, 92, 92), rgb(252, 156, 92), rgb(252, 188, 116) };

static void atariKey(bool on)  // a chunky block with an i cut out
{
  rect(596, 138, 32, 24, on ? T_OR : T_PF);
  uint16_t c = on ? 0 : T_WHITE;
  rect(608, 142, 8, 4, c);
  rect(608, 148, 8, 10, c);
}

static void atariGuide()
{
  clear(0);
  for (int i = 0; i < 4; i++) {
    rect(0, i * 2, W, 2, T_PFC[i]);
    rect(0, H - 2 - i * 2, W, 2, T_PFC[i]);
  }
  setStyle({ &VFD_FONT, false, false, false });
  text(K(GUIDE[guide_page].k), 16, 16, 3, 3, Ink{ T_OR });
  for (int i = 0; i < GUIDE_N; i++) rect(W - 30 - (GUIDE_N - i) * 22, 20, 16, 14, i == guide_page ? T_GREEN : T_PF);  // the page, as score blocks
  static const uint16_t BANDS[3] = { rgb(252, 252, 104), rgb(252, 156, 92), rgb(212, 92, 92) };
  for (int i = 0; i < 3; i++) text(phrase(i).c_str(), 16, 52 + i * 28, 3, 3, Ink{ BANDS[i] });
  text(L("< tap the sides >", "< kenarlara dokun >", "< tocca i lati >", "< toca los lados >"), 16, 144, 2, 2, Ink{ T_DIM });
  atariKey(true);
}

static void drawAtari(AssistState s, uint32_t t, const char *hhmm, bool use_bot)
{
  if (guide_open) return atariGuide();
  clear(0);
  const uint16_t *PF = T_PFC;
  for (int i = 0; i < 4; i++) {
    rect(0, i * 2, W, 2, PF[i]);
    rect(0, H - 2 - i * 2, W, 2, PF[i]);
  }
  Box va = { 12, 14, 200, 144 };
  if (!use_bot) {
    Look lk;
    lk.snap = 4;
    lk.scan = true;
    kitt(va, s, t, lk);
  } else {
    BotStyle st = { 8, 6, T_OR, 0, T_WHITE, T_PF,
                    { rgb(252, 252, 104), rgb(252, 188, 116), rgb(252, 156, 92), rgb(232, 124, 92), rgb(212, 92, 92), rgb(184, 60, 60) },
                    T_GREEN, rgb(212, 92, 92), T_PF, false, flatPaint };
    bot(va, s, t, st);
  }
  setStyle({ &VFD_FONT, false, false, false });
  const int X = 236;
  Content c = content(21);
  text(c.label, X, 16, 3, 3, Ink{ T_OR });
  text(hhmm, W - 14 - textWidth(hhmm, 3), 16, 3, 3, Ink{ T_GREEN });
  if (c.code.length()) {
    text(line(c, 0).c_str(), X, 50, 2, 2, Ink{ T_WHITE });
    text(line(c, 1).c_str(), X, 70, 2, 2, Ink{ T_DIM });
    String code = c.code.substring(0, 3) + " " + c.code.substring(3);
    text(code.c_str(), X, 96, 8, 7, Ink{ T_OR });
    return;
  }
  text(line(c, 0).c_str(), X, 54, 3, 3, Ink{ T_WHITE });
  for (int i = 1; i < PAGE_LINES; i++) text(line(c, i).c_str(), X, 54 + i * 28, 3, 3, Ink{ s == AssistState::Error ? rgb(212, 92, 92) : T_WHITE });
  if (showsKey(s)) {
    text(tip(t).c_str(), X, 144, 2, 2, Ink{ T_GREEN });
    atariKey(false);
  } else {
    text(c.foot.c_str(), X, 144, 2, 2, Ink{ T_DIM });
  }
}

// ---------------------------------------------------------------------------------------------------------------

void AssistantFace_Draw(const char *hhmm)
{
  Style saved = style();
  AssistState s = Assistant_State();
  uint32_t t = millis();
  bool use_bot = settings::assistBot();
  // the guide is for the ready screen: talking (a hold works from the guide too) or 30 s untouched close it
  if (guide_open && (s != AssistState::Ready || millis() - guide_ms > 30000)) guide_open = false;
  noClip();
  switch (theme::current()) {
    case theme::C64: drawC64(s, t, hhmm, use_bot); break;
    case theme::AMIGA: drawAmiga(s, t, hhmm, use_bot); break;
    case theme::ATARI: drawAtari(s, t, hhmm, use_bot); break;
    default: drawVfd(s, t, hhmm, use_bot); break;
  }
  setStyle(saved);
}

#endif
