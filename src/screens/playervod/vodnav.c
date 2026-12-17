/*
 * Pure logic of the VOD and clip player (P27). Android sources: player/VodNavigation.kt (VodChapters, SeekStepper),
 * player/VodNext.kt, clips/ClipQueue.kt, chat/ClipSource.kt, apihelpers/RestrictedVodPlaylist.kt,
 * api/gql/GqlParser.kt (parseVideoChapters), ui/tv/player/PlayerControlsOverlay.kt (formatTime, CHAPTER_COLORS),
 * util/TimeUtil.kt (hms). Rules and numbers: player_vod.md 3.1.1, 3.2, 4.5, 6.1, 7, 8.1, 2.2, 2.4-2.6.
 */
#include "vodnav.h"

#include "sj.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- seek stepper ---- */

static const long STEPS_S[] = { 10, 10, 10, 20, 30, 60, 120, 180, 300 };
#define N_STEPS ((int)(sizeof STEPS_S / sizeof STEPS_S[0]))

long seek_press(SeekStepper *s, int dir, uint32_t now_ms, long *total_ms)
{
    if (dir != s->last_dir || !s->have || (uint32_t)(now_ms - s->last_at) > SEEK_RESET_GAP_MS) {
        s->streak = 0;
        s->total_ms = 0;
    }
    s->last_dir = dir;
    s->last_at = now_ms;
    s->have = 1;
    long step = STEPS_S[s->streak < N_STEPS - 1 ? s->streak : N_STEPS - 1] * 1000L * dir;
    s->streak++;
    s->total_ms += step;
    if (total_ms) *total_ms = s->total_ms;
    return step;
}

void vod_hms(long sec, char *out, size_t n)
{
    if (sec < 0) sec = 0;
    snprintf(out, n, "%02ld:%02ld:%02ld", sec / 3600, sec / 60 % 60, sec % 60);
}

void seek_hud_text(long total_ms, long target_ms, char *out, size_t n)
{
    long sec = (total_ms < 0 ? -total_ms : total_ms) / 1000;
    char delta[32], t[32];
    if (sec < 60) {
        snprintf(delta, sizeof delta, "%ld s", sec);
    } else {
        char h[32];
        vod_hms(sec, h, sizeof h);
        const char *p = h;
        if (!strncmp(p, "00:", 3)) p += 3;   /* removePrefix("00:") */
        if (*p == '0') p++;                   /* removePrefix("0") */
        snprintf(delta, sizeof delta, "%s", p);
    }
    vod_hms(target_ms / 1000, t, sizeof t);
    /* U+2212 minus, two spaces around U+2192 */
    snprintf(out, n, "%s%s  \xE2\x86\x92  %s", total_ms < 0 ? "\xE2\x88\x92" : "+", delta, t);
}

void vod_format_time(long ms, char *out, size_t n)
{
    long s = ms < 0 ? 0 : ms / 1000;
    long h = s / 3600, m = s / 60 % 60, sec = s % 60;
    if (h > 0) snprintf(out, n, "%ld:%02ld:%02ld", h, m, sec);
    else snprintf(out, n, "%02ld:%02ld", m, sec);
}

long vod_left_ms(long pos_ms, long dur_ms, float rate)
{
    if (dur_ms <= 0) return -1;
    if (pos_ms < 0) pos_ms = 0;
    if (pos_ms >= dur_ms) return 0;
    if (rate <= 0.0f) rate = 1.0f;
    return (long)((double)(dur_ms - pos_ms) / (double)rate + 0.5);
}

void vod_clock_hm(int hour, int min, const char *fmt, char *out, size_t n)
{
    if (fmt && !strcmp(fmt, "h:mm a")) {
        int h = hour % 12;
        snprintf(out, n, "%d:%02d %s", h ? h : 12, min, hour < 12 ? "AM" : "PM");
    } else if (fmt && !strcmp(fmt, "HH:mm")) {
        snprintf(out, n, "%02d:%02d", hour, min);
    } else {
        snprintf(out, n, "%d:%02d", hour, min);
    }
}

/* ---- chapters ---- */

int chapter_index_at(const VodChapter *c, int n, long pos)
{
    int at = -1;
    for (int i = 0; i < n; i++)
        if (c[i].pos_ms <= pos) at = i;   /* indexOfLast */
    return at;
}

long chapter_end_ms(const VodChapter *c, int n, int i, long dur)
{
    if (i < 0 || i >= n) return 0;
    if (i + 1 < n) return c[i + 1].pos_ms;
    long by_len = c[i].pos_ms + c[i].dur_ms;
    if (c[i].dur_ms > 0 && dur > 0) return by_len < dur ? by_len : dur;
    if (c[i].dur_ms > 0) return by_len;
    if (dur > 0) return dur;
    return c[i].pos_ms;
}

int chapter_next(const VodChapter *c, int n, long pos)
{
    for (int i = 0; i < n; i++)
        if (c[i].pos_ms > pos + 1000) return i;
    return -1;
}

int chapter_previous(const VodChapter *c, int n, long pos)
{
    int i = chapter_index_at(c, n, pos);
    if (i < 0) return -1;
    return pos - c[i].pos_ms > 5000 || i == 0 ? i : i - 1;
}

uint32_t chapter_color(const char *name)
{
    static const uint32_t pal[8] = { 0xFF9146FF, 0xFF00B8A9, 0xFFF6416C, 0xFFFFC857,
                                     0xFF4D96FF, 0xFFFF9F45, 0xFF6BCB77, 0xFFC780FA };
    int32_t h = java_string_hash(name);
    int m = (int)(((h % 8) + 8) % 8);   /* floorMod */
    return pal[m];
}

static int by_pos(const void *a, const void *b)
{
    long pa = ((const VodChapter *)a)->pos_ms, pb = ((const VodChapter *)b)->pos_ms;
    return pa < pb ? -1 : pa > pb ? 1 : 0;
}

int vod_parse_chapters(const Sj *root, VodChapter *out, int max)
{
    const Sj *data = root ? sj_get(root, "data") : NULL;
    const Sj *video = data && data->type == SJ_OBJ ? sj_get(data, "video") : NULL;
    const Sj *mom = video && video->type == SJ_OBJ ? sj_get(video, "moments") : NULL;
    const Sj *edges = mom && mom->type == SJ_OBJ ? sj_get(mom, "edges") : NULL;
    if (!edges || edges->type != SJ_ARR) return 0;
    int n = 0;
    for (int i = 0; i < sj_len(edges) && n < max; i++) {
        const Sj *e = sj_at(edges, i);
        const Sj *node = e && e->type == SJ_OBJ ? sj_get(e, "node") : NULL;
        if (!node || node->type != SJ_OBJ) continue;
        /* a broken edge is skipped: description, both numbers and details must be there */
        const Sj *d = sj_get(node, "description"), *pm = sj_get(node, "positionMilliseconds"),
                 *dm = sj_get(node, "durationMilliseconds"), *det = sj_get(node, "details");
        if (!d || d->type != SJ_STR || !pm || !dm || !det || det->type != SJ_OBJ) continue;
        if ((pm->type != SJ_NUM && pm->type != SJ_STR) || (dm->type != SJ_NUM && dm->type != SJ_STR)) continue;
        VodChapter *c = &out[n];
        memset(c, 0, sizeof *c);
        snprintf(c->name, sizeof c->name, "%s", d->str ? d->str : "");
        c->pos_ms = (long)sj_ll(node, "positionMilliseconds", 0);
        c->dur_ms = (long)sj_ll(node, "durationMilliseconds", 0);
        const Sj *g = sj_get(det, "game");
        const char *img = g && g->type == SJ_OBJ ? sj_str(g, "boxArtURL") : "";
        snprintf(c->image, sizeof c->image, "%s",
                 img[0] ? img : "https://static-cdn.jtvnw.net/ttv-static/404_boxart-285x380.jpg");
        n++;
    }
    qsort(out, (size_t)n, sizeof *out, by_pos);
    return n;
}

/* ---- next recording ---- */

int vod_next_pick(long long cur_id, long long cur_pub_ms, const VodCandidate *c, int n)
{
    long long at = cur_pub_ms;
    if (at <= 0) {
        at = 0;
        for (int i = 0; i < n; i++)
            if (c[i].id == cur_id) { at = c[i].published_ms; break; }
        if (at <= 0) return -1;
    }
    int newer = -1, older = -1;
    for (int i = 0; i < n; i++) {
        if (c[i].id == cur_id || c[i].progress_pct >= 90 || c[i].published_ms <= 0) continue;
        long long p = c[i].published_ms;
        if (p > at && (newer < 0 || p < c[newer].published_ms)) newer = i;
        if (p < at && (older < 0 || p > c[older].published_ms)) older = i;
    }
    return newer >= 0 ? newer : older;
}

/* ---- clip queue ---- */

static ItemList q;

void clipq_clear(void)
{
    items_free(&q);
    memset(&q, 0, sizeof q);
}

void clipq_set(const Item *items, int n)
{
    clipq_clear();
    for (int i = 0; i < n; i++) {
        if (items[i].kind != IT_CLIP) continue;
        Item *x = items_add(&q);
        if (x) *x = items[i];
    }
}

void clipq_set_one(const Item *it)
{
    clipq_set(it, 1);
}

int clipq_size(void) { return q.n; }

static int index_of(const char *slug)
{
    for (int i = 0; i < q.n; i++)
        if (!strcmp(q.v[i].id, slug)) return i;
    return -1;
}

int clipq_position(const char *slug, int *index1, int *size)
{
    int at = index_of(slug);
    if (at < 0 || q.n < 2) return 0;
    if (index1) *index1 = at + 1;
    if (size) *size = q.n;
    return 1;
}

const Item *clipq_neighbor(const char *slug, int step)
{
    int at = index_of(slug);
    if (at < 0) return NULL;
    int k = at + step;
    return k >= 0 && k < q.n ? &q.v[k] : NULL;
}

const Item *clipq_next(const char *slug, int (*skip)(const char *slug))
{
    int at = index_of(slug);
    if (at < 0) return NULL;
    for (int i = at + 1; i < q.n; i++)
        if (!skip || !skip(q.v[i].id)) return &q.v[i];
    return NULL;
}

/* ---- clip source and live check ---- */

static int is_letter_or_digit(unsigned char c)
{
    /* Kotlin isLetterOrDigit: for real slugs the ASCII set; bytes of non-ASCII letters are kept (UTF-8 lead and
     * continuation bytes), as their code point is a letter in practice */
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 0x80;
}

void vod_slug_filter(const char *in, char *out, size_t n)
{
    size_t k = 0;
    for (const unsigned char *p = (const unsigned char *)(in ? in : ""); *p && k + 1 < n; p++)
        if (is_letter_or_digit(*p) || *p == '-' || *p == '_') out[k++] = (char)*p;
    if (n) out[k] = 0;
}

void vod_login_filter(const char *in, char *out, size_t n)
{
    size_t k = 0;
    for (const unsigned char *p = (const unsigned char *)(in ? in : ""); *p && k + 1 < n; p++)
        if (is_letter_or_digit(*p) || *p == '_') out[k++] = (char)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p);
    if (n) out[k] = 0;
}

int vod_parse_clip_source(const Sj *root, ClipSourceInfo *out)
{
    memset(out, 0, sizeof *out);
    const Sj *data = root ? sj_get(root, "data") : NULL;
    const Sj *clip = data && data->type == SJ_OBJ ? sj_get(data, "clip") : NULL;
    if (!clip || clip->type != SJ_OBJ) return -1;
    const Sj *video = sj_get(clip, "video");
    if (!video || video->type != SJ_OBJ) return -1;
    long long id = sj_ll(video, "id", 0);
    if (id <= 0) return -1;
    const Sj *off = sj_get(clip, "videoOffsetSeconds");
    if (!off || off->type != SJ_NUM) return -1;   /* the recording expired */
    out->video_id = id;
    out->offset_s = off->num > 0 ? (long)off->num : 0;
    const Sj *b = sj_get(clip, "broadcaster");
    if (b && b->type == SJ_OBJ) {
        snprintf(out->user_id, sizeof out->user_id, "%s", sj_str(b, "id"));
        snprintf(out->login, sizeof out->login, "%s", sj_str(b, "login"));
        snprintf(out->name, sizeof out->name, "%s", sj_str(b, "displayName"));
    }
    snprintf(out->title, sizeof out->title, "%s", sj_str(clip, "title"));
    return 0;
}

int vod_parse_user_live(const Sj *root)
{
    const Sj *data = root ? sj_get(root, "data") : NULL;
    const Sj *user = data && data->type == SJ_OBJ ? sj_get(data, "user") : NULL;
    const Sj *st = user && user->type == SJ_OBJ ? sj_get(user, "stream") : NULL;
    return st && st->type == SJ_OBJ;
}

/* ---- restricted VODs ---- */

int vod_restricted_marker(const char *body)
{
    return body && (strstr(body, "vod_manifest_restricted") || strstr(body, "unauthorized_entitlements") ||
                    strstr(body, "Forbidden"));
}

static int by_name_desc(const void *a, const void *b)
{
    return -strcmp((const char *)a, (const char *)b);
}

int vod_restricted_qualities(const char *video_id, const char *token_value_json, const char *broadcast_type,
                             const char *animated_preview_url, char names[][24], char urls[][400], int max)
{
    if (!broadcast_type || !broadcast_type[0] || !animated_preview_url || !animated_preview_url[0]) return 0;
    Sj *tok = sj_parse(token_value_json ? token_value_json : "");
    const Sj *cs = tok && tok->type == SJ_OBJ ? sj_get(tok, "chansub") : NULL;
    const Sj *rb = cs && cs->type == SJ_OBJ ? sj_get(cs, "restricted_bitrates") : NULL;
    char tmp[32][24];
    int n = 0;
    if (rb && rb->type == SJ_ARR)
        for (int i = 0; i < sj_len(rb) && n < 32; i++) {
            const Sj *e = sj_at(rb, i);
            if (!e || e->type != SJ_STR || !e->str) continue;
            snprintf(tmp[n++], sizeof tmp[0], "%s", e->str);
        }
    sj_free(tok);
    /* base = animatedPreviewURL without "/storyboards..." */
    char base[400];
    snprintf(base, sizeof base, "%s", animated_preview_url);
    char *sb = strstr(base, "/storyboards");
    if (sb) *sb = 0;
    /* sortQualities: by name descending, audio_only last, chunked dropped beside 1080p60 or first without it,
     * 1080p60 first */
    qsort(tmp, (size_t)n, sizeof tmp[0], by_name_desc);
    char ord[32][24];
    int m = 0, audio = -1, chunked = -1, fhd = -1;
    for (int i = 0; i < n; i++) {
        if (!strcmp(tmp[i], "audio_only")) audio = audio < 0 ? i : -2;
        else if (!strcmp(tmp[i], "chunked")) chunked = chunked < 0 ? i : -2;
        else if (!strcmp(tmp[i], "1080p60")) fhd = fhd < 0 ? i : -2;
    }
    if (fhd >= 0) snprintf(ord[m++], sizeof ord[0], "%s", tmp[fhd]);
    else if (chunked >= 0) snprintf(ord[m++], sizeof ord[0], "%s", tmp[chunked]);
    for (int i = 0; i < n; i++) {
        if (i == fhd || i == audio || i == chunked) continue;
        snprintf(ord[m++], sizeof ord[0], "%s", tmp[i]);
    }
    if (audio >= 0) snprintf(ord[m++], sizeof ord[0], "%s", tmp[audio]);
    int k = 0;
    for (int i = 0; i < m && k < max; i++, k++) {
        snprintf(names[k], 24, "%s", ord[i]);
        if (!strcmp(broadcast_type, "HIGHLIGHT"))
            snprintf(urls[k], 400, "%s/%s/highlight-%s.m3u8", base, ord[i], video_id);
        else
            snprintf(urls[k], 400, "%s/%s/index-dvr.m3u8", base, ord[i]);
    }
    return k;
}

/* ---- seek previews (storyboards) ---- */

static int sb_file_ok(const char *f)
{
    if (!f || !f[0] || strstr(f, "..")) return 0;
    for (const char *p = f; *p; p++)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || *p == '-' ||
              *p == '_' || *p == '.'))
            return 0;
    return 1;
}

static int sb_entry(const Sj *e, VodStoryboard *out)
{
    memset(out, 0, sizeof *out);
    if (!e || e->type != SJ_OBJ) return -1;
    out->count = (int)sj_ll(e, "count", 0);
    out->cols = (int)sj_ll(e, "cols", 0);
    out->rows = (int)sj_ll(e, "rows", 0);
    out->w = (int)sj_ll(e, "width", 0);
    out->h = (int)sj_ll(e, "height", 0);
    const Sj *iv = sj_get(e, "interval");
    double sec = iv && iv->type == SJ_NUM ? iv->num : 0;
    out->interval_ms = (long)(sec * 1000.0 + 0.5);
    const Sj *im = sj_get(e, "images");
    if (im && im->type == SJ_ARR)
        for (int i = 0; i < sj_len(im) && out->nimg < VOD_SB_SHEETS; i++) {
            const Sj *f = sj_at(im, i);
            if (!f || f->type != SJ_STR || !sb_file_ok(f->str) || strlen(f->str) >= sizeof out->img[0]) break;
            snprintf(out->img[out->nimg++], sizeof out->img[0], "%s", f->str);
        }
    if (out->count <= 0 || out->cols <= 0 || out->rows <= 0 || out->w <= 0 || out->h <= 0 || out->interval_ms <= 0 ||
        out->nimg <= 0 || out->cols > 64 || out->rows > 256 || out->w > 2048 || out->h > 2048)
        return -1;
    long all = (long)out->nimg * out->cols * out->rows;
    if (out->count > all) out->count = (int)all;
    return 0;
}

int vod_parse_storyboard(const Sj *root, VodStoryboard *out)
{
    memset(out, 0, sizeof *out);
    if (!root || root->type != SJ_ARR) return -1;
    VodStoryboard tmp;
    int have = 0;
    for (int i = 0; i < sj_len(root); i++) {
        const Sj *e = sj_at(root, i);
        if (sb_entry(e, &tmp)) continue;
        if (!strcmp(sj_str(e, "quality"), "high")) { *out = tmp; return 0; }
        if (!have) { *out = tmp; have = 1; }
    }
    if (!have) memset(out, 0, sizeof *out);
    return have ? 0 : -1;
}

int vod_storyboard_tile(const VodStoryboard *sb, long ms, int *sheet, int *col, int *row)
{
    if (!sb || sb->count <= 0 || sb->interval_ms <= 0 || sb->cols <= 0 || sb->rows <= 0) return -1;
    long i = ms <= 0 ? 0 : ms / sb->interval_ms;
    if (i >= sb->count) i = sb->count - 1;
    long per = (long)sb->cols * sb->rows, in = i % per;
    if (sheet) *sheet = (int)(i / per);
    if (col) *col = (int)(in % sb->cols);
    if (row) *row = (int)(in / sb->cols);
    return (int)i;
}

int vod_storyboard_url(const char *info_url, const char *file, char *out, size_t n)
{
    if (!info_url || strncmp(info_url, "https://", 8) || !sb_file_ok(file)) return -1;
    const char *slash = strrchr(info_url, '/');
    if (!slash || slash < info_url + 8) return -1;
    int len = (int)(slash - info_url) + 1;
    int w = snprintf(out, n, "%.*s%s", len, info_url, file);
    return w > 0 && (size_t)w < n ? 0 : -1;
}
