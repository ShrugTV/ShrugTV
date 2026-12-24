/* Package-local header of P18. Destination: src/play/playerr.h.
 * Why a playback failed, from the text the start path and the media layer leave behind (ps_error(), media_error()),
 * and what the error card offers for it on OK. Pure C, no state: tests/test_playerr.c feeds it captured texts.
 *
 * The texts it reads (playstart.c writes the first ones, the media layers the rest):
 *   "no network"                         the token request got no answer at all
 *   "token refused"                      GQL answered, without a token
 *   "Channel offline"                    usher's 404 for a live channel
 *   "master HTTP <status> [<code>]"      usher refused a master; <code> = its error_code (content_geoblocked, ...)
 *   "Playback stalled (buffering)"       the stall watch gave up after its reloads ("(frozen)": the picture stood)
 *   "Playback failed"                    no finer reason known
 *   "playback error <code> <text>"       the TV's media pipeline (media_webos.c), "load refused", ...
 *   "the TV does not start this stream"  no picture after three loads (media_webos.c)
 *   "ERROR_CODE_<NAME>: <message>"       Media3 on Android (ShrugPlayer.java)
 *   "usher HTTP <status> [<code>]"       Android and the PC engine (media_desktop.c)
 */
#ifndef SHRUG_PLAYERR_H
#define SHRUG_PLAYERR_H

#include <stddef.h>

typedef enum {
    PERR_NONE,          /* no failure text */
    PERR_GENERIC,
    PERR_NETWORK,       /* no connection */
    PERR_REFUSED,       /* Twitch refused the token or the playlist without saying why */
    PERR_GEO,           /* not in this region */
    PERR_SUBS,          /* subscribers only */
    PERR_RESTRICTED,    /* a restricted recording */
    PERR_OFFLINE,       /* a live channel that is offline */
    PERR_GONE,          /* a recording or clip that no longer exists */
    PERR_SLOW,          /* segments too slow, repeated buffering */
    PERR_DECODER,       /* the device's decoder refused the format */
    PERR_DEVICE,        /* the TV loads the stream, but no picture ever comes */
    PERR_LIB,           /* the LG has no FFmpeg that unpacks TS streams, neither the app's nor its own (#686) */
    PERR__N
} PerrCause;

typedef enum {
    PERR_ACT_RETRY,     /* the same item again */
    PERR_ACT_LOWER,     /* the same item with a lower height cap */
    PERR_ACT_LAST_VOD,  /* the channel's last recording */
    PERR_ACT_BACK       /* OK leaves the player as Back does */
} PerrAction;

/* live: a live stream (a 404 means offline), else a recording or clip (a 404 means gone) */
PerrCause perr_classify(const char *why, int live);
const char *perr_name(PerrCause c);           /* "network", "geo", ... for the log and HA; "" for PERR_NONE */
int perr_text(PerrCause c);                   /* the S_ string id of the card's sentence (-1 for PERR_NONE) */
/* lower_cap: perr_lower_cap's answer (0 = nothing lower); have_vod: the channel's last recording is known */
PerrAction perr_action(PerrCause c, int lower_cap, int have_vod);
/* 1 = the live card may offer the next channel (nothing on this channel helps: refused, offline, generic) */
int perr_suggest_next(PerrCause c);
/* The next lower height cap than cap: the highest of heights[0..n) below it (0 and -1 entries skipped), else the
 * ladder 1080 720 480 360 160. 0 = nothing lower (cap <= 160, or audio only = -1). */
int perr_lower_cap(int cap, const int *heights, int n);
/* usher's refusal body ([{"error":"...","error_code":"content_geoblocked",...}]): the error_code ([a-z0-9_] only, at
 * most n-1 characters) into out, "" when there is none */
void perr_usher_code(const char *body, char *out, size_t n);

#endif
