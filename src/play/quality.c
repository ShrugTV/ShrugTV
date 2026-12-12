/*
 * Stream qualities (quality.h), ported from the Android app: PlaybackUrlResolver.qualitiesFromMaster (:79-101),
 * QualityController.applyPreference (:177-188: 2 -> 1280x720, 3 -> 854x480, everything else 1920x1080, always the
 * highest bitrate within it) and QualityMatch (name parsing, menu names). The TV's pipeline has no track override, so
 * a quality is played by giving it the variant playlist (or the bridge the variant to remux).
 */
#include "quality.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the list of a master playlist ---- */

/* Attribute value of an EXT-X-STREAM-INF line ("BANDWIDTH=123," -> "123"), "" when missing */
static void attr(const char *line, size_t len, const char *key, char *out, size_t n)
{
    out[0] = 0;
    size_t kl = strlen(key);
    for (size_t i = 0; i + kl < len; i++) {
        if ((i == 0 || line[i - 1] == ':' || line[i - 1] == ',') && !strncmp(line + i, key, kl) && line[i + kl] == '=') {
            const char *v = line + i + kl + 1;
            size_t vl = 0;
            if (*v == '"') {
                v++;
                while (v + vl < line + len && v[vl] != '"') vl++;
            } else {
                while (v + vl < line + len && v[vl] != ',') vl++;
            }
            if (vl >= n) vl = n - 1;
            memcpy(out, v, vl);
            out[vl] = 0;
            return;
        }
    }
}

int quality_is_audio_only(const char *name)
{
    if (!name) return 0;
#ifdef _WIN32
    return !_stricmp(name, "audio_only") || !_stricmp(name, "audio only");
#else
    return !strcasecmp(name, "audio_only") || !strcasecmp(name, "audio only");
#endif
}

int quality_parse_name(const char *name, int *height, int *fps)
{
    *height = 0;
    *fps = 0;
    if (!name) return 0;
    /* first "(\d{3,4})p(\d{2,3})?" in the name; a longer digit run is matched by its last 3-4 digits like the regex */
    for (const char *p = name; *p; p++) {
        if (!isdigit((unsigned char)*p)) continue;
        const char *q = p;
        while (isdigit((unsigned char)*q)) q++;
        size_t run = (size_t)(q - p);
        if (*q == 'p' && run >= 3) {
            const char *d = run > 4 ? q - 4 : p;
            *height = atoi(d);
            const char *f = q + 1;
            size_t fl = 0;
            int v = 0;
            while (fl < 3 && isdigit((unsigned char)f[fl])) v = v * 10 + (f[fl++] - '0');
            *fps = fl >= 2 ? v : 30;
            return 1;
        }
        p = q - 1;
    }
    return 0;
}

int quality_from_master(const char *master, const char *master_url, QVariant *out, int max)
{
    if (max < 1) return 0;
    int n = 0;
    memset(&out[0], 0, sizeof out[0]);
    snprintf(out[0].name, sizeof out[0].name, "Auto");
    snprintf(out[0].url, sizeof out[0].url, "%s", master_url ? master_url : "");
    n = 1;
    char name[sizeof out[0].name] = "";
    int have_name = 0;
    /* the EXT-X-STREAM-INF line the URL belongs to (height, fps, bandwidth) */
    char inf_res[32] = "", inf_fps[16] = "", inf_bw[24] = "", inf_video[48] = "";
    for (const char *p = master ? master : ""; *p; ) {
        size_t ll = strcspn(p, "\r\n");
        const char *nm = NULL;
        for (size_t i = 0; i + 6 <= ll; i++) if (!strncmp(p + i, "NAME=\"", 6)) { nm = p + i + 6; break; }
        if (nm) {
            /* (?<=NAME=").+(?=",): greedy up to the last '",' of the line */
            const char *end = NULL;
            for (const char *s = nm; s + 1 < p + ll; s++) if (s[0] == '"' && s[1] == ',') end = s;
            if (end) {
                size_t l = (size_t)(end - nm);
                if (l >= sizeof name) l = sizeof name - 1;
                memcpy(name, nm, l);
                name[l] = 0;
                have_name = 1;
            }
        }
        if (!strncmp(p, "#EXT-X-STREAM-INF:", 18)) {
            attr(p + 18, ll - 18, "RESOLUTION", inf_res, sizeof inf_res);
            attr(p + 18, ll - 18, "FRAME-RATE", inf_fps, sizeof inf_fps);
            attr(p + 18, ll - 18, "BANDWIDTH", inf_bw, sizeof inf_bw);
            attr(p + 18, ll - 18, "VIDEO", inf_video, sizeof inf_video);
        }
        /* http.+m3u8: from the first "http" to the last "m3u8" of the line */
        const char *h = NULL, *m = NULL;
        for (size_t i = 0; i + 4 <= ll; i++) {
            if (!h && !strncmp(p + i, "http", 4)) h = p + i;
            if (h && p + i > h && !strncmp(p + i, "m3u8", 4)) m = p + i + 4;
        }
        if (h && m && have_name && n < max) {
            QVariant *v = &out[n];
            memset(v, 0, sizeof *v);
            snprintf(v->name, sizeof v->name, "%s", name);
            size_t ul = (size_t)(m - h);
            if (ul >= sizeof v->url) ul = sizeof v->url - 1;
            memcpy(v->url, h, ul);
            v->url[ul] = 0;
            const char *x = strchr(inf_res, 'x');
            v->height = x ? atoi(x + 1) : 0;
            v->fps = inf_fps[0] ? (int)(atof(inf_fps) + 0.5) : 0;
            v->bandwidth = atol(inf_bw);
            v->audio_only = quality_is_audio_only(name) || quality_is_audio_only(inf_video) || !strcmp(inf_video, "audio_only");
            if (!v->height && !v->audio_only) {
                int hh, ff;
                if (quality_parse_name(name, &hh, &ff)) { v->height = hh; if (!v->fps) v->fps = ff; }
            }
            if (v->audio_only) v->height = 0;
            n++;
            have_name = 0;
            name[0] = 0;
            inf_res[0] = inf_fps[0] = inf_bw[0] = inf_video[0] = 0;
        } else if (h && m) {
            have_name = 0;
        }
        p += ll;
        while (*p == '\r' || *p == '\n') p++;
    }
    /* moveAudioOnlyToEnd */
    for (int i = 1; i < n - 1; i++) {
        if (!quality_is_audio_only(out[i].name)) continue;
        QVariant a = out[i];
        memmove(&out[i], &out[i + 1], sizeof out[0] * (size_t)(n - 1 - i));
        out[n - 1] = a;
        break;
    }
    return n;
}

/* ---- the setting ---- */

int quality_cap(int pref_value)
{
    switch (pref_value) {
    case 2: return 720;
    case 3: return 480;
    default: return 1080;
    }
}

int quality_pick(const QVariant *v, int n, int cap)
{
    int pick = -1;
    for (int i = 1; i < n; i++) {
        if (cap == -1) { if (v[i].audio_only) { pick = i; break; } continue; }
        if (v[i].audio_only || !v[i].height || (cap > 0 && v[i].height > cap)) continue;
        if (pick < 0 || v[i].bandwidth > v[pick].bandwidth ||
            (v[i].bandwidth == v[pick].bandwidth && v[i].height > v[pick].height))
            pick = i;
    }
    int fallback = pick < 0;
    for (int i = 1; fallback && i < n; i++)     /* nothing within the cap: the smallest picture */
        if (!v[i].audio_only && v[i].height && (pick < 0 || v[i].height < v[pick].height ||
                                                (v[i].height == v[pick].height && v[i].bandwidth < v[pick].bandwidth)))
            pick = i;
    for (int i = 1; pick < 0 && i < n; i++) pick = i;
    return pick;
}

/* ---- menu names ---- */

void quality_display_name(const char *name, const char *source_word, const char *audio_word, char *out, size_t n)
{
    if (!n) return;
    out[0] = 0;
    if (!name) return;
    if (quality_is_audio_only(name)) { snprintf(out, n, "%s", audio_word ? audio_word : ""); return; }
    size_t w = 0;
    for (const char *p = name; *p && w + 1 < n; ) {
        int hit = 1;
        static const char tag[] = "(source)";
        for (size_t i = 0; i < sizeof tag - 1; i++)
            if (!p[i] || tolower((unsigned char)p[i]) != tag[i]) { hit = 0; break; }
        if (hit) {
            int k = snprintf(out + w, n - w, "(%s)", source_word ? source_word : "");
            if (k < 0) break;
            w += (size_t)k < n - w ? (size_t)k : n - w - 1;
            p += sizeof tag - 1;
        } else {
            out[w++] = *p++;
        }
    }
    out[w] = 0;
}

/* ---- the item that plays ---- */

static volatile int current_cap = 1080;

void quality_set_current(int cap) { __atomic_store_n(&current_cap, cap, __ATOMIC_SEQ_CST); }
int  quality_current(void) { return __atomic_load_n(&current_cap, __ATOMIC_SEQ_CST); }
