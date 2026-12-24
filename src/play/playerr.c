/*
 * Playback failure causes (playerr.h): the error card names the cause in one sentence and offers
 * the action that fits it on OK. Only the final message changes; the retries and the stall watch of playstart.c and
 * health.c run as before and leave their last text behind, which is classified here.
 */
#include "playerr.h"

#include "strings_ids.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

/* case-insensitive strstr on short ASCII texts */
static int has(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < n && hay[i] && tolower((unsigned char)hay[i]) == needle[i]) i++;
        if (i == n) return 1;
    }
    return 0;
}

/* the HTTP status after "HTTP " (usher, master), 0 when none */
static int http_status(const char *why)
{
    for (const char *p = why; *p; p++) {
        if ((p[0] == 'H' || p[0] == 'h') && !strncmp(p + 1, "TTP ", 4) && isdigit((unsigned char)p[5])) {
            int s = 0;
            for (p += 5; isdigit((unsigned char)*p); p++) s = s * 10 + (*p - '0');
            return s;
        }
    }
    return -1;
}

PerrCause perr_classify(const char *why, int live)
{
    if (!why || !why[0]) return PERR_NONE;
    int st = http_status(why);
    if (st < 0 && has(why, "response code: 404")) st = 404;      /* Media3's ERROR_CODE_IO_BAD_HTTP_STATUS */
    /* what usher says in its body is the best reason (a 403 carries it) */
    if (has(why, "geoblock") || has(why, "region")) return PERR_GEO;
    if (has(why, "entitlement") || has(why, "subscri") || has(why, "vod_manifest_restricted")) return PERR_SUBS;
    if (has(why, "restricted")) return PERR_RESTRICTED;
    if (has(why, "channel offline") || st == 404 || has(why, "http_404"))
        return live ? PERR_OFFLINE : PERR_GONE;
    if (st == 410) return live ? PERR_OFFLINE : PERR_GONE;       /* Gone: the Windows bridge passes it on as it is */
    if (st == 0 || has(why, "no network") || has(why, "network_connection") || has(why, "connection_failed") ||
        has(why, "connection_timeout") || has(why, "timed out") || has(why, "no luna connection"))
        return PERR_NETWORK;
    if (has(why, "token refused") || st == 401 || st == 403) return PERR_REFUSED;
    if (has(why, "stalled") || has(why, "behind_live_window")) return PERR_SLOW;
    if (has(why, "without ffmpeg")) return PERR_LIB;
    if (has(why, "does not start")) return PERR_DEVICE;
    /* Media3's decoder and format codes, the TV's error texts that name the format (an assumption: the C3's texts
     * were not captured yet) */
    if (has(why, "decod") || has(why, "codec") || has(why, "format_unsupported") || has(why, "exceeds_capabilities") ||
        has(why, "unsupported") || has(why, "not supported") || has(why, "audio_track") || has(why, "drm"))
        return PERR_DECODER;
    return PERR_GENERIC;
}

const char *perr_name(PerrCause c)
{
    static const char *const N[PERR__N] = { "", "generic", "network", "refused", "geo", "subscribers", "restricted",
                                            "offline", "gone", "slow", "decoder", "device", "library" };
    return c >= 0 && c < PERR__N ? N[c] : "";
}

int perr_text(PerrCause c)
{
    switch (c) {
    case PERR_NETWORK: return S_webos_perr_network;
    case PERR_REFUSED: return S_webos_perr_refused;
    case PERR_GEO: return S_webos_perr_geo;
    case PERR_SUBS: return S_webos_perr_subs;
    case PERR_RESTRICTED: return S_webos_perr_restricted;
    case PERR_OFFLINE: return S_webos_perr_offline;
    case PERR_GONE: return S_webos_perr_gone;
    case PERR_SLOW: return S_webos_perr_slow;
    case PERR_DECODER: return S_webos_perr_decoder;
    case PERR_DEVICE: return S_webos_perr_device;
    case PERR_LIB: return S_webos_perr_library;
    case PERR_GENERIC: return S_webos_perr_generic;
    default: return -1;
    }
}

PerrAction perr_action(PerrCause c, int lower_cap, int have_vod)
{
    switch (c) {
    case PERR_GEO: case PERR_SUBS: case PERR_RESTRICTED: case PERR_GONE: case PERR_LIB:
        return PERR_ACT_BACK;
    case PERR_OFFLINE:
        /* no recording known: OK asks usher again (one request), as the card did before */
        return have_vod ? PERR_ACT_LAST_VOD : PERR_ACT_RETRY;
    case PERR_SLOW: case PERR_DECODER: case PERR_DEVICE:
        /* a lower variant needs less bandwidth, and Twitch's high variants are the ones in newer codecs */
        return lower_cap > 0 ? PERR_ACT_LOWER : PERR_ACT_RETRY;
    default:
        return PERR_ACT_RETRY;
    }
}

int perr_suggest_next(PerrCause c)
{
    switch (c) {
    case PERR_NETWORK: case PERR_SLOW: case PERR_DECODER: case PERR_DEVICE: case PERR_LIB:
        return 0;   /* another channel fails the same way, or a lower quality helps here */
    default:
        return 1;
    }
}

int perr_lower_cap(int cap, const int *heights, int n)
{
    if (cap < 0) return 0;              /* audio only */
    if (cap == 0) cap = 100000;         /* no cap: below the best */
    int best = 0;
    for (int i = 0; heights && i < n; i++)
        if (heights[i] > 0 && heights[i] < cap && heights[i] > best) best = heights[i];
    if (best) return best;
    static const int LADDER[] = { 1080, 720, 480, 360, 160 };
    for (size_t i = 0; i < sizeof LADDER / sizeof LADDER[0]; i++)
        if (LADDER[i] < cap) return LADDER[i];
    return 0;
}

void perr_usher_code(const char *body, char *out, size_t n)
{
    if (!n) return;
    out[0] = 0;
    const char *p = body ? strstr(body, "\"error_code\"") : NULL;
    if (!p) return;
    p += 12;
    while (*p == ' ' || *p == ':') p++;
    if (*p++ != '"') return;
    size_t j = 0;
    for (; *p && *p != '"' && j + 1 < n; p++) {
        char ch = (char)tolower((unsigned char)*p);
        if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_') out[j++] = ch;
    }
    out[j] = 0;
}
