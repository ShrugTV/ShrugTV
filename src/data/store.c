/*
 * Local stores (store.h, P09): the equivalents of Android's Room tables and state lists, kept in memory and written as
 * small JSON files into the data directory (data.md 1, 5, 7.2; docs/arch/P09.md).
 *
 *   favorites.json   ["123","456"]          favorite_info as a set of channel ids, sorted as strings
 *   live history     pref_live_stream_history_channel_ids (prefs.h), LiveStreamHistory.kt rules
 *   clips_seen.json  {"slugs":"a,b,c"}      the Android prefs file clips_seen, key slugs (ClipsSeen.kt rules)
 *   vod.json         store_vod.c            vod_info rows (VodProgressStore.kt, MainApp.kt pruning)
 *   watch_stats.json store_stats.c          watch_session rows (WatchStatsStore.kt)
 *   home.bin         opaque blob of the home package, tagged with the user id (HomeCache.kt)
 *   priv/<name>.json never exported: auth, companion devices, MQTT
 *
 * This file holds the shared machinery of store.c, store_vod.c and store_stats.c:
 * - Reads happen once in store_init (REGISTER_INIT INIT_STORE, after prefs_load); a file that does not parse is kept
 *   as <name>.bad and the store starts empty, so nothing the user had is overwritten silently.
 * - A change bumps the kind's version, emits EV_STORE and (re)starts a 500 ms timer per file; the timer serialises
 *   on the main thread and hands the text to the io thread, which writes <name>.tmp + rename (fs_write_atomic). Every
 *   snapshot carries a sequence number per file: a late older snapshot never overwrites a newer file (store_quit
 *   writes synchronously while older io writes may still be queued).
 * - Main-thread API (store.h). filter.c is separate (its lists live in prefs).
 */
#include "store.h"
#include "app.h"
#include "events.h"
#include "fsutil.h"
#include "jobs.h"
#include "jw.h"
#include "prefs.h"
#include "reg.h"
#include "sj.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sched.h>
#endif

/* ---- internal API shared with store_vod.c and store_stats.c (no private header: the package owns only .c files) ---- */
void  store__changed(StoreKind k);            /* version++, EV_STORE, debounced save of the kind's file */
char *store__read(const char *name, int *bad);/* whole file or NULL; *bad = 0 */
void  store__keep_bad(const char *name);      /* renames <name> to <name>.bad (unparsable file) */
char *vod__serialise(void);
void  vod__load(const char *text, int *bad);
void  vod__prune(int max_items);
void  vod__reset(void);
char *stats__serialise(void);
void  stats__load(const char *text, int *bad);
void  stats__reset(void);
void  store_flush(void);
void  store_quit(void);
void  store__reset_all(void);

/* not in store.h v1: requested in docs/arch/cr_P09.md 1 (context menu "Remove from live history") */
void livehist_remove(const char *user_id);

#define DEBOUNCE_MS 500
#define CLIPS_MAX 500
#define LIVEHIST_MAX 100

static unsigned versions[ST_DEVICES + 1];

/* ---- spin lock for the write sequence (io thread and main thread) ---- */
static atomic_flag wlk = ATOMIC_FLAG_INIT;
static void spin(void)
{
    while (atomic_flag_test_and_set_explicit(&wlk, memory_order_acquire)) {
#ifdef _WIN32
        SwitchToThread();
#else
        sched_yield();
#endif
    }
}
static void unspin(void) { atomic_flag_clear_explicit(&wlk, memory_order_release); }

/* ---- files ---- */

typedef struct {
    StoreKind kind;
    const char *name;
    char *(*ser)(void);
    AppTimer timer;
    int dirty;
    unsigned long long seq, written;   /* written: guarded by wlk */
} StoreFile;

static char *fav_serialise(void);
static char *clips_serialise(void);
static char *home_serialise_dummy(void) { return NULL; }

static StoreFile files[] = {
    { ST_FAVORITES, "favorites.json", fav_serialise, 0, 0, 0, 0 },
    { ST_CLIPS_SEEN, "clips_seen.json", clips_serialise, 0, 0, 0, 0 },
    { ST_PROGRESS, "vod.json", vod__serialise, 0, 0, 0, 0 },
    { ST_STATS, "watch_stats.json", stats__serialise, 0, 0, 0, 0 },
    { ST_HOMECACHE, "home.bin", home_serialise_dummy, 0, 0, 0, 0 },
};
#define N_FILES ((int)(sizeof files / sizeof files[0]))

static StoreFile *file_of(StoreKind k)
{
    for (int i = 0; i < N_FILES; i++) if (files[i].kind == k) return &files[i];
    return NULL;
}

static char *path_of(const char *name, char *out, size_t n)
{
    const char *dir = app_data_dir();
    return fs_join(out, n, dir ? dir : "", name);
}

char *store__read(const char *name, int *bad)
{
    char p[1024];
    if (bad) *bad = 0;
    return fs_read_all(path_of(name, p, sizeof p), NULL);
}

void store__keep_bad(const char *name)
{
    char p[1024], b[1100];
    path_of(name, p, sizeof p);
    snprintf(b, sizeof b, "%s.bad", p);
    fs_remove(b);
    if (rename(p, b) != 0) fprintf(stderr, "store: could not keep %s as .bad\n", p);
    else fprintf(stderr, "store: %s did not parse, kept as %s\n", p, b);
}

typedef struct { StoreFile *f; unsigned long long seq; void *data; size_t n; int remove; char path[1024]; } Snap;

static void write_snap(Snap *s)
{
    spin();
    if (s->seq > s->f->written) {
        int r = s->remove ? fs_remove(s->path) : fs_write_atomic(s->path, s->data, s->n);
        if (r == 0) s->f->written = s->seq;
        else fprintf(stderr, "store: could not write %s\n", s->path);
    }
    unspin();
}

static void io_write(void *ud)
{
    Snap *s = ud;
    write_snap(s);
    free(s->data);
    free(s);
}

/* home.bin state (kept here: its snapshot is binary) */
static char *home_user;
static void *home_blob;
static size_t home_n;

static Snap *snapshot(StoreFile *f)
{
    Snap *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->f = f;
    if (f->kind == ST_HOMECACHE) {
        if (!home_user) s->remove = 1;
        else {
            size_t ul = strlen(home_user);
            s->n = 8 + 4 + ul + 4 + home_n;
            unsigned char *b = malloc(s->n);
            if (!b) { free(s); return NULL; }
            memcpy(b, "SHRUGHC1", 8);
            for (int i = 0; i < 4; i++) b[8 + i] = (unsigned char)(ul >> (8 * i));
            memcpy(b + 12, home_user, ul);
            for (int i = 0; i < 4; i++) b[12 + ul + i] = (unsigned char)(home_n >> (8 * i));
            if (home_n) memcpy(b + 16 + ul, home_blob, home_n);
            s->data = b;
        }
    } else {
        s->data = f->ser();
        if (!s->data) { free(s); return NULL; }
        s->n = strlen(s->data);
    }
    s->seq = ++f->seq;
    f->dirty = 0;
    path_of(f->name, s->path, sizeof s->path);
    return s;
}

static void save_due(void *ud)
{
    StoreFile *f = ud;
    f->timer = 0;
    Snap *s = snapshot(f);
    if (s) io_submit(io_write, s);
}

void store__changed(StoreKind k)
{
    if (k < 0 || k > ST_DEVICES) return;
    versions[k]++;
    StoreFile *f = file_of(k);
    if (f) {
        f->dirty = 1;
        if (f->timer) app_timer_cancel(f->timer);
        f->timer = app_timer(DEBOUNCE_MS, save_due, f);
    }
    app_emit(EV_STORE, (int)k, NULL, NULL);
}

/* Writes every pending file now, on the calling thread (app quit; tests). */
void store_flush(void)
{
    for (int i = 0; i < N_FILES; i++) {
        StoreFile *f = &files[i];
        if (f->timer) { app_timer_cancel(f->timer); f->timer = 0; }
        if (!f->dirty) continue;
        Snap *s = snapshot(f);
        if (s) io_write(s);
    }
}

void store_quit(void) { store_flush(); }
REGISTER_QUIT(store_quit, 30);

unsigned store_version(StoreKind k) { return k >= 0 && k <= ST_DEVICES ? versions[k] : 0; }

/* ---- small string list ---- */

typedef struct { char **v; int n, cap; } StrList;

static int sl_push(StrList *l, const char *s, size_t len)
{
    if (l->n == l->cap) {
        int c = l->cap ? l->cap * 2 : 16;
        char **nv = realloc(l->v, (size_t)c * sizeof *nv);
        if (!nv) return -1;
        l->v = nv;
        l->cap = c;
    }
    char *d = malloc(len + 1);
    if (!d) return -1;
    memcpy(d, s, len);
    d[len] = 0;
    l->v[l->n++] = d;
    return 0;
}

static void sl_remove_at(StrList *l, int i)
{
    free(l->v[i]);
    memmove(&l->v[i], &l->v[i + 1], (size_t)(l->n - i - 1) * sizeof l->v[0]);
    l->n--;
}

static int sl_find(const StrList *l, const char *s)
{
    for (int i = 0; i < l->n; i++) if (!strcmp(l->v[i], s)) return i;
    return -1;
}

static void sl_clear(StrList *l)
{
    for (int i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
    memset(l, 0, sizeof *l);
}

/* Splits "a,b,,c" into its non-empty parts (Kotlin split(',').filter { it.isNotEmpty() }). */
static void sl_split(StrList *l, const char *raw, char sep)
{
    for (const char *p = raw ? raw : ""; *p;) {
        const char *e = strchr(p, sep);
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len) sl_push(l, p, len);
        p += len;
        if (*p) p++;
    }
}

static char *sl_join(const StrList *l, char sep)
{
    size_t n = 1;
    for (int i = 0; i < l->n; i++) n += strlen(l->v[i]) + 1;
    char *r = malloc(n), *w = r;
    if (!r) return NULL;
    for (int i = 0; i < l->n; i++) {
        if (i) *w++ = sep;
        size_t k = strlen(l->v[i]);
        memcpy(w, l->v[i], k);
        w += k;
    }
    *w = 0;
    return r;
}

/* ---- favourites (favorite_info; FavoriteChannels.kt) ---- */

static StrList favs;   /* sorted as strings (GET /api/favorites order) */

static int fav_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

int fav_has(const char *user_id)
{
    return user_id && *user_id && sl_find(&favs, user_id) >= 0;
}

void fav_set(const char *user_id, int on)
{
    if (!user_id || !*user_id || strlen(user_id) > 23) return;
    int at = sl_find(&favs, user_id);
    if (on) {
        if (at >= 0) return;                      /* Room inserts a duplicate row; the id set stays the same */
        if (sl_push(&favs, user_id, strlen(user_id))) return;
        qsort(favs.v, (size_t)favs.n, sizeof favs.v[0], fav_cmp);
    } else {
        if (at < 0) return;
        sl_remove_at(&favs, at);                  /* deleteByChannelId removes every row of the id */
    }
    store__changed(ST_FAVORITES);
}

int fav_list(char (*out)[24], int max)
{
    int n = 0;
    for (int i = 0; i < favs.n && n < max; i++) snprintf(out[n++], 24, "%s", favs.v[i]);
    return n;
}

static char *fav_serialise(void)
{
    JsonW w;
    jw_init(&w, 0);
    jw_arr(&w);
    for (int i = 0; i < favs.n; i++) jw_str(&w, favs.v[i]);
    jw_end(&w);
    if (w.oom) { jw_free(&w); return NULL; }
    return jw_take(&w, NULL);
}

static void fav_load(const char *text, int *bad)
{
    Sj *root = sj_parse(text);
    if (!root || root->type != SJ_ARR) { *bad = 1; sj_free(root); return; }
    for (Sj *e = root->child; e; e = e->next) {
        const char *s = e->type == SJ_STR ? e->str : e->type == SJ_NUM ? e->str : NULL;
        if (!s || !*s || strlen(s) > 23 || sl_find(&favs, s) >= 0) continue;
        sl_push(&favs, s, strlen(s));
    }
    qsort(favs.v, (size_t)favs.n, sizeof favs.v[0], fav_cmp);
    sj_free(root);
}

/* ---- live history (pref_live_stream_history_channel_ids; LiveStreamHistory.kt) ---- */

static PrefId hist_pref(void) { return pref_id("pref_live_stream_history_channel_ids"); }

/* LiveStreamHistory.updateIdList */
static char *hist_update(const char *raw, const char *id, int add)
{
    if (!*raw && add) return strdup(id);
    if (!*raw && !add) return strdup("");
    StrList l = { 0 };
    sl_split(&l, raw, ',');
    int at = sl_find(&l, id);                     /* MutableList.remove: the first occurrence only */
    if (at >= 0) sl_remove_at(&l, at);
    if (add) {
        if (sl_push(&l, id, strlen(id)) == 0) {
            char *last = l.v[l.n - 1];
            memmove(&l.v[1], &l.v[0], (size_t)(l.n - 1) * sizeof l.v[0]);
            l.v[0] = last;
        }
    }
    while (l.n > LIVEHIST_MAX) sl_remove_at(&l, l.n - 1);
    char *r = sl_join(&l, ',');
    sl_clear(&l);
    return r;
}

static void hist_store(const char *id, int add)
{
    PrefId p = hist_pref();
    if (p == PREF_NONE || !id || !*id) return;
    char *next = hist_update(pref_str(p), id, add);
    if (!next) return;
    if (strcmp(next, pref_str(p))) {
        pref_set_str(p, next);
        versions[ST_LIVE_HISTORY]++;
        app_emit(EV_STORE, ST_LIVE_HISTORY, NULL, NULL);
    }
    free(next);
}

void livehist_add(const char *user_id) { hist_store(user_id, 1); }
void livehist_remove(const char *user_id) { hist_store(user_id, 0); }

int livehist_list(char (*out)[24], int max)
{
    PrefId p = hist_pref();
    if (p == PREF_NONE) return 0;
    StrList l = { 0 };
    sl_split(&l, pref_str(p), ',');
    int n = 0;
    for (int i = 0; i < l.n && n < max; i++) snprintf(out[n++], 24, "%s", l.v[i]);
    sl_clear(&l);
    return n;
}

void livehist_clear(void)
{
    PrefId p = hist_pref();
    if (p == PREF_NONE) return;
    int changed = *pref_str(p) != 0;
    pref_set_str(p, "");
    if (changed) {
        versions[ST_LIVE_HISTORY]++;
        app_emit(EV_STORE, ST_LIVE_HISTORY, NULL, NULL);
    }
}

/* ---- clips seen (prefs file clips_seen, key slugs; ClipsSeen.kt) ---- */

static StrList seen;   /* newest last */

/* ClipsSeen.decode: non-empty parts, duplicates dropped (LinkedHashSet keeps the first) */
static void clips_decode(const char *raw)
{
    StrList l = { 0 };
    sl_split(&l, raw, ',');
    for (int i = 0; i < l.n; i++)
        if (sl_find(&seen, l.v[i]) < 0) sl_push(&seen, l.v[i], strlen(l.v[i]));
    sl_clear(&l);
}

void clipsseen_mark(const char *slug)
{
    if (!slug || !*slug) return;
    int at = sl_find(&seen, slug);
    if (at >= 0) sl_remove_at(&seen, at);
    if (sl_push(&seen, slug, strlen(slug))) return;
    while (seen.n > CLIPS_MAX) sl_remove_at(&seen, 0); /* takeLast(MAX) */
    store__changed(ST_CLIPS_SEEN);                     /* also when it was the newest already: ClipsFeed.forget() */
}

int clipsseen_has(const char *slug)
{
    return slug && *slug && sl_find(&seen, slug) >= 0;
}

static char *clips_serialise(void)
{
    char *joined = sl_join(&seen, ',');
    if (!joined) return NULL;
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kstr(&w, "slugs", joined);
    jw_end(&w);
    free(joined);
    if (w.oom) { jw_free(&w); return NULL; }
    return jw_take(&w, NULL);
}

static void clips_load(const char *text, int *bad)
{
    Sj *root = sj_parse(text);
    if (!root || root->type != SJ_OBJ) { *bad = 1; sj_free(root); return; }
    const char *s = sj_str_or_null(root, "slugs");
    if (s) clips_decode(s);
    sj_free(root);
}

/* ---- saved home screen (HomeCache.kt: version, user, rows; here an opaque blob of the home package) ---- */

static int home_loaded;

static void home_read(void)
{
    home_loaded = 1;
    char p[1024];
    size_t n = 0;
    unsigned char *b = (unsigned char *)fs_read_all(path_of("home.bin", p, sizeof p), &n);
    if (!b) return;
    int ok = n >= 16 && !memcmp(b, "SHRUGHC1", 8);
    size_t ul = 0, bl = 0;
    if (ok) {
        for (int i = 0; i < 4; i++) ul |= (size_t)b[8 + i] << (8 * i);
        ok = ul <= n - 16;
    }
    if (ok) {
        for (int i = 0; i < 4; i++) bl |= (size_t)b[12 + ul + i] << (8 * i);
        ok = 16 + ul + bl == n;
    }
    if (ok) {
        home_user = malloc(ul + 1);
        home_blob = malloc(bl ? bl : 1);
        if (home_user && home_blob) {
            memcpy(home_user, b + 12, ul);
            home_user[ul] = 0;
            memcpy(home_blob, b + 16 + ul, bl);
            home_n = bl;
        } else {
            free(home_user); free(home_blob);
            home_user = NULL; home_blob = NULL;
        }
    } else {
        /* "unreadable saved home screen": HomeCache deletes the file */
        fs_remove(p);
    }
    free(b);
}

int homecache_save(const char *user_id, const void *blob, size_t n)
{
    if (!user_id || (!blob && n)) return -1;
    char *u = strdup(user_id);
    void *c = malloc(n ? n : 1);
    if (!u || !c) { free(u); free(c); return -1; }
    if (n) memcpy(c, blob, n);
    free(home_user); free(home_blob);
    home_user = u; home_blob = c; home_n = n;
    home_loaded = 1;
    store__changed(ST_HOMECACHE);
    return 0;
}

void *homecache_load(const char *user_id, size_t *n)
{
    if (n) *n = 0;
    if (!home_loaded) home_read();
    if (!user_id || !home_user || strcmp(home_user, user_id)) return NULL;   /* another account: nothing */
    void *c = malloc(home_n ? home_n : 1);
    if (!c) return NULL;
    memcpy(c, home_blob, home_n);
    if (n) *n = home_n;
    return c;
}

void homecache_clear(void)
{
    free(home_user); free(home_blob);
    home_user = NULL; home_blob = NULL; home_n = 0;
    home_loaded = 1;
    store__changed(ST_HOMECACHE);     /* the snapshot of an empty cache removes home.bin */
}

/* ---- private files (priv/<name>.json; never exported) ---- */

typedef struct { char name[64]; char *json; } Priv;
static Priv privs[16];
static int n_privs;

static int priv_name_ok(const char *name)
{
    if (!name || !*name || strlen(name) >= sizeof privs[0].name) return 0;
    for (const char *p = name; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-'))
            return 0;
    return 1;
}

static char *priv_path(const char *name, char *out, size_t n)
{
    char rel[128];
    snprintf(rel, sizeof rel, "priv/%s.json", name);
    return path_of(rel, out, n);
}

int priv_read(const char *name, char **json)
{
    if (json) *json = NULL;
    if (!json || !priv_name_ok(name)) return -1;
    for (int i = 0; i < n_privs; i++)
        if (!strcmp(privs[i].name, name)) {
            *json = strdup(privs[i].json);
            return *json ? 0 : -1;
        }
    char p[1024];
    *json = fs_read_all(priv_path(name, p, sizeof p), NULL);
    return *json ? 0 : -1;
}

typedef struct { char path[1024]; char *text; } PrivSnap;

static void priv_io(void *ud)
{
    PrivSnap *s = ud;
    if (fs_write_atomic(s->path, s->text, strlen(s->text)) != 0) fprintf(stderr, "store: could not write %s\n", s->path);
    free(s->text);
    free(s);
}

int priv_write(const char *name, const char *json)
{
    if (!priv_name_ok(name) || !json) return -1;
    int at = -1;
    for (int i = 0; i < n_privs; i++) if (!strcmp(privs[i].name, name)) at = i;
    if (at < 0) {
        if (n_privs == (int)(sizeof privs / sizeof privs[0])) return -1;
        at = n_privs++;
        snprintf(privs[at].name, sizeof privs[at].name, "%s", name);
        privs[at].json = NULL;
    }
    char *copy = strdup(json);
    PrivSnap *s = calloc(1, sizeof *s);
    if (!copy || !s || !(s->text = strdup(json))) {
        free(copy);
        if (s) free(s->text);
        free(s);
        if (!privs[at].json) n_privs--;
        return -1;
    }
    free(privs[at].json);
    privs[at].json = copy;
    char dir[1024];
    fs_mkdirs(path_of("priv", dir, sizeof dir));
    priv_path(name, s->path, sizeof s->path);
    io_submit(priv_io, s);            /* in order on the io thread: a later write of the same name lands later */
    if (!strcmp(name, "devices")) {
        versions[ST_DEVICES]++;
        app_emit(EV_STORE, ST_DEVICES, NULL, NULL);
    }
    return 0;
}

/* ---- start ---- */

static void load_file(const char *name, void (*load)(const char *, int *))
{
    int bad = 0;
    char *t = store__read(name, &bad);
    if (!t) return;
    load(t, &bad);
    free(t);
    if (bad) store__keep_bad(name);
}

/* Empties every store in memory (tests, and a second store_init). */
void store__reset_all(void)
{
    sl_clear(&favs);
    sl_clear(&seen);
    vod__reset();
    stats__reset();
    free(home_user); free(home_blob);
    home_user = NULL; home_blob = NULL; home_n = 0; home_loaded = 0;
    for (int i = 0; i < n_privs; i++) free(privs[i].json);
    n_privs = 0;
    for (int i = 0; i < N_FILES; i++) {
        if (files[i].timer) app_timer_cancel(files[i].timer);
        files[i].timer = 0;
        files[i].dirty = 0;
    }
}

int store_init(void)
{
    store__reset_all();
    load_file("favorites.json", fav_load);
    load_file("clips_seen.json", clips_load);
    load_file("vod.json", vod__load);
    load_file("watch_stats.json", stats__load);
    home_read();
    /* MainApp.cleanupVodHistoryAsync at app start: 200 recordings, then the watch statistics by the kept months */
    vod__prune(200);
    stats_prune();
    return 0;
}
REGISTER_INIT(store_init, INIT_STORE);

/* ---- full backup (data.md 7.3, data-12): decision gate, stays "unsupported" ---- */

int store_export_json(struct JsonW *w, unsigned what) { (void)w; (void)what; return -2; }

int store_import_json(const struct Sj *root, unsigned what, char *report, size_t n)
{
    (void)root; (void)what;
    if (report && n) snprintf(report, n, "unsupported");
    return -2;
}
