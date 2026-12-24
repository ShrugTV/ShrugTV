/*
 * Seek previews of a recording (P27): while the user seeks, a picture of the target position
 * from the recording's storyboards right above the playhead, the target time under it and the jump and chapter as a
 * small line, without a frame. With the bar open it stands on the bar's timeline; with the bar
 * closed on a thin seek line at the bottom (pv_preview_seekline), so it is always at the playhead, never in the centre.
 * The picture's round corners are cut into the decoded sheet on the worker (alpha), so drawing stays one copy.
 *
 * Nothing happens until the first seek step of a recording. Then one job asks GQL for video.seekPreviewsURL and
 * fetches the info file (tw_vod.c); after that the sheet holding the wanted tile is fetched and decoded on a worker
 * (JPEG -> ARGB surface) and uploaded on the main thread in bands of PV_SB_BAND_BYTES per frame into one static
 * texture, so neither the decode nor one big upload stalls a frame. At most PV_SB_CACHE sheets (5.5 MB each for the
 * usual 1100 x 1240 px of "high") are kept, least recently wanted first out; all of it belongs to the current
 * recording and is freed when another item opens or the player closes. Without storyboards (no URL, an error, a
 * clip) nothing is drawn: the player behaves as before.
 */
#include "accent.h"
#include "pv_int.h"

#include "app.h"
#include "gfx.h"
#include "imgcheck.h"
#include "jobs.h"
#include "log.h"
#include "media.h"
#include "net.h"
#include "testdrive.h"
#include "text.h"
#include "theme.h"

#include <SDL2/SDL_image.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "playervod"
#define PV_SB_CACHE 4
#define PV_SB_BAND_BYTES (640 * 1024)   /* per frame: about 150 rows of an 1100 px sheet */
#define PV_PREVIEW_W 320.0f             /* frame px of the picture */
#define PV_PREVIEW_R 16.0f              /* its corner radius in frame px (8 dp) */

typedef enum { SH_FREE, SH_LOADING, SH_UPLOADING, SH_READY, SH_FAILED } ShState;

typedef struct {
    ShState st;
    int idx;                      /* sheet number in the storyboard */
    SDL_Surface *surf;            /* decoded, until uploaded */
    SDL_Texture *tex;
    int w, h, up_rows;            /* texture size; rows uploaded so far */
    Uint32 wanted;                /* app_now() of the last want (LRU) */
    Uint64 max_band_us;
    int bands;
} Sheet;

static struct {
    PvSbState st;
    unsigned gen;                 /* bumps on reset: late answers of the previous item are dropped */
    char info_url[400];
    VodStoryboard sb;
    Sheet sh[PV_SB_CACHE];
    int want_sheet;               /* the sheet of the last wanted tile, -1 none */
} sb;

typedef struct {
    unsigned gen;
    char id[24];
    int sheet;
    char url[512];
    char info_url[400];
    VodStoryboard sb;
    int ok;
    SDL_Surface *surf;
    Uint32 ms;
} SbJob;

static Uint64 us_now(void)
{
    return SDL_GetPerformanceCounter() * 1000000ULL / SDL_GetPerformanceFrequency();
}

static void sheet_free(Sheet *s)
{
    if (s->surf) SDL_FreeSurface(s->surf);
    if (s->tex) gfx_destroy_texture(s->tex, (size_t)s->w * (size_t)s->h * 4);
    memset(s, 0, sizeof *s);
}

void pv_preview_reset(void)
{
    for (int i = 0; i < PV_SB_CACHE; i++) sheet_free(&sb.sh[i]);
    unsigned gen = sb.gen + 1;
    memset(&sb, 0, sizeof sb);
    sb.gen = gen;
    sb.want_sheet = -1;
}

PvSbState pv_preview_state(void) { return sb.st; }

int pv_preview_sheets(void)
{
    int n = 0;
    for (int i = 0; i < PV_SB_CACHE; i++) n += sb.sh[i].st == SH_READY;
    return n;
}

/* ---- jobs ---- */

static void info_run(void *ud)
{
    SbJob *j = ud;
    Uint32 t0 = SDL_GetTicks();
    j->ok = twv_storyboard(j->id, j->info_url, sizeof j->info_url, &j->sb) == 0;
    j->ms = SDL_GetTicks() - t0;
}

static void info_done(void *ud, int dropped)
{
    SbJob *j = ud;
    if (!dropped && j->gen == sb.gen && sb.st == PVSB_LOADING) {
        if (j->ok) {
            sb.st = PVSB_READY;
            sb.sb = j->sb;
            snprintf(sb.info_url, sizeof sb.info_url, "%s", j->info_url);
            LOGI(TAG, "storyboard: %d tiles %dx%d px every %ld ms on %d sheets (%d ms)", sb.sb.count, sb.sb.w, sb.sb.h,
                 sb.sb.interval_ms, sb.sb.nimg, (int)j->ms);
            if (pv.preview_on) pv_preview_want(pv.seek_target);
        } else {
            sb.st = PVSB_NONE;
            LOGI(TAG, "storyboard: none (%d ms)", (int)j->ms);
        }
        app_dirty();
    }
    free(j);
}

static void round_tiles(SDL_Surface *s, int tw, int th);

static void sheet_run(void *ud)
{
    SbJob *j = ud;
    Uint32 t0 = SDL_GetTicks();
    NetOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_IMAGE;
    o.timeout_ms = 8000;
    o.max_bytes = 4 << 20;
    Buf b;
    memset(&b, 0, sizeof b);
    if (net_request_ex(j->url, &o, &b) == 0 && b.status == 200 && imgcheck_ok(b.data, b.len, 0)) {
        SDL_RWops *rw = SDL_RWFromConstMem(b.data, (int)b.len);
        SDL_Surface *raw = rw ? IMG_Load_RW(rw, 1) : NULL;
        if (raw) {
            j->surf = SDL_ConvertSurfaceFormat(raw, SDL_PIXELFORMAT_ARGB8888, 0);
            SDL_FreeSurface(raw);
            if (j->surf) round_tiles(j->surf, j->sb.w, j->sb.h);
        }
    }
    buf_free(&b);
    j->ms = SDL_GetTicks() - t0;
}

/* cuts the round corners of every tile into the sheet's alpha (worker thread): the radius is PV_PREVIEW_R at the
 * drawn width PV_PREVIEW_W, in tile px; the edge pixel gets its coverage (4x4 samples) */
static void round_tiles(SDL_Surface *s, int tw, int th)
{
    if (tw <= 0 || th <= 0 || s->format->format != SDL_PIXELFORMAT_ARGB8888) return;
    float r = PV_PREVIEW_R * (float)tw / PV_PREVIEW_W;
    int n = (int)ceilf(r);
    if (n < 1 || 2 * n > tw || 2 * n > th) return;
    unsigned char cov[64 * 64];
    if (n > 64) return;
    for (int y = 0; y < n; y++)                 /* coverage of the top-left corner, 0..255 */
        for (int x = 0; x < n; x++) {
            int in = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++) {
                    float dx = r - ((float)x + (sx + 0.5f) / 4.0f), dy = r - ((float)y + (sy + 0.5f) / 4.0f);
                    if (dx <= 0 || dy <= 0 || dx * dx + dy * dy <= r * r) in++;
                }
            cov[y * n + x] = (unsigned char)(in * 255 / 16);
        }
    if (SDL_MUSTLOCK(s)) SDL_LockSurface(s);
    for (int ty = 0; ty + th <= s->h; ty += th)
        for (int tx = 0; tx + tw <= s->w; tx += tw)
            for (int y = 0; y < n; y++)
                for (int x = 0; x < n; x++) {
                    unsigned c = cov[y * n + x];
                    if (c == 255) continue;
                    int px[4] = { tx + x, tx + tw - 1 - x, tx + x, tx + tw - 1 - x };
                    int py[4] = { ty + y, ty + y, ty + th - 1 - y, ty + th - 1 - y };
                    for (int k = 0; k < 4; k++) {
                        Uint32 *p = (Uint32 *)((Uint8 *)s->pixels + (size_t)py[k] * (size_t)s->pitch) + px[k];
                        Uint32 a = (*p >> 24) * c / 255;
                        *p = (*p & 0x00FFFFFFu) | (a << 24);
                    }
                }
    if (SDL_MUSTLOCK(s)) SDL_UnlockSurface(s);
}

static Sheet *find_sheet(int idx)
{
    for (int i = 0; i < PV_SB_CACHE; i++)
        if (sb.sh[i].st != SH_FREE && sb.sh[i].idx == idx) return &sb.sh[i];
    return NULL;
}

static void sheet_done(void *ud, int dropped)
{
    SbJob *j = ud;
    Sheet *s = !dropped && j->gen == sb.gen ? find_sheet(j->sheet) : NULL;
    if (s && s->st == SH_LOADING) {
        if (j->surf && j->surf->w > 0 && j->surf->h > 0 && j->surf->w <= 4096 && j->surf->h <= 4096) {
            s->surf = j->surf;
            j->surf = NULL;
            s->w = s->surf->w;
            s->h = s->surf->h;
            s->up_rows = 0;
            s->st = SH_UPLOADING;
            LOGI(TAG, "storyboard sheet %d: %dx%d px fetched and decoded in %d ms", s->idx, s->w, s->h, (int)j->ms);
        } else {
            s->st = SH_FAILED;
            LOGI(TAG, "storyboard sheet %d failed (%d ms)", s->idx, (int)j->ms);
        }
        app_dirty();
    }
    if (j->surf) SDL_FreeSurface(j->surf);
    free(j);
}

/* ---- main thread ---- */

static void want_sheet(int idx)
{
    Sheet *s = find_sheet(idx);
    Uint32 now = app_now();
    if (s) { s->wanted = now ? now : 1; return; }
    if (idx < 0 || idx >= sb.sb.nimg) return;
    /* a free slot, else the least recently wanted one that is not loading */
    Sheet *slot = NULL;
    for (int i = 0; i < PV_SB_CACHE && !slot; i++)
        if (sb.sh[i].st == SH_FREE) slot = &sb.sh[i];
    if (!slot)
        for (int i = 0; i < PV_SB_CACHE; i++) {
            Sheet *c = &sb.sh[i];
            if (c->st == SH_LOADING) continue;
            if (!slot || c->wanted < slot->wanted) slot = c;
        }
    if (!slot) return;                         /* all loading: asked again with the next step */
    SbJob *j = calloc(1, sizeof *j);
    if (!j) return;
    if (vod_storyboard_url(sb.info_url, sb.sb.img[idx], j->url, sizeof j->url)) { free(j); return; }
    sheet_free(slot);
    slot->st = SH_LOADING;
    slot->idx = idx;
    slot->wanted = now ? now : 1;
    j->gen = sb.gen;
    j->sheet = idx;
    j->sb = sb.sb;                             /* the tile size: round_tiles cuts the corners */
    if (!jobs_submit(JP_VISIBLE, 0, NULL, sheet_run, sheet_done, j)) {
        free(j);
        slot->st = SH_FREE;
    }
}

void pv_preview_want(long target_ms)
{
    if (!pv.open || pv.clip || pv.vod_id <= 0) return;
    if (sb.st == PVSB_IDLE) {
        SbJob *j = calloc(1, sizeof *j);
        if (!j) return;
        j->gen = sb.gen;
        snprintf(j->id, sizeof j->id, "%lld", pv.vod_id);
        sb.st = PVSB_LOADING;
        if (!jobs_submit(JP_VISIBLE, 0, NULL, info_run, info_done, j)) { free(j); sb.st = PVSB_IDLE; }
        return;
    }
    if (sb.st != PVSB_READY) return;
    int sheet;
    if (vod_storyboard_tile(&sb.sb, target_ms, &sheet, NULL, NULL) < 0) return;
    sb.want_sheet = sheet;
    want_sheet(sheet);
}

/* uploads the next band of decoded sheets (the wanted sheet first); 1 = a frame should show it */
int pv_preview_tick(void)
{
    Sheet *s = NULL;
    for (int i = 0; i < PV_SB_CACHE; i++)
        if (sb.sh[i].st == SH_UPLOADING && (!s || sb.sh[i].idx == sb.want_sheet)) s = &sb.sh[i];
    if (!s) return 0;
    SDL_Renderer *r = gfx_renderer();
    if (!s->tex) {
        s->tex = r ? SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, s->w, s->h) : NULL;
        if (!s->tex) {
            LOGW(TAG, "storyboard sheet %d: no texture", s->idx);
            SDL_FreeSurface(s->surf);
            s->surf = NULL;
            s->st = SH_FAILED;
            return 0;
        }
        SDL_SetTextureBlendMode(s->tex, SDL_BLENDMODE_BLEND);   /* the preview fades with the HUD: NONE would ignore it */
        PerfStats *p = app_perf_mut();
        p->tex_creations++;
        p->tex_bytes += (size_t)s->w * (size_t)s->h * 4;
    }
    int rows = PV_SB_BAND_BYTES / (s->w * 4);
    if (rows < 1) rows = 1;
    if (rows > s->h - s->up_rows) rows = s->h - s->up_rows;
    SDL_Rect band = { 0, s->up_rows, s->w, rows };
    Uint64 t0 = us_now();
    SDL_UpdateTexture(s->tex, &band, (const Uint8 *)s->surf->pixels + (size_t)s->up_rows * (size_t)s->surf->pitch,
                      s->surf->pitch);
    Uint64 us = us_now() - t0;
    if (us > s->max_band_us) s->max_band_us = us;
    s->bands++;
    PerfStats *p = app_perf_mut();
    p->tex_uploads++;
    p->frame_uploads++;
    p->tex_upload_bytes += (Uint64)rows * (Uint64)s->w * 4;
    s->up_rows += rows;
    if (s->up_rows >= s->h) {
        SDL_FreeSurface(s->surf);
        s->surf = NULL;
        s->st = SH_READY;
        LOGI(TAG, "storyboard sheet %d uploaded in %d bands, longest %llu us", s->idx, s->bands,
             (unsigned long long)s->max_band_us);
#ifdef SHRUG_DESKTOP
        td_metric("vod_sb_band_max_us", (double)s->max_band_us);
        td_metric("vod_sb_sheets", pv_preview_sheets());
#endif
    } else {
        app_dirty();                            /* the next band with the next frame */
    }
    return 1;
}

/* ---- drawing ---- */

static TextStyle time_style(void) { return text_style(14, FW_BOLD); }
static TextStyle small_style(void) { return text_style(12, FW_SEMIBOLD); }

/* the small line under the time: the jump of the seek HUD ("+17:20", the part before the arrow) and the chapter */
static void small_line(long target_ms, char *out, size_t n)
{
    out[0] = 0;
    const char *arrow = pv.hud[0] ? strstr(pv.hud, "\xE2\x86\x92") : NULL;
    if (arrow) {
        size_t k = (size_t)(arrow - pv.hud);
        while (k > 0 && pv.hud[k - 1] == ' ') k--;
        if (k >= n) k = n - 1;
        memcpy(out, pv.hud, k);
        out[k] = 0;
    }
    int ci = pv.nch ? chapter_index_at(pv.ch, pv.nch, target_ms) : -1;
    if (ci >= 0) {
        size_t k = strlen(out);
        snprintf(out + k, n - k, "%s%s", k ? " \xC2\xB7 " : "", pv.ch[ci].name);
    }
}

/* the preview's size for the current storyboard; 0 = nothing to draw (no storyboard, or not seeking) */
int pv_preview_size(float *w, float *h)
{
    if (!pv.preview_on || sb.st != PVSB_READY || tween_value(&pv.hud_fade) <= 0.001f) return 0;
    TextStyle ts = time_style(), cs = small_style();
    float iw = PV_PREVIEW_W, ih = iw * (float)sb.sb.h / (float)sb.sb.w;
    char sl[160];
    small_line(pv.seek_target, sl, sizeof sl);
    *w = iw;
    *h = ih + dp(6) + text_line_height(&ts) + (sl[0] ? text_line_height(&cs) : 0);
    return 1;
}

/* white text with a soft dark copy under it (one cached texture, drawn twice) */
static void shadow_text(const char *t, const TextStyle *st, const TextBox *b, float x, float y, Argb c)
{
    text_draw(t, st, b, x, y + dp(1), 0xB3000000);
    text_draw(t, st, b, x, y, c);
}

/* the preview with its top-left corner at x, y (pv_preview_size gave its size) */
void pv_preview_draw(float x, float y, long target_ms)
{
    float w, h;
    if (!pv_preview_size(&w, &h)) return;
    TextStyle ts = time_style(), cs = small_style();
    float a = tween_value(&pv.hud_fade);
    float iw = w, ih = iw * (float)sb.sb.h / (float)sb.sb.w;
    gfx_push_alpha(a);
    gfx_tag("seek_preview");
    Rectf ir = rectf(x, y, iw, ih);
    gfx_glow(ir, PV_PREVIEW_R, dp(10), 0x99000000);   /* soft shadow, baked 9-slice */
    int sheet, col, row;
    int tile = vod_storyboard_tile(&sb.sb, target_ms, &sheet, &col, &row);
    Sheet *s = tile >= 0 ? find_sheet(sheet) : NULL;
    SDL_Rect src = { col * sb.sb.w, row * sb.sb.h, sb.sb.w, sb.sb.h };
    int shown = s && s->tex && (s->st == SH_READY || (s->st == SH_UPLOADING && src.y + src.h <= s->up_rows)) &&
                src.x + src.w <= s->w && src.y + src.h <= s->h;
    if (shown) gfx_tex(s->tex, &src, ir, 0xFFFFFFFF);
    else gfx_rrect(ir, PV_PREVIEW_R, TV.c.surface);
    char t[24], sl[160];
    vod_format_time(target_ms, t, sizeof t);
    small_line(target_ms, sl, sizeof sl);
    TextBox tb = { iw, 1, TXT_CENTER };
    float ty = ir.y + ih + dp(6);
    shadow_text(t, &ts, &tb, ir.x, ty, 0xFFFFFFFF);
    if (sl[0]) shadow_text(sl, &cs, &tb, ir.x, ty + text_line_height(&ts), 0xFFE6E6E6);
    gfx_tag(NULL);
    gfx_pop_alpha();
}

/* The bar is closed: a thin seek line at the bottom of the video area (the bar's margin, round ends) with the preview
 * above the target. 1 = drawn (the caller leaves out its HUD box: the preview names the jump). */
int pv_preview_seekline(Rectf va)
{
    float pw, ph;
    long dur = pv.tl_dur > 0 ? pv.tl_dur : media_duration_ms();
    if (!pv_preview_size(&pw, &ph) || dur <= 0) return 0;
    float a = tween_value(&pv.hud_fade);
    float m = dp(48), x = va.x + m, w = va.w - 2 * m, th = 6.0f, cy = va.y + va.h - dp(40);
    float prog = (float)pv.seek_target / (float)dur;
    prog = prog < 0 ? 0 : prog > 1 ? 1 : prog;
    float played = w * prog;
    gfx_push_alpha(a);
    gfx_tag("seek_line");
    gfx_rrect(rectf(x, cy - th / 2, w, th), th / 2, 0x59FFFFFF);
    if (played >= th) gfx_rrect(rectf(x, cy - th / 2, played, th), th / 2, accent_for(pv.cur.login, TV.c.accent));
    gfx_circle(x + played, cy, dp(5), 0xFFFFFFFF);
    gfx_tag(NULL);
    gfx_pop_alpha();
    float px = x + played - pw / 2;
    if (px < x) px = x;
    if (px + pw > x + w) px = x + w - pw;
    pv_preview_draw(px, cy - dp(14) - ph, pv.seek_target);
    return 1;
}
