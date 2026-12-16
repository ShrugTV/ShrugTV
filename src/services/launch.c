/*
 * Start parameters as deep links (login_misc.md 12.2, login_misc-22, player_live-v8, player_vod-v5): the URI grammar
 * of DeepLinkActivity.targetFor and PlayerActivity.movieFromDeepLink, reached through the webOS launch parameters
 * {"target": "<uri>"} (LG's own key "contentTarget" is read too).
 *   shrugtv://stream/<login>[?id=<user id>]       a live stream by login (taken as is; id lets the chat start at once)
 *   shrugtv://vod/<id>                            a recording (first run of digits of the last segment)
 *   shrugtv://clip/<slug>[?queue=<slug>,<slug>]   a clip, then up to 50 more (trimmed, empty ones and the slug skipped)
 *   channel://com.shrug.shrugtv/startstream/<user id>[/<row>]   a live stream by user id (segment 1, else 0)
 * Anything else is rejected. A link DeepLinkActivity accepts but that names nothing opens the player with nothing to
 * play, as on Android. Cold start: the player opens with NAVF_FROM_DEEPLINK (Back opens home, leaveToApp); while a
 * player is open a new link replaces what plays (onNewIntent); otherwise the player opens over the current screen.
 * Where the parameters come from: PC SHRUG_LAUNCH_PARAMS at start and testdrive "launch"; TV argv[1] and the relaunch
 * event (cr_P16.md 2, P37).
 */
#include "app.h"
#include "events.h"
#include "reg.h"
#include "scr.h"
#include "model.h"
#include "player.h"
#include "playstart.h"
#include "sj.h"
#include "log.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#define TAG "DeepLink"
#define QUEUE_MAX 50

/* ------------------------------------------------------------------------------ android.net.Uri, the parts used */

typedef struct {
    char scheme[32], host[256];
    char seg[16][256];
    int n_seg;
    const char *query;            /* points into the source, up to '#' (query_len) */
    size_t query_len;
    int has_host;
} Uri;

static int hexv(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Uri.decode: %XX as UTF-8 bytes (a broken escape stays as it is), '+' -> ' ' only for query values */
static void pct_decode(const char *s, size_t n, int plus, char *out, size_t on)
{
    size_t o = 0;
    for (size_t i = 0; i < n && o + 1 < on; i++) {
        if (s[i] == '%' && i + 2 < n && hexv((unsigned char)s[i + 1]) >= 0 && hexv((unsigned char)s[i + 2]) >= 0) {
            out[o++] = (char)(hexv((unsigned char)s[i + 1]) * 16 + hexv((unsigned char)s[i + 2]));
            i += 2;
        } else if (plus && s[i] == '+') {
            out[o++] = ' ';
        } else {
            out[o++] = s[i];
        }
    }
    out[o] = 0;
}

static void uri_parse(const char *s, Uri *u)
{
    memset(u, 0, sizeof *u);
    const char *colon = strchr(s, ':');
    if (!colon) return;                                      /* relative: no scheme, no host */
    size_t sl = (size_t)(colon - s);
    if (sl == 0 || sl >= sizeof u->scheme) return;
    memcpy(u->scheme, s, sl);
    const char *p = colon + 1;
    const char *frag = strchr(p, '#');
    const char *end = frag ? frag : p + strlen(p);
    if (p[0] != '/') return;                                 /* opaque (mailto:x): no host */
    if (p[0] == '/' && p[1] == '/') {
        const char *a = p + 2, *ae = a;
        while (ae < end && *ae != '/' && *ae != '?') ae++;
        /* host: after the last '@', before a port */
        const char *h = a;
        for (const char *q = a; q < ae; q++) if (*q == '@') h = q + 1;
        const char *he = ae;
        if (h < ae && *h == '[') {
            const char *rb = memchr(h, ']', (size_t)(ae - h));
            he = rb ? rb + 1 : ae;
        } else {
            for (const char *q = h; q < ae; q++) if (*q == ':') { he = q; break; }
        }
        if (he > h) {
            pct_decode(h, (size_t)(he - h), 0, u->host, sizeof u->host);
            u->has_host = 1;
        }
        p = ae;
    }
    const char *qm = memchr(p, '?', (size_t)(end - p));
    const char *pe = qm ? qm : end;
    /* path segments: split on '/', empty ones skipped, each decoded */
    const char *q = p;
    while (q < pe) {
        while (q < pe && *q == '/') q++;
        const char *b = q;
        while (q < pe && *q != '/') q++;
        if (q > b && u->n_seg < 16) {
            pct_decode(b, (size_t)(q - b), 0, u->seg[u->n_seg], sizeof u->seg[0]);
            u->n_seg++;
        }
    }
    if (qm) {
        u->query = qm + 1;
        u->query_len = (size_t)(end - (qm + 1));
    }
}

/* Uri.getQueryParameter: the first parameter with that (encoded) name; "" without '='; NULL = absent */
static int uri_query(const Uri *u, const char *key, char *out, size_t n)
{
    if (!u->query) return 0;
    const char *s = u->query, *e = u->query + u->query_len;
    size_t kl = strlen(key);
    while (s <= e) {
        const char *amp = memchr(s, '&', (size_t)(e - s));
        const char *pe = amp ? amp : e;
        const char *eq = memchr(s, '=', (size_t)(pe - s));
        const char *ne = eq ? eq : pe;
        if ((size_t)(ne - s) == kl && !memcmp(s, key, kl)) {
            if (eq) pct_decode(eq + 1, (size_t)(pe - eq - 1), 1, out, n);
            else out[0] = 0;
            return 1;
        }
        if (!amp) break;
        s = amp + 1;
    }
    return 0;
}

/* ------------------------------------------------------------------------------------------- parsing */

static int kt_to_int(const char *s, int *out)   /* String.toIntOrNull */
{
    const char *p = s;
    int neg = 0;
    if (*p == '+' || *p == '-') neg = *p++ == '-';
    if (!*p) return -1;
    long long v = 0;
    for (; *p; p++) {
        if (*p < '0' || *p > '9') return -1;
        v = v * 10 + (*p - '0');
        if (v > (long long)INT_MAX + 1) return -1;
    }
    if (neg) v = -v;
    if (v > INT_MAX || v < INT_MIN) return -1;
    *out = (int)v;
    return 0;
}

static long long digits_id(const char *s)   /* Movie.setVideoIdFromString */
{
    for (const char *p = s; *p;) {
        if (*p < '0' || *p > '9') { p++; continue; }
        const char *q = p;
        while (*q >= '0' && *q <= '9') q++;
        if (q - p <= 19) {
            char buf[20];
            memcpy(buf, p, (size_t)(q - p));
            buf[q - p] = 0;
            unsigned long long v = strtoull(buf, NULL, 10);
            if (v <= (unsigned long long)LLONG_MAX) return (long long)v;
        }
        p = q;
    }
    return 0;
}

static int kt_blank(const char *s)
{
    for (; *s; s++)
        if (!(*s == ' ' || (*s >= 9 && *s <= 13) || (*s >= 28 && *s <= 31))) return 0;
    return 1;
}

static void trim_ascii(char *s)   /* String.trim() on a slug piece (slugs are ASCII; other spaces stay) */
{
    char *a = s;
    while (*a == ' ' || (*a >= 9 && *a <= 13) || (*a >= 28 && *a <= 31)) a++;
    char *e = a + strlen(a);
    while (e > a && (e[-1] == ' ' || (e[-1] >= 9 && e[-1] <= 13) || (e[-1] >= 28 && e[-1] <= 31))) e--;
    memmove(s, a, (size_t)(e - a));
    s[e - a] = 0;
}

static void blank_item(Item *it)
{
    memset(it, 0, sizeof *it);
    it->offset_s = -1;
    it->progress_pct = -1;
    it->row = ROW_DEEPLINK;
}

/* -1 = rejected (DeepLinkActivity.targetFor), 0 = accepted, nothing to play, 1 = *it (and for a clip *queue, with the
 * clip itself first) filled. queue may be NULL. */
int launch_parse_uri(const char *uri, Item *it, ItemList *queue)
{
    Uri u;
    blank_item(it);
    if (queue) memset(queue, 0, sizeof *queue);
    if (!uri) return -1;
    uri_parse(uri, &u);
    if (!u.scheme[0] || !u.has_host) return -1;
    int sh = !strcmp(u.scheme, "shrugtv");
    if (!strcmp(u.scheme, "channel") && !strcmp(u.host, "com.shrug.shrugtv")) {
        /* channel://com.shrug.shrugtv/startstream/<id>; a single segment used to crash (B9) */
        const char *id = u.n_seg > 1 ? u.seg[1] : u.n_seg > 0 ? u.seg[0] : NULL;
        if (!id) return 0;
        int v;
        if (kt_to_int(id, &v) != 0) v = 0;
        it->kind = IT_STREAM;
        if (v) snprintf(it->user_id, sizeof it->user_id, "%d", v);
        return 1;
    }
    if (sh && !strcmp(u.host, "stream")) {
        if (!u.n_seg) return 0;
        const char *login = u.seg[u.n_seg - 1];
        it->kind = IT_STREAM;
        snprintf(it->login, sizeof it->login, "%s", login);
        snprintf(it->name, sizeof it->name, "%s", login);
        char id[64];
        int v;
        if (uri_query(&u, "id", id, sizeof id) && kt_to_int(id, &v) == 0 && v)
            snprintf(it->user_id, sizeof it->user_id, "%d", v);
        return 1;
    }
    if (sh && !strcmp(u.host, "vod")) {
        if (!u.n_seg) return 0;
        it->kind = IT_VOD;
        it->vod_id = digits_id(u.seg[u.n_seg - 1]);
        snprintf(it->id, sizeof it->id, "%lld", it->vod_id);
        return 1;
    }
    if (sh && !strcmp(u.host, "clip")) {
        const char *slug = u.n_seg ? u.seg[u.n_seg - 1] : "";
        if (kt_blank(slug)) return 0;
        it->kind = IT_CLIP;
        snprintf(it->id, sizeof it->id, "%s", slug);
        if (queue) {
            Item *first = items_add(queue);
            if (first) *first = *it;
            char *q = malloc(u.query_len + 2);
            if (q && uri_query(&u, "queue", q, u.query_len + 2)) {
                int more = 0;
                for (char *s = q; more < QUEUE_MAX;) {
                    char *comma = strchr(s, ',');
                    if (comma) *comma = 0;
                    trim_ascii(s);
                    if (*s && strcmp(s, slug)) {
                        Item *x = items_add(queue);
                        if (x) {
                            blank_item(x);
                            x->kind = IT_CLIP;
                            snprintf(x->id, sizeof x->id, "%s", s);
                        }
                        more++;
                    }
                    if (!comma) break;
                    s = comma + 1;
                }
            }
            free(q);
        }
        return 1;
    }
    return -1;
}

/* The URI in webOS launch parameters: {"target": "..."} or LG's {"contentTarget": "..."}; a bare "scheme://..." text
 * is taken too (PC). out gets "" when there is none. */
void launch_params_target(const char *params, char *out, size_t n)
{
    out[0] = 0;
    if (!params) return;
    const char *p = params;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if (*p != '{') {
        if (strstr(p, "://")) snprintf(out, n, "%s", p);
        return;
    }
    Sj *o = sj_parse(p);
    if (o && o->type == SJ_OBJ) {
        /* the TV hands argv[1] as {"event":"launch",...,"parameters":{...}} (measured on a C3) */
        const Sj *in = sj_get(o, "parameters");
        const Sj *q = in && in->type == SJ_OBJ ? in : o;
        const char *t = sj_str(q, "target");
        if (!*t) t = sj_str(q, "contentTarget");
        snprintf(out, n, "%s", t);
    }
    sj_free(o);
}

#ifdef SHRUG_DESKTOP
static int n_opened;
#endif

/* Opens what the link names (main thread). cold = the app was started by the link. 0 = something was done. */
int launch_open_uri(const char *uri, int cold)
{
    Item it;
    ItemList q;
    int r = launch_parse_uri(uri, &it, &q);
    if (r < 0) {
        LOGW(TAG, "rejected: %s", uri ? uri : "");
        items_free(&q);
        return -1;
    }
    if (player_is_open()) {
        /* onNewIntent: the open player plays it; a link that names nothing changes nothing */
        if (r > 0) player_switch(&it, q.n ? &q : NULL, 0, -1);
    } else {
        NavArg a;
        memset(&a, 0, sizeof a);
        a.item = r > 0 ? &it : NULL;
        a.queue = q.n ? &q : NULL;
        a.index = 0;
        a.row = ROW_DEEPLINK;
        a.start_ms = -1;
        a.flags = cold ? NAVF_FROM_DEEPLINK : 0;
        nav_go(NAV_PLAYER, &a);
    }
#ifdef SHRUG_DESKTOP
    td_metric("launch_opened", ++n_opened);
    td_metric("launch_queue", q.n);
    td_metric("launch_kind", r > 0 ? it.kind : -1);
    td_metric("launch_cold", cold);
#endif
    items_free(&q);
    return 0;
}

/* app_run, as soon as requests can be sent: a link to a stream needs its token whatever happens before the player
 * opens about 0.2 s later. */
void launch_early(const char *params)
{
#ifdef SHRUG_DESKTOP
    if (getenv("SHRUG_LAUNCH_PARAMS")) params = getenv("SHRUG_LAUNCH_PARAMS");
#endif
    char uri[2048];
    Item it;
    launch_params_target(params, uri, sizeof uri);
    if (uri[0] && launch_parse_uri(uri, &it, NULL) > 0 && it.kind == IT_STREAM) ps_prepare_start(it.login);
}

/* A relaunch of the running app with new parameters (webOS "relaunch"; P37 wires the event, cr_P16.md 2). */
int launch_relaunch(const char *params)
{
    char uri[2048];
    launch_params_target(params, uri, sizeof uri);
    if (!uri[0]) return -1;
    return launch_open_uri(uri, 0);
}

/* EV_LAUNCH: the system hands the running app a new launch (media_webos.c) */
static void on_launch(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)a; (void)ud;
    if (data) launch_relaunch((const char *)data);
}

/* ---- cold start ---- */

static char *pending;

static void open_pending(void *ud)
{
    (void)ud;
    if (!pending) return;
    launch_open_uri(pending, 1);
    free(pending);
    pending = NULL;
}

/* After every other start-up step; the post runs in the first loop pass, after the start route was opened. */
REGISTER_INIT(launch_init, INIT_SCREENS + 90);
int launch_init(void)
{
    app_listen(EV_LAUNCH, on_launch, NULL);
    const char *params = NULL;
#ifdef SHRUG_DESKTOP
    params = getenv("SHRUG_LAUNCH_PARAMS");
#ifdef SHRUG_WINDOWS
    if (!params) params = app_launch_params();     /* shrugtv.exe shrugtv://stream/<login> */
#endif
#else
    params = app_launch_params();   /* argv[1]; the TV wraps the parameters */
#endif
    char uri[2048];
    launch_params_target(params, uri, sizeof uri);
    if (!uri[0]) return 0;
    pending = malloc(strlen(uri) + 1);
    if (!pending) return 0;
    strcpy(pending, uri);
    app_post(open_pending, NULL);
    return 0;
}

#ifdef SHRUG_DESKTOP
/* launch <params or uri> [cold]: a relaunch with these parameters ("cold" = as if the app was started by them) */
REGISTER_TD("launch", td_launch);
int td_launch(const char *td_args_)
{
    char *argv[3], buf[2048];
    int n = td_args(td_args_ ? td_args_ : "", argv, 3, buf, sizeof buf);
    if (n < 1) return 1;
    char uri[2048];
    launch_params_target(argv[0], uri, sizeof uri);
    if (!uri[0]) return 1;
    launch_open_uri(uri, n > 1 && !strcmp(argv[1], "cold"));
    return 0;
}
#endif
