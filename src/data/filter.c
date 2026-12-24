/*
 * Content filters (filter.h, P09): FilterSettings.kt on top of the preferences (home.md 3.6, 5.10, 5.11; home-23).
 *
 * - pref_filtering_channels / pref_filtering_categories hold ';'-separated names with their original case; empty parts
 *   are dropped. A channel is matched by its DISPLAY name (Movie.displayName = Item.name), a category by its name
 *   (stream game_name = Item.game; a category item: Item.game, or Item.name when game is empty), case-insensitively.
 * - filter_hides_channel/category answer list membership only (the context menu's switch state, isChannelFiltered);
 *   filter_hides_item/filter_apply apply addIfNotFiltered: nothing is hidden unless pref_filtering_use_filtering is on;
 *   then channel, category, and with pref_filtering_reruns a stream of type "rerun".
 * - add/remove = FilterSettings.modify: read the stored list, add when no entry equals the name ignoring case (the
 *   stored name keeps its case), remove every entry that equals it, write the list joined by ';'.
 * - Case: Android lower-cases with Locale.ROOT; this port compares Unicode simple case folds (utf8_casefold). They
 *   agree for every name except a few letters (final sigma, long s, dotted capital I, Cherokee): P09.md.
 * - Threads: the list loaders run on the ui lane, so the folded lists are guarded by a spin lock and rebuilt from
 *   pref_str_copy whenever the stored text changed (checked through prefs_version, cheap per call).
 */
#include "filter.h"
#include "prefs.h"
#include "utf.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sched.h>
#endif

#define RAW_MAX 32768

typedef struct { char *raw; char **fold; int n; } NameSet;

static NameSet chans, cats;
static unsigned version, seen_prefs_version = ~0u;
static int loaded_use = -1, loaded_reruns = -1;
static atomic_flag lk = ATOMIC_FLAG_INIT;

static void lock(void)
{
    while (atomic_flag_test_and_set_explicit(&lk, memory_order_acquire)) {
#ifdef _WIN32
        SwitchToThread();
#else
        sched_yield();
#endif
    }
}
static void unlock(void) { atomic_flag_clear_explicit(&lk, memory_order_release); }

static char *fold_dup(const char *s)
{
    size_t n = strlen(s) * 3 + 4;      /* a fold never grows a code point beyond 3 bytes per input byte */
    char *o = malloc(n);
    if (!o) return NULL;
    utf8_casefold(s, o, n);
    return o;
}

static void set_free(NameSet *s)
{
    for (int i = 0; i < s->n; i++) free(s->fold[i]);
    free(s->fold);
    free(s->raw);
    memset(s, 0, sizeof *s);
}

static void set_build(NameSet *s, const char *raw)
{
    set_free(s);
    s->raw = strdup(raw);
    int parts = 1;
    for (const char *p = raw; *p; p++) if (*p == ';') parts++;
    s->fold = calloc((size_t)parts, sizeof *s->fold);
    if (!s->fold) return;
    for (const char *p = raw; *p;) {
        const char *e = strchr(p, ';');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len) {
            char *part = malloc(len + 1);
            if (part) {
                memcpy(part, p, len);
                part[len] = 0;
                s->fold[s->n] = fold_dup(part);
                if (s->fold[s->n]) s->n++;
                free(part);
            }
        }
        p += len;
        if (*p) p++;
    }
}

static PrefId P(const char *k) { return pref_id(k); }

/* Re-reads the stored lists when any preference changed since the last look (caller holds the lock). */
static void sync_locked(void)
{
    unsigned pv = prefs_version();
    if (pv == seen_prefs_version && chans.raw && cats.raw) return;
    seen_prefs_version = pv;
    static char buf[RAW_MAX];
    int changed = 0;
    PrefId pc = P("pref_filtering_channels"), pg = P("pref_filtering_categories");
    pref_str_copy(pc, buf, sizeof buf);
    if (!chans.raw || strcmp(chans.raw, buf)) { set_build(&chans, buf); changed = 1; }
    pref_str_copy(pg, buf, sizeof buf);
    if (!cats.raw || strcmp(cats.raw, buf)) { set_build(&cats, buf); changed = 1; }
    int use = pref_bool(P("pref_filtering_use_filtering")), reruns = pref_bool(P("pref_filtering_reruns"));
    if (use != loaded_use || reruns != loaded_reruns) { loaded_use = use; loaded_reruns = reruns; changed = 1; }
    if (changed) version++;
}

static int set_has_locked(const NameSet *s, const char *name)
{
    if (!name || !*name || !s->n) return 0;
    char stack[512];
    size_t need = strlen(name) * 3 + 4;
    char *f = need <= sizeof stack ? stack : malloc(need);
    if (!f) return 0;
    utf8_casefold(name, f, need);
    int hit = 0;
    for (int i = 0; i < s->n && !hit; i++) hit = !strcmp(s->fold[i], f);
    if (f != stack) free(f);
    return hit;
}

int filter_hides_channel(const char *login)
{
    lock();
    sync_locked();
    int r = set_has_locked(&chans, login);
    unlock();
    return r;
}

int filter_hides_category(const char *name)
{
    lock();
    sync_locked();
    int r = set_has_locked(&cats, name);
    unlock();
    return r;
}

static int hides_locked(const Item *it)
{
    if (!loaded_use) return 0;
    if (it->kind == IT_GAME) return set_has_locked(&cats, it->game[0] ? it->game : it->name);
    return set_has_locked(&chans, it->name) || set_has_locked(&cats, it->game) ||
           (loaded_reruns && !strcmp(it->type, "rerun"));
}

int filter_hides_item(const Item *it)
{
    if (!it) return 0;
    lock();
    sync_locked();
    int r = hides_locked(it);
    unlock();
    return r;
}

int filter_apply(ItemList *l)
{
    if (!l) return 0;
    lock();
    sync_locked();
    int out = 0, removed = 0;
    for (int i = 0; i < l->n; i++) {
        if (hides_locked(&l->v[i])) { removed++; continue; }
        if (out != i) l->v[out] = l->v[i];
        out++;
    }
    l->n = out;
    unlock();
    return removed;
}

/* FilterSettings.modify (main thread: it writes a preference) */
static void modify(const char *key, const char *name, int add)
{
    if (!name) return;
    PrefId id = P(key);
    if (id == PREF_NONE) return;
    const char *raw = pref_str(id);
    char *fname = fold_dup(name);
    if (!fname) return;
    size_t cap = strlen(raw) + strlen(name) + 2, o = 0;
    char *next = malloc(cap);
    if (!next) { free(fname); return; }
    int present = 0, first = 1;
    for (const char *p = raw; *p;) {
        const char *e = strchr(p, ';');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len) {
            char *part = malloc(len + 1);
            if (part) {
                memcpy(part, p, len);
                part[len] = 0;
                char *fp = fold_dup(part);
                int same = fp && !strcmp(fp, fname);
                free(fp);
                if (same) present = 1;
                if (!same || add) {
                    if (!first) next[o++] = ';';
                    memcpy(next + o, part, len);
                    o += len;
                    first = 0;
                }
                free(part);
            }
        }
        p += len;
        if (*p) p++;
    }
    if (add && !present) {
        if (!first) next[o++] = ';';
        size_t k = strlen(name);
        memcpy(next + o, name, k);
        o += k;
    }
    next[o] = 0;
    pref_set_str(id, next);        /* joinToString(";") of the parsed list: empty parts of the old text disappear */
    free(next);
    free(fname);
    lock();
    sync_locked();
    unlock();
}

void filter_add_channel(const char *login) { modify("pref_filtering_channels", login, 1); }
void filter_add_category(const char *name) { modify("pref_filtering_categories", name, 1); }
void filter_remove_channel(const char *login) { modify("pref_filtering_channels", login, 0); }
void filter_remove_category(const char *name) { modify("pref_filtering_categories", name, 0); }

int filter_pref(const char *key)
{
    return key && (!strncmp(key, "pref_filtering_", 15) || !strcmp(key, "*"));
}

unsigned filter_version(void)
{
    lock();
    sync_locked();
    unsigned v = version;
    unlock();
    return v;
}
