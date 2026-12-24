/* CONTRACT v1 - owner: P18. The captions of the stream that plays: text only, drawn by the player
 * (screens/player/pl_captions.c) in one look on every device. Where the text comes from:
 *   LG        the bridge hands every video picture over (captions_h264, captions_mp4), decoded here (cc608.c) into cues,
 *             and media_webos.c says where playing is (captions_at)
 *   Windows   mpv decodes; media_windows.c passes "sub-text" on (captions_say)
 *   Android   ExoPlayer decodes; media_android.c passes its cues on (captions_say)
 * A stream has captions once text came; before that nobody offers the switch. */
#ifndef SHRUG_CAPTIONS_H
#define SHRUG_CAPTIONS_H

#include <stddef.h>
#include <stdint.h>

/* ---- main thread ---- */
int         captions_on(void);            /* the viewer's switch (pref_captions) */
void        captions_set(int on);
int         captions_available(void);     /* the stream that plays carries some */
const char *captions_text(void);          /* now, lines joined by newlines; "" = nothing */
unsigned    captions_version(void);       /* counts up with every new text and when the first one came */
void        captions_reset(void);         /* another stream plays */
void        captions_found(int yes);      /* mpv: it carries captions or not, their text comes only while they are on */
void        captions_say(const char *utf8);
/* The bridge's cues of a slot up to this media time; the newest one is the text now. */
void        captions_at(int slot, long pos_ms);

/* ---- the bridge's threads, one per slot ---- */
void captions_slot_reset(int slot);       /* before its threads run */
void captions_h264(int slot, const uint8_t *d, size_t n, int nal_len, long pts_ms, long dts_ms);
void captions_mp4(int slot, const uint8_t *init, size_t ninit, const uint8_t *seg, size_t n, long start_ms);

/* pure, for the unit test: the id of the captions' track in mpv's "track-list", 0 = none */
int  captions_mpv_track(const char *json);

#endif
