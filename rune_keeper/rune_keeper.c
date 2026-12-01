// Rune Keeper: raise a dragon on runes forged from your own cards.
// Privacy: card IDs are never stored, only a salted 32-bit hash. Read-only, nothing is emulated.
#include <furi.h>
#include <stdlib.h>
#include <furi_hal_rtc.h>
#include <furi_hal_random.h>
#include <gui/gui.h>
#include <gui/elements.h>
#include <input/input.h>
#include <storage/storage.h>
#include <notification/notification_messages.h>
#include <nfc/nfc.h>
#include <nfc/nfc_scanner.h>
#include <nfc/protocols/iso14443_3a/iso14443_3a_poller_sync.h>
#include <lfrfid/lfrfid_worker.h>
#include <lfrfid/protocols/lfrfid_protocols.h>
#include <toolbox/protocols/protocol_dict.h>

/* ------------------------------------------------------------------ data */
typedef enum { ElFire, ElFrost, ElStorm, ElEarth, ElLight, ElN } Elem;
static const char* EL_NAME[] = {"Fire", "Frost", "Storm", "Earth", "Light"};
static const char* RAR_NAME[] = {"", "Common", "Rare", "Epic", "Legend"};
static const char* STAGE_NAME[] = {"Egg", "Hatchling", "Drake", "Dragon", "Elder"};

#define MAX_TAGS  64
#define MAX_RUNES 12
#define MAGIC     0x524B5031u

typedef struct {
    uint8_t elem, rarity, power, pad;
} Rune;

typedef struct {
    uint32_t magic;
    uint16_t level, floor;
    uint32_t xp, last_ts;
    int16_t hunger;
    uint16_t gold, shards, wins;
    uint16_t aff[ElN];
    uint8_t tag_n, rune_n, tag_next, pad;
    uint32_t tag_hash[MAX_TAGS];
    uint16_t tag_day[MAX_TAGS];
    Rune runes[MAX_RUNES];
} Save;

typedef enum { ScrLair, ScrScan, ScrBag, ScrHunt } Screen;
typedef enum { PhAim, PhShow, PhWind, PhAlert, PhEnd } Phase;
typedef enum { EvInput, EvNfc, EvLf } EvType;

typedef struct {
    EvType type;
    InputEvent input;
    uint32_t protos;
    ProtocolId lf;
} Ev;

typedef struct {
    uint8_t kind; // 0 slime 1 skeleton 2 wraith 3 knight 4 wyrm
    int16_t ehp, emax, eatk;
    int16_t dhp, dmax, datk;
    uint8_t weak;
    int16_t breath;
    Phase ph;
    uint32_t t0, wait;
    float mk, speed;
    int8_t dir;
    int16_t zc, zw;
    char fx[20];
    bool won;
} Battle;

typedef struct {
    FuriMessageQueue* q;
    ViewPort* vp;
    Gui* gui;
    NotificationApp* notif;
    FuriMutex* mx;
    Save s;
    Screen scr;
    uint8_t menu, bag_sel, bag_top;
    bool msg_on, next_on;
    char msg[4][28];
    char next[4][28];
    uint32_t frame;
    // scanning
    bool lf_mode, lf_running;
    Nfc* nfc;
    NfcScanner* scanner;
    ProtocolDict* dict;
    LFRFIDWorker* lf;
    Battle b;
} App;

static const char* ENEMY_NAME[] = {"Slime", "Skeleton", "Wraith", "Baron's Knight", "Baron's Wyrm"};

/* --------------------------------------------------------------- helpers */
static uint32_t now_ts(void) {
    return furi_hal_rtc_get_timestamp();
}
static uint16_t today(void) {
    return (uint16_t)(now_ts() / 86400u);
}
static uint32_t rnd(uint32_t n) {
    return n ? furi_hal_random_get() % n : 0;
}
static uint8_t stage_of(uint16_t lvl) {
    return lvl < 3 ? 0 : lvl < 6 ? 1 : lvl < 10 ? 2 : lvl < 15 ? 3 : 4;
}
static uint32_t xp_need(uint16_t lvl) {
    return 30 + lvl * 20;
}
static uint8_t dominant(const Save* s) {
    uint8_t d = 0;
    for(uint8_t i = 1; i < ElN; i++)
        if(s->aff[i] > s->aff[d]) d = i;
    return d;
}
static bool has_aff(const Save* s) {
    for(uint8_t i = 0; i < ElN; i++)
        if(s->aff[i]) return true;
    return false;
}
static uint32_t fnv(const uint8_t* d, size_t n, uint32_t h) {
    for(size_t i = 0; i < n; i++) {
        h ^= d[i];
        h *= 16777619u;
    }
    return h;
}
static uint32_t mix(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static void msg(App* a, const char* l0, const char* l1, const char* l2, const char* l3) {
    const char* l[4] = {l0, l1, l2, l3};
    bool queue = a->msg_on && !a->next_on;
    for(int i = 0; i < 4; i++) {
        if(queue)
            strlcpy(a->next[i], l[i] ? l[i] : "", sizeof(a->next[i]));
        else
            strlcpy(a->msg[i], l[i] ? l[i] : "", sizeof(a->msg[i]));
    }
    if(queue) a->next_on = true;
    a->msg_on = true;
}

/* ------------------------------------------------------------- save/load */
static void save_game(App* a) {
    a->s.magic = MAGIC;
    Storage* st = furi_record_open(RECORD_STORAGE);
    storage_simply_mkdir(st, STORAGE_APP_DATA_PATH_PREFIX);
    File* f = storage_file_alloc(st);
    if(storage_file_open(f, APP_DATA_PATH("save.bin"), FSAM_WRITE, FSOM_CREATE_ALWAYS))
        storage_file_write(f, &a->s, sizeof(Save));
    storage_file_close(f);
    storage_file_free(f);
    furi_record_close(RECORD_STORAGE);
}

static void load_game(App* a) {
    bool ok = false;
    Storage* st = furi_record_open(RECORD_STORAGE);
    File* f = storage_file_alloc(st);
    if(storage_file_open(f, APP_DATA_PATH("save.bin"), FSAM_READ, FSOM_OPEN_EXISTING))
        ok = storage_file_read(f, &a->s, sizeof(Save)) == sizeof(Save) && a->s.magic == MAGIC;
    storage_file_close(f);
    storage_file_free(f);
    furi_record_close(RECORD_STORAGE);
    if(!ok) {
        memset(&a->s, 0, sizeof(Save));
        a->s.level = 1;
        a->s.hunger = 80;
        a->s.gold = 10;
        a->s.shards = 5;
        a->s.last_ts = now_ts();
        msg(a, "A dragon egg!", "Touch your own cards", "to forge runes, then", "feed them to the egg.");
    }
}

// Hunger drops 1 point per 30 minutes of real time
static void apply_time(App* a) {
    uint32_t t = now_ts();
    if(t < a->s.last_ts) {
        a->s.last_ts = t;
        return;
    }
    uint32_t steps = (t - a->s.last_ts) / 1800u;
    if(!steps) return;
    a->s.last_ts += steps * 1800u;
    int32_t h = a->s.hunger - (int32_t)steps;
    a->s.hunger = h < 0 ? 0 : h;
}

static void gain_xp(App* a, uint32_t x) {
    uint8_t st0 = stage_of(a->s.level);
    a->s.xp += x;
    bool up = false;
    while(a->s.xp >= xp_need(a->s.level)) {
        a->s.xp -= xp_need(a->s.level);
        a->s.level++;
        up = true;
    }
    if(!up) return;
    uint8_t st1 = stage_of(a->s.level);
    static char l1[28];
    snprintf(l1, sizeof(l1), "Level %u!", a->s.level);
    if(st1 != st0) {
        static char l2[28];
        snprintf(l2, sizeof(l2), "It is now a %s!", STAGE_NAME[st1]);
        msg(a, st0 == 0 ? "The egg hatched!" : "Your dragon grew!", l1, l2, st0 == 0 ? "Now it can hunt." : "");
    } else {
        msg(a, "Level up!", l1, "", "");
    }
    notification_message(a->notif, &sequence_success);
}

/* ---------------------------------------------------------------- drawing */
static void fill_tri(Canvas* c, int x0, int y0, int x1, int y1, int x2, int y2) {
    int px[3] = {x0, x1, x2}, py[3] = {y0, y1, y2};
    int miny = MIN(y0, MIN(y1, y2)), maxy = MAX(y0, MAX(y1, y2));
    for(int y = miny; y <= maxy; y++) {
        int lo = 1000, hi = -1000;
        for(int e = 0; e < 3; e++) {
            int xa = px[e], ya = py[e], xb = px[(e + 1) % 3], yb = py[(e + 1) % 3];
            if(ya == yb) {
                if(y == ya) {
                    lo = MIN(lo, MIN(xa, xb));
                    hi = MAX(hi, MAX(xa, xb));
                }
            } else if(y >= MIN(ya, yb) && y <= MAX(ya, yb)) {
                int x = xa + (y - ya) * (xb - xa) / (yb - ya);
                lo = MIN(lo, x);
                hi = MAX(hi, x);
            }
        }
        if(hi >= lo) canvas_draw_line(c, lo, y, hi, y);
    }
}

typedef struct {
    int cx, cy, dir;
    float s;
} Tf;
#define PX(t, dx) ((t).cx + (int)((t).dir * (dx) * (t).s))
#define PY(t, dy) ((t).cy + (int)((dy) * (t).s))

static void tri(Canvas* c, Tf t, float ax, float ay, float bx, float by, float qx, float qy) {
    fill_tri(c, PX(t, ax), PY(t, ay), PX(t, bx), PY(t, by), PX(t, qx), PY(t, qy));
}

static void draw_dragon(
    Canvas* c, int cx, int cy, float s, int dir, uint8_t stage, int el, bool flap, bool blink) {
    Tf t = {cx, cy, dir, s};
    int r = (int)(7 * s);
    if(r < 2) r = 2;
    // tail
    float tx[] = {-5, -10, -15, -19}, ty[] = {2, 4, 2, -2};
    for(int i = 0; i < 3; i++) {
        canvas_draw_line(c, PX(t, tx[i]), PY(t, ty[i]), PX(t, tx[i + 1]), PY(t, ty[i + 1]));
        canvas_draw_line(c, PX(t, tx[i]), PY(t, ty[i]) + 1, PX(t, tx[i + 1]), PY(t, ty[i + 1]) + 1);
    }
    tri(c, t, -19, -2, -23, -5, -21, 1);
    // wings (back)
    float f = flap ? 7 : 0;
    tri(c, t, -1, -4, -9, -20 + f, -13, -9 + f / 2);
    tri(c, t, -1, -4, 5, -6, -9, -20 + f);
    // body
    canvas_draw_disc(c, PX(t, 0), PY(t, 0), r);
    canvas_draw_disc(c, PX(t, 4), PY(t, 1), (int)(5 * s) + 1);
    // legs
    int lw = MAX(2, (int)(2 * s)), lh = MAX(2, (int)(5 * s));
    canvas_draw_box(c, PX(t, 4) - lw / 2, PY(t, 4), lw, lh);
    canvas_draw_box(c, PX(t, -4) - lw / 2, PY(t, 4), lw, lh);
    // neck + head
    tri(c, t, 2, -4, 7, 1, 10, -10);
    tri(c, t, 2, -4, 10, -10, 6, -11);
    canvas_draw_disc(c, PX(t, 10), PY(t, -11), MAX(2, (int)(3.5f * s)));
    tri(c, t, 11, -14, 18, -11, 11, -8);
    // horns
    if(stage >= 2) canvas_draw_line(c, PX(t, 9), PY(t, -13), PX(t, 5), PY(t, -19));
    if(stage >= 3) canvas_draw_line(c, PX(t, 11), PY(t, -14), PX(t, 9), PY(t, -20));
    if(stage >= 4) {
        tri(c, t, 4, -10, 2, -16, 7, -12);
        tri(c, t, 0, -6, -3, -12, 3, -8);
    }
    // wing bones and eye in white
    canvas_set_color(c, ColorWhite);
    canvas_draw_line(c, PX(t, -1), PY(t, -4), PX(t, -9), PY(t, -20 + f));
    if(!blink)
        canvas_draw_dot(c, PX(t, 12), PY(t, -12));
    else
        canvas_draw_line(c, PX(t, 11), PY(t, -12), PX(t, 13), PY(t, -12));
    canvas_set_color(c, ColorBlack);
    if(el < 0) return;
    // element marks
    switch(el) {
    case ElFire:
        tri(c, t, -23, -5, -26, -12, -21, -8);
        if(flap) tri(c, t, 19, -12, 24, -14, 23, -10);
        break;
    case ElFrost:
        tri(c, t, -6, -5, -7, -11, -3, -6);
        tri(c, t, 0, -7, 0, -13, 3, -7);
        break;
    case ElStorm:
        canvas_draw_line(c, PX(t, 7), PY(t, -27), PX(t, 10), PY(t, -23));
        canvas_draw_line(c, PX(t, 10), PY(t, -23), PX(t, 7), PY(t, -22));
        canvas_draw_line(c, PX(t, 7), PY(t, -22), PX(t, 11), PY(t, -17));
        break;
    case ElEarth:
        canvas_set_color(c, ColorWhite);
        canvas_draw_frame(c, PX(t, -3) - 1, PY(t, -3), 3, 3);
        canvas_draw_frame(c, PX(t, 1) - 1, PY(t, -1), 3, 3);
        canvas_set_color(c, ColorBlack);
        break;
    case ElLight:
        canvas_draw_circle(c, PX(t, 10), PY(t, -20), MAX(2, (int)(3 * s)));
        break;
    }
}

static void draw_egg(Canvas* c, int cx, int cy, int wob, uint16_t lvl) {
    canvas_draw_disc(c, cx + wob, cy - 6, 7);
    canvas_draw_disc(c, cx + wob, cy, 8);
    canvas_set_color(c, ColorWhite);
    canvas_draw_line(c, cx + wob - 3, cy - 9, cx + wob - 1, cy - 6);
    canvas_draw_line(c, cx + wob - 1, cy - 6, cx + wob - 3, cy - 3);
    if(lvl >= 2) {
        canvas_draw_line(c, cx + wob + 2, cy - 1, cx + wob + 4, cy + 2);
        canvas_draw_line(c, cx + wob + 4, cy + 2, cx + wob + 2, cy + 4);
    }
    canvas_draw_dot(c, cx + wob - 4, cy - 10);
    canvas_set_color(c, ColorBlack);
}

static void draw_enemy(Canvas* c, uint8_t k, int cx, int cy, uint32_t fr) {
    int bob = (fr / 6) % 2;
    switch(k) {
    case 0: // slime
        canvas_draw_disc(c, cx, cy + 2 - bob, 8 - bob);
        canvas_draw_box(c, cx - 8, cy + 3, 17, 6);
        canvas_set_color(c, ColorWhite);
        canvas_draw_box(c, cx - 4, cy, 2, 2);
        canvas_draw_box(c, cx + 2, cy, 2, 2);
        canvas_set_color(c, ColorBlack);
        break;
    case 1: // skeleton
        canvas_draw_disc(c, cx, cy - 10, 4);
        canvas_draw_line(c, cx, cy - 6, cx, cy + 3);
        for(int i = 0; i < 3; i++)
            canvas_draw_line(c, cx - 4, cy - 4 + i * 2, cx + 4, cy - 4 + i * 2);
        canvas_draw_line(c, cx, cy + 3, cx - 3, cy + 9);
        canvas_draw_line(c, cx, cy + 3, cx + 3, cy + 9);
        canvas_draw_line(c, cx - 4, cy - 4, cx - 8, cy - 9 + bob * 2);
        canvas_draw_line(c, cx - 8, cy - 9 + bob * 2, cx - 8, cy - 18 + bob * 2);
        canvas_set_color(c, ColorWhite);
        canvas_draw_dot(c, cx - 2, cy - 11);
        canvas_draw_dot(c, cx + 1, cy - 11);
        canvas_set_color(c, ColorBlack);
        break;
    case 2: // wraith
        fill_tri(c, cx, cy - 12 - bob, cx - 10, cy + 9, cx + 10, cy + 9);
        canvas_draw_disc(c, cx, cy - 12 - bob, 5);
        canvas_set_color(c, ColorWhite);
        canvas_draw_box(c, cx - 3, cy - 13 - bob, 2, 2);
        canvas_draw_box(c, cx + 1, cy - 13 - bob, 2, 2);
        for(int x = -9; x < 10; x += 5)
            fill_tri(c, cx + x, cy + 9, cx + x + 2, cy + 5, cx + x + 4, cy + 9);
        canvas_set_color(c, ColorBlack);
        break;
    case 3: // knight
        canvas_draw_box(c, cx - 5, cy - 6, 10, 11);
        canvas_draw_disc(c, cx, cy - 10, 4);
        canvas_draw_box(c, cx - 4, cy - 11, 8, 4);
        canvas_draw_box(c, cx - 4, cy + 5, 3, 5);
        canvas_draw_box(c, cx + 1, cy + 5, 3, 5);
        canvas_draw_rframe(c, cx + 5, cy - 5, 6, 9, 1);
        canvas_draw_line(c, cx - 6, cy - 2, cx - 10, cy - 16 + bob * 2);
        canvas_draw_line(c, cx - 8, cy - 6 + bob, cx - 12, cy - 6 + bob);
        canvas_set_color(c, ColorWhite);
        canvas_draw_line(c, cx - 3, cy - 10, cx + 3, cy - 10);
        canvas_set_color(c, ColorBlack);
        break;
    default: // wyrm boss: a dark dragon facing left
        draw_dragon(c, cx + 2, cy + 2, 0.8f, -1, 3, -1, bob, false);
        break;
    }
}

static void draw_bar(Canvas* c, int x, int y, int w, int h, int v, int max) {
    canvas_draw_frame(c, x, y, w, h);
    if(max <= 0) return;
    int f = (w - 2) * MAX(0, MIN(v, max)) / max;
    canvas_draw_box(c, x + 1, y + 1, f, h - 2);
}

static void draw_lair(Canvas* c, App* a) {
    Save* s = &a->s;
    uint8_t st = stage_of(s->level);
    int el = has_aff(s) ? dominant(s) : -1;
    bool flap = (a->frame / 8) % 2;
    bool blink = (a->frame % 60) < 3;
    canvas_draw_line(c, 0, 50, 62, 50);
    for(int x = 2; x < 62; x += 7)
        canvas_draw_dot(c, x, 52);
    if(st == 0)
        draw_egg(c, 30, 41, ((a->frame / 4) % 8 == 0) ? 1 : 0, s->level);
    else {
        static const float sc[] = {0, 0.75f, 0.95f, 1.15f, 1.35f};
        draw_dragon(c, 32, 49 - (int)(9 * sc[st]), sc[st], 1, st, el, flap, blink);
    }
    if(s->hunger < 20) canvas_draw_str(c, 2, 9, "Hungry!");

    canvas_set_font(c, FontPrimary);
    canvas_draw_str(c, 66, 9, STAGE_NAME[st]);
    canvas_set_font(c, FontSecondary);
    char b[32];
    snprintf(b, sizeof(b), "Lv%u", s->level % 100);
    canvas_draw_str(c, 66, 19, b);
    draw_bar(c, 86, 13, 41, 6, s->xp, xp_need(s->level));
    canvas_draw_str(c, 66, 28, "Food");
    draw_bar(c, 90, 22, 37, 6, s->hunger, 100);
    snprintf(b, sizeof(b), "G%u Sh%u F%u", s->gold % 10000, s->shards % 1000, (s->floor + 1) % 1000);
    canvas_draw_str(c, 66, 38, b);
    canvas_draw_str(c, 66, 47, el < 0 ? "No element" : EL_NAME[el]);

    static const char* items[] = {"Scan", "Feed", "Hunt"};
    for(int i = 0; i < 3; i++) {
        int x = 1 + i * 42;
        if(a->menu == i) {
            canvas_draw_rbox(c, x, 54, 40, 10, 2);
            canvas_set_color(c, ColorWhite);
        }
        canvas_draw_str_aligned(c, x + 20, 62, AlignCenter, AlignBottom, items[i]);
        canvas_set_color(c, ColorBlack);
    }
}

static void draw_scan(Canvas* c, App* a) {
    canvas_set_font(c, FontPrimary);
    canvas_draw_str_aligned(c, 64, 2, AlignCenter, AlignTop, "Rune Forge");
    canvas_set_font(c, FontSecondary);
    // anvil with a pulsing rune
    canvas_draw_box(c, 12, 38, 26, 5);
    canvas_draw_box(c, 18, 43, 14, 6);
    canvas_draw_box(c, 14, 49, 22, 3);
    int p = (a->frame / 5) % 3;
    canvas_draw_line(c, 25, 18 - p, 31, 25);
    canvas_draw_line(c, 31, 25, 25, 33 + p);
    canvas_draw_line(c, 25, 33 + p, 19, 25);
    canvas_draw_line(c, 19, 25, 25, 18 - p);
    canvas_draw_line(c, 25, 21, 25, 30);
    canvas_draw_str(c, 46, 24, a->lf_mode ? "Touch YOUR fob" : "Touch YOUR card");
    canvas_draw_str(c, 46, 34, a->lf_mode ? "(125 kHz)" : "(NFC)");
    canvas_draw_str(c, 46, 44, "1 rune a day");
    canvas_draw_str_aligned(
        c, 64, 63, AlignCenter, AlignBottom, a->lf_mode ? "< > NFC" : "< > 125 kHz");
}

static void draw_bag(Canvas* c, App* a) {
    Save* s = &a->s;
    canvas_set_font(c, FontPrimary);
    canvas_draw_str(c, 0, 9, "Feed");
    canvas_set_font(c, FontSecondary);
    char b[32];
    snprintf(b, sizeof(b), "G%u Sh%u Food%d", s->gold, s->shards, s->hunger);
    canvas_draw_str_aligned(c, 127, 9, AlignRight, AlignBottom, b);
    canvas_draw_line(c, 0, 11, 127, 11);
    int n = 2 + s->rune_n;
    for(int row = 0; row < 5; row++) {
        int i = a->bag_top + row;
        if(i >= n) break;
        if(i == 0) snprintf(b, sizeof(b), "Meat  (8 gold)  +30 food");
        else if(i == 1) snprintf(b, sizeof(b), "Forge rune (5 shards)");
        else {
            Rune* r = &s->runes[i - 2];
            snprintf(b, sizeof(b), "%s %s rune  pow %u", RAR_NAME[r->rarity], EL_NAME[r->elem], r->power);
        }
        int y = 13 + row * 10;
        if(i == a->bag_sel) {
            canvas_draw_box(c, 0, y, 124, 10);
            canvas_set_color(c, ColorWhite);
        }
        canvas_draw_str(c, 2, y + 8, b);
        canvas_set_color(c, ColorBlack);
    }
    if(n > 5) elements_scrollbar(c, a->bag_sel, n);
    if(s->rune_n == 0) canvas_draw_str(c, 2, 42, "No runes yet: Scan cards!");
}

static void draw_hunt(Canvas* c, App* a) {
    Battle* b = &a->b;
    canvas_set_font(c, FontSecondary);
    canvas_draw_str(c, 0, 8, ENEMY_NAME[b->kind]);
    draw_bar(c, 80, 2, 47, 6, b->ehp, b->emax);
    char t[24];
    snprintf(t, sizeof(t), "weak: %s", EL_NAME[b->weak]);
    canvas_draw_str(c, 0, 17, t);

    uint8_t st = stage_of(a->s.level);
    static const float sc[] = {0, 0.5f, 0.6f, 0.7f, 0.8f};
    int dx = (b->ph == PhShow && b->fx[0] != 'D' && b->fx[0] != 'O' && b->fx[0] != 'T') ? 4 : 0;
    draw_dragon(
        c, 22 + dx, 40, sc[st], 1, st, has_aff(&a->s) ? dominant(&a->s) : -1, (a->frame / 6) % 2, false);
    int shake = (b->ph == PhShow && dx) ? ((a->frame % 2) ? 1 : -1) : 0;
    draw_enemy(c, b->kind, 100 + shake, 34, a->frame);
    if(b->ph == PhAlert) {
        canvas_set_font(c, FontPrimary);
        canvas_draw_str_aligned(c, 100, 22, AlignCenter, AlignBottom, "!!");
        canvas_draw_str_aligned(c, 58, 30, AlignCenter, AlignCenter, "DOWN!");
        canvas_set_font(c, FontSecondary);
    }
    if(b->ph == PhShow && b->fx[0]) {
        canvas_set_font(c, FontPrimary);
        canvas_draw_str_aligned(c, 60, 26, AlignCenter, AlignCenter, b->fx);
        canvas_set_font(c, FontSecondary);
    }
    // own hp + breath
    draw_bar(c, 0, 48, 40, 5, b->dhp, b->dmax);
    draw_bar(c, 44, 48, 22, 5, b->breath, 100);
    if(b->breath >= 100) canvas_draw_str(c, 70, 53, "UP:breath");
    // timing bar
    if(b->ph == PhAim) {
        canvas_draw_frame(c, 0, 56, 128, 8);
        int zx = 14 + b->zc - b->zw / 2;
        canvas_draw_box(c, zx, 57, b->zw, 6);
        canvas_set_color(c, ColorXOR);
        canvas_draw_box(c, 14 + (int)b->mk - 1, 55, 3, 9);
        canvas_set_color(c, ColorBlack);
    } else if(b->ph == PhWind) {
        canvas_draw_str_aligned(c, 64, 63, AlignCenter, AlignBottom, "watch the enemy...");
    }
}

static void draw_cb(Canvas* c, void* ctx) {
    App* a = ctx;
    furi_mutex_acquire(a->mx, FuriWaitForever);
    canvas_clear(c);
    canvas_set_font(c, FontSecondary);
    switch(a->scr) {
    case ScrLair: draw_lair(c, a); break;
    case ScrScan: draw_scan(c, a); break;
    case ScrBag: draw_bag(c, a); break;
    case ScrHunt: draw_hunt(c, a); break;
    }
    if(a->msg_on) {
        canvas_set_color(c, ColorWhite);
        canvas_draw_box(c, 4, 6, 120, 52);
        canvas_set_color(c, ColorBlack);
        canvas_draw_rframe(c, 4, 6, 120, 52, 3);
        canvas_set_font(c, FontPrimary);
        canvas_draw_str_aligned(c, 64, 16, AlignCenter, AlignBottom, a->msg[0]);
        canvas_set_font(c, FontSecondary);
        for(int i = 1; i < 4; i++)
            canvas_draw_str_aligned(c, 64, 17 + i * 10, AlignCenter, AlignBottom, a->msg[i]);
    }
    furi_mutex_release(a->mx);
}

/* --------------------------------------------------------------- scanning */
static void scan_cb(NfcScannerEvent e, void* ctx) {
    App* a = ctx;
    if(e.type != NfcScannerEventTypeDetected) return;
    uint32_t m = 0;
    for(size_t i = 0; i < e.data.protocol_num; i++)
        m |= 1u << e.data.protocols[i];
    Ev ev = {.type = EvNfc, .protos = m};
    furi_message_queue_put(a->q, &ev, 0);
}

static void lf_cb(LFRFIDWorkerReadResult r, ProtocolId p, void* ctx) {
    App* a = ctx;
    if(r != LFRFIDWorkerReadDone) return;
    Ev ev = {.type = EvLf, .lf = p};
    furi_message_queue_put(a->q, &ev, 0);
}

static void scan_start(App* a) {
    if(!a->lf_mode) {
        a->scanner = nfc_scanner_alloc(a->nfc);
        nfc_scanner_start(a->scanner, scan_cb, a);
    } else {
        lfrfid_worker_start_thread(a->lf);
        lfrfid_worker_read_start(a->lf, LFRFIDWorkerReadTypeAuto, lf_cb, a);
        a->lf_running = true;
    }
    notification_message(a->notif, &sequence_blink_start_magenta);
}

static void scan_stop(App* a) {
    if(a->scanner) {
        nfc_scanner_stop(a->scanner);
        nfc_scanner_free(a->scanner);
        a->scanner = NULL;
    }
    if(a->lf_running) {
        lfrfid_worker_stop(a->lf);
        lfrfid_worker_stop_thread(a->lf);
        a->lf_running = false;
    }
    notification_message(a->notif, &sequence_blink_stop);
}

static const uint8_t SALT[] = "rune-keeper/v1";

// Turns a card hash into a rune. Same card gives a new roll every day.
static void forge_from_hash(App* a, uint32_t h, bool lf) {
    Save* s = &a->s;
    uint16_t d = today();
    int idx = -1;
    for(int i = 0; i < s->tag_n; i++)
        if(s->tag_hash[i] == h) idx = i;
    if(idx >= 0 && s->tag_day[idx] == d) {
        msg(a, "This rune sleeps", "You already used this", "card today.", "Come back tomorrow!");
        return;
    }
    if(s->rune_n >= MAX_RUNES) {
        msg(a, "Rune bag is full", "Feed some runes to", "your dragon first.", "");
        return;
    }
    bool first = idx < 0;
    if(first) {
        idx = s->tag_n < MAX_TAGS ? s->tag_n++ : (s->tag_next++ % MAX_TAGS);
        s->tag_hash[idx] = h;
    }
    s->tag_day[idx] = d;
    uint32_t roll = mix(h ^ (d * 2654435761u)) % 100;
    Rune r;
    r.rarity = roll < 58 ? 1 : roll < 86 ? 2 : roll < 97 ? 3 : 4;
    r.elem = lf ? ((h & 1) ? ElFire : ElEarth) : (uint8_t[]){ElFrost, ElStorm, ElLight}[h % 3];
    r.power = r.rarity * 3 + (mix(h) >> 8) % 3;
    r.pad = 0;
    s->runes[s->rune_n++] = r;
    static char l1[28], l2[28];
    snprintf(l1, sizeof(l1), "%s %s rune", RAR_NAME[r.rarity], EL_NAME[r.elem]);
    snprintf(l2, sizeof(l2), "Power %u", r.power);
    msg(a, r.rarity >= 3 ? "A mighty rune!" : "Rune forged!", l1, l2, first ? "New card: +20 XP" : "");
    if(first) gain_xp(a, 20);
    notification_message(a->notif, r.rarity >= 3 ? &sequence_success : &sequence_single_vibro);
    save_game(a);
}

static void handle_nfc(App* a, uint32_t m) {
    if(!(m & (1u << NfcProtocolIso14443_3a))) {
        msg(a, "Strange tongue", "This card type has no", "rune in it. Try a", "different card.");
        return;
    }
    Iso14443_3aData* d = iso14443_3a_alloc();
    if(iso14443_3a_poller_sync_read(a->nfc, d) == Iso14443_3aErrorNone && d->uid_len) {
        // random-UID cards (0x08...) change every tap: use the card type instead
        uint32_t h = fnv(SALT, sizeof(SALT), 2166136261u);
        if(d->uid_len == 4 && d->uid[0] == 0x08)
            h = fnv(d->atqa, 2, fnv(&d->sak, 1, h ^ 0x5A5A));
        else
            h = fnv(d->uid, d->uid_len, h);
        forge_from_hash(a, h, false);
    } else {
        msg(a, "Lost the card", "Hold it still and", "try again.", "");
    }
    iso14443_3a_free(d);
}

static void handle_lf(App* a, ProtocolId p) {
    uint8_t buf[16] = {0};
    size_t n = protocol_dict_get_data_size(a->dict, p);
    if(n > sizeof(buf)) n = sizeof(buf);
    protocol_dict_get_data(a->dict, p, buf, n);
    uint32_t h = fnv(SALT, sizeof(SALT), 2166136261u ^ (uint32_t)p);
    h = fnv(buf, n, h);
    forge_from_hash(a, h, true);
}

/* ----------------------------------------------------------------- battle */
static void battle_aim(App* a) {
    Battle* b = &a->b;
    b->ph = PhAim;
    b->mk = 0;
    b->dir = 1;
    b->zw = MAX(8, 26 - a->s.floor);
    b->zc = 20 + rnd(60);
    b->speed = 55.0f + a->s.floor * 6.0f;
    b->t0 = furi_get_tick();
}

static void battle_show(App* a, const char* fx, uint32_t ms) {
    strlcpy(a->b.fx, fx, sizeof(a->b.fx));
    a->b.ph = PhShow;
    a->b.t0 = furi_get_tick();
    a->b.wait = ms;
}

static void hunt_start(App* a) {
    Save* s = &a->s;
    if(stage_of(s->level) == 0) {
        msg(a, "Not yet", "The egg must hatch.", "Feed it runes until", "level 3.");
        return;
    }
    if(s->hunger < 15) {
        msg(a, "Too hungry", "Your dragon won't hunt", "on an empty belly.", "Feed it first.");
        return;
    }
    Battle* b = &a->b;
    memset(b, 0, sizeof(Battle));
    bool boss = (s->floor % 5) == 4;
    b->kind = boss ? 4 : MIN(3u, (uint32_t)(s->floor / 2 + rnd(2)));
    b->emax = b->ehp = (12 + s->floor * 7) * (boss ? 2 : 1);
    b->eatk = (int16_t)((3 + s->floor * 1.2f) * (boss ? 1.5f : 1.0f));
    b->dmax = b->dhp = 25 + s->level * 6;
    uint16_t maxaff = s->aff[dominant(s)];
    b->datk = 4 + s->level * 2 + maxaff / 3;
    b->weak = rnd(ElN);
    a->scr = ScrHunt;
    battle_aim(a);
}

static void enemy_turn(App* a) {
    a->b.ph = PhWind;
    a->b.t0 = furi_get_tick();
    a->b.wait = 600 + rnd(1000);
}

static void battle_end(App* a, bool won) {
    Save* s = &a->s;
    a->b.ph = PhEnd;
    if(won) {
        bool boss = a->b.kind == 4;
        uint16_t g = 5 + s->floor * 3, sh = boss ? 4 : 1;
        s->gold += g;
        s->shards += sh;
        s->wins++;
        s->floor++;
        s->hunger = MAX(0, s->hunger - 8);
        static char l1[28], l2[28];
        snprintf(l1, sizeof(l1), "+%u gold  +%u shards", g, sh);
        snprintf(l2, sizeof(l2), "Next: floor %u", s->floor + 1);
        msg(a, boss ? "The Wyrm falls!" : "Victory!", l1, l2, "");
        gain_xp(a, 15 + s->floor * 5);
        notification_message(a->notif, &sequence_success);
    } else {
        s->hunger = MAX(0, s->hunger - 15);
        msg(a, "Retreat...", "Your dragon flies back", "to the lair to rest.", "Feed it and try again.");
        notification_message(a->notif, &sequence_error);
    }
    a->scr = ScrLair;
    save_game(a);
}

static void deal(App* a, int dmg, const char* label) {
    Battle* b = &a->b;
    if(dominant(&a->s) == b->weak && has_aff(&a->s)) dmg = dmg * 3 / 2;
    b->ehp -= dmg;
    char fx[20];
    snprintf(fx, sizeof(fx), "%s %d", label, dmg);
    battle_show(a, fx, 650);
    notification_message(a->notif, &sequence_single_vibro);
}

static void battle_input(App* a, InputKey k) {
    Battle* b = &a->b;
    if(k == InputKeyBack) {
        battle_end(a, false);
        return;
    }
    if(b->ph == PhAim) {
        if(k == InputKeyUp && b->breath >= 100) {
            b->breath = 0;
            deal(a, b->datk * 3, "BREATH");
        } else if(k == InputKeyOk) {
            int dist = abs((int)b->mk - b->zc);
            if(dist <= 2) {
                b->breath = MIN(100, b->breath + 35);
                deal(a, b->datk * 2, "CRIT");
            } else if(dist <= b->zw / 2) {
                b->breath = MIN(100, b->breath + 20);
                deal(a, b->datk, "Hit");
            } else {
                b->breath = MIN(100, b->breath + 5);
                battle_show(a, "Miss", 500);
            }
        }
    } else if(k == InputKeyDown) {
        if(b->ph == PhAlert) {
            b->breath = MIN(100, b->breath + 10);
            battle_show(a, "Dodged!", 500);
        } else if(b->ph == PhWind) {
            b->dhp -= b->eatk;
            battle_show(a, "Too early!", 600);
            notification_message(a->notif, &sequence_double_vibro);
        }
    }
}

static void battle_tick(App* a) {
    Battle* b = &a->b;
    uint32_t now = furi_get_tick();
    uint32_t el = now - b->t0;
    switch(b->ph) {
    case PhAim: {
        static uint32_t last;
        float dt = (now - last) / 1000.0f;
        if(dt > 0.1f) dt = 0.03f;
        last = now;
        b->mk += b->dir * b->speed * dt;
        if(b->mk >= 100) {
            b->mk = 100;
            b->dir = -1;
        }
        if(b->mk <= 0) {
            b->mk = 0;
            b->dir = 1;
        }
        break;
    }
    case PhShow:
        if(el >= b->wait) {
            if(b->ehp <= 0) battle_end(a, true);
            else if(b->dhp <= 0) battle_end(a, false);
            else if(b->fx[0] == 'D' || b->fx[0] == 'O' || b->fx[0] == 'T') battle_aim(a);
            else enemy_turn(a);
        }
        break;
    case PhWind:
        if(el >= b->wait) {
            b->ph = PhAlert;
            b->t0 = now;
            b->wait = MAX(250, 650 - a->s.floor * 15);
            notification_message(a->notif, &sequence_blink_red_100);
        }
        break;
    case PhAlert:
        if(el >= b->wait) {
            b->dhp -= b->eatk;
            battle_show(a, "Ouch!", 600);
            notification_message(a->notif, &sequence_double_vibro);
        }
        break;
    default: break;
    }
}

/* ------------------------------------------------------------------ input */
static void input_cb(InputEvent* e, void* ctx) {
    App* a = ctx;
    Ev ev = {.type = EvInput, .input = *e};
    furi_message_queue_put(a->q, &ev, FuriWaitForever);
}

static void bag_use(App* a) {
    Save* s = &a->s;
    if(a->bag_sel == 0) {
        if(s->gold < 8) msg(a, "Not enough gold", "Hunt monsters to", "earn gold.", "");
        else if(s->hunger >= 100) msg(a, "Full", "Your dragon is not", "hungry right now.", "");
        else {
            s->gold -= 8;
            s->hunger = MIN(100, s->hunger + 30);
        }
    } else if(a->bag_sel == 1) {
        if(s->shards < 5) msg(a, "Not enough shards", "Bosses and hunts", "drop rune shards.", "");
        else if(s->rune_n >= MAX_RUNES) msg(a, "Rune bag is full", "", "", "");
        else {
            s->shards -= 5;
            uint32_t h = furi_hal_random_get();
            Rune r = {.elem = h % ElN, .rarity = 1, .power = 3 + (h >> 8) % 3, .pad = 0};
            s->runes[s->rune_n++] = r;
            static char l1[28];
            snprintf(l1, sizeof(l1), "Common %s rune", EL_NAME[r.elem]);
            msg(a, "Forged from shards", l1, "", "");
        }
    } else {
        int i = a->bag_sel - 2;
        Rune r = s->runes[i];
        for(int k = i; k < s->rune_n - 1; k++)
            s->runes[k] = s->runes[k + 1];
        s->rune_n--;
        s->aff[r.elem] += r.power;
        s->hunger = MIN(100, s->hunger + 10 + r.power * 2);
        if(a->bag_sel >= 2 + s->rune_n && a->bag_sel > 0) a->bag_sel--;
        notification_message(a->notif, &sequence_single_vibro);
        gain_xp(a, r.power * 12);
    }
    save_game(a);
}

static bool on_input(App* a, InputEvent* in) {
    if(in->type != InputTypeShort && in->type != InputTypeRepeat) return true;
    InputKey k = in->key;
    if(a->msg_on) {
        if(k == InputKeyOk || k == InputKeyBack) {
            if(a->next_on) {
                memcpy(a->msg, a->next, sizeof(a->msg));
                a->next_on = false;
            } else
                a->msg_on = false;
        }
        return true;
    }
    switch(a->scr) {
    case ScrLair:
        if(k == InputKeyBack) return false;
        if(k == InputKeyLeft) a->menu = (a->menu + 2) % 3;
        if(k == InputKeyRight) a->menu = (a->menu + 1) % 3;
        if(k == InputKeyOk) {
            if(a->menu == 0) {
                a->scr = ScrScan;
                scan_start(a);
            } else if(a->menu == 1) {
                a->scr = ScrBag;
                a->bag_sel = 0;
                a->bag_top = 0;
            } else
                hunt_start(a);
        }
        break;
    case ScrScan:
        if(k == InputKeyBack) {
            scan_stop(a);
            a->scr = ScrLair;
        }
        if(k == InputKeyLeft || k == InputKeyRight) {
            scan_stop(a);
            a->lf_mode = !a->lf_mode;
            scan_start(a);
        }
        break;
    case ScrBag: {
        int n = 2 + a->s.rune_n;
        if(k == InputKeyBack) a->scr = ScrLair;
        if(k == InputKeyUp && a->bag_sel > 0) a->bag_sel--;
        if(k == InputKeyDown && a->bag_sel + 1 < n) a->bag_sel++;
        if(k == InputKeyOk) bag_use(a);
        if(a->bag_sel < a->bag_top) a->bag_top = a->bag_sel;
        if(a->bag_sel >= a->bag_top + 5) a->bag_top = a->bag_sel - 4;
        break;
    }
    case ScrHunt:
        if(in->type == InputTypeShort) battle_input(a, k);
        break;
    }
    return true;
}

/* ------------------------------------------------------------------- main */
int32_t rune_keeper_app(void* p) {
    UNUSED(p);
    App* a = malloc(sizeof(App));
    memset(a, 0, sizeof(App));
    a->q = furi_message_queue_alloc(8, sizeof(Ev));
    a->mx = furi_mutex_alloc(FuriMutexTypeNormal);
    a->notif = furi_record_open(RECORD_NOTIFICATION);
    a->nfc = nfc_alloc();
    a->dict = protocol_dict_alloc(lfrfid_protocols, LFRFIDProtocolMax);
    a->lf = lfrfid_worker_alloc(a->dict);
    load_game(a);
    apply_time(a);

    a->vp = view_port_alloc();
    view_port_draw_callback_set(a->vp, draw_cb, a);
    view_port_input_callback_set(a->vp, input_cb, a);
    a->gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(a->gui, a->vp, GuiLayerFullscreen);

    bool run = true;
    Ev ev;
    uint32_t last_time_check = furi_get_tick();
    while(run) {
        if(furi_message_queue_get(a->q, &ev, 30) == FuriStatusOk) {
            if(ev.type == EvInput) {
                furi_mutex_acquire(a->mx, FuriWaitForever);
                run = on_input(a, &ev.input);
                furi_mutex_release(a->mx);
            } else if(a->scr == ScrScan && !a->msg_on) {
                furi_mutex_acquire(a->mx, FuriWaitForever);
                scan_stop(a);
                if(ev.type == EvNfc && !a->lf_mode) handle_nfc(a, ev.protos);
                if(ev.type == EvLf && a->lf_mode) handle_lf(a, ev.lf);
                a->scr = ScrLair;
                furi_mutex_release(a->mx);
            }
        }
        furi_mutex_acquire(a->mx, FuriWaitForever);
        a->frame++;
        if(a->scr == ScrHunt && !a->msg_on) battle_tick(a);
        if(furi_get_tick() - last_time_check > 60000) {
            apply_time(a);
            last_time_check = furi_get_tick();
        }
        furi_mutex_release(a->mx);
        view_port_update(a->vp);
    }

    scan_stop(a);
    save_game(a);
    gui_remove_view_port(a->gui, a->vp);
    view_port_free(a->vp);
    furi_record_close(RECORD_GUI);
    lfrfid_worker_free(a->lf);
    protocol_dict_free(a->dict);
    nfc_free(a->nfc);
    furi_record_close(RECORD_NOTIFICATION);
    furi_mutex_free(a->mx);
    furi_message_queue_free(a->q);
    free(a);
    return 0;
}
