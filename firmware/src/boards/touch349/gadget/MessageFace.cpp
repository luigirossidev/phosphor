#ifdef BOARD_TOUCH349

#include "MessageFace.h"
#include "Px.h"
#include "Settings.h"
#include "Theme.h"
#include "ThemeFonts.h"
#include "Vfd.h"

using namespace vfd;
using px::rgb;

// ---------------------------------------------------------------------------------------------------------------
// Fitting the text

static constexpr int MAX_LINES = 6;

// Word wrap to lines of at most max_chars glyphs; a word longer than a line is cut. Returns how many lines it takes,
// up to max_lines + 1 (one more than fits means it does not fit).
static int wrap(const String &s, int max_chars, String *lines, int max_lines)
{
  int n = 0;
  String line, word;
  auto push = [&](const String &l) {
    if (n <= max_lines) lines[n] = l;
    n++;
  };
  auto flushWord = [&]() {
    if (!word.length()) return;
    String cand = line.length() ? line + " " + word : word;
    if (glyphCount(cand.c_str()) <= max_chars || !line.length()) {
      line = cand;
    } else {
      push(line);
      line = word;
    }
    while (glyphCount(line.c_str()) > max_chars) {  // a word longer than a line
      const char *p = line.c_str();
      int bytes = 0;
      for (int g = 0; g < max_chars && p[bytes]; g++) {
        bytes++;
        while ((p[bytes] & 0xC0) == 0x80) bytes++;
      }
      push(line.substring(0, bytes));
      line = line.substring(bytes);
    }
    word = "";
  };
  for (unsigned i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == ' ' || c == '\n' || c == '\t' || c == '\r') flushWord();
    else word += c;
  }
  flushWord();
  if (line.length()) push(line);
  return min(n, max_lines + 1);
}

struct Size {
  int p, lines;  // font pixel size, lines allowed
};
struct Fitted {
  int p = 2, n = 0;
  String lines[MAX_LINES + 1];
};

// The biggest size of sizes[] the text fits in, width px wide in the current font. If none, the last size with what
// fits, the last line ending in "...".
static Fitted fit(const String &s, const Size *sizes, int k, int width)
{
  Fitted f;
  int adv = style().font->adv;
  for (int i = 0; i < k; i++) {
    f.p = sizes[i].p;
    int chars = (width + f.p) / (adv * f.p);
    f.n = wrap(s, chars, f.lines, sizes[i].lines);
    if (f.n <= sizes[i].lines) return f;
    if (i == k - 1) {
      f.n = sizes[i].lines;
      String &last = f.lines[f.n - 1];
      while (last.length() && glyphCount(last.c_str()) > chars - 3) last.remove(last.length() - 1);
      last.trim();
      last += "...";
    }
  }
  return f;
}

static const char *untitled() { return L("Message", "Mesaj", "Messaggio", "Mensaje"); }

// ---------------------------------------------------------------------------------------------------------------
// VFD: a departure board. The envelope blinks, the title in the accent color, the time; the text on a grid of
// unlit cells.

static const char *const ENVELOPE[] = { "#########", "##.....##", "#.#...#.#", "#..#.#..#", "#...#...#", "#.......#", "#########" };

static void drawVfd(const String &title, const String &msg, const char *hhmm, uint32_t t)
{
  setStyle(Style());
  clear(BG);
  bool on = (t / 600) % 2 == 0;
  for (int j = 0; j < 7; j++)
    for (int i = 0; i < 9; i++) {
      bool lit = ENVELOPE[j][i] == '#';
      int x = 10 + i * 3, y = 8 + j * 3;
      if (lit && on) rect(x - 1, y - 1, 3, 3, HOTH);
      rect(x, y, 2, 2, lit ? (on ? HOT : DIM) : GHOST);
    }
  if (title.length()) text(title.c_str(), 46, 8, 3, 2, HOT_INK);
  else text(untitled(), 46, 8, 3, 2, DIM_INK);
  text(hhmm, W - 10 - textWidth(hhmm, 3), 8, 3, 2, LIT_INK);
  rect(10, 34, W - 20, 1, HALO);

  static const Size SIZES[] = { { 4, 2 }, { 3, 3 }, { 2, 5 } };
  Fitted f = fit(msg, SIZES, 3, W - 20);
  int p = f.p, lh = 7 * p + (p > 2 ? 9 : 6), cols = (W - 20 + p) / (6 * p);
  int rows = (H - 46) / lh, y0 = 44 + (H - 44 - rows * lh) / 2;
  for (int r = 0; r < rows; r++)  // the unlit cells: 5 x 7 dots each
    for (int c = 0; c < cols; c++)
      for (int j = 0; j < 7; j++)
        for (int i = 0; i < 5; i++) rect(10 + c * 6 * p + i * p, y0 + r * lh + j * p, p - 1, p - 1, GHOST);
  int top = max(0, (rows - f.n) / 2);
  for (int i = 0; i < f.n; i++) text(f.lines[i].c_str(), 10, y0 + (top + i) * lh, p, p - 1, Ink{ LIT, HALO, GHOST });
}

// ---------------------------------------------------------------------------------------------------------------
// C64-style: loading from tape. The border flashes in raster bars; FOUND and the title, then the text.

static const uint16_t C_BLUE = rgb(53, 40, 121), C_WHITE = rgb(255, 255, 255), C_LBLUE = rgb(108, 94, 181);
static const uint16_t C_BARS[] = { rgb(136, 57, 50), rgb(112, 164, 178), rgb(111, 61, 134), rgb(88, 141, 67), rgb(53, 40, 121),
                                   rgb(184, 199, 111), rgb(111, 79, 37), rgb(154, 210, 132), rgb(108, 94, 181), rgb(154, 103, 89) };

static void drawC64(const String &title, const String &msg, uint32_t t)
{
  const int nb = sizeof(C_BARS) / sizeof(C_BARS[0]);
  uint32_t seed = t / 60;
  for (int y = 0, k = 0; y < H; k++) {
    int h = 3 + (seed * 7 + k * 13) % 9;
    rect(0, y, W, h, C_BARS[(seed + k * 3) % nb]);
    y += h;
  }
  rect(24, 16, W - 48, H - 32, C_BLUE);
  setStyle({ &C64_FONT, false, false, false });
  const int X = 40;
  int row = 0;
  if (title.length()) {
    text((String("FOUND ") + title).c_str(), X, 24, 2, 2, Ink{ C_LBLUE });
    row = 2;
  }
  const Size sizes[] = { { 2, title.length() ? 4 : 6 } };
  Fitted f = fit(msg, sizes, 1, W - 2 * X);
  for (int i = 0; i < f.n; i++) text(f.lines[i].c_str(), X, 24 + (row + i) * 18, 2, 2, Ink{ C_WHITE });
}

// ---------------------------------------------------------------------------------------------------------------
// Amiga-style: a System Request over the Workbench. The title in the window's bar, the text, the time and OK.

static const uint16_t A_BG = rgb(0, 85, 170), A_DEEP = rgb(0, 68, 136), A_WHITE = rgb(255, 255, 255), A_BLACK = rgb(0, 0, 34);

static void bevel(int x, int y, int w, int h, bool inset)
{
  rect(x, y, w, 1, inset ? A_BLACK : A_WHITE);
  rect(x, y, 1, h, inset ? A_BLACK : A_WHITE);
  rect(x, y + h - 1, w, 1, inset ? A_WHITE : A_BLACK);
  rect(x + w - 1, y, 1, h, inset ? A_WHITE : A_BLACK);
}

static void drawAmiga(const String &title, const String &msg, const char *hhmm)
{
  setStyle({ &AMIGA_FONT, false, false, false });
  clear(A_BG);
  rect(0, 0, W, 12, A_WHITE);  // the screen's title bar behind
  text("Phosphor", 6, 2, 1, 1, Ink{ A_BLACK });
  const int x = 16, y = 18, w = W - 32, h = H - 26;
  rect(x + 6, y + 6, w, h, A_DEEP);  // drop shadow
  rect(x, y, w, h, A_BG);
  bevel(x, y, w, h, false);
  rect(x + 2, y + 2, w - 4, 20, A_WHITE);
  const char *name = title.length() ? title.c_str() : untitled();
  int tw = textWidth(name, 2);
  for (int yy = y + 6; yy < y + 20; yy += 3) rect(x + 54 + tw, yy, w - 80 - tw, 1, A_BG);  // drag stripes
  rect(x + 6, y + 5, 16, 14, A_BG);  // close gadget
  rect(x + 11, y + 9, 6, 6, A_WHITE);
  text(name, x + 30, y + 4, 2, 2, Ink{ A_BLACK });

  static const Size SIZES[] = { { 2, 4 } };
  Fitted f = fit(msg, SIZES, 1, w - 36);
  const int body = y + 30, body_h = h - 30 - 38, lh = 22;
  int ty = body + (body_h - f.n * lh) / 2;
  for (int i = 0; i < f.n; i++) {
    text(f.lines[i].c_str(), x + 20, ty + i * lh + 2, 2, 2, Ink{ A_BLACK });  // shadow
    text(f.lines[i].c_str(), x + 18, ty + i * lh, 2, 2, Ink{ A_WHITE });
  }
  const int bw = 76, bx = x + w - bw - 12, by = y + h - 34;
  bevel(bx, by, bw, 26, false);
  text("OK", bx + (bw - textWidth("OK", 2)) / 2, by + 5, 2, 2, Ink{ A_WHITE });
  text(hhmm, x + 18, by + 5, 2, 2, Ink{ A_BLACK });
}

// ---------------------------------------------------------------------------------------------------------------
// 2600-style: the cartridge screen. Playfield stripes, the title big, every line of the text in its own color band.

static const uint16_t T_OR = rgb(252, 188, 116), T_GREEN = rgb(92, 186, 92);
static const uint16_t T_PFC[4] = { rgb(184, 60, 60), rgb(212, 92, 92), rgb(252, 156, 92), rgb(252, 188, 116) };
static const uint16_t T_BANDS[6] = { rgb(252, 252, 104), rgb(252, 188, 116), rgb(252, 156, 92), rgb(232, 124, 92), rgb(212, 92, 92),
                                     rgb(184, 60, 60) };

static void drawAtari(const String &title, const String &msg, const char *hhmm)
{
  clear(0);
  for (int i = 0; i < 4; i++) {
    rect(0, i * 2, W, 2, T_PFC[i]);
    rect(0, H - 2 - i * 2, W, 2, T_PFC[i]);
  }
  setStyle({ &VFD_FONT, false, false, false });
  int y = 18;
  if (title.length()) {
    text(title.c_str(), 16, y, 4, 4, Ink{ T_OR });
    text(hhmm, W - 16 - textWidth(hhmm, 3), y + 4, 3, 3, Ink{ T_GREEN });
    y += 44;
  }
  static const Size WITH[] = { { 4, 2 }, { 3, 3 }, { 2, 4 } }, WITHOUT[] = { { 4, 3 }, { 3, 4 }, { 2, 6 } };
  Fitted f = fit(msg, title.length() ? WITH : WITHOUT, 3, W - 32);
  int lh = 7 * f.p + (f.p > 2 ? 8 : 6);
  for (int i = 0; i < f.n; i++) text(f.lines[i].c_str(), 16, y + i * lh, f.p, f.p, Ink{ T_BANDS[(i * 2) % 6] });
}

// ---------------------------------------------------------------------------------------------------------------

void MessageFace_Draw(const String &title, const String &msg, const char *hhmm)
{
  Style saved = style();
  noClip();
  uint32_t t = millis();
  switch (theme::current()) {
    case theme::C64: drawC64(title, msg, t); break;
    case theme::AMIGA: drawAmiga(title, msg, hhmm); break;
    case theme::ATARI: drawAtari(title, msg, hhmm); break;
    default: drawVfd(title, msg, hhmm, t); break;
  }
  setStyle(saved);
}

uint32_t MessageFace_FrameMs()
{
  switch (theme::current()) {
    case theme::C64: return 60;  // the raster bars
    case theme::AMIGA:
    case theme::ATARI: return 1000;  // the time
    default: return 300;  // the envelope
  }
}

bool MessageFace_OwnBorder() { return theme::current() == theme::C64; }

#endif
