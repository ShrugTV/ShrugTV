/*
 * Highlights of the running stream (P34; player_live.md 13, gap player_live-23). Package-local header: only
 * src/screens/highlights/ and src/screens/rewind/ include it. Android: ui/tv/player/PlayerHighlights.kt,
 * PlayerHighlightsOverlay.kt, PlayerViewModel.kt:1263-1304.
 */
#ifndef SHRUG_HL_INT_H
#define SHRUG_HL_INT_H

#include "anim.h"
#include "keys.h"
#include "model.h"
#include "types.h"

#include <stddef.h>
#include <stdint.h>

#define HL_COUNT 5                        /* PlayerHighlights.COUNT */
#define HL_FETCH 20                       /* FETCH: Helix sorts by views; a few more than shown */
#define HL_CACHE_MS 120000                /* CACHE_MS */
#define HL_FALLBACK_MS (12LL * 3600 * 1000)   /* FALLBACK_WINDOW without a known start */

/* ---- hl_rules.c (pure; tested by rw_selftest) ---- */
int64_t hl_since_ms(int64_t started_ms, int64_t now_ms);         /* start, else now - 12 h; whole seconds */
int  hl_pick(const Item *in, int n, Item *out, int max);          /* with a slug, most viewed first (stable), max */
long hl_seconds_into(int64_t clip_ms, int64_t start_ms);         /* -1 when a time is missing or before the start */
void hl_duration(long sec, char *out, size_t n);                 /* ClipsFormat.duration: "4:05" / "1:02:03" */
void hl_meta(const Item *clip, int64_t start_ms, char *out, size_t n);   /* "after 4:05  ·  1.2K views" */
void hl_cache_key(const char *user_id, int64_t since_ms, char *out, size_t n);   /* "<id>@<ISO seconds>" */

/* ---- tw_highlights.c (worker thread): PlayerHighlights.load; 0 = ok (n may be 0), -1 = no answer ---- */
int  twh_clips(const char *user_id, int64_t since_ms, Item *out, int max, int *n);

/* ---- highlights.c ---- */
typedef enum { HLS_LOADING, HLS_LIST, HLS_EMPTY, HLS_ERROR } HlState;
int  hl_back_key(const KeyEv *k);         /* Back on a clip opened from the highlights: the live stream again */
int  hl_strip_open(void);
#ifdef SHRUG_DESKTOP
int  hl__state(void);
int  hl__count(void);
int  hl__focus(void);
int  hl__from_live(void);                 /* 1 = a way back to live is kept */
int  hl__requests(void);
void hl__open(void);                      /* the bar button's action */
#endif

#endif
