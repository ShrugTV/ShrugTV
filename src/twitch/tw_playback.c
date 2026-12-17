/*
 * The playback URLs of a live channel, a video and a clip (twitch.h): the GQL access token, then the usher or source
 * URL. Every call blocks: worker threads only.
 */
#include "twitch.h"
#include "log.h"
#include "net.h"
#include "sj.h"
#include "tapi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void copy(char *dst, size_t n, const char *src) { snprintf(dst, n, "%s", src ? src : ""); }

static double numd(const Sj *obj, const char *key)
{
    Sj *v = sj_get(obj, key);
    return v && v->type == SJ_NUM ? v->num : 0;
}

/* Keeps only the characters an id, login, slug or language code can have, so nothing reaches a URL or a GQL string
 * unescaped. extra: further allowed characters. */
static void clean(const char *s, const char *extra, char *out, size_t n)
{
    size_t j = 0;
    for (; s && *s && j + 1 < n; s++) {
        char c = *s;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (c && strchr(extra, c)))
            out[j++] = c;
    }
    out[j] = 0;
}

/* Numeric ids (users, games, videos) */
static void digits(const char *s, char *out, size_t n)
{
    size_t j = 0;
    for (; s && *s && j + 1 < n; s++) if (*s >= '0' && *s <= '9') out[j++] = *s;
    out[j] = 0;
}

static void url_encode(const char *s, char *out, size_t n)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    if (!n) return;
    for (; s && *s; s++) {
        unsigned char ch = (unsigned char)*s;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || strchr("-_.~", ch)) {
            if (o + 1 >= n) break;
            out[o++] = (char)ch;
        } else {
            if (o + 3 >= n) break;
            out[o++] = '%';
            out[o++] = hex[ch >> 4];
            out[o++] = hex[ch & 15];
        }
    }
    out[o] = 0;
}

/* The body of a GQL POST; malloc'd, NULL unless HTTP 200. *no_answer = 1 when no answer came at all (status 0: no
 * network), so the error card can say so */
static char *gql_text(const char *body, int *no_answer)
{
    Buf b;
    tapi__gql_raw(NULL, body, &b);
    *no_answer = b.status == 0;
    if (b.status == 200 && b.data) return b.data;
    buf_free(&b);
    return NULL;
}

/* PlaybackUrlResolver.kt:236-285 with RemoteSettings (login_misc.md 5, login_misc-21, player_live-33): token params
 * platform "android", playerBackend "mediaplayer", playerType "mobile", anonymous (no streamToken); the usher URL with
 * its doubled query and p = 0..5 exactly as Android builds it. Low latency (&fast_bread=true) and the homelab proxy
 * are the player's (P18/P26). */
int tw_playback_url(const char *login, char *url, int n)
{
    char clean[64];
    int j = 0;
    for (int i = 0; login[i] && j < 63; i++) {
        char c = login[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')
            clean[j++] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    clean[j] = 0;
    if (!clean[0]) return -1;
    char body[640];
    snprintf(body, sizeof body,
             "{\"query\":\"query {\\r\\n  streamPlaybackAccessToken(channelName: \\\"%s\\\", params: {\\r\\n    "
             "platform: \\\"%s\\\",\\r\\n    playerBackend:\\\"%s\\\"\\r\\n    playerType:\\\"%s\\\"\\r\\n  })    "
             "{    value    signature    __typename  }  \\r\\n}\",\"variables\":{}}",
             clean, "android", "mediaplayer", "mobile");
    TapiOpts po = { NETP_PLAY, 0, 0 };                /* the start path: first through the net gate */
    Buf b;
    tapi__gql_raw(&po, body, &b);
    int no_answer = b.status == 0;
    Sj *o = b.status == 200 ? sj_parse(b.data) : NULL;
    buf_free(&b);
    Sj *tok = sj_get(sj_get(o, "data"), "streamPlaybackAccessToken");
    int ok = sj_str(tok, "value")[0] != 0;
    if (ok) {
        size_t vn = strlen(sj_str(tok, "value")) * 3 + 1;
        char *value = malloc(vn), sig[192];
        ok = value != NULL;
        if (ok) {
            tw__form_enc(sj_str(tok, "value"), value, vn);         /* URLEncoder.encode(value, "utf-8") */
            copy(sig, sizeof sig, sj_str(tok, "signature"));
            int k = snprintf(url, (size_t)n,
                             "https://usher.ttvnw.net/api/channel/hls/%s.m3u8?allow_source=true&allow_audio_only=true"
                             "&playlist_include_framerate=true&type=any?player=twitchweb&&token=%s&sig=%s"
                             "&allow_audio_only=true&allow_source=true&playlist_include_framerate=true&type=any&p=%d",
                             clean, value, sig, rand() % 6);
            ok = k > 0 && k < n;
            free(value);
        }
    } else {
        LOGW("twitch", "no playback token for %s%s", clean, no_answer ? " (no answer)" : "");
    }
    sj_free(o);
    return ok ? 0 : no_answer ? -2 : -1;
}

int tw__parse_vod_token(const char *json, const char *vod_id, char *url, size_t n)
{
    char id[24];
    digits(vod_id, id, sizeof id);
    Sj *o = sj_parse(json);
    Sj *tok = sj_get(sj_get(o, "data"), "videoPlaybackAccessToken");
    const char *value = sj_str(tok, "value"), *sig = sj_str(tok, "signature");
    int ok = id[0] && value[0] && sig[0];
    if (ok) {
        size_t vn = strlen(value) * 3 + 1;
        char *v = malloc(vn), s[192];
        ok = v != NULL;
        if (ok) {
            url_encode(value, v, vn);
            url_encode(sig, s, sizeof s);
            /* PlaybackUrlResolver.buildVodPlaylistUrl (player_vod-15): Android's query order, type=any, p = 0..5 */
            int k = snprintf(url, n, "https://usher.ttvnw.net/vod/%s.m3u8?player=twitchweb&&token=%s&sig=%s"
                             "&allow_audio_only=true&allow_source=true&playlist_include_framerate=true&type=any&p=%d",
                             id, v, s, rand() % 6);
            ok = k > 0 && (size_t)k < n;
        }
        free(v);
    }
    sj_free(o);
    return ok ? 0 : -1;
}

int tw__parse_clip_url(const char *json, char *url, size_t n)
{
    Sj *o = sj_parse(json);
    Sj *clip = sj_get(sj_get(o, "data"), "clip");
    Sj *tok = sj_get(clip, "playbackAccessToken");
    const char *value = sj_str(tok, "value"), *sig = sj_str(tok, "signature");
    /* The highest resolution, at equal resolution the higher frame rate */
    const Sj *best = NULL;
    double best_q = -1, best_fps = -1;
    Sj *qs = sj_get(clip, "videoQualities");
    for (Sj *q = qs ? qs->child : NULL; q; q = q->next) {
        if (!sj_str(q, "sourceURL")[0]) continue;
        double res = atof(sj_str(q, "quality")), fps = numd(q, "frameRate");
        if (res > best_q || (res == best_q && fps > best_fps)) { best = q; best_q = res; best_fps = fps; }
    }
    int ok = best && value[0] && sig[0];
    if (ok) {
        size_t vn = strlen(value) * 3 + 1;
        char *v = malloc(vn), s[192];
        ok = v != NULL;
        if (ok) {
            url_encode(value, v, vn);
            url_encode(sig, s, sizeof s);
            const char *src = sj_str(best, "sourceURL");
            int k = snprintf(url, n, "%s%csig=%s&token=%s", src, strchr(src, '?') ? '&' : '?', s, v);
            ok = k > 0 && (size_t)k < n;
        }
        free(v);
    }
    sj_free(o);
    return ok ? 0 : -1;
}

int tw_vod_url(const char *vod_id, char *url, size_t n)
{
    char id[24], body[512];
    digits(vod_id, id, sizeof id);
    if (!id[0]) return -1;
    /* the token as Android asks for it: platform android, playerType mobile (player_vod-15, login_misc.md 5) */
    snprintf(body, sizeof body,
             "{\"query\":\"query {\\r\\n  videoPlaybackAccessToken(id: \\\"%s\\\", params: {\\r\\n    "
             "platform: \\\"%s\\\",\\r\\n    playerBackend:\\\"%s\\\"\\r\\n    playerType:\\\"%s\\\"\\r\\n  })    "
             "{    value    signature    __typename  }  \\r\\n}\",\"variables\":{}}",
             id, "android", "mediaplayer", "mobile");
    int no_answer = 0;
    char *text = gql_text(body, &no_answer);
    int r = text ? tw__parse_vod_token(text, id, url, n) : no_answer ? -2 : -1;
    free(text);
    return r;
}

int tw_clip_url(const char *slug, char *url, size_t n)
{
    char s[128], body[640];
    clean(slug, "-_", s, sizeof s);
    if (!s[0]) return -1;
    snprintf(body, sizeof body, "{\"query\":\"{ clip(slug: \\\"%s\\\") { videoQualities { frameRate quality sourceURL } "
             "playbackAccessToken(params: { platform: \\\"web\\\", playerBackend: \\\"mediaplayer\\\", "
             "playerType: \\\"site\\\" }) { signature value } } }\"}", s);
    int no_answer = 0;
    char *text = gql_text(body, &no_answer);
    int r = text ? tw__parse_clip_url(text, url, n) : no_answer ? -2 : -1;
    free(text);
    return r;
}
