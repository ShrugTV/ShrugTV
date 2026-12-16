/* Package-local header of P32 (ARCHITECTURE.md 8.4: included only by P32's own files). Destination:
 * src/play/seamless.h. Seamless live playback (player_live.md 17): the bridge hands every live media playlist to
 * sl_process; with "stitched" in it the clean playlist of an alternate access token (embed, popout, autoplay) takes
 * its place, else only its live segments are kept. The playlist algorithms are pure C and unit-tested in
 * tests/test_seamless.c with recorded playlists; the state is thread-safe (both bridge threads and the main thread
 * use it). */
#ifndef SHRUG_SEAMLESS_H
#define SHRUG_SEAMLESS_H

#include <stddef.h>

/* The labels of a stitched section (logs); sl_state_for tells them apart by prefix */
#define SL_LABEL_ALT  "Alternate source"
#define SL_LABEL_TRIM "Trimmed \xE2\x80\x93 picture waits"

enum { SL_STATE_NONE = 0, SL_STATE_ALT = 1, SL_STATE_TRIM = 2 };

/* A variant of a master playlist; url is malloc'd */
typedef struct {
    char channel[64];       /* login, lower case */
    char video[64];         /* VIDEO="..." group id, "" when none */
    int  height;            /* RESOLUTION=WxH, 0 when none (audio only) */
    char *url;
} SlVariant;

/* ---- pure playlist helpers ---- */
/* parseMaster: every #EXT-X-STREAM-INF whose next line starts with "http". Returns the count; *out is malloc'd (free
 * it with sl_free_variants), NULL when there is none. */
int  sl_parse_master(const char *channel, const char *text, SlVariant **out);
void sl_free_variants(SlVariant *v, int n);
/* pickVariant: the same VIDEO id; else the highest height > 0 not above the wanted one (any when it is 0); else the
 * smallest height > 0; else NULL (audio only is never picked). */
const SlVariant *sl_pick_variant(const SlVariant *v, int n, const SlVariant *wanted);
/* The playlist with only its live segments: no stitched segments, prefetch lines or stitched DATERANGEs; leading
 * removed segments raise MEDIA-SEQUENCE. malloc'd. */
char *sl_strip(const char *text);
/* renumber: MEDIA-SEQUENCE continuous per media URL across token sessions, by EXT-X-PROGRAM-DATE-TIME. malloc'd. */
char *sl_renumber(const char *url, const char *text);
/* Channel login from a master URL: "/hls/<ch>.m3u8" or "/hls-raw/<ch>.m3u8", else the "channel" of the access token
 * in its query (a rewritten URL may carry only that). 1 = found (lower case). */
int  sl_channel_from_url(const char *url, char *out, size_t n);
/* Drops whole segments from the front until the text fits in cap - 1 bytes, raising MEDIA-SEQUENCE for each (the
 * bridge's buffer is fixed). Returns the new length, or 0 when even without segments it does not fit. In place. */
size_t sl_fit(char *text, size_t cap);

/* ---- the playlist state (thread-safe) ---- */
/* registerMaster: the master a bridge slot resolved and the variant it follows (BridgeMasterHook) */
void sl_register_master(int slot, const char *master_url, const char *master, const char *variant_url);
/* process: what the bridge should parse for a media playlist of that URL: NULL = unchanged, else a malloc'd text (a
 * clean alternate playlist or the trimmed one, renumbered). slot = the bridge slot it came from (state and
 * priority). */
char *sl_process(int slot, const char *url, const char *text);
/* The bridge's playlist hook: the media URL of the slot from sl_register_master, then sl_process, fitted to cap. */
size_t sl_playlist_hook(int slot, char *text, size_t len, size_t cap);
/* The state of the slot that plays: SL_STATE_* of the URLs in a stitched section, "alternate" winning. */
int  sl_state_for(int slot);
/* Every stitched section ends at once (channel change, player start and end) */
void sl_clear_sections(void);
/* Number of media URLs in a stitched section (testdrive, tests) */
int  sl_sections(void);

/* ---- seams for the tests (unit and testdrive) ---- */
/* HTTP of this module: GET (body NULL) or the GQL POST (body set) at prio (NetPrio); 1 = HTTP 200 with *out a malloc'd
 * text. NULL restores the network. */
typedef int (*SlHttp)(const char *url, const char *body, int prio, char **out);
void sl__set_http(SlHttp fn);
/* Called (any thread) when the set of sections changed; the player integration posts a re-evaluation to the main
 * thread. NULL = none. */
void sl__set_on_change(void (*fn)(void));
/* Forgets every map (registrations, alternate masters, preferred types, served playlists, sections). */
void sl__reset(void);

#endif
