/*
 * Colour emoji for text.c (P04; theme.md 2.2a, theme-v1, G22): the Noto Color Emoji pictures Android draws, from the
 * atlases of assets/emoji/ (tools/gen_emoji.py: 512 x 512 PNGs, glyphs 40 px tall, index.txt).
 *  - Matching: the longest sequence of the index at the position (ZWJ sequences, skin tones, keycaps, flags, tag
 *    flags), U+FE0F ignored on both sides, U+FE0E forces text. A single code point without U+FE0F whose default
 *    presentation is text (digits, '#', (c), arrows ...) is reported as text_default: text.c then uses a text font
 *    when one has the glyph, like Android's font fallback.
 *  - Size: the CBDT metrics at 109 ppem scaled to the text size (Noto: 136 x 128 px, advance 1.245 em).
 *  - Atlases are loaded on first use and kept within BUDGET_EMOJI (least recently used first; atlases drawn in the
 *    current frame are never dropped). In a frame a thread reads and decodes them (bgload.h); the
 *    emoji shows a frame or two later. Drawn untinted: only the text colour's alpha applies.
 *  - The index (279 KB text) is parsed by the boot thread (emoji_preload, app.c) while the window comes up; a digit,
 *    '#' or '*' only looks at it when U+FE0F or U+20E3 follows, as a plain one is always drawn as text (
 *    every digit, the splash's "v0.6.0" too, loaded the index on the main thread).
 * Main thread only, except emoji_preload.
 */
#define TEXT_PRIVATE_ONLY
#include "text.c"
#undef TEXT_PRIVATE_ONLY

#include "app.h"
#include "bgload.h"
#include "gfx.h"
#include "log.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SEQ 12
#define PPEM 109.0f

typedef struct {
    uint32_t cp[MAX_SEQ]; int n;
    int atlas, x, y, w, h;        /* cell in the atlas */
    float adv, bx, by, bw, bh;    /* at 109 ppem */
} Emoji;

static Emoji *emo;
static int n_emo, loaded;
static int *htab;                 /* open addressing over sequence hashes, -1 empty */
static int hcap;
static int max_len;
static int index_missing;
static SDL_atomic_t pre_state;    /* PRE_*: who parses the index */
enum { PRE_IDLE, PRE_RUNNING, PRE_DONE, PRE_MAIN };

typedef struct {
    SDL_Texture *tex; size_t bytes; Uint32 used_frame, used;
    SDL_Surface *pic;             /* decoded, not a texture yet */
    int asked, failed;
} Atlas;
static Atlas *atlases;
static int n_atlases;
static size_t atlas_bytes;
static Uint32 atlas_clock;

static unsigned seq_hash(const uint32_t *cp, int n)
{
    unsigned h = 2166136261u;
    for (int i = 0; i < n; i++) h = (h ^ cp[i]) * 16777619u;
    return h;
}

static void insert(int id)
{
    unsigned h = seq_hash(emo[id].cp, emo[id].n) & (unsigned)(hcap - 1);
    while (htab[h] >= 0) h = (h + 1) & (unsigned)(hcap - 1);
    htab[h] = id;
}

static int lookup(const uint32_t *cp, int n)
{
    if (!hcap) return -1;
    unsigned h = seq_hash(cp, n) & (unsigned)(hcap - 1);
    for (; htab[h] >= 0; h = (h + 1) & (unsigned)(hcap - 1)) {
        const Emoji *e = &emo[htab[h]];
        if (e->n == n && !memcmp(e->cp, cp, (size_t)n * sizeof *cp)) return htab[h];
    }
    return -1;
}

/* Reads and parses index.txt into emo/htab; no logging and no SDL object, so the boot thread may run it. Lines:
 * "<hex>[-<hex>...] atlas x y w h adv bx by bw bh" (tools/gen_emoji.py). */
static void parse_index(void)
{
    char path[800];
    snprintf(path, sizeof path, "%semoji/index.txt", app_asset_dir());
    SDL_RWops *rw = SDL_RWFromFile(path, "rb");
    if (!rw) {
        index_missing = 1;
        return;
    }
    Sint64 size = SDL_RWsize(rw);
    char *buf = size > 0 ? malloc((size_t)size + 1) : NULL;
    if (!buf || SDL_RWread(rw, buf, 1, (size_t)size) != (size_t)size) {
        free(buf);
        SDL_RWclose(rw);
        return;
    }
    SDL_RWclose(rw);
    buf[size] = 0;
    int lines = 0;
    for (char *p = buf; *p; p++) lines += *p == '\n';
    emo = calloc((size_t)lines + 1, sizeof *emo);
    if (!emo) { free(buf); return; }
    for (char *line = buf; line && *line;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        if (*line && *line != '#') {
            Emoji *e = &emo[n_emo];
            memset(e, 0, sizeof *e);
            char *p = line;
            while (*p && *p != ' ' && e->n < MAX_SEQ) {
                e->cp[e->n++] = (uint32_t)strtoul(p, &p, 16);
                if (*p == '-') p++;
            }
            int iv[5], ok = e->n > 0;
            float fv[5];
            for (int k = 0; ok && k < 5; k++) {
                char *q;
                iv[k] = (int)strtol(p, &q, 10);
                ok = q != p;
                p = q;
            }
            for (int k = 0; ok && k < 5; k++) {
                char *q;
                fv[k] = strtof(p, &q);
                ok = q != p;
                p = q;
            }
            if (ok) {
                e->atlas = iv[0]; e->x = iv[1]; e->y = iv[2]; e->w = iv[3]; e->h = iv[4];
                e->adv = fv[0]; e->bx = fv[1]; e->by = fv[2]; e->bw = fv[3]; e->bh = fv[4];
                if (e->n > max_len) max_len = e->n;
                if (e->atlas + 1 > n_atlases) n_atlases = e->atlas + 1;
                n_emo++;
            }
        }
        line = nl ? nl + 1 : NULL;
    }
    free(buf);
    for (hcap = 1024; hcap < n_emo * 2; hcap *= 2) {}
    htab = malloc((size_t)hcap * sizeof *htab);
    atlases = calloc((size_t)(n_atlases ? n_atlases : 1), sizeof *atlases);
    if (!htab || !atlases) { hcap = 0; n_emo = 0; return; }
    for (int i = 0; i < hcap; i++) htab[i] = -1;
    for (int i = 0; i < n_emo; i++) insert(i);
}

/* The boot thread (app.c): parses the index unless the main thread already took it over */
void emoji_preload(void)
{
    if (!SDL_AtomicCAS(&pre_state, PRE_IDLE, PRE_RUNNING)) return;
    parse_index();
    SDL_MemoryBarrierRelease();
    SDL_AtomicSet(&pre_state, PRE_DONE);
}

static void load_index(void)
{
    if (loaded) return;
    loaded = 1;
    Uint64 t0 = SDL_GetPerformanceCounter();
    const char *how = "preloaded";
    if (SDL_AtomicCAS(&pre_state, PRE_IDLE, PRE_MAIN)) {
        parse_index();
        SDL_AtomicSet(&pre_state, PRE_DONE);
        how = "loaded on the main thread";
    } else {
        while (SDL_AtomicGet(&pre_state) == PRE_RUNNING) SDL_Delay(1);
        SDL_MemoryBarrierAcquire();
    }
    Uint32 us = (Uint32)((SDL_GetPerformanceCounter() - t0) * 1000000 / SDL_GetPerformanceFrequency());
    if (index_missing) LOGW("text", "emoji index missing: %semoji/index.txt", app_asset_dir());
    else LOGI("text", "%d emoji sequences in %d atlases (%s, %u us on the main thread)", n_emo, n_atlases, how,
              (unsigned)us);
}

static uint32_t cp_at(const char *s, int len, int *i)
{
    const unsigned char *u = (const unsigned char *)s;
    int k = *i;
    uint32_t c = u[k];
    int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
    if (!n || k + n > len) { *i = k + 1; return 0xFFFD; }
    if (n == 1) { *i = k + 1; return c; }
    c &= 0x7Fu >> n;
    for (int j = 1; j < n; j++) c = (c << 6) | (u[k + j] & 0x3F);
    *i = k + n;
    return c;
}

/* Emoji_Presentation=Yes below U+1F000 (Unicode emoji-data); everything from U+1F000 on that the font has is
 * treated as emoji presentation too (the few text-default ones there are not used as text in the app). */
static int emoji_presentation(uint32_t c)
{
    static const uint32_t r[][2] = {
        { 0x231A, 0x231B }, { 0x23E9, 0x23EC }, { 0x23F0, 0x23F0 }, { 0x23F3, 0x23F3 }, { 0x25FD, 0x25FE },
        { 0x2614, 0x2615 }, { 0x2648, 0x2653 }, { 0x267F, 0x267F }, { 0x2693, 0x2693 }, { 0x26A1, 0x26A1 },
        { 0x26AA, 0x26AB }, { 0x26BD, 0x26BE }, { 0x26C4, 0x26C5 }, { 0x26CE, 0x26CE }, { 0x26D4, 0x26D4 },
        { 0x26EA, 0x26EA }, { 0x26F2, 0x26F3 }, { 0x26F5, 0x26F5 }, { 0x26FA, 0x26FA }, { 0x26FD, 0x26FD },
        { 0x2705, 0x2705 }, { 0x270A, 0x270B }, { 0x2728, 0x2728 }, { 0x274C, 0x274C }, { 0x274E, 0x274E },
        { 0x2753, 0x2755 }, { 0x2757, 0x2757 }, { 0x2795, 0x2797 }, { 0x27B0, 0x27B0 }, { 0x27BF, 0x27BF },
        { 0x2B1B, 0x2B1C }, { 0x2B50, 0x2B50 }, { 0x2B55, 0x2B55 } };
    if (c >= 0x1F000) return 1;
    for (int i = 0; i < COUNT_OF(r); i++)
        if (c >= r[i][0] && c <= r[i][1]) return 1;
    return 0;
}

int emoji_match(const char *s, int len, int *nbytes, int *text_default)
{
    *nbytes = 0;
    *text_default = 0;
    if (len <= 0) return -1;
    unsigned char b = (unsigned char)s[0];
    /* fast exit: ASCII other than the keycap bases, and Latin/Greek/Cyrillic/CJK letters are never emoji starts */
    if (b < 0x80 && !(b == '#' || b == '*' || (b >= '0' && b <= '9'))) return -1;
    /* a keycap base is an emoji only with U+FE0F (EF B8 8F) or U+20E3 (E2 83 A3) after it; alone it has text
       presentation and every bundled font has it, so text.c would draw it as text anyway */
    if (b < 0x80) {
        const unsigned char *u = (const unsigned char *)s;
        if (len < 4 || !((u[1] == 0xEF && u[2] == 0xB8 && u[3] == 0x8F) || (u[1] == 0xE2 && u[2] == 0x83 && u[3] == 0xA3)))
            return -1;
    }
    if (b >= 0xC0 && b < 0xE2 && b != 0xC2) return -1;
    load_index();
    if (!n_emo) return -1;
    uint32_t cps[MAX_SEQ];
    int ends[MAX_SEQ];            /* byte end after each kept code point (FE0F after it included) */
    int n = 0, i = 0, fe0f_after_first = 0;
    while (i < len && n < max_len) {
        int at = i;
        uint32_t c = cp_at(s, len, &i);
        if (c == 0xFE0F) {
            if (!n) return -1;
            if (n == 1) fe0f_after_first = 1;
            ends[n - 1] = i;
            continue;
        }
        if (c == 0xFE0E) {
            if (n == 1) return -1;   /* text presentation asked for */
            ends[n - 1] = i;
            break;
        }
        if (n && !(c == 0x200D || c == 0x20E3 || (c >= 0x1F3FB && c <= 0x1F3FF) || (c >= 0xE0020 && c <= 0xE007F) ||
                   (c >= 0x1F1E6 && c <= 0x1F1FF) || cps[n - 1] == 0x200D)) {
            i = at;               /* not part of a sequence */
            break;
        }
        cps[n] = c;
        ends[n] = i;
        n++;
    }
    for (int k = n; k > 0; k--) {
        int id = lookup(cps, k);
        if (id < 0) continue;
        if (cps[k - 1] == 0x200D) continue;
        *nbytes = ends[k - 1];
        if (k == 1 && !fe0f_after_first && !emoji_presentation(cps[0])) *text_default = 1;
        return id;
    }
    return -1;
}

void emoji_metrics(int id, float px, float *adv, float *w, float *h, float *bx, float *by)
{
    *adv = *w = *h = *bx = *by = 0;
    if (id < 0 || id >= n_emo) return;
    const Emoji *e = &emo[id];
    float k = px / PPEM;
    *adv = e->adv * k;
    *w = e->bw * k;
    *h = e->bh * k;
    *bx = e->bx * k;
    *by = e->by * k;
}

static SDL_Surface *atlas_read(void *ud)     /* ud = the atlas's number */
{
    char rel[64];
    snprintf(rel, sizeof rel, "emoji/emoji_%d.png", (int)(intptr_t)ud);
    return bgload_png(rel);
}

static void atlas_arrived(void *ud, SDL_Surface *s)
{
    Atlas *a = &atlases[(intptr_t)ud];
    a->asked = 0;
    if (a->tex || a->pic) SDL_FreeSurface(s);        /* read at once meanwhile */
    else if (!s) a->failed = 1;
    else a->pic = s;
    app_dirty();
}

static Atlas *atlas_get(int i)
{
    if (i < 0 || i >= n_atlases) return NULL;
    Atlas *a = &atlases[i];
    a->used = ++atlas_clock;
    a->used_frame = (Uint32)app_perf()->frames;
    if (a->tex || a->failed) return a;
    void *ud = (void *)(intptr_t)i;
    if (!a->pic && gfx_can_wait()) {
        if (!a->asked) { a->asked = 1; bgload(atlas_read, atlas_arrived, ud); }
        return a;
    }
    if (!a->pic) a->pic = atlas_read(ud);
    if (!a->pic) { a->failed = 1; return a; }
    if (gfx_defer()) return a;
    SDL_Surface *c = a->pic;
    a->pic = NULL;
    /* linear filtering (40 px cells drawn at text size); the hint, not SDL_SetTextureScaleMode, because the TV's
       own libSDL2 may predate 2.0.12 */
    const char *old = SDL_GetHint(SDL_HINT_RENDER_SCALE_QUALITY);
    char keep[16];
    snprintf(keep, sizeof keep, "%s", old ? old : "0");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    a->tex = gfx_create_texture(c);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, keep);
    a->bytes = (size_t)c->w * (size_t)c->h * 4;
    SDL_FreeSurface(c);
    if (!a->tex) { a->failed = 1; return a; }
    SDL_SetTextureBlendMode(a->tex, SDL_BLENDMODE_BLEND);
    atlas_bytes += a->bytes;
    return a;
}

void emoji_draw(int id, Rectf dst, Uint8 alpha)
{
    if (id < 0 || id >= n_emo || !alpha) return;
    const Emoji *e = &emo[id];
    Atlas *a = atlas_get(e->atlas);
    if (!a || !a->tex) return;
    SDL_Rect src = { e->x, e->y, e->w, e->h };
    gfx_tex(a->tex, &src, dst, ARGB(alpha, 0xFFFFFF));
}

/* Runs after app.c counted the frame just presented (perf.frames++ follows SDL_RenderPresent), so that frame's atlases
 * carry frames - 1. They stay even over budget: dropping them meant re-creating up to four 512 px atlases on every
 * frame of a page with many emoji (clip grid, chat; 20 ms per frame). */
void emoji_trim(void)
{
    Uint32 frame = (Uint32)app_perf()->frames;
    while (atlas_bytes > BUDGET_EMOJI) {
        int old = -1;
        for (int i = 0; i < n_atlases; i++)
            if (atlases[i].tex && atlases[i].used_frame + 1 < frame && (old < 0 || atlases[i].used < atlases[old].used))
                old = i;
        if (old < 0) break;
        gfx_destroy_texture(atlases[old].tex, atlases[old].bytes);
        atlas_bytes -= atlases[old].bytes;
        atlases[old].tex = NULL;
        atlases[old].bytes = 0;
    }
}

