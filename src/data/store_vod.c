/*
 * VOD progress and history (store.h, P09): the Room table vod_info as vod.json (data.md 5.1, player_vod.md 13.3).
 *
 * vod.json is an array of rows; the member names are the Room column names in schema order, including the historical
 * spelling "vod_legth", and SQL NULL is JSON null:
 *   [{"id":1,"broadcast_id":2310000000,"position":1234,"last_access":"2026-11-30T18:04:11.532Z","published_date":null,
 *     "video_thumbnail":"https://...-800x450.jpg","logo_image":"https://...","vod_legth":7200,"channel_name":"Name",
 *     "category_name":"Just Chatting","title":"...","channel_id":123,"channel_name_english":"login"}]
 * Rules ported from Android:
 * - progress_save = VodProgressStore.save: only recordings (IT_VOD with a video id > 0) and only from 1 s on; a new row
 *   takes every column, an existing one (the first with that broadcast_id, findByBroadcastId) only position,
 *   vod_legth (when the duration is known) and last_access. last_access = Instant.now().toString() in UTC.
 * - progress_position_ms = positionMs (first row, position * 1000); progress_percent = Movie.resumeProgressPercent on
 *   the row applySavedVodPositions picks (associateBy: the last row of an id), integer division, -1 = no row.
 * - vodhist_list = getHistory (last_access and channel_name_english not NULL, ORDER BY last_access DESC as text) then
 *   continueWatching's stable re-sort by the parsed time; an unparsable time empties the row like its catch does.
 * - vodhist_clear = clearHistory: last_access = NULL, the positions stay.
 * - vod__prune = MainApp.cleanupVodHistory(200) at start: history > 200 -> newest 200 by parsed last_access stay;
 *   then table > 200 -> the 200 highest ids stay. An unparsable last_access aborts the clean-up (its catch).
 */
#include "store.h"
#include "clock.h"
#include "jw.h"
#include "sj.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void store__changed(StoreKind k);

typedef struct {
    int id;
    long long broadcast_id;
    int position, vod_legth, channel_id;
    char *last_access, *published_date, *video_thumbnail, *logo_image, *channel_name, *category_name, *title,
         *channel_name_english;    /* NULL = SQL NULL */
} Vod;

static Vod *rows;
static int n_rows, cap_rows;
static int max_id;                 /* AUTOINCREMENT: next id = highest id ever loaded or given + 1 */

static char *dupn(const char *s) { return s ? strdup(s) : NULL; }

static void vod_free(Vod *v)
{
    free(v->last_access); free(v->published_date); free(v->video_thumbnail); free(v->logo_image);
    free(v->channel_name); free(v->category_name); free(v->title); free(v->channel_name_english);
}

void vod__reset(void)
{
    for (int i = 0; i < n_rows; i++) vod_free(&rows[i]);
    free(rows);
    rows = NULL;
    n_rows = cap_rows = max_id = 0;
}

static Vod *vod_add(void)
{
    if (n_rows == cap_rows) {
        int c = cap_rows ? cap_rows * 2 : 64;
        Vod *nv = realloc(rows, (size_t)c * sizeof *nv);
        if (!nv) return NULL;
        rows = nv;
        cap_rows = c;
    }
    Vod *v = &rows[n_rows++];
    memset(v, 0, sizeof *v);
    return v;
}

static void vod_delete_id(int id)
{
    for (int i = 0; i < n_rows; i++)
        if (rows[i].id == id) {
            vod_free(&rows[i]);
            memmove(&rows[i], &rows[i + 1], (size_t)(n_rows - i - 1) * sizeof rows[0]);
            n_rows--;
            return;
        }
}

/* ---- file ---- */

char *vod__serialise(void)
{
    JsonW w;
    jw_init(&w, 0);
    jw_arr(&w);
    for (int i = 0; i < n_rows; i++) {
        const Vod *v = &rows[i];
        jw_obj(&w);
        jw_kint(&w, "id", v->id);
        jw_kint(&w, "broadcast_id", v->broadcast_id);
        jw_kint(&w, "position", v->position);
        jw_kstr(&w, "last_access", v->last_access);
        jw_kstr(&w, "published_date", v->published_date);
        jw_kstr(&w, "video_thumbnail", v->video_thumbnail);
        jw_kstr(&w, "logo_image", v->logo_image);
        jw_kint(&w, "vod_legth", v->vod_legth);
        jw_kstr(&w, "channel_name", v->channel_name);
        jw_kstr(&w, "category_name", v->category_name);
        jw_kstr(&w, "title", v->title);
        jw_kint(&w, "channel_id", v->channel_id);
        jw_kstr(&w, "channel_name_english", v->channel_name_english);
        jw_end(&w);
    }
    jw_end(&w);
    if (w.oom) { jw_free(&w); return NULL; }
    return jw_take(&w, NULL);
}

static int clamp_int(long long v) { return v > INT_MAX ? INT_MAX : v < INT_MIN ? INT_MIN : (int)v; }

/* every column but the id */
static void row_of(const Sj *e, Vod *v)
{
    v->broadcast_id = sj_ll(e, "broadcast_id", 0);
    v->position = clamp_int(sj_ll(e, "position", 0));
    v->vod_legth = clamp_int(sj_ll(e, "vod_legth", 0));
    v->channel_id = clamp_int(sj_ll(e, "channel_id", 0));
    v->last_access = dupn(sj_str_or_null(e, "last_access"));
    v->published_date = dupn(sj_str_or_null(e, "published_date"));
    v->video_thumbnail = dupn(sj_str_or_null(e, "video_thumbnail"));
    v->logo_image = dupn(sj_str_or_null(e, "logo_image"));
    v->channel_name = dupn(sj_str_or_null(e, "channel_name"));
    v->category_name = dupn(sj_str_or_null(e, "category_name"));
    v->title = dupn(sj_str_or_null(e, "title"));
    v->channel_name_english = dupn(sj_str_or_null(e, "channel_name_english"));
}

void vod__load(const char *text, int *bad)
{
    Sj *root = sj_parse(text);
    if (!root || root->type != SJ_ARR) { *bad = 1; sj_free(root); return; }
    for (Sj *e = root->child; e; e = e->next) {
        if (e->type != SJ_OBJ) continue;
        Vod *v = vod_add();
        if (!v) break;
        v->id = clamp_int(sj_ll(e, "id", 0));
        row_of(e, v);
        if (v->id <= 0) v->id = 0;           /* given below, after the highest id is known */
        if (v->id > max_id) max_id = v->id;
    }
    for (int i = 0; i < n_rows; i++) if (!rows[i].id) rows[i].id = ++max_id;
    sj_free(root);
}

/* ---- time ---- */

/* TimeUtil.parseIso: Instant.parse ("...Z"), else the old "yyyy-MM-dd'T'HH:mm:ss.SSSZ" with a "+0100" offset.
 * Returns 0 and the instant in *ms, -1 when neither form fits (the Kotlin code throws there). */
static int parse_iso(const char *s, long long *ms)
{
    if (!s) return -1;
    size_t n = strlen(s);
    if (n < 20 || s[4] != '-' || s[7] != '-' || s[10] != 'T' || s[13] != ':' || s[16] != ':') return -1;
    int z = s[n - 1] == 'Z';
    int legacy = !z && n == 28 && s[19] == '.' && (s[23] == '+' || s[23] == '-');
    if (!z && !legacy) return -1;
    long long t = parse_rfc3339_ms(s);
    if (t < 0 && strncmp(s, "1970", 4) > 0) return -1;
    *ms = t;
    return 0;
}

/* Instant.now().toString(): milliseconds only when they are not 0 (Android's clock has ms resolution) */
static void iso_now(char out[32])
{
    long long now = wall_ms();
    fmt_rfc3339_ms(now, now % 1000 != 0, out);
}

/* ---- progress ---- */

static Vod *find_first(long long id)
{
    for (int i = 0; i < n_rows; i++) if (rows[i].broadcast_id == id) return &rows[i];
    return NULL;
}

static Vod *find_last(long long id)
{
    for (int i = n_rows - 1; i >= 0; i--) if (rows[i].broadcast_id == id) return &rows[i];
    return NULL;
}

long progress_position_ms(long long vod_id)
{
    if (vod_id <= 0) return 0;
    Vod *v = find_first(vod_id);
    return v ? (long)v->position * 1000L : 0;
}

int progress_percent(long long vod_id, int duration_s)
{
    Vod *v = vod_id > 0 ? find_last(vod_id) : NULL;
    if (!v) return -1;
    if (v->position <= 0 || duration_s <= 0) return 0;
    return (int)((unsigned)v->position * 100u) / duration_s;    /* Kotlin Int arithmetic */
}

/* Movie.setVideoIdFromString: the first run of digits */
static long long video_id_of(const Item *it)
{
    if (it->vod_id > 0) return it->vod_id;
    for (const char *p = it->id; *p; p++)
        if (*p >= '0' && *p <= '9') {
            long long v = 0;
            for (; *p >= '0' && *p <= '9'; p++) {
                if (v > (LLONG_MAX - 9) / 10) return 0;   /* toLongOrNull fails: no id */
                v = v * 10 + (*p - '0');
            }
            return v;
        }
    return 0;
}

/* Movie.setVodThumbnailUrl: the stored card image of a recording is the 800x450 picture */
static char *thumb_of(const char *t)
{
    char out[640];
    size_t o = 0;
    for (const char *p = t; *p && o < sizeof out - 8;) {
        if (!strncmp(p, "%{width}", 8)) { memcpy(out + o, "800", 3); o += 3; p += 8; }
        else if (!strncmp(p, "%{height}", 9)) { memcpy(out + o, "450", 3); o += 3; p += 9; }
        else out[o++] = *p++;
    }
    out[o] = 0;
    return strdup(out);
}

void progress_save(const Item *vod, long pos_ms, long dur_ms)
{
    /* a stream, a clip or a live archive (rewind) is never saved: only IT_VOD reaches the table */
    if (!vod || vod->kind != IT_VOD) return;
    long long video_id = video_id_of(vod);
    if (video_id <= 0) return;
    int cur = (int)(pos_ms / 1000);
    int dur = dur_ms > 0 ? (dur_ms / 1000 > INT_MAX ? INT_MAX : (int)(dur_ms / 1000)) : 0;
    if (cur <= 0) return;
    char now[32];
    iso_now(now);
    Vod *v = find_first(video_id);
    if (!v) {
        v = vod_add();
        if (!v) return;
        v->id = ++max_id;
        v->broadcast_id = video_id;
        v->position = cur;
        v->vod_legth = dur;
        v->last_access = strdup(now);
        v->channel_name = strdup(vod->name);
        v->channel_name_english = strdup(vod->login);
        v->title = strdup(vod->title);
        v->category_name = strdup(vod->game);
        v->video_thumbnail = thumb_of(vod->thumb);
        v->logo_image = strdup(vod->avatar);
        v->channel_id = (int)strtol(vod->user_id, NULL, 10);
    } else {
        v->position = cur;
        if (dur > 0) v->vod_legth = dur;
        free(v->last_access);
        v->last_access = strdup(now);
    }
    store__changed(ST_PROGRESS);
}

/* ---- history ---- */

typedef struct { const Vod *v; long long t; int ord; } HEnt;

/* SQLite ORDER BY last_access DESC (text, BINARY collation); equal texts keep the table order (assumption: SQLite's
 * sorter sees the rows in rowid order and is stable) */
static int cmp_text_desc(const void *a, const void *b)
{
    const HEnt *x = a, *y = b;
    int c = strcmp(y->v->last_access, x->v->last_access);
    return c ? c : x->ord - y->ord;
}

/* sortedWith / sortByDescending on the parsed time: stable */
static int cmp_time_desc(const void *a, const void *b)
{
    const HEnt *x = a, *y = b;
    if (x->t != y->t) return y->t > x->t ? 1 : -1;
    return x->ord - y->ord;
}

/* history rows in getHistory order, then re-sorted by time; -1 when a time does not parse */
static int history(HEnt **out)
{
    *out = NULL;
    int n = 0;
    HEnt *h = malloc(((size_t)n_rows + 1) * sizeof *h);
    if (!h) return 0;
    for (int i = 0; i < n_rows; i++)
        if (rows[i].last_access && rows[i].channel_name_english) { h[n].v = &rows[i]; h[n].ord = i; n++; }
    qsort(h, (size_t)n, sizeof *h, cmp_text_desc);
    for (int i = 0; i < n; i++) {
        h[i].ord = i;
        if (parse_iso(h[i].v->last_access, &h[i].t)) { free(h); return -1; }
    }
    qsort(h, (size_t)n, sizeof *h, cmp_time_desc);
    *out = h;
    return n;
}

/* Rows of a backup file (data.md 7.3): of two rows of a recording the one watched last stays. A time that does not parse
 * would empty the whole history (above) and is left out, a picture address that is not https too. Returns how many
 * were taken. */
int vod__merge(const struct Sj *arr)
{
    int taken = 0;
    for (const Sj *e = arr->child; e; e = e->next) {
        if (e->type != SJ_OBJ) continue;
        long long id = sj_ll(e, "broadcast_id", 0), theirs = 0, mine = 0;
        const char *at = sj_str_or_null(e, "last_access");
        if (id <= 0 || sj_ll(e, "position", -1) < 0 || (at && parse_iso(at, &theirs))) continue;
        Vod *v = find_first(id);
        if (v && (!at || (v->last_access && !parse_iso(v->last_access, &mine) && mine >= theirs))) continue;
        if (v) vod_free(v);
        else if (!(v = vod_add())) break;
        else v->id = ++max_id;
        row_of(e, v);
        char **url[] = { &v->video_thumbnail, &v->logo_image };
        for (int i = 0; i < 2; i++)
            if (*url[i] && **url[i] && strncmp(*url[i], "https://", 8)) { free(*url[i]); *url[i] = NULL; }
        taken++;
    }
    if (taken) store__changed(ST_PROGRESS);
    return taken;
}

static void cp(char *dst, size_t n, const char *s) { snprintf(dst, n, "%s", s ? s : ""); }

int vodhist_list(VodRow *out, int max)
{
    HEnt *h;
    int n = history(&h);
    if (n < 0) return 0;                         /* continueWatching: an exception gives an empty row */
    int k = 0;
    for (int i = 0; i < n && k < max; i++, k++) {
        const Vod *v = h[i].v;
        VodRow *r = &out[k];
        memset(r, 0, sizeof *r);
        r->broadcast_id = v->broadcast_id;
        r->position_s = v->position;
        r->vod_legth_s = v->vod_legth;
        cp(r->last_access, sizeof r->last_access, v->last_access);
        cp(r->title, sizeof r->title, v->title);
        snprintf(r->channel_id, sizeof r->channel_id, "%d", v->channel_id);
        cp(r->channel_name, sizeof r->channel_name, v->channel_name);
        cp(r->channel_name_english, sizeof r->channel_name_english, v->channel_name_english);
        cp(r->category_name, sizeof r->category_name, v->category_name);
        cp(r->video_thumbnail, sizeof r->video_thumbnail, v->video_thumbnail);
        cp(r->logo_image, sizeof r->logo_image, v->logo_image);
    }
    free(h);
    return k;
}

void vodhist_clear(void)
{
    int changed = 0;
    for (int i = 0; i < n_rows; i++)
        if (rows[i].last_access) { free(rows[i].last_access); rows[i].last_access = NULL; changed = 1; }
    (void)changed;
    store__changed(ST_PROGRESS);
}

/* ---- pruning at start ---- */

static int cmp_id_desc(const void *a, const void *b)
{
    int x = *(const int *)a, y = *(const int *)b;
    return y > x ? 1 : y < x ? -1 : 0;
}

void vod__prune(int max_items)
{
    int changed = 0;
    HEnt *h;
    int n = history(&h);
    if (n < 0) return;                           /* parseIso threw: the whole clean-up stops */
    if (h && n > max_items) {
        int *ids = malloc((size_t)(n - max_items) * sizeof *ids);
        if (ids) {
            for (int i = max_items; i < n; i++) ids[i - max_items] = h[i].v->id;
            for (int i = 0; i < n - max_items; i++) vod_delete_id(ids[i]);
            free(ids);
            changed = 1;
        }
    }
    free(h);
    if (n_rows > max_items) {
        int *ids = malloc((size_t)n_rows * sizeof *ids);
        if (ids) {
            for (int i = 0; i < n_rows; i++) ids[i] = rows[i].id;
            int total = n_rows;
            qsort(ids, (size_t)total, sizeof *ids, cmp_id_desc);
            for (int i = max_items; i < total; i++) vod_delete_id(ids[i]);
            free(ids);
            changed = 1;
        }
    }
    if (changed) store__changed(ST_PROGRESS);
}
