#ifdef BOARD_TOUCH349

#include "GameSetteMezzo.h"
#include <esp_random.h>
#include "../../../core/Board.h"
#include "../../../core/state.h"
#include "Motion.h"
#include "Radio.h"
#include "RetroScene.h"
#include "Settings.h"
#include "Sfx.h"
#include "Theme.h"
#include "Vfd.h"

using namespace vfd;

// Sette e mezzo with Neapolitan cards against the same cartoon dealer as the 21 (GameBlackjack.cpp, which this file
// started as): a match of 10 hands, the side that wins more hands wins the match. No money, no bets. One 40-card deck
// (coppe, denari, spade, bastoni; 1 to 7 count their value, fante, cavallo and re count a half), reshuffled when fewer
// than 10 cards are left. The re di denari is the matta: it counts whatever gives the hand its best total. One card each,
// the dealer's face down; you draw until you stand or pass 7½, then the dealer turns his card and draws while he is under
// 5. A tie goes to the dealer (the house rule of the real game). Sette e mezzo reale (7½ with two cards: a 7 and a
// figure, or the matta with either) beats any other 7½. Totals are kept in half points: 15 = 7½.
// The match lives in RAM: leave the app and come back, it carries on (a finished one starts over).
// CARTA / STO: the buttons on the right, under the score and one pip per hand. Knocks on the table work as in the 21:
// on your turn one knock is STO and two quick knocks (within 600 ms) are CARTA; between hands a knock deals.
// After each hand a sound clip, when the asset pack has it (tools/sfx.py, assets/local/): sfx_laugh when the dealer
// wins, sfx_woohoo when he loses. Without them the 21's beeps and jingles.
// The dealer is the 21's character, holding Neapolitan cards (assets dealer7_<pose>_<theme>, made from the 21's sprites
// by design/retro-proto/dealer7.py); without them the 21's sprites, then a placeholder, are drawn.

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------------------------------------------------

enum class Ph : uint8_t { Start, Deal, Player, Dealer, Result, Over };
enum class Out : uint8_t { None, Win, Lose, Tie, Reale, Bust, DealerBust, DealerReale };
enum Pose : uint8_t { P_IDLE, P_BLINK, P_TALK, P_SMUG, P_SAD, P_SHOCK, POSES };
enum Ev : uint8_t { EV_START, EV_DEAL, EV_HIT, EV_PBUST, EV_DBUST, EV_PREALE, EV_TIE, EV_DWIN, EV_PWIN, EV_DREALE, EV_IDLE, EV_POKE, EV_SHUFFLE,
                    EV_MWIN, EV_MLOSE, EV_MDRAW, EV_MATTA, EV_COUNT };

constexpr int HANDS = 10;                       // hands in a match
constexpr int DLR_W = 150;                      // the dealer character
constexpr int CW = 60, CH = 70;                 // a card
constexpr int ROW_D = 7, ROW_P = 94;            // dealer row, player row (y)
constexpr int HAND_X = 206, HAND_W = 300;       // the cards of a hand
constexpr int TOT_X = 154;                      // hand total, left of the cards
constexpr int SIDE_X = 514, SIDE_W = 118;       // score, pips and the button column
constexpr int PIP_Y = 48, PIP = 9, PIP_PITCH = 11;
constexpr int BTN_Y0 = 64, BTN_H = 48, BTN_PITCH = 54;
constexpr int MAX_CARDS = 14;                   // 12 figures and the matta still do not pass 7½
constexpr int DECK = 40;
constexpr int LIMIT = 15;                       // 7½ in half points
constexpr int BANK_STANDS = 10;                 // the dealer stands on 5 or more
constexpr int RESHUFFLE = 10;                   // a new deck when fewer cards than this are left
constexpr int MATTA = 1 * 10 + 9;               // re di denari
constexpr uint32_t BUBBLE_MS = 2000;
constexpr uint32_t DEAL_GAP = 260;              // between the cards of the deal
constexpr uint32_t SLIDE_MS = 200;
constexpr uint32_t OVER_MS = 2200;              // the last hand's result shows this long before the match result

struct Hand {
  int c[MAX_CARDS];
  uint32_t born[MAX_CARDS];  // millis() at which the card starts sliding in
  int n = 0;
};

Ph ph = Ph::Start;
Out out = Out::None;
int deck[DECK];
int deck_pos = DECK;  // all used: the first deal shuffles
Hand pl, dl;
bool hole_up = false;  // the dealer's second card is face up
uint32_t phase_ms = 0, lock_until = 0, last_input_ms = 0, dealer_next_ms = 0, result_ms = 0;

// the match
int8_t res[HANDS];  // per hand: 1 you won, -1 the dealer won (ties included)
int hands_done = 0, p_wins = 0, d_wins = 0;

// input
bool touching = false;
uint32_t last_down_ms = 0, last_up_ms = 0;
constexpr uint32_t KNOCK_PAIR_MS = 600;   // the second knock of a pair lands within this of the first
constexpr uint32_t KNOCK_TOUCH_MS = 140;  // the touch driver reports a finger up to ~140 ms after the knock it makes
uint32_t knock_t[2] = { 0, 0 };           // the knocks heard so far: one, or a pair
int knock_n = 0;
uint32_t missed_ms = 0;                   // the last knock that came too early, 0 = none: see the tick

// the dealer
char bubble[96] = "";
uint32_t bubble_until = 0, blink_at = 0, nudge_ms = 0;
int8_t react = -1;  // the pose held while the bubble shows, -1 = just talk
int last_line[EV_COUNT];

// win jingle: Radio_Beep plays one tone at a time, so the notes are fed from tick
int jingle_hz[8], jingle_ms[8], jingle_n = 0, jingle_i = 0;
uint32_t jingle_next = 0;

void newMatch()
{
  hands_done = p_wins = d_wins = 0;
  for (int i = 0; i < HANDS; i++) res[i] = 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// Cards and hands
// ---------------------------------------------------------------------------------------------------------------------

// A card is 0..39: suit = c / 10 (0 coppe, 1 denari, 2 spade, 3 bastoni), rank = c % 10 (0..6 = 1..7, 7 fante, 8 cavallo,
// 9 re).
int suitOf(int c) { return c / 10; }
int rankOf(int c) { return c % 10; }
int halfValue(int c) { return rankOf(c) <= 6 ? (rankOf(c) + 1) * 2 : 1; }

void shuffle()
{
  for (int i = 0; i < DECK; i++) deck[i] = i;
  for (int i = DECK - 1; i > 0; i--) {  // Fisher-Yates
    int j = (int)(esp_random() % (uint32_t)(i + 1));
    int t = deck[i];
    deck[i] = deck[j];
    deck[j] = t;
  }
  deck_pos = 0;
}

// Best total of the first n cards in half points: the matta takes whichever value (a half or 1..7) gives the highest
// total not over 7½.
int total(const Hand &h, int n)
{
  int sum = 0;
  bool matta = false;
  for (int i = 0; i < n && i < h.n; i++) {
    if (h.c[i] == MATTA) matta = true;
    else sum += halfValue(h.c[i]);
  }
  if (!matta) return sum;
  int best = sum + 1;  // as a half: busts only if the rest already did
  for (int v = 2; v <= 14; v += 2) {
    if (sum + v <= LIMIT) best = max(best, sum + v);
  }
  return best;
}

// Sette e mezzo reale: two cards, a 7 (or the matta) and a figure (or the matta).
bool reale(const Hand &h)
{
  if (h.n != 2 || total(h, 2) != LIMIT) return false;
  auto seven = [](int c) { return c == MATTA || rankOf(c) == 6; };
  auto figure = [](int c) { return c == MATTA || rankOf(c) >= 7; };
  return (seven(h.c[0]) && figure(h.c[1])) || (seven(h.c[1]) && figure(h.c[0]));
}

// A total as text: "5", "5½", "½".
void totalText(int t, char *b, size_t n)
{
  if (t / 2 == 0 && t % 2) snprintf(b, n, "½");
  else snprintf(b, n, "%d%s", t / 2, t % 2 ? "½" : "");
}

void addCard(Hand &h, uint32_t when)
{
  if (h.n >= MAX_CARDS) return;
  if (deck_pos >= DECK) shuffle();
  h.c[h.n] = deck[deck_pos++];
  h.born[h.n] = when;
  h.n++;
}

// ---------------------------------------------------------------------------------------------------------------------
// The dealer talks
// ---------------------------------------------------------------------------------------------------------------------

struct Line {
  const char *en, *tr, *it, *es;
};

const Line LINES_START[] = { { "Ten hands. Seven and a half, not a hair more.", "On el. Yedi buçuk, fazlası yok.", "Dieci mani. Sette e mezzo, non di più.", "Diez manos. Siete y medio, ni uno más." },
                             { "Neapolitan cards. Now it's serious.", "Napoli kartları. Artık ciddiyiz.", "Carte napoletane. Si fa sul serio.", "Cartas napolitanas. Va en serio." } };
const Line LINES_DEAL[] = { { "One each. No tricks.", "Birer tane. Hile yok.", "Una a testa. Niente trucchi.", "Una por cabeza. Sin trucos." },
                            { "Let's see what luck brings.", "Bakalım şans ne getirecek.", "Vediamo che dice la sorte.", "A ver qué dice la suerte." },
                            { "Shuffled by hand. Mine.", "Elle karıştırdım. Hem de benim elimle.", "Mescolate a mano. La mia.", "Barajadas a mano. La mía." } };
const Line LINES_HIT[] = { { "Another one? Brave.", "Bir tane daha mı? Cesursun.", "Un'altra? Coraggioso.", "¿Otra? Valiente." },
                           { "Greedy. I like it.", "Açgözlü. Hoşuma gitti.", "Ingordo. Mi piace.", "Codicioso. Me gusta." },
                           { "Knock knock. Who's there? A card.", "Tık tık. Kim o? Kart.", "Toc toc. Chi è? Una carta.", "Toc toc. ¿Quién es? Una carta." } };
const Line LINES_PBUST[] = { { "Busted! Delicious.", "Patladın! Nefis.", "Sballato! Delizioso.", "¡Te pasaste! Delicioso." }, { "The house thanks you.", "Kasa teşekkür eder.", "Il banco ringrazia.", "La banca lo agradece." } };
const Line LINES_DBUST[] = { { "Oh no... I busted.", "Olamaz... patladım.", "Mannaggia... ho sballato.", "Oh no... me pasé." }, { "That was not in the plan.", "Bu planda yoktu.", "Questo non era previsto.", "Esto no estaba previsto." } };
const Line LINES_PREALE[] = { { "Royal seven and a half?! Who tipped you?", "Kraliyet yedi buçuk?! Kim söyledi sana?", "Sette e mezzo reale?! Chi ti ha aiutato?", "¡¿Siete y medio real?! ¿Quién te ayudó?" },
                              { "Okay, okay. Take it.", "Tamam tamam. Al götür.", "Va bene, va bene. Prendi.", "Vale, vale. Toma." } };
const Line LINES_TIE[] = { { "A tie? A tie means mine.", "Berabere mi? Berabere benimdir.", "Pari? Pari vuol dire mio.", "¿Empate? Empate es mío." },
                           { "Tie goes to the house. Rules.", "Beraberlik kasanın. Kural bu.", "Pari, vince il banco. Regole.", "Empate, gana la banca. Reglas." } };
const Line LINES_DWIN[] = { { "The house always wins.", "Kasa her zaman kazanır.", "Il banco vince sempre.", "La banca siempre gana." },
                            { "One more for the house.", "Bir sayı da kasaya.", "Un altro punto al banco.", "Otro punto para la banca." },
                            { "Better luck next hand.", "Gelecek ele şans.", "Andrà meglio la prossima.", "Suerte en la próxima." } };
const Line LINES_PWIN[] = { { "Beginner's luck.", "Acemi şansı.", "Fortuna del principiante.", "Suerte de principiante." }, { "Enjoy it. It won't last.", "Tadını çıkar. Uzun sürmez.", "Goditela. Non durerà.", "Disfrútalo. No durará." }, { "Hm. I let you win.", "Hm. Kazanmana izin verdim.", "Hm. Ti ho fatto vincere.", "Hm. Te dejé ganar." } };
const Line LINES_DREALE[] = { { "Royal seven and a half. Sorry, not sorry.", "Kraliyet yedi buçuk. Üzgünüm, değilim.", "Sette e mezzo reale. Scusa, anzi no.", "Siete y medio real. Perdón, o no." } };
const Line LINES_IDLE[] = { { "Hello? I have a family.", "Alo? Benim de ailem var.", "Pronto? Ho una famiglia.", "¿Hola? Tengo familia." },
                            { "Decide. The house is getting cold.", "Karar ver, kasa soğuyor.", "Decidi. Il banco si raffredda.", "Decide. La banca se enfría." },
                            { "Are you shy? Don't be.", "Utandın mı? Utanma.", "Timido? Non esserlo.", "¿Tímido? No lo seas." } };
const Line LINES_POKE[] = { { "Hands off the dealer.", "Krupiyeye dokunma.", "Giù le mani dal croupier.", "No toques al crupier." }, { "Stop it. I'm ticklish.", "Yapma. Gıdığım var.", "Basta. Soffro il solletico.", "Para. Tengo cosquillas." } };
const Line LINES_SHUFFLE[] = { { "New deck. Fresh start.", "Yeni deste. Temiz sayfa.", "Mazzo nuovo. Si riparte.", "Baraja nueva. A empezar." } };
const Line LINES_MWIN[] = { { "You took the match. I need a holiday.", "Maçı aldın. Bana tatil lazım.", "Partita tua. Mi serve una vacanza.", "Partida tuya. Necesito vacaciones." },
                            { "Fine. You win. This time.", "Peki. Kazandın. Bu seferlik.", "Ok. Hai vinto. Per stavolta.", "Vale. Ganas. Por esta vez." } };
const Line LINES_MLOSE[] = { { "The match is mine. As always.", "Maç benim. Her zamanki gibi.", "La partita è mia. Come sempre.", "La partida es mía. Como siempre." },
                             { "Better luck next match.", "Gelecek maça artık.", "Andrà meglio la prossima partita.", "Suerte en la próxima partida." } };
const Line LINES_MDRAW[] = { { "A draw. Rematch?", "Berabere. Rövanş?", "Pareggio. Rivincita?", "Empate. ¿Revancha?" } };
const Line LINES_MATTA[] = { { "The wild king! Shameless luck.", "Joker papaz! Utanmaz şans.", "La matta! Che fortuna sfacciata.", "¡El comodín! Qué suerte descarada." },
                             { "The king of coins... likes you.", "Karo papazı... seni seviyor.", "Il re di denari... ti vuole bene.", "El rey de oros... te quiere bien." } };

struct Table {
  const Line *l;
  int n;
  int8_t pose;
};
#define T(a, p) { a, (int)(sizeof(a) / sizeof(a[0])), p }
const Table TABLES[EV_COUNT] = {
  T(LINES_START, -1), T(LINES_DEAL, -1), T(LINES_HIT, -1), T(LINES_PBUST, P_SMUG), T(LINES_DBUST, P_SAD), T(LINES_PREALE, P_SHOCK),
  T(LINES_TIE, P_SMUG), T(LINES_DWIN, P_SMUG), T(LINES_PWIN, P_SAD), T(LINES_DREALE, P_SMUG), T(LINES_IDLE, -1), T(LINES_POKE, -1),
  T(LINES_SHUFFLE, -1), T(LINES_MWIN, P_SAD), T(LINES_MLOSE, P_SMUG), T(LINES_MDRAW, -1), T(LINES_MATTA, P_SHOCK),
};
#undef T

void say(Ev e)
{
  const Table &t = TABLES[e];
  int i = (int)(esp_random() % (uint32_t)t.n);
  if (t.n > 1 && i == last_line[e]) i = (i + 1) % t.n;
  last_line[e] = i;
  strlcpy(bubble, L(t.l[i].en, t.l[i].tr, t.l[i].it, t.l[i].es), sizeof(bubble));
  bubble_until = millis() + BUBBLE_MS;
  react = t.pose;
  nudge_ms = millis();
}

bool bubbleOn(uint32_t now) { return bubble[0] && (int32_t)(bubble_until - now) > 0; }

Pose poseNow(uint32_t now)
{
  if (bubbleOn(now)) {
    if (react >= 0) return (Pose)react;
    return (now / 150) % 2 ? P_IDLE : P_TALK;
  }
  if (ph == Ph::Over && p_wins != d_wins) return p_wins > d_wins ? P_SAD : P_SMUG;  // the match result stays on his face
  if ((int32_t)(now - blink_at) >= 0) {
    if ((int32_t)(now - blink_at) < 150) return P_BLINK;
    blink_at = now + 3000 + esp_random() % 2000;
  }
  return P_IDLE;
}

// ---------------------------------------------------------------------------------------------------------------------
// Game
// ---------------------------------------------------------------------------------------------------------------------

// The speaker shakes the case: knocks are ignored while a beep plays and just after it.
uint32_t beep_quiet_until = 0;

void beep(int hz, int ms)
{
  if (Sfx_Playing()) return;  // a clip has the speaker
  Radio_Beep(hz, ms);
  beep_quiet_until = millis() + ms + 250;
}

void startJingle(bool big)
{
  static const int NOTES[8] = { 523, 659, 784, 1046, 1175, 1318, 1568, 2093 };
  jingle_n = big ? 8 : 4;
  for (int i = 0; i < jingle_n; i++) {
    jingle_hz[i] = NOTES[i];
    jingle_ms[i] = big ? 80 : 100;
  }
  jingle_i = 0;
  jingle_next = millis();
}

// The hand is over: score it, the dealer reacts. A tie goes to the dealer, a reale beats any other 7½.
void settle()
{
  hole_up = true;
  int pt = total(pl, pl.n), dt = total(dl, dl.n);
  bool pr = reale(pl), dr = reale(dl);
  if (pt > LIMIT) out = Out::Bust;
  else if (pr && !dr) out = Out::Reale;
  else if (dr && !pr) out = Out::DealerReale;
  else if (dt > LIMIT) out = Out::DealerBust;
  else if (pt > dt) out = Out::Win;
  else if (pt < dt) out = Out::Lose;
  else out = Out::Tie;
  int8_t r = (out == Out::Reale || out == Out::DealerBust || out == Out::Win) ? 1 : -1;
  if (hands_done < HANDS) res[hands_done++] = r;
  if (r > 0) p_wins++;
  else d_wins++;
  ph = Ph::Result;
  result_ms = millis();
  lock_until = millis() + 350;
  const char *clip = r > 0 ? "sfx_woohoo" : "sfx_laugh";  // the dealer lost / won
  if (Sfx_Play(clip)) {
    beep_quiet_until = millis() + Sfx_Ms(clip) + 250;  // the speaker shakes the case: no knocks meanwhile
    jingle_n = 0;
  }
  bool quiet = Sfx_Playing();
  switch (out) {
    case Out::Reale: say(EV_PREALE); if (!quiet) startJingle(true); break;
    case Out::DealerBust: say(EV_DBUST); if (!quiet) startJingle(false); break;
    case Out::Win: say(EV_PWIN); if (!quiet) startJingle(false); break;
    case Out::Tie: say(EV_TIE); beep(196, 140); break;
    case Out::Bust: say(EV_PBUST); beep(196, 140); break;
    case Out::DealerReale: say(EV_DREALE); beep(196, 140); break;
    default: say(EV_DWIN); beep(196, 140); break;
  }
}

// The tenth hand is in: the match result.
void endMatch()
{
  ph = Ph::Over;
  result_ms = millis();
  lock_until = millis() + 600;
  jingle_n = 0;
  if (p_wins > d_wins) {
    say(EV_MWIN);
    startJingle(true);
  } else if (p_wins < d_wins) {
    say(EV_MLOSE);
    beep(165, 260);
  } else {
    say(EV_MDRAW);
    beep(440, 120);
  }
  bubble_until = millis() + 3000;
}

// The player is done (stand, 7½): the dealer turns his card and draws.
void dealerTurn()
{
  ph = Ph::Dealer;
  phase_ms = millis();
  hole_up = false;
  dealer_next_ms = millis() + 450;  // a beat before the hole card turns
  lock_until = dealer_next_ms;
}

void deal()
{
  uint32_t now = millis();
  bool shuffled = false;
  if (DECK - deck_pos < RESHUFFLE) {
    shuffle();
    shuffled = true;
  }
  out = Out::None;
  hole_up = false;
  pl.n = dl.n = 0;
  addCard(pl, now + 80);
  addCard(dl, now + 80 + DEAL_GAP);
  ph = Ph::Deal;
  phase_ms = now + 80 + DEAL_GAP + SLIDE_MS + 120;  // the deal is over
  lock_until = phase_ms;
  jingle_n = 0;
  say(shuffled ? EV_SHUFFLE : (pl.c[0] == MATTA ? EV_MATTA : EV_DEAL));
  state.dirty = true;
}

void hit()
{
  uint32_t now = millis();
  addCard(pl, now);
  beep(520, 18);
  int t = total(pl, pl.n);
  lock_until = now + SLIDE_MS + 100;
  if (t > LIMIT) {
    phase_ms = lock_until;  // see the card land, then the result: the dealer does not draw
    ph = Ph::Dealer;
    dealer_next_ms = 0;
    return;
  }
  if (t == LIMIT) {
    phase_ms = lock_until;
    ph = Ph::Dealer;
    dealer_next_ms = lock_until;
    hole_up = false;
    return;
  }
  say(pl.c[pl.n - 1] == MATTA ? EV_MATTA : EV_HIT);
}

void stand()
{
  dealerTurn();
  beep(330, 25);
}

// The big button between hands, and the knock there: deal the next hand, show the match result after the tenth, or
// start a new match.
void dealAction()
{
  uint32_t now = millis();
  if ((int32_t)(now - lock_until) < 0) return;
  if (ph == Ph::Over) {
    newMatch();
    deal();
  } else if (ph == Ph::Result && hands_done >= HANDS) {
    endMatch();
  } else if (ph == Ph::Start || ph == Ph::Result) {
    deal();
  }
  state.dirty = true;
}

// Knocks: on your turn one = stand, two = hit; between hands any knock deals.
void knockAction(int n)
{
  uint32_t now = millis();
  if ((int32_t)(now - lock_until) < 0) return;
  last_input_ms = now;
  if (ph == Ph::Player) {
    if (n >= 2) hit();
    else stand();
  } else {
    dealAction();
  }
  state.dirty = true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Drawing: the pieces that differ per theme
// ---------------------------------------------------------------------------------------------------------------------

// Suits, 10 x 10, in up to three inks as on Neapolitan cards: '#' the suit's main ink, '+' the second, '%' the third.
const char *const COPPE[] = { "##########", "#++++++++#", ".#++++++#.", ".#++##++#.", "..#++++#..", "...#++#...", "....##....", "....##....", "...####...", ".########." };
const char *const DENARI[] = { "...####...", ".##++++##.", ".#++++++#.", "#++%%%%++#", "#++%..%++#", "#++%..%++#", "#++%%%%++#", ".#++++++#.", ".##++++##.", "...####..." };
const char *const SPADE[] = { "....##....", "...#++#...", "...#++#...", "...#++#...", "...#++#...", "...#++#...", ".%%%%%%%%.", "..%.##.%..", "....%%....", "...%%%%..." };
const char *const BASTONI[] = { "......%%%.", ".....%#++%", "....%##+#%", "....%####%", "...%##%%%.", "..%##%....", ".%##%.....", "%##%......", "%#%.......", ".%........" };
const char *const *const SUITS[4] = { COPPE, DENARI, SPADE, BASTONI };
constexpr int SUIT_ROWS = 10;
const char *const RANKS[7] = { "1", "2", "3", "4", "5", "6", "7" };

// Figures, 12 x 14: 'k' the suit's ink, 's' skin, 'g' gold, 'd' dark. Fante (a page), cavallo (a horse's head), re.
const char *const FANTE[] = { "....dddd....", "...dssssd...", "...dsdsdd...", "...dssssd...", "....dssd....", "..kkkkkkkk..", ".kkkggkkkkk.",
                              ".kkkkggkkkk.", ".kk.kkkk.kk.", ".ss.kkkk.ss.", "....kkkk....", "....d..d....", "....d..d....", "...dd..dd..." };
const char *const CAVALLO[] = { "....dd.d....", "...dkkdkd...", "..dkkkkkkd..", ".dkkdkkkkkd.", ".dkkkkkkkkd.", "dkkkkkkkkkd.", "dssdkkkkkkd.",
                                ".dd.dkkkkkd.", "....dkkkkkd.", "...dkkkkkkd.", "...dkggkkkd.", "..dkkkkkkkkd", "..dkkkkkkkkd", "..dddddddddd" };
const char *const RE[] = { ".g.g.gg.g.g.", ".gggggggggg.", ".gkgkggkgkg.", "..dssssssd..", "..dsdssdsd..", "..dssssssd..", "..ddsssddd..",
                           "...dddddd...", ".kkkkggkkkk.", "kkkkkggkkkkk", "kk.kkggkk.kk", "ss.kkkkkk.ss", "...kkkkkk...", "...kk..kk..." };
const char *const *const FIGURES[3] = { FANTE, CAVALLO, RE };
const char *const STAR[] = { "..#..", ".###.", "#####", ".###.", "..#.." };  // marks the matta

// The tile icon: a card with 7½ on it.
const char *const ICON_7H[] = { "..########..", ".#........#.", ".#####....#.", ".#...#....#.", ".#..#..#..#.", ".#..#.#...#.",
                                ".#..##.##.#.", ".#.#.#...##.", ".#.....##.#.", ".#....#...#.", ".#....###.#.", "..########.." };

void iconSetteMezzo(int x, int y, uint16_t c) { sprite(ICON_7H, 12, x, y, 4, c); }

struct Pal {
  uint16_t face, edge, ink, red, gold, blue, light, green, brown, skin, felt, felt2, back1, back2, wall, wall2, chip;
};

Pal pal()
{
  using px::rgb;
  switch (theme::current()) {
    case theme::C64:
      return { 0xFFFF, rgb(149, 149, 149), rgb(0, 0, 0), rgb(136, 57, 57), rgb(184, 199, 111), rgb(64, 49, 141), rgb(120, 105, 196), rgb(88, 141, 67),
               rgb(103, 67, 0), rgb(184, 105, 98), rgb(88, 141, 67), rgb(68, 117, 52), HALO, BG, BG, HALO, rgb(136, 57, 57) };
    case theme::AMIGA:
      return { 0xFFFF, rgb(0, 0, 34), rgb(0, 0, 34), rgb(221, 68, 0), rgb(255, 170, 0), rgb(0, 68, 170), rgb(170, 204, 255), rgb(0, 119, 68),
               rgb(119, 68, 17), rgb(255, 204, 153), rgb(0, 102, 68), rgb(0, 85, 68), rgb(0, 68, 136), rgb(255, 136, 0), rgb(0, 85, 170), rgb(0, 68, 136), rgb(221, 68, 0) };
    case theme::ATARI:
      return { rgb(236, 236, 236), rgb(160, 160, 200), rgb(24, 26, 80), rgb(200, 72, 48), rgb(232, 176, 64), rgb(42, 60, 176), rgb(132, 168, 240), rgb(44, 140, 60),
               rgb(140, 80, 32), rgb(252, 188, 116), rgb(28, 88, 44), rgb(36, 104, 52), rgb(24, 26, 80), rgb(160, 160, 200), rgb(0, 0, 0), rgb(24, 26, 80), rgb(200, 72, 48) };
    default:  // VFD: the light colors become lit, the dark ones dim; coppe and denari in the accent
      return { GHOST, DIM, LIT, HOT, LIT, LIT, DIM, LIT, DIM, DIM, rgb(2, 14, 14), rgb(4, 24, 24), GHOST, DIM, BG, GHOST, HOT };
  }
}

// A sprite in several inks: each character of keys is drawn in the color at the same index of colors; '.' is empty.
void paint(const char *const *rows, int n, int x, int y, int s, const char *keys, const uint16_t *colors)
{
  for (int j = 0; j < n; j++) {
    for (int i = 0; rows[j][i]; i++) {
      const char *k = strchr(keys, rows[j][i]);
      if (rows[j][i] != '.' && k) rect(x + i * s, y + j * s, s, s, colors[k - keys]);
    }
  }
}

// The three inks of a suit.
void suitInks(int s, const Pal &p, uint16_t out[3])
{
  switch (s) {
    case 0: out[0] = p.red, out[1] = p.gold, out[2] = p.red; break;    // coppe: a golden cup, red outline
    case 1: out[0] = p.red, out[1] = p.gold, out[2] = p.red; break;    // denari: a gold coin
    case 2: out[0] = p.blue, out[1] = p.light, out[2] = p.gold; break; // spade: a pale blade, golden hilt
    default: out[0] = p.green, out[1] = p.light, out[2] = p.brown; break;  // bastoni: a green club, brown bark
  }
}

void drawSuit(int s, int x, int y, int scale, const Pal &p)
{
  if (style().glow) {  // VFD: a thin halo around it
    const uint16_t halo[3] = { HALO, HALO, HALO };
    paint(SUITS[s], SUIT_ROWS, x - 1, y, scale, "#+%", halo);
    paint(SUITS[s], SUIT_ROWS, x + 1, y, scale, "#+%", halo);
    paint(SUITS[s], SUIT_ROWS, x, y - 1, scale, "#+%", halo);
    paint(SUITS[s], SUIT_ROWS, x, y + 1, scale, "#+%", halo);
  }
  uint16_t inks[3];
  suitInks(s, p, inks);
  paint(SUITS[s], SUIT_ROWS, x, y, scale, "#+%", inks);
}

// The back: a lattice of small diamonds inside a frame.
void drawBack(int x, int y, const Pal &p)
{
  static const char *const DIAMOND[] = { ".#.", "###", ".#." };
  rect(x, y, CW, CH, p.back1);
  frame(x, y, CW, CH, p.edge);
  frame(x + 3, y + 3, CW - 6, CH - 6, p.back2);
  for (int j = 0; j < 9; j++) {
    for (int i = 0; i < 7; i++) {
      if ((i + j) % 2 == 0) sprite(DIAMOND, 3, x + 6 + i * 7, y + 5 + j * 7, 2, p.back2);
    }
  }
}

void drawFace(int c, int x, int y, const Pal &p)
{
  int s = suitOf(c), r = rankOf(c);
  uint16_t inks[3];
  suitInks(s, p, inks);
  rect(x, y, CW, CH, p.face);
  if (r <= 6) {  // the number, a small suit under it
    bool accent = s <= 1;  // coppe and denari in red
    Ink t = style().glow ? (accent ? HOT_INK : LIT_INK) : Ink{ inks[0] };
    text(RANKS[r], x + 5, y + 4, 3, t);
    drawSuit(s, x + 6, y + 28, 2, p);
  } else {  // a figure in the suit's ink, a small suit under it
    const uint16_t fig[4] = { inks[0], p.skin, p.gold, p.ink };
    paint(FIGURES[r - 7], 14, x + 4, y + 4, 2, "ksgd", fig);
    drawSuit(s, x + 6, y + 36, 1, p);
  }
  drawSuit(s, x + CW - 32, y + CH - 33, 3, p);
  if (c == MATTA) sprite(STAR, 5, x + CW - 10, y + 4, 1, p.red);
}

// A card of a hand: slides in from the shoe at the top right.
void drawCard(const Hand &h, int i, int tx, int ty, bool down, const Pal &p, uint32_t now)
{
  int32_t age = (int32_t)(now - h.born[i]);
  if (age < 0) return;
  int x = tx, y = ty;
  if (age < (int32_t)SLIDE_MS) {
    float t = age / (float)SLIDE_MS, e = 1 - (1 - t) * (1 - t);
    x = tx + (int)((540 - tx) * (1 - e));
    y = ty + (int)((-80 - ty) * (1 - e));
  }
  if (style().glow) frame(x - 1, y - 1, CW + 2, CH + 2, HALO);
  if (down) {
    drawBack(x, y, p);
    return;
  }
  drawFace(h.c[i], x, y, p);
  frame(x, y, CW, CH, p.edge);
}

void drawHand(const Hand &h, int y, bool hole_down, const Pal &p, uint32_t now)
{
  if (!h.n) return;
  int step = h.n > 1 ? min(CW + 6, (HAND_W - CW) / (h.n - 1)) : 0;
  for (int i = 0; i < h.n; i++) drawCard(h, i, HAND_X + i * step, y, hole_down && i == 0, p, now);
}

// Total of a hand: "5", "5½"; the dealer's only while his first card is face up.
void drawTotal(const Hand &h, int y, int shown, uint32_t now)
{
  int n = 0;
  for (int i = 0; i < h.n && i < shown; i++) {
    if ((int32_t)(now - h.born[i]) >= (int32_t)SLIDE_MS / 2) n = i + 1;
  }
  if (!n) return;
  int t = total(h, n);
  char b[12];
  totalText(t, b, sizeof(b));
  Ink ink = t >= LIMIT ? HOT_INK : LIT_INK;
  int pt = textWidth(b, 2) <= 50 ? 2 : 1;
  text(b, TOT_X + max(0, 48 - textWidth(b, pt)), y + 26, pt, ink);
}

void button(int x, int y, int w, int h, const char *label, bool on)
{
  int sc = textWidth(label, 3) <= w - 6 ? 3 : 2;
  int tw = textWidth(label, sc), th = sc * 7;
  switch (theme::current()) {
    case theme::C64:
      rect(x, y, w, h, on ? HALO : BG);
      frame(x, y, w, h, HALO);
      text(label, x + (w - tw) / 2, y + (h - th) / 2, sc, Ink{ on ? (uint16_t)0xFFFF : HALO });
      break;
    case theme::AMIGA: {
      uint16_t grey = px::rgb(153, 153, 170);
      rect(x, y, w, h, on ? grey : px::rgb(0, 68, 136));
      rect(x, y, w, 2, 0xFFFF);
      rect(x, y, 2, h, 0xFFFF);
      rect(x, y + h - 2, w, 2, px::rgb(0, 0, 34));
      rect(x + w - 2, y, 2, h, px::rgb(0, 0, 34));
      text(label, x + (w - tw) / 2, y + (h - th) / 2, sc, Ink{ on ? px::rgb(0, 0, 34) : px::rgb(100, 140, 190) });
      break;
    }
    case theme::ATARI:
      rect(x, y, w, h, on ? px::rgb(252, 188, 116) : px::rgb(24, 26, 80));
      rect(x, y + h - 4, w, 4, on ? px::rgb(208, 128, 92) : px::rgb(0, 0, 0));
      text(label, x + (w - tw) / 2, y + (h - th) / 2 - 2, sc, Ink{ on ? (uint16_t)0 : px::rgb(160, 160, 200) });
      break;
    default:
      if (on) {
        frame(x - 1, y - 1, w + 2, h + 2, HALO);
        rect(x, y, w, h, GHOST);
      }
      frame(x, y, w, h, on ? LIT : DIM);
      if (on) frame(x + 2, y + 2, w - 4, h - 4, HALO);
      text(label, x + (w - tw) / 2, y + (h - th) / 2, sc, on ? LIT_INK : DIM_INK);
      break;
  }
}

// The felt: the table in the theme's own look.
void drawFelt(const Pal &p)
{
  int x = DLR_W + 2, y = 2, w = SIDE_X - 6 - x, h = H - 4;
  switch (theme::current()) {
    case theme::C64:
      rect(x, y, w, h, p.felt);
      frame(x, y, w, h, HALO);
      frame(x + 1, y + 1, w - 2, h - 2, HALO);
      break;
    case theme::AMIGA:
      for (int j = 0; j < h; j += 4) {  // a little shading: the light falls from the top
        int k = j * 5 / h;
        uint16_t c = k == 0 ? px::rgb(0, 119, 85) : (k == 1 ? px::rgb(0, 110, 77) : (k == 2 ? p.felt : (k == 3 ? px::rgb(0, 94, 68) : p.felt2)));
        rect(x, y + j, w, min(4, h - j), c);
      }
      rect(x, y, w, 2, 0xFFFF);
      rect(x, y, 2, h, 0xFFFF);
      rect(x, y + h - 2, w, 2, px::rgb(0, 0, 34));
      rect(x + w - 2, y, 2, h, px::rgb(0, 0, 34));
      break;
    case theme::ATARI:
      for (int j = 0; j < h; j += 4) rect(x, y + j, w, min(4, h - j), (j / 4) & 1 ? p.felt2 : p.felt);
      rect(x, y, w, 4, px::rgb(236, 236, 236));
      rect(x, y + h - 4, w, 4, px::rgb(236, 236, 236));
      break;
    default:
      rect(x, y, w, h, p.felt);
      frame(x, y, w, h, DIM);
      frame(x + 2, y + 2, w - 4, h - 4, GHOST);
      for (int j = 8; j < h - 6; j += 8) {  // the glass grid: faint dots
        for (int i = 8; i < w - 6; i += 8) rect(x + i, y + j, 1, 1, GHOST);
      }
      break;
  }
}

// What stands behind the dealer.
void drawWall(const Pal &p)
{
  switch (theme::current()) {
    case theme::C64:
      rect(0, 0, DLR_W, H, p.wall);
      for (int j = 0; j < H; j += 16) rect(0, j, DLR_W, 2, px::rgb(68, 56, 140));
      break;
    case theme::AMIGA: {  // copper sky: bars that run from deep red to orange to blue
      static const uint16_t COPPER[] = { px::rgb(68, 0, 68), px::rgb(119, 0, 68), px::rgb(170, 34, 34), px::rgb(221, 85, 0), px::rgb(255, 136, 0),
                                         px::rgb(255, 187, 68), px::rgb(255, 221, 136), px::rgb(136, 187, 221), px::rgb(68, 136, 204) };
      for (int j = 0; j < H; j += 6) rect(0, j, DLR_W, 6, COPPER[min(8, j * 9 / H)]);
      break;
    }
    case theme::ATARI:
      rect(0, 0, DLR_W, H, p.wall);
      for (int j = 0; j < H; j += 24) rect(0, j + 4, DLR_W, 8, px::rgb(24, 26, 80));
      break;
    default:
      rect(0, 0, DLR_W, H, BG);
      for (int j = 10; j < H; j += 10) {
        for (int i = 6; i < DLR_W; i += 10) rect(i, j, 1, 1, GHOST);
      }
      rect(DLR_W - 1, 0, 1, H, GHOST);
      break;
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// The dealer character
// ---------------------------------------------------------------------------------------------------------------------

const char *const POSE_NAMES[POSES] = { "idle", "blink", "talk", "smug", "sad", "shock" };

// A stand-in until the sprites are in the asset pack: the same six poses from discs and rectangles.
void drawPlaceholder(Pose ps, uint32_t now, const Pal &p)
{
  uint16_t line = theme::current() == theme::VFD ? LIT : px::rgb(24, 20, 40);
  uint16_t white = theme::current() == theme::VFD ? LIT : 0xFFFF;
  int cx = 75, cy = 92, bob = (ps == P_TALK && (now / 150) % 2) ? 2 : 0;
  cy += bob;
  // shoulders and bow tie
  rect(20, 140, 110, 32, theme::current() == theme::VFD ? GHOST : (theme::current() == theme::C64 ? HALO : px::rgb(40, 40, 60)));
  if (theme::current() == theme::VFD) frame(20, 140, 110, 32, DIM);
  rect(62, 136, 26, 12, theme::current() == theme::VFD ? HOT : p.chip);
  rect(72, 138, 6, 8, line);
  // head
  Apps_Disc(cx, cy, 36, theme::current() == theme::VFD ? DIM : line);
  Apps_Disc(cx, cy, 34, p.skin);
  // visor
  rect(cx - 40, cy - 38, 80, 12, theme::current() == theme::VFD ? HOT : p.chip);
  rect(cx - 30, cy - 50, 60, 14, theme::current() == theme::VFD ? HOT : p.chip);
  // eyes
  int ey = cy - 8;
  int er = ps == P_SHOCK ? 10 : 7;
  for (int s = -1; s <= 1; s += 2) {
    int ex = cx + s * 15;
    if (ps == P_BLINK) {
      rect(ex - 7, ey, 15, 3, line);
    } else {
      Apps_Disc(ex, ey, er, white);
      Apps_Disc(ex + (ps == P_SMUG ? s * -2 : 0), ey + (ps == P_SAD ? 3 : 0), ps == P_SHOCK ? 3 : 4, theme::current() == theme::VFD ? BG : line);
      if (ps == P_SMUG) rect(ex - 9, ey - 9, 19, 10, p.skin);  // half-lidded
      if (ps == P_SMUG) rect(ex - 9, ey, 19, 2, line);
    }
    // brows
    if (ps == P_SAD) rect(ex - 7 + s * 2, ey - 13 + (s > 0 ? 0 : 3), 14, 3, line);
    else if (ps == P_SHOCK) rect(ex - 7, ey - 18, 14, 3, line);
  }
  // mouth
  int my = cy + 20;
  switch (ps) {
    case P_TALK: rect(cx - 12, my - 2, 24, (now / 150) % 2 ? 12 : 7, line); break;
    case P_SHOCK: Apps_Disc(cx, my + 2, 9, line); break;
    case P_SMUG: rect(cx - 14, my, 26, 3, line); rect(cx + 10, my - 4, 6, 4, line); break;
    case P_SAD: rect(cx - 12, my + 4, 24, 3, line); rect(cx - 14, my + 7, 4, 4, line); rect(cx + 10, my + 7, 4, 4, line); break;
    default: rect(cx - 12, my, 24, 3, line); rect(cx - 14, my - 3, 4, 3, line); rect(cx + 10, my - 3, 4, 3, line); break;
  }
}

const char *themeKey()
{
  switch (theme::current()) {
    case theme::C64: return "c64";
    case theme::AMIGA: return "amiga";
    case theme::ATARI: return "atari";
    default: return "vfd";
  }
}

void drawDealer(uint32_t now, const Pal &p)
{
  Pose ps = poseNow(now);
  // The dealer with Neapolitan cards in his hand (dealer7_*); the 21's dealer (dealer_*) if the asset pack has none.
  static const char *const SETS[2] = { "dealer7", "dealer" };
  char name[24];
  for (const char *set : SETS) {
    snprintf(name, sizeof(name), "%s_%s_%s", set, POSE_NAMES[ps], themeKey());
    if (RetroSprite_Draw(name, 0, H, true)) return;
    if (ps != P_IDLE) {  // a missing pose falls back to the idle one
      snprintf(name, sizeof(name), "%s_idle_%s", set, themeKey());
      if (RetroSprite_Draw(name, 0, H, true)) return;
    }
  }
  drawPlaceholder(ps, now, p);
}

// Words wrapped to lines of at most w px at size 2; returns the line count.
int wrap(const char *s, int w, char lines[][40], int max_lines)
{
  int n = 0;
  lines[0][0] = 0;
  const char *p = s;
  while (*p && n < max_lines) {
    const char *e = strchr(p, ' ');
    int len = e ? (int)(e - p) : (int)strlen(p);
    char word[40];
    len = min(len, 38);
    memcpy(word, p, len);
    word[len] = 0;
    char trial[80];
    snprintf(trial, sizeof(trial), "%s%s%s", lines[n], lines[n][0] ? " " : "", word);
    if (lines[n][0] && textWidth(trial, 2) > w) {
      n++;
      if (n >= max_lines) break;
      strlcpy(lines[n], word, 40);
    } else {
      strlcpy(lines[n], trial, 40);
    }
    p += len;
    if (*p == ' ') p++;
  }
  return min(n + 1, max_lines);
}

// The speech bubble over the felt, its tail toward the dealer's head.
void drawBubble(const Pal &p)
{
  static char lines[4][40];
  int n = wrap(bubble, 250, lines, 4);
  int tw = 0;
  for (int i = 0; i < n; i++) tw = max(tw, textWidth(lines[i], 2));
  int bw = tw + 20, bh = n * 18 + 12, bx = 144, by = 30;
  uint16_t fill, edge;
  Ink ink;
  if (theme::current() == theme::VFD) {
    fill = BG;
    edge = LIT;
    ink = LIT_INK;
  } else {
    fill = 0xFFFF;
    edge = theme::current() == theme::C64 ? HALO : theme::current() == theme::AMIGA ? px::rgb(0, 0, 34) : px::rgb(24, 26, 80);
    ink = Ink{ theme::current() == theme::C64 ? px::rgb(53, 40, 121) : edge };
  }
  rect(bx, by, bw, bh, fill);
  frame(bx, by, bw, bh, edge);
  frame(bx + 1, by + 1, bw - 2, bh - 2, edge);
  for (int i = 0; i < 10; i++) {  // tail: down and to the left, toward the dealer's head
    int x0 = bx + 22 - i * 2, w = 14 - i;
    rect(x0, by + bh - 2 + i, w, 1, fill);
    rect(x0, by + bh - 2 + i, 2, 1, edge);
    rect(x0 + w - 2, by + bh - 2 + i, 2, 1, edge);
  }
  for (int i = 0; i < n; i++) text(lines[i], bx + 10, by + 6 + i * 18, 2, ink);
  (void)p;
}

// ---------------------------------------------------------------------------------------------------------------------
// The screen
// ---------------------------------------------------------------------------------------------------------------------

const char *resultText()
{
  switch (out) {
    case Out::Reale: return L("ROYAL 7½!", "KRALİYET 7½!", "7½ REALE!", "¡7½ REAL!");
    case Out::Win: return L("YOU WIN", "KAZANDIN", "HAI VINTO", "GANAS");
    case Out::DealerBust: return L("DEALER BUSTS", "KASA PATLADI", "BANCO SBALLA", "BANCA SE PASA");
    case Out::Tie: return L("TIE: HOUSE WINS", "BERABERE: KASA", "PARI: VINCE BANCO", "EMPATE: GANA BANCA");
    case Out::Bust: return L("BUST", "PATLADIN", "SBALLATO", "TE PASAS");
    case Out::DealerReale: return L("DEALER ROYAL 7½", "KASADA KRALİYET", "7½ REALE BANCO", "7½ REAL BANCA");
    case Out::Lose: return L("DEALER WINS", "KASA KAZANDI", "BANCO VINCE", "GANA LA BANCA");
    default: return "";
  }
}

// Centre a line of text over the felt.
void feltText(const char *t, int y, int sc, Ink ink)
{
  int x0 = DLR_W + 2, w = SIDE_X - 6 - x0;
  text(t, x0 + (w - textWidth(t, sc)) / 2, y, sc, ink);
}

// The score: you on the left, the dealer on the right.
void drawScore(int x, int y, int w, int sc)
{
  char a[4], b[4];
  snprintf(a, sizeof(a), "%d", p_wins);
  snprintf(b, sizeof(b), "%d", d_wins);
  text(a, x, y, sc, LIT_INK);
  text(b, x + w - textWidth(b, sc), y, sc, HOT_INK);
  text("-", x + (w - textWidth("-", sc)) / 2, y, sc, DIM_INK);
}

// One pip per hand: won (lit), lost (accent), push (a bar), the hand on the table (a lit frame), still to come (faint).
void drawPips()
{
  int x0 = SIDE_X + (SIDE_W - (HANDS - 1) * PIP_PITCH - PIP) / 2;
  bool live = ph == Ph::Deal || ph == Ph::Player || ph == Ph::Dealer;
  for (int i = 0; i < HANDS; i++) {
    int x = x0 + i * PIP_PITCH;
    if (i < hands_done) {
      if (res[i] > 0) rect(x, PIP_Y, PIP, PIP, LIT);
      else if (res[i] < 0) rect(x, PIP_Y, PIP, PIP, HOT);
      else rect(x, PIP_Y + 3, PIP, 3, DIM);
    } else if (live && i == hands_done) {
      frame(x, PIP_Y, PIP, PIP, LIT);
    } else {
      frame(x, PIP_Y, PIP, PIP, DIM);
    }
  }
}

void drawSide(uint32_t now)
{
  drawScore(SIDE_X + 6, 6, SIDE_W - 12, 4);
  const char *you = L("YOU", "SEN", "TU", "TÚ"), *him = L("HOUSE", "KASA", "BANCO", "BANCA");
  text(you, SIDE_X + 6, 37, 1, DIM_INK);
  text(him, SIDE_X + SIDE_W - 6 - textWidth(him, 1), 37, 1, DIM_INK);
  drawPips();
  bool unlocked = (int32_t)(now - lock_until) >= 0;
  int big = H - 4 - BTN_Y0;
  if (ph == Ph::Start || ph == Ph::Result || ph == Ph::Over) {
    const char *label = ph == Ph::Over ? L("AGAIN", "TEKRAR", "ANCORA", "OTRA") : (hands_done >= HANDS ? L("RESULT", "SONUÇ", "ESITO", "FINAL") : L("DEAL", "DAĞIT", "DAI", "DAR"));
    button(SIDE_X, BTN_Y0, SIDE_W, big, label, unlocked);
  } else {
    bool mine = ph == Ph::Player && unlocked;
    button(SIDE_X, BTN_Y0, SIDE_W, BTN_H, L("CARD", "KART", "CARTA", "CARTA"), mine);
    button(SIDE_X, BTN_Y0 + BTN_PITCH, SIDE_W, BTN_H, L("STAND", "DUR", "STO", "PLANTO"), mine);
    if (ph == Ph::Player && knock_n == 1) {  // one knock heard: STAND unless a second comes
      uint16_t c = theme::current() == theme::VFD ? HOT : 0xFFFF;
      frame(SIDE_X - 3, BTN_Y0 + BTN_PITCH - 3, SIDE_W + 6, BTN_H + 6, c);
      frame(SIDE_X - 2, BTN_Y0 + BTN_PITCH - 2, SIDE_W + 4, BTN_H + 4, c);
    }
  }
}

// Before the first hand: the name and the length of the match.
void drawStartScreen()
{
  const char *t = "7½";
  text(t, 506 - textWidth(t, 7) - 6, 12, 7, HOT_INK);
  const char *n = L("10 HANDS", "10 EL", "10 MANI", "10 MANOS");
  text(n, 506 - textWidth(n, 3) - 6, 132, 3, LIT_INK);  // low: the dealer's bubble covers the middle
}

// After the tenth hand: who took the match, and the score.
void drawOverScreen(uint32_t now)
{
  const char *r = p_wins > d_wins ? L("YOU WIN", "KAZANDIN", "HAI VINTO", "GANAS") : (p_wins < d_wins ? L("HOUSE WINS", "KASA KAZANDI", "BANCO VINCE", "GANA LA BANCA") : L("DRAW", "BERABERE", "PAREGGIO", "EMPATE"));
  bool flash = p_wins > d_wins && (int32_t)(now - result_ms) < 2400 && ((now - result_ms) / 200) % 2;
  feltText(r, 112, 4, p_wins > d_wins ? (flash ? HOT_INK : LIT_INK) : (p_wins < d_wins ? HOT_INK : LIT_INK));
  int x0 = DLR_W + 2, w = SIDE_X - 6 - x0;
  drawScore(x0 + w / 2 - 90, 30, 180, 9);
}

void setteMezzoDraw(const DateTime &)
{
  uint32_t now = millis();
  Pal p = pal();
  clear();
  drawWall(p);
  drawDealer(now, p);
  drawFelt(p);
  if (ph == Ph::Start) {
    drawStartScreen();
  } else if (ph == Ph::Over) {
    drawOverScreen(now);
  } else {
    bool reveal = hole_up || ph == Ph::Result;
    drawHand(dl, ROW_D, !reveal, p, now);
    drawHand(pl, ROW_P, false, p, now);
    drawTotal(dl, ROW_D, reveal ? dl.n : 0, now);
    drawTotal(pl, ROW_P, pl.n, now);
    if (ph == Ph::Result) {
      const char *r = resultText();
      bool won = res[hands_done - 1] > 0;
      bool flash = won && (int32_t)(now - result_ms) < 1600 && ((now - result_ms) / 200) % 2;
      int w = textWidth(r, 2);
      text(r, HAND_X + (HAND_W - w) / 2, ROW_D + CH + 2, 2, won ? (flash ? LIT_INK : HOT_INK) : LIT_INK);
    }
  }
  drawSide(now);
  if (bubbleOn(now)) drawBubble(p);
  if (theme::current() == theme::C64) {  // the machine's border (the app draws the whole panel)
    const theme::Def &d = theme::def();
    rect(0, 0, W, d.border_w, d.border);
    rect(0, H - d.border_w, W, d.border_w, d.border);
    rect(0, 0, d.border_w, H, d.border);
    rect(W - d.border_w, 0, d.border_w, H, d.border);
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// Input and loop
// ---------------------------------------------------------------------------------------------------------------------

void setteMezzoEnter()
{
  uint32_t now = millis();
  for (int i = 0; i < EV_COUNT; i++) last_line[i] = -1;
  if (ph == Ph::Deal || ph == Ph::Player || ph == Ph::Dealer) {
    // back in the middle of a hand: the cards stay on the table, the dealer carries on
    for (int i = 0; i < pl.n; i++) pl.born[i] = now - 1000;
    for (int i = 0; i < dl.n; i++) dl.born[i] = now - 1000;
    if (ph == Ph::Deal) ph = Ph::Player;
    if (ph == Ph::Dealer) {
      dealer_next_ms = now + 400;
      hole_up = false;
    }
  } else if (ph == Ph::Over) {  // a finished match: a new one
    newMatch();
    ph = Ph::Start;
  }
  lock_until = now + 300;
  touching = false;
  knock_n = 0;
  missed_ms = 0;
  Motion_TakeKnock();  // forget old knocks
  jingle_n = 0;
  last_input_ms = now;
  nudge_ms = now;
  blink_at = now + 2000 + esp_random() % 2000;
  bubble[0] = 0;
  bubble_until = 0;
  react = -1;
  if (ph == Ph::Start) {
    say(EV_START);
    bubble_until = now + 3000;
  }
}

void setteMezzoExit()
{
  jingle_n = 0;
  Sfx_Stop();
}

bool setteMezzoGesture(Gesture g, int x, int y)
{
  if (g == Gesture::LongPress) return true;
  // Tap, and an up/down swipe too: a sloppy tap. (Left/right swipes are the framework's: back to the Play menu.)
  if (g != Gesture::Tap && g != Gesture::SwipeUp && g != Gesture::SwipeDown) return false;
  uint32_t now = millis();
  last_input_ms = now;
  nudge_ms = now;
  state.dirty = true;
  if (x < DLR_W) {  // poke the dealer
    if (!bubbleOn(now)) say(EV_POKE);
    return true;
  }
  if (x < SIDE_X - 6) return true;
  if (y < BTN_Y0 - 2) return true;
  if ((int32_t)(now - lock_until) < 0) return true;
  if (ph == Ph::Start || ph == Ph::Result || ph == Ph::Over) {
    dealAction();
  } else if (ph == Ph::Player) {
    if (y < BTN_Y0 + BTN_H + (BTN_PITCH - BTN_H) / 2) hit();
    else stand();
  }
  return true;
}

void setteMezzoTouch(bool down, int, int)
{
  touching = down;
  if (down) {
    last_down_ms = millis();
    knock_n = 0;  // a finger on the glass settles it: no knock action after a tap
  } else {
    last_up_ms = millis();
  }
}

// Is the touch driver's last edge within 250 ms of t?
bool touchNear(uint32_t t)
{
  int32_t d = (int32_t)(last_down_ms - t), u = (int32_t)(last_up_ms - t);
  return touching || (d > -250 && d < 250) || (u > -250 && u < 250);
}

void setteMezzoTick()
{
  uint32_t now = millis();
  // Knocks. One that comes while a beep shakes the case, while the cards are moving or between hands' phases is dropped
  // (a double knock on the betting screen deals once; its second knock lands in the deal and is gone). A knock lands
  // slightly before the touch driver reports the finger (30 ms polling): a knock is acted on KNOCK_TOUCH_MS late at the
  // earliest, so touchNear() can tell a real knock from a finger landing on the glass.
  // The second knock of a pair whose first one was dropped is dropped too: alone it would stand.
  uint32_t t;
  while (Motion_NextKnock(t)) {
    bool listen = (int32_t)(t - beep_quiet_until) > 0 && (int32_t)(t - lock_until) >= 0 &&
                  (ph == Ph::Player || ph == Ph::Start || ph == Ph::Result || ph == Ph::Over);
    if (!listen) {
      missed_ms = t;
    } else if (missed_ms && t - missed_ms <= KNOCK_PAIR_MS) {
      missed_ms = 0;
    } else {
      if (knock_n == 1 && t - knock_t[0] <= KNOCK_PAIR_MS) {
        knock_t[1] = t;
        knock_n = 2;
      } else if (knock_n == 0) {
        knock_t[0] = t;
        knock_n = 1;
      }
      state.dirty = true;
    }
  }
  if (knock_n) {
    // signed: a knock can land just after `now` was read
    int32_t since0 = (int32_t)(now - knock_t[0]), since = (int32_t)(now - knock_t[knock_n - 1]);
    bool finger = touchNear(knock_t[0]) || (knock_n == 2 && touchNear(knock_t[1]));
    int n = 0;
    if (ph != Ph::Player) n = since0 >= (int32_t)KNOCK_TOUCH_MS ? 1 : 0;    // betting / result: deal now
    else if (knock_n == 2) n = since >= (int32_t)KNOCK_TOUCH_MS ? 2 : 0;  // a pair: hit
    else if (since0 > (int32_t)KNOCK_PAIR_MS) n = 1;                    // no second knock came: stand
    if (n) {
      knock_n = 0;
      state.dirty = true;
      if (!finger) knockAction(n);
    }
  }

  if (ph == Ph::Deal && (int32_t)(now - phase_ms) >= 0) {
    // the deal is down: your turn (one card cannot make 7½)
    ph = Ph::Player;
    state.dirty = true;
  }
  if (ph == Ph::Dealer && (int32_t)(now - phase_ms) >= 0) {
    if (total(pl, pl.n) > LIMIT) {  // the player busted: no draw, show it
      settle();
      state.dirty = true;
    } else if (dealer_next_ms && (int32_t)(now - dealer_next_ms) >= 0) {
      if (!hole_up) {  // turn his card
        hole_up = true;
        beep(440, 18);
        dealer_next_ms = now + 650;
      } else if (total(dl, dl.n) < BANK_STANDS && dl.n < MAX_CARDS) {  // stands on 5 or more
        addCard(dl, now);
        beep(520, 18);
        dealer_next_ms = now + 700;
      } else {
        dealer_next_ms = 0;
        settle();
      }
      state.dirty = true;
    }
  }
  if (ph == Ph::Result && hands_done >= HANDS && (int32_t)(now - result_ms) > (int32_t)OVER_MS) {  // the match is over
    endMatch();
    state.dirty = true;
  }
  // the dealer gets bored
  if ((ph == Ph::Start || ph == Ph::Player || (ph == Ph::Result && hands_done < HANDS)) && (int32_t)(now - last_input_ms) > 20000 && (int32_t)(now - nudge_ms) > 20000 && !bubbleOn(now)) {
    say(EV_IDLE);
    state.dirty = true;
  }
  if (jingle_n && jingle_i < jingle_n && (int32_t)(now - jingle_next) >= 0) {
    beep(jingle_hz[jingle_i], jingle_ms[jingle_i]);
    jingle_next = now + jingle_ms[jingle_i] + 35;
    jingle_i++;
  }
}

uint32_t setteMezzoFrameMs()
{
  uint32_t now = millis();
  bool anim = ph == Ph::Deal || ph == Ph::Dealer || bubbleOn(now) || ((ph == Ph::Result || ph == Ph::Over) && (int32_t)(now - result_ms) < 2500);
  for (int i = 0; i < pl.n && !anim; i++) anim = (int32_t)(now - pl.born[i]) < (int32_t)SLIDE_MS + 50;
  for (int i = 0; i < dl.n && !anim; i++) anim = (int32_t)(now - dl.born[i]) < (int32_t)SLIDE_MS + 50;
  return anim ? 40 : 70;  // 70: still fine enough for the 150 ms blink
}

}  // namespace

const App APP_SETTEMEZZO = { "settemezzo", "7½", "7½", "7½", "7½", iconSetteMezzo, true, true, setteMezzoEnter, setteMezzoExit, setteMezzoDraw, setteMezzoGesture, setteMezzoTick, setteMezzoFrameMs, nullptr, nullptr, setteMezzoTouch };

#endif
