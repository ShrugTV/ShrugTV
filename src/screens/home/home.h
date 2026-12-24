/* Package-local header of P20 (home screen); included only by the files of src/screens/home/.
 * Home = HomeActivity.kt + HomeScreen.kt + HomeData.kt + HomeCache.kt + HomeRowOrder.kt of the Android app. */
#ifndef SHRUG_HOME_H
#define SHRUG_HOME_H

#include "events.h"
#include "model.h"
#include "scr.h"

/* ---- rows (HomeActivity.builtInRows, HomeRowOrder.DEFAULT) ---- */
enum {
    RK_FOLLOWED_LIVE, RK_UPCOMING, RK_LIVE_HISTORY, RK_CONTINUE, RK_FOLLOWED_CHANNELS, RK_CLIPS, RK_CLIPS_SURPRISE,
    RK_FOLLOWED_CATEGORIES, RK_PAST_BROADCASTS, RK_TOP_CATEGORIES, RK_TOP_STREAMS, RK_LANGUAGE_STREAMS,
    RK__N
};

typedef struct {
    const char *id;               /* language-independent row id (pref_row_order, cache) */
    int title;                    /* StrId */
    int pref;                     /* PrefId of the row's switch */
    RowType row;
} HomeRowKind;

const HomeRowKind *home_row_kind(int k);
int  home_row_by_id(const char *id);                        /* RK_* or -1 */
/* HomeRowOrder.order: the built-in order sorted by `saved` (comma-separated ids, unknown ignored, duplicates
 * dropped, the rest behind in built-in order; "upcoming", which came later, behind "followed_live"). Pure. Returns
 * RK__N. */
int  home_row_order_of(const char *saved, int out[RK__N]);
int  home_row_order(int out[RK__N]);                        /* from pref_row_order */
int  home_row_on(int k);                                    /* the row's switch (main thread or worker) */
/* Signed out, or with an expired sign-in: the rows that need no account, in order; count. */
int  home_rows_public(int out[RK__N]);

/* What a row loader needs, snapshot on the main thread (stores are main-thread API). */
typedef struct {
    char user_id[24], login[64], lang[16];
    char (*ids)[24];              /* live history (RK_LIVE_HISTORY) or favourites (RK_PAST_BROADCASTS, RK_UPCOMING) */
    int n_ids;
} HomeLoadCtx;

/* Worker: loads row k into out (filters applied where Android applies them). 0 = ok, -1 = failed (out->failed).
 * RK_UPCOMING only: out->cursor set = not through yet, call again. */
int  home_load_row(int k, const HomeLoadCtx *c, ItemList *out);
/* A card of "Live soon" whose planned start is long past. Any thread. */
int  home_upcoming_over(const Item *it);
/* Main thread: "Continue watching" from the local VOD history (HomeData.continueWatching). */
void home_continue_items(ItemList *out);

/* ---- saved home screen (HomeCache.kt), JSON blob in store.h's home.bin ---- */
typedef struct { int kind; ItemList items; } HomeCacheRow;
char *home_cache_pack(const HomeCacheRow *rows, int n, size_t *len);          /* any thread; caller frees */
int   home_cache_unpack(const char *blob, size_t n, HomeCacheRow *rows, int max);   /* any thread; row count */

/* ---- hero plug-in (docs/arch/P20.md "Hero plug-in") ---- */
#define HERO_EV_STATE     EV_PKG(20, 0)
#define HERO_EV_ROWS      EV_PKG(20, 1)
#define HERO_EV_CARD      EV_PKG(20, 2)
#define HERO_EV_SCROLL    EV_PKG(20, 3)
#define HERO_EV_FOCUS     EV_PKG(20, 4)
#define HERO_EV_LAYOUT    EV_PKG(20, 6)         /* a: y where the rows start; data: const int *, 1 = Cinema */
#define HERO_EV_ACTIVE    EV_PKG(20, 5)
#define HERO_EV_RETRY     EV_PKG(20, 50)
#define HERO_EV_FOCUSABLE EV_PKG(20, 51)
enum { HL_UNKNOWN = 0, HL_IN = 1, HL_OUT = 2, HL_ERROR = 3 };


/* ---- testdrive (home.c, dev_home.c) ---- */
int home_dbg_rest(char *out, size_t n);           /* "<stage> <login shown|->" */

/* ---- monthly statistics card (StatsCardGate) ---- */
typedef struct { long long total_sec; char top[96]; int shown; Uint32 until; } HomeStatsCard;
int  home_stats_card_due(HomeStatsCard *c);       /* main thread: checks and marks the month; 1 = show it */
void home_stats_card_draw(const HomeStatsCard *c);
void home_duration_text(long long sec, char *out, size_t n);   /* formatDuration(HOURS_MINUTES) */

#endif
