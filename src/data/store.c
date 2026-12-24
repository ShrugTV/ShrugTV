/*
 * Local stores (store.h, P09): the equivalents of Android's Room tables and state lists, kept in memory and written as
 * small JSON files into the data directory (data.md 1, 5, 7.2; docs/arch/P09.md).
 *
 *   favorites.json   ["123","456"]          favorite_info as a set of channel ids, sorted as strings
 *   live history     pref_live_stream_history_channel_ids (prefs.h), LiveStreamHistory.kt rules
 *   clips_seen.json  {"slugs":"a,b,c"}      the Android prefs file clips_seen, key slugs (ClipsSeen.kt rules)
 *   vod.json         store_vod.c            vod_info rows (VodProgressStore.kt, MainApp.kt pruning)
 *   watch_stats.json store_stats.c          watch_session rows (WatchStatsStore.kt)
 *   watch_session.json                      the running session alone, once a minute (stats_checkpoint); merged into
 *                                           watch_stats.json by the next start when its run did not get to that itself
 *   home.bin         opaque blob of the home package, tagged with the user id (HomeCache.kt)
 *   priv/<name>.json never exported: auth, companion devices, MQTT
 *
 * This file holds the shared machinery of store.c, store_vod.c and store_stats.c:
 * - Reads happen once in store_init (REGISTER_INIT INIT_STORE, after prefs_load); a file that does not parse is kept
 *   as <name>.bad, so nothing the user had is overwritten silently. Missing or unparsable, the store takes the file's
 *   second copy (datamirror.c) and writes it back; only without a usable copy it starts empty.
 * - A change bumps the kind's version, emits EV_STORE and (re)starts a 500 ms timer per file; the timer serialises
 *   on the main thread and hands the text to the io thread, which writes <name>.tmp + rename (fs_write_atomic). Every
 *   snapshot carries a sequence number per file: a late older snapshot never overwrites a newer file (store_quit
 *   writes synchronously while older io writes may still be queued).
 * - Main-thread API (store.h). filter.c is separate (its lists live in prefs).
 * - store_export_json/store_import_json: the stores as members of the backup file (src/companion/api_backup.c).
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
int   vod__merge(const struct Sj *arr);
char *stats__serialise(void);
void  stats__load(const char *text, int *bad);
void  stats__reset(void);
int   stats__merge(const struct Sj *arr);
void  store_flush(void);
void  store_quit(void);
void  store__reset_all(void);
void  store__part(StoreKind k, char *text);

/* not in store.h v1: requested in docs/arch/archive/cr_P09.md 1 (context menu "Remove from live history") */
void livehist_remove(const char *user_id);

#define DEBOUNCE_MS 500
#define RETRY_MS 60000       /* a write that failed (full disk) is tried again, and at the end */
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
    const char *part;                  /* a small file with the newest change alone; a write of the whole file ends it */
} StoreFile;

static char *fav_serialise(void);
static char *clips_serialise(void);
static char *home_serialise_dummy(void) { return NULL; }

static StoreFile files[] = {
    { ST_FAVORITES, "favorites.json", fav_serialise, 0, 0, 0, 0, NULL },
    { ST_CLIPS_SEEN, "clips_seen.json", clips_serialise, 0, 0, 0, 0, NULL },
    { ST_PROGRESS, "vod.json", vod__serialise, 0, 0, 0, 0, NULL },
    { ST_STATS, "watch_stats.json", stats__serialise, 0, 0, 0, 0, "watch_session.json" },
    { ST_HOMECACHE, "home.bin", home_serialise_dummy, 0, 0, 0, 0, NULL },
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
    if (fs_rename(p, b) != 0) fprintf(stderr, "store: could not keep %s as .bad\n", p);
    else fprintf(stderr, "store: %s did not parse, kept as %s\n", p, b);
}

typedef struct { StoreFile *f; unsigned long long seq; void *data; size_t n; int remove; char path[1024]; } Snap;

static void save_failed(void *ud);

static void write_snap(Snap *s)
{
    int failed = 0;
    spin();
    if (s->seq > s->f->written) {
        failed = (s->remove ? fs_remove(s->path) : fs_write_atomic(s->path, s->data, s->n)) != 0;
        if (!failed) {
            char part[1024];
            s->f->written = s->seq;
            if (s->f->part && fs_exists(path_of(s->f->part, part, sizeof part))) fs_remove(part);
        }
    }
    unspin();
    if (failed) {
        fprintf(stderr, "store: could not write %s\n", s->path);
        app_post(save_failed, s->f);
    }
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

/* main thread */
static void save_failed(void *ud)
{
    StoreFile *f = ud;
    f->dirty = 1;
    if (!f->timer) f->timer = app_timer(RETRY_MS, save_due, f);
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

typedef struct { char *text; char path[1024]; } Part;

static void io_part(void *ud)
{
    Part *p = ud;
    if (fs_write_atomic(p->path, p->text, strlen(p->text)) != 0) fprintf(stderr, "store: could not write %s\n", p->path);
    free(p->text);
    free(p);
}

/* A change that comes every minute: only its own row goes to disk, in the file's small one (takes text). The rows in
 * memory have it, so the next write of the whole file has it too, and ends the small one. */
void store__part(StoreKind k, char *text)
{
    StoreFile *f = file_of(k);
    Part *p = text && f && f->part ? calloc(1, sizeof *p) : NULL;
    if (!p) { free(text); return; }
    p->text = text;
    path_of(f->part, p->path, sizeof p->path);
    versions[k]++;
    io_submit(io_part, p);
    app_emit(EV_STORE, (int)k, NULL, NULL);
}

static void priv_flush(void);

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
    priv_flush();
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

typedef struct { char name[64]; char *json; int unsaved; } Priv;   /* unsaved: the last write failed */
static Priv privs[16];
static int n_privs;
static AppTimer priv_timer;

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

typedef struct { char path[1024], name[64]; char *text; } PrivSnap;

static PrivSnap *priv_snap(const char *name, const char *text)
{
    PrivSnap *s = calloc(1, sizeof *s);
    if (!s || !(s->text = strdup(text))) { free(s); return NULL; }
    char dir[1024];
    fs_mkdirs(path_of("priv", dir, sizeof dir));
    priv_path(name, s->path, sizeof s->path);
    snprintf(s->name, sizeof s->name, "%s", name);
    return s;
}

static void priv_retry(void *ud);

/* main thread */
static void priv_failed(void *ud)
{
    for (int i = 0; i < n_privs; i++) if (!strcmp(privs[i].name, ud)) privs[i].unsaved = 1;
    free(ud);
    if (!priv_timer) priv_timer = app_timer(RETRY_MS, priv_retry, NULL);
}

static void priv_io(void *ud)
{
    PrivSnap *s = ud;
    if (fs_write_atomic(s->path, s->text, strlen(s->text)) != 0) {
        fprintf(stderr, "store: could not write %s\n", s->path);
        char *name = strdup(s->name);
        if (name) app_post(priv_failed, name);
    }
    free(s->text);
    free(s);
}

/* the private files whose last write failed, once more */
static void priv_again(void (*run)(void (*fn)(void *), void *ud))
{
    for (int i = 0; i < n_privs; i++) {
        if (!privs[i].unsaved) continue;
        privs[i].unsaved = 0;
        PrivSnap *s = priv_snap(privs[i].name, privs[i].json);
        if (s) run(priv_io, s);
    }
}
static void run_here(void (*fn)(void *), void *ud) { fn(ud); }
static void priv_retry(void *ud) { (void)ud; priv_timer = 0; priv_again(io_submit); }
static void priv_flush(void) { priv_again(run_here); }

static int parses(const char *text)
{
    Sj *v = text ? sj_parse(text) : NULL;
    sj_free(v);
    return v != NULL;
}

/* A missing or damaged private file comes back from its second copy like the stores; no .bad of
 * the damaged one, it may hold secrets. */
static char *priv_rescue(const char *name, const char *path, char *own)
{
    size_t n;
    if (parses(own)) return own;
    char *copy = fs_read_copy(path, &n);
    if (!parses(copy)) { free(copy); return own; }
    fprintf(stderr, "store: %s was %s, restored from its copy\n", path, own ? "damaged" : "missing");
    free(own);
    PrivSnap *s = priv_snap(name, copy);
    if (s) io_submit(priv_io, s);
    return copy;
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
    priv_path(name, p, sizeof p);
    *json = priv_rescue(name, p, fs_read_all(p, NULL));
    return *json ? 0 : -1;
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
    PrivSnap *s = copy ? priv_snap(name, json) : NULL;
    if (!s) {
        free(copy);
        if (!privs[at].json) n_privs--;
        return -1;
    }
    free(privs[at].json);
    privs[at].json = copy;
    privs[at].unsaved = 0;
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
    char p[1024], *t = store__read(name, &bad);
    int there = t != NULL;
    if (there) {
        load(t, &bad);
        free(t);
        if (!bad) return;
        store__keep_bad(name);
    }
    size_t n;
    t = fs_read_copy(path_of(name, p, sizeof p), &n);
    if (!t) return;
    bad = 0;
    load(t, &bad);
    if (!bad) {
        fs_write_atomic(p, t, n);
        fprintf(stderr, "store: %s was %s, restored from its copy\n", name, there ? "damaged" : "missing");
    }
    free(t);
}

/* The session of a run that ended before it was written to watch_stats.json (crash, power cut, killed in the background). */
static void load_part(void)
{
    char p[1024], *t = fs_read_all(path_of(file_of(ST_STATS)->part, p, sizeof p), NULL);
    if (!t) return;
    Sj *a = sj_parse(t);
    if (a && a->type == SJ_ARR && stats__merge(a)) fprintf(stderr, "store: took the last session from watch_session.json\n");
    else fs_remove(p);               /* damaged, or in watch_stats.json already; else its next write removes it */
    sj_free(a);
    free(t);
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
    if (priv_timer) app_timer_cancel(priv_timer);
    priv_timer = 0;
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
    load_part();
    return 0;
}
REGISTER_INIT(store_init, INIT_STORE);

/* ---- full backup (data.md 7.3, format 2) ---- */

static void put_list(JsonW *w, const char *key, const StrList *l)
{
    jw_key(w, key);
    jw_arr(w);
    for (int i = 0; i < l->n; i++) jw_str(w, l->v[i]);
    jw_end(w);
}

/* the file's own text: vod.json and watch_stats.json already have the backup's columns */
static void put_text(JsonW *w, const char *key, char *text)
{
    if (!text) { w->oom = 1; return; }
    jw_key(w, key);
    jw_raw(w, text);
    free(text);
}

#define WANTS(k) (!what || (what & 1u << (k)))

int store_export_json(struct JsonW *w, unsigned what)
{
    if (WANTS(ST_LIVE_HISTORY)) {
        StrList l = { 0 };
        if (hist_pref() != PREF_NONE) sl_split(&l, pref_str(hist_pref()), ',');
        put_list(w, "live_history", &l);
        sl_clear(&l);
    }
    if (WANTS(ST_FAVORITES)) put_list(w, "favorites", &favs);
    if (WANTS(ST_CLIPS_SEEN)) put_list(w, "clips_seen", &seen);
    if (WANTS(ST_PROGRESS)) put_text(w, "vod", vod__serialise());
    if (WANTS(ST_STATS)) put_text(w, "watch_sessions", stats__serialise());
    return w->oom ? -1 : 0;
}

/* an entry of a list of ids (digits) or clip slugs; NULL = not one, left out */
static const char *entry(const Sj *e, int digits)
{
    const char *s = e->type == SJ_STR || (digits && e->type == SJ_NUM) ? e->str : NULL;
    size_t n = s ? strlen(s) : 0;
    if (!n || n > (digits ? 20u : 120u)) return NULL;
    for (const char *p = s; *p; p++)
        if (!((*p >= '0' && *p <= '9') || (!digits && ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || *p == '_' || *p == '-'))))
            return NULL;
    return s;
}

static int import_favorites(const Sj *a)
{
    int had = favs.n;
    for (const Sj *e = a->child; e; e = e->next) {
        const char *s = entry(e, 1);
        if (s && sl_find(&favs, s) < 0) sl_push(&favs, s, strlen(s));
    }
    if (favs.n == had) return 0;
    qsort(favs.v, (size_t)favs.n, sizeof favs.v[0], fav_cmp);
    store__changed(ST_FAVORITES);
    return favs.n - had;
}

/* the file's clips count as seen before the ones seen here; the newest CLIPS_MAX stay */
static int import_clips(const Sj *a)
{
    StrList l = { 0 };
    int taken = 0;
    for (const Sj *e = a->child; e; e = e->next) {
        const char *s = entry(e, 0);
        if (s && sl_find(&seen, s) < 0 && sl_find(&l, s) < 0) sl_push(&l, s, strlen(s));
    }
    while (l.n && l.n + seen.n > CLIPS_MAX) sl_remove_at(&l, 0);
    if ((taken = l.n) > 0) {
        for (int i = 0; i < seen.n; i++) sl_push(&l, seen.v[i], strlen(seen.v[i]));
        sl_clear(&seen);
        seen = l;
        store__changed(ST_CLIPS_SEEN);
    } else sl_clear(&l);
    return taken;
}

/* channels watched here stay in front */
static int import_live_history(const Sj *a)
{
    StrList l = { 0 };
    PrefId p = hist_pref();
    if (p == PREF_NONE) return 0;
    sl_split(&l, pref_str(p), ',');
    int had = l.n;
    for (const Sj *e = a->child; e && l.n < LIVEHIST_MAX; e = e->next) {
        const char *s = entry(e, 1);
        if (s && sl_find(&l, s) < 0) sl_push(&l, s, strlen(s));
    }
    int taken = l.n - had;
    char *next = taken ? sl_join(&l, ',') : NULL;
    sl_clear(&l);
    if (!next) return 0;
    pref_set_str(p, next);
    free(next);
    versions[ST_LIVE_HISTORY]++;
    app_emit(EV_STORE, ST_LIVE_HISTORY, NULL, NULL);
    return taken;
}

static int import_vod(const Sj *a)
{
    int taken = vod__merge(a);
    if (taken) vod__prune(200);
    return taken;
}

int store_import_json(const struct Sj *root, unsigned what, char *report, size_t n)
{
    static const struct { StoreKind kind; const char *key; int (*merge)(const Sj *); } KINDS[] = {
        { ST_LIVE_HISTORY, "live_history", import_live_history }, { ST_FAVORITES, "favorites", import_favorites },
        { ST_CLIPS_SEEN, "clips_seen", import_clips }, { ST_PROGRESS, "vod", import_vod },
        { ST_STATS, "watch_sessions", stats__merge },
    };
    int taken = 0;
    size_t at = 0;
    if (report && n) report[0] = 0;
    for (size_t i = 0; i < sizeof KINDS / sizeof KINDS[0]; i++) {
        const Sj *a = WANTS(KINDS[i].kind) ? sj_get(root, KINDS[i].key) : NULL;
        if (!a || a->type != SJ_ARR) continue;
        int k = KINDS[i].merge(a);
        taken += k;
        if (report && at < n) at += (size_t)snprintf(report + at, n - at, "%s%s %d", at ? ", " : "", KINDS[i].key, k);
    }
    return taken;
}
