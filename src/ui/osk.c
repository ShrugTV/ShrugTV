/*
 * On-screen keyboard (osk.h). Android types into the Fire TV system IME (browse.md 3.2, settings.md 4.2); a native
 * webOS SDL app gets no system keyboard (browse-8, to be confirmed on the TV by P37), so the port draws the IME
 * itself, with the geometry and colours measured in reference shot 19 (1920 x 1080):
 *   panel 840 x 480 px, top corners ~12 px, a 96 px header strip #1C2128 (the IME's voice button is left out: voice
 *   search was dropped from the app, browse.md 3.2), body #191D23; keys 67 x 73 px on a 79.2 x 86 px grid from
 *   (29.5, 118) inside the panel, r 6 px, a 3 px #15181D shadow below; letter keys #272D34, shift / ?123 / delete #313A43, the action key #3A4B5D;
 *   labels Roboto 20 sp #BDC1C6, the digit hints of the top row 10 sp #868B8B in the top-right corner; the focused
 *   key white with dark labels, scaled 1.06 (71 x 78 px in the shot).
 * Layouts: OSK_LETTERS and OSK_SEARCH (qwerty with "?123" symbols; the action key is "done" or the magnifier),
 * OSK_NUMBERS (digits, the number dialog's typing mode: KeyboardType.Number) and OSK_HEX (colour code).
 * Keys: arrows on DOWN/REPEAT move the focus (no wrap); Up from the top row and Down from the bottom row leave the
 * keyboard (OSK_LEAVE_UP/DOWN); OK (click) presses the focused key; the remote's digits type digits; K_DEL deletes
 * before the cursor; K_ENTER submits. Text from a PC keyboard or the phone arrives through osk_text().
 * Colours are the system keyboard's, not skin tokens (the IME does not follow the app's skin).
 */
#include "osk.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
#include "text.h"
#include "theme.h"

#include <stdio.h>
#include <string.h>

#define PANEL_W 840.0f
#define HEADER_H 96.0f
#define KEY_X0 29.5f
#define KEY_Y0 (HEADER_H + 22.0f)
#define PITCH_X 79.2f
#define PITCH_Y 86.0f
#define KEY_W 67.0f
#define KEY_H 73.0f
#define BOTTOM_PAD 31.0f

#define C_HEADER 0xFF1C2128u
#define C_BODY 0xFF191D23u
#define C_KEY 0xFF272D34u
#define C_SPECIAL 0xFF313A43u
#define C_ACTION 0xFF3A4B5Du
#define C_FOCUS 0xFFFFFFFFu
#define C_LABEL 0xFFBDC1C6u
#define C_HINT 0xFF868B8Bu
#define C_LABEL_F 0xFF202124u
#define C_HINT_F 0xFF5F6368u
#define C_SHADOW 0xFF15181Du
#define FOCUS_SCALE 1.06f

typedef enum { KK_CHR, KK_SHIFT, KK_SYM, KK_LEFT, KK_RIGHT, KK_SPACE, KK_BKSP, KK_ACTION } KeyKind;
typedef struct { KeyKind kind; const char *chr; int span; } OKey;
typedef struct { int n; OKey k[10]; } ORow;
typedef struct { int rows; ORow r[4]; } OLayout;

#define C1(s) { KK_CHR, s, 1 }
static const OLayout L_LETTERS = { 4, {
    { 10, { C1("q"), C1("w"), C1("e"), C1("r"), C1("t"), C1("y"), C1("u"), C1("i"), C1("o"), C1("p") } },
    { 10, { C1("a"), C1("s"), C1("d"), C1("f"), C1("g"), C1("h"), C1("j"), C1("k"), C1("l"), C1(",") } },
    { 10, { { KK_SHIFT, NULL, 1 }, C1("z"), C1("x"), C1("c"), C1("v"), C1("b"), C1("n"), C1("m"), C1("."),
            { KK_BKSP, NULL, 1 } } },
    { 7, { { KK_SYM, "?123", 1 }, { KK_LEFT, NULL, 1 }, { KK_RIGHT, NULL, 1 }, { KK_SPACE, " ", 3 }, C1("-"), C1("_"),
           { KK_ACTION, NULL, 2 } } } } };
static const OLayout L_SYMBOLS = { 4, {
    { 10, { C1("1"), C1("2"), C1("3"), C1("4"), C1("5"), C1("6"), C1("7"), C1("8"), C1("9"), C1("0") } },
    { 10, { C1("@"), C1("#"), C1("$"), C1("%"), C1("&"), C1("*"), C1("+"), C1("="), C1("("), C1(")") } },
    { 10, { C1("!"), C1("\""), C1("'"), C1(":"), C1(";"), C1("/"), C1("?"), C1("<"), C1(">"), { KK_BKSP, NULL, 1 } } },
    { 7, { { KK_SYM, "ABC", 1 }, { KK_LEFT, NULL, 1 }, { KK_RIGHT, NULL, 1 }, { KK_SPACE, " ", 3 }, C1(","), C1("."),
           { KK_ACTION, NULL, 2 } } } } };
static const OLayout L_NUMBERS = { 2, {
    { 10, { C1("1"), C1("2"), C1("3"), C1("4"), C1("5"), C1("6"), C1("7"), C1("8"), C1("9"), C1("0") } },
    { 4, { { KK_LEFT, NULL, 2 }, { KK_RIGHT, NULL, 2 }, { KK_BKSP, NULL, 3 }, { KK_ACTION, NULL, 3 } } } } };
static const OLayout L_HEX = { 3, {
    { 10, { C1("1"), C1("2"), C1("3"), C1("4"), C1("5"), C1("6"), C1("7"), C1("8"), C1("9"), C1("0") } },
    { 8, { C1("A"), C1("B"), C1("C"), C1("D"), C1("E"), C1("F"), C1("#"), { KK_BKSP, NULL, 3 } } },
    { 3, { { KK_LEFT, NULL, 3 }, { KK_RIGHT, NULL, 3 }, { KK_ACTION, NULL, 4 } } } } };

static const OLayout *layout_of(const Osk *o)
{
    switch (o->layout) {
    case OSK_NUMBERS: return &L_NUMBERS;
    case OSK_HEX: return &L_HEX;
    default: return o->symbols ? &L_SYMBOLS : &L_LETTERS;
    }
}

static int unit_start(const ORow *r, int i)
{
    int u = 0;
    for (int j = 0; j < i; j++) u += r->k[j].span;
    return u;
}

static int u16_len(const char *s)
{
    int n = 0;
    while (*s) {
        unsigned char c = (unsigned char)*s;
        int len = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        n += len == 4 ? 2 : 1;
        for (int i = 0; i < len && *s; i++) s++;
    }
    return n;
}

void osk_init(Osk *o, int layout, const char *initial, int max_u16)
{
    memset(o, 0, sizeof *o);
    o->layout = layout;
    o->max_u16 = max_u16;
    snprintf(o->text, sizeof o->text, "%s", initial ? initial : "");
    o->cursor = (int)strlen(o->text);
}

/* inserts s at the cursor if it fits the UTF-16 limit and the buffer */
static int insert(Osk *o, const char *s)
{
    size_t n = strlen(o->text), add = strlen(s);
    if (!add || n + add >= sizeof o->text) return OSK_NONE;
    if (o->max_u16 > 0 && u16_len(o->text) + u16_len(s) > o->max_u16) return OSK_NONE;
    memmove(o->text + o->cursor + add, o->text + o->cursor, n - (size_t)o->cursor + 1);
    memcpy(o->text + o->cursor, s, add);
    o->cursor += (int)add;
    return OSK_CHANGED;
}

static int prev_cp(const Osk *o, int at)
{
    if (at <= 0) return 0;
    at--;
    while (at > 0 && ((unsigned char)o->text[at] & 0xC0) == 0x80) at--;
    return at;
}

static int next_cp(const Osk *o, int at)
{
    int n = (int)strlen(o->text);
    if (at >= n) return n;
    at++;
    while (at < n && ((unsigned char)o->text[at] & 0xC0) == 0x80) at++;
    return at;
}

static int backspace(Osk *o)
{
    if (o->cursor <= 0) return OSK_NONE;
    int p = prev_cp(o, o->cursor);
    memmove(o->text + p, o->text + o->cursor, strlen(o->text + o->cursor) + 1);
    o->cursor = p;
    return OSK_CHANGED;
}

static int press(Osk *o, const OKey *k)
{
    switch (k->kind) {
    case KK_CHR: {
        char buf[8];
        snprintf(buf, sizeof buf, "%s", k->chr);
        if (o->shift && !o->symbols && buf[0] >= 'a' && buf[0] <= 'z' && !buf[1]) buf[0] = (char)(buf[0] - 32);
        int r = insert(o, buf);
        if (o->shift && !o->symbols && buf[0] >= 'A' && buf[0] <= 'Z') o->shift = 0;   /* one-shot shift */
        return r;
    }
    case KK_SPACE: return insert(o, " ");
    case KK_SHIFT: o->shift = !o->shift; return OSK_MOVED;
    case KK_SYM:
        o->symbols = !o->symbols;
        o->shift = 0;
        return OSK_MOVED;
    case KK_LEFT: { int c = prev_cp(o, o->cursor); if (c == o->cursor) return OSK_NONE; o->cursor = c; return OSK_MOVED; }
    case KK_RIGHT: { int c = next_cp(o, o->cursor); if (c == o->cursor) return OSK_NONE; o->cursor = c; return OSK_MOVED; }
    case KK_BKSP: return backspace(o);
    case KK_ACTION: return OSK_SUBMIT;
    }
    return OSK_NONE;
}

static void clamp_focus(Osk *o)
{
    const OLayout *l = layout_of(o);
    if (o->row < 0) o->row = 0;
    if (o->row >= l->rows) o->row = l->rows - 1;
    if (o->col < 0) o->col = 0;
    if (o->col >= l->r[o->row].n) o->col = l->r[o->row].n - 1;
}

/* the key of row r under the centre of the focused key */
static int col_below(const OLayout *l, int from_row, int from_col, int r)
{
    const ORow *fr = &l->r[from_row];
    float centre = unit_start(fr, from_col) + fr->k[from_col].span / 2.0f;
    const ORow *tr = &l->r[r];
    for (int i = 0; i < tr->n; i++) {
        int s = unit_start(tr, i);
        if (centre >= s && centre < s + tr->k[i].span) return i;
    }
    return tr->n - 1;
}

int osk_key(Osk *o, const KeyEv *k)
{
    clamp_focus(o);
    const OLayout *l = layout_of(o);
    int move = k->act == KA_DOWN || k->act == KA_REPEAT;
    switch (k->code) {
    case K_LEFT:
        if (!move) return OSK_NONE;
        if (o->col == 0) return OSK_NONE;
        o->col--;
        return OSK_MOVED;
    case K_RIGHT:
        if (!move) return OSK_NONE;
        if (o->col >= l->r[o->row].n - 1) return OSK_NONE;
        o->col++;
        return OSK_MOVED;
    case K_UP:
        if (!move) return OSK_NONE;
        if (o->row == 0) return OSK_LEAVE_UP;
        o->col = col_below(l, o->row, o->col, o->row - 1);
        o->row--;
        return OSK_MOVED;
    case K_DOWN:
        if (!move) return OSK_NONE;
        if (o->row >= l->rows - 1) return OSK_LEAVE_DOWN;
        o->col = col_below(l, o->row, o->col, o->row + 1);
        o->row++;
        return OSK_MOVED;
    case K_OK: {
        if (k->act != KA_CLICK) return OSK_NONE;
        int r = press(o, &l->r[o->row].k[o->col]);
        clamp_focus(o);
        return r;
    }
    case K_ENTER: return k->act == KA_CLICK ? OSK_SUBMIT : OSK_NONE;
    case K_DEL: return move ? backspace(o) : OSK_NONE;
    default:
        if (k->code >= K_0 && k->code <= K_9 && k->act == KA_CLICK) {
            char d[2] = { (char)('0' + (k->code - K_0)), 0 };
            return insert(o, d);
        }
        return OSK_NONE;
    }
}

int osk_text(Osk *o, const char *utf8)
{
    if (!utf8) return OSK_NONE;
    char buf[OSK_TEXT_MAX];
    size_t n = 0;
    for (const char *p = utf8; *p && n + 1 < sizeof buf; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == 0x7F) continue;                     /* no control characters in a single-line field */
        if (o->layout == OSK_NUMBERS && (c < '0' || c > '9')) continue;   /* NumberInput.digits */
        buf[n++] = (char)c;
    }
    buf[n] = 0;
    if (!n) return OSK_NONE;
    /* insert as much as fits, one code point at a time */
    int changed = OSK_NONE;
    for (size_t i = 0; i < n;) {
        unsigned char c = (unsigned char)buf[i];
        size_t len = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        char cp[5] = { 0 };
        memcpy(cp, buf + i, len > n - i ? n - i : len);
        if (insert(o, cp) != OSK_CHANGED) break;
        changed = OSK_CHANGED;
        i += len;
    }
    return changed;
}

float osk_height(const Osk *o)
{
    const OLayout *l = layout_of(o);
    return KEY_Y0 + l->rows * PITCH_Y - (PITCH_Y - KEY_H) + BOTTOM_PAD;
}

static TextStyle sans(float sp, int weight)
{
    TextStyle s = text_style(sp, weight);
    s.family = FONT_SANS;
    s.tracking = 0;
    return s;
}

static void draw_label(const char *s, float sp, Rectf r, Argb c)
{
    TextStyle st = sans(sp, FW_REGULAR);
    TextMetrics m = text_measure(s, &st, NULL);
    /* the IME sits its labels 2.5 px below the centred line box (ref 19: x-height of "w" 749..769 in 718..791) */
    text_draw(s, &st, NULL, r.x + (r.w - m.w) / 2, r.y + (r.h - m.h) / 2 + 2.5f, c);
}

static void draw_glyph(KeyKind kind, const Osk *o, Rectf r, Argb c)
{
    float cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    switch (kind) {
    case KK_SHIFT: {                  /* outlined up arrow, filled while shift is on */
        SDL_FPoint p[7] = { { cx, cy - 15 }, { cx + 15, cy }, { cx + 7, cy }, { cx + 7, cy + 14 }, { cx - 7, cy + 14 },
                            { cx - 7, cy }, { cx - 15, cy } };
        if (o->shift) {
            SDL_FPoint head[3] = { p[0], p[1], p[6] };
            gfx_poly(head, 3, c);
            gfx_fill(rectf(cx - 7, cy, 14, 14), c);
        } else
            for (int i = 0; i < 7; i++) gfx_line(p[i].x, p[i].y, p[(i + 1) % 7].x, p[(i + 1) % 7].y, 3, 1, c);
        break;
    }
    case KK_BKSP: {                   /* the delete-left key: a tag outline with an x */
        SDL_FPoint p[5] = { { cx - 18, cy }, { cx - 8, cy - 13 }, { cx + 18, cy - 13 }, { cx + 18, cy + 13 },
                            { cx - 8, cy + 13 } };
        for (int i = 0; i < 5; i++) gfx_line(p[i].x, p[i].y, p[(i + 1) % 5].x, p[(i + 1) % 5].y, 3, 1, c);
        gfx_line(cx - 1, cy - 6, cx + 11, cy + 6, 3, 1, c);
        gfx_line(cx + 11, cy - 6, cx - 1, cy + 6, 3, 1, c);
        break;
    }
    case KK_LEFT: case KK_RIGHT: {
        float d = kind == KK_LEFT ? -1 : 1;
        SDL_FPoint t[3] = { { cx + d * 6, cy }, { cx - d * 5, cy - 10 }, { cx - d * 5, cy + 10 } };
        gfx_poly(t, 3, c);
        break;
    }
    case KK_SPACE:                    /* the open-box space sign */
        gfx_fill(rectf(cx - 16, cy + 2, 32, 3), c);
        gfx_fill(rectf(cx - 16, cy - 5, 3, 10), c);
        gfx_fill(rectf(cx + 13, cy - 5, 3, 10), c);
        break;
    case KK_ACTION:
        if (o->layout == OSK_SEARCH) icon_draw(IC_magnify, cx - 18, cy - 18, 36, c);
        else icon_draw(IC_exo_ic_check, cx - 18, cy - 18, 36, c);
        break;
    default: break;
    }
}

float osk_draw(Osk *o, float x, float y, int focused)
{
    clamp_focus(o);
    const OLayout *l = layout_of(o);
    float h = osk_height(o);
    gfx_tag("osk");
    gfx_rrect_corners(rectf(x, y, PANEL_W, h), 12, 12, 0, 0, C_BODY);
    gfx_rrect_corners(rectf(x, y, PANEL_W, HEADER_H), 12, 12, 0, 0, C_HEADER);
    for (int r = 0; r < l->rows; r++) {
        const ORow *row = &l->r[r];
        for (int i = 0; i < row->n; i++) {
            const OKey *k = &row->k[i];
            int u = unit_start(row, i);
            Rectf kr = rectf(x + KEY_X0 + u * PITCH_X, y + KEY_Y0 + r * PITCH_Y, KEY_W + (k->span - 1) * PITCH_X, KEY_H);
            int f = focused && r == o->row && i == o->col;
            Argb fill = k->kind == KK_ACTION ? C_ACTION
                      : (k->kind == KK_SHIFT || k->kind == KK_SYM || k->kind == KK_BKSP) ? C_SPECIAL : C_KEY;
            if (f) gfx_push_scale(kr.x + kr.w / 2, kr.y + kr.h / 2, FOCUS_SCALE);   /* ref 19: 71 x 78 px */
            gfx_rrect(rectf(kr.x, kr.y + 3, kr.w, kr.h), 6, C_SHADOW);   /* the key's drop shadow */
            gfx_rrect(kr, 6, f ? C_FOCUS : fill);
            Argb lc = f ? C_LABEL_F : C_LABEL;
            if (k->kind == KK_CHR) {
                char buf[8];
                snprintf(buf, sizeof buf, "%s", k->chr);
                if (o->shift && !o->symbols && o->layout != OSK_HEX && buf[0] >= 'a' && buf[0] <= 'z' && !buf[1])
                    buf[0] = (char)(buf[0] - 32);
                draw_label(buf, 20, kr, lc);
                if (r == 0 && l == &L_LETTERS) {      /* digit hints 1..0 on the top letter row */
                    char d[2] = { (char)(i == 9 ? '0' : '1' + i), 0 };
                    TextStyle hs = sans(10, FW_REGULAR);
                    TextMetrics m = text_measure(d, &hs, NULL);
                    text_draw(d, &hs, NULL, kr.x + kr.w - 2.5f - m.w, kr.y + 4, f ? C_HINT_F : C_HINT);
                }
            } else if (k->kind == KK_SYM) {
                draw_label(k->chr, 11, kr, lc);
            } else {
                draw_glyph(k->kind, o, kr, lc);
            }
            if (f) gfx_pop_scale();
        }
    }
    gfx_tag(NULL);
    return h;
}

#ifdef SHRUG_DESKTOP
/* tests and testdrive: the label of the focused key ("q", "?123", "shift", "space", "del", "left", "right", "done") */
const char *osk_focused_name(const Osk *o)
{
    Osk c = *o;
    clamp_focus(&c);
    const OKey *k = &layout_of(&c)->r[c.row].k[c.col];
    switch (k->kind) {
    case KK_CHR: case KK_SYM: return k->chr;
    case KK_SHIFT: return "shift";
    case KK_SPACE: return "space";
    case KK_BKSP: return "del";
    case KK_LEFT: return "left";
    case KK_RIGHT: return "right";
    case KK_ACTION: return "done";
    }
    return "";
}
#endif
