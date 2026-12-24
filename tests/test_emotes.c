/* LINK: utf.c unicode_tables.c */
/*
 * Unit test of src/chat/emotes.c (P17; chat-6, chat-7, chat-25, chat-v6): the providers' parsers with Android's file
 * choice, the precedence of EmoteManager (global BTTV > FFZ > 7TV, a global name beats a channel one, personal first),
 * matching with ICU's \b, zero-width grouping (ChatMessageRenderer.placeEmotes), provider switches, badge sets, the
 * channel cache (8 channels, 10 minutes) and the history URL. Network, chat ring and kernel are faked; the loader
 * thread runs against canned answers.
 */
#include "emotes.h"
#include "chat.h"
#include "events.h"
#include "net.h"
#include "sj.h"
#include "tapi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

/* the lists on disk: only channel 1010 has a BTTV copy on disk, every
 * other list comes from the faked network */
const char *app_data_dir(void) { return "unused/"; }
char *fs_join(char *out, size_t n, const char *dir, const char *name) { snprintf(out, n, "%s%s", dir, name); return out; }
int fs_mkdirs(const char *dir) { (void)dir; return 0; }
char *fs_read_all(const char *path, size_t *n)
{
    static const char disk[] = "{\"channelEmotes\":[{\"id\":\"db\",\"code\":\"DiskB\"}],\"sharedEmotes\":[]}";
    if (n) *n = 0;
    if (!strstr(path, "BTTV_1010.json")) return NULL;
    if (n) *n = sizeof disk - 1;
    return _strdup(disk);
}
int fs_write_cache(const char *path, const void *data, size_t n) { (void)path; (void)data; (void)n; return -1; }


static int checks, failures;
#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

/* ---- fakes ---- */
static volatile LONG fetches, helix_calls, emitted;
static char last_url[300];
static long long now = 1700000000000LL;
long long wall_ms(void) { return now; }
void app_emit(int ev, int a, void *data, void (*free_fn)(void *))
{
    (void)a;
    if (ev == EV_EMOTES) InterlockedIncrement(&emitted);
    if (free_fn) free_fn(data);
}

static const char *answer(const char *url)
{
    if (strstr(url, "betterttv.net/3/cached/users/twitch/"))
        return "{\"channelEmotes\":[{\"id\":\"cb\",\"code\":\"ChanB\"}],\"sharedEmotes\":[]}";
    if (strstr(url, "7tv.io/v3/users/twitch/"))
        return "{\"emote_set\":{\"id\":\"SET1\",\"emotes\":[{\"id\":\"c7\",\"name\":\"Chan7\",\"data\":{\"animated\":false,"
               "\"host\":{\"url\":\"//cdn.7tv.app/emote/C7\",\"files\":[{\"name\":\"1x.webp\",\"width\":32,\"height\":32,"
               "\"format\":\"WEBP\"}]}}}]},\"user\":{\"id\":\"USR1\"}}";
    if (strstr(url, "frankerfacez.com/v1/room/id/"))
        return "{\"status\":404,\"error\":\"Not Found\"}";
    if (strstr(url, "recent-messages"))
        return "{\"messages\":[\"@id=1 :a!a@a PRIVMSG #chan :one\"]}";
    return NULL;
}

/* every request of the loader: URL, priority and timeout; slow_ms holds channel lists back to
 * see them in flight side by side */
static CRITICAL_SECTION req_cs;
static struct { char url[200]; int prio; long timeout; } seen[256];
static int n_seen;
static volatile LONG in_flight, max_flight, slow_ms;
static int seen_find(const char *part, int *prio, long *timeout)   /* the last request whose URL holds part */
{
    int found = 0;
    EnterCriticalSection(&req_cs);
    for (int i = 0; i < n_seen; i++)
        if (strstr(seen[i].url, part)) { *prio = seen[i].prio; *timeout = seen[i].timeout; found = 1; }
    LeaveCriticalSection(&req_cs);
    return found;
}

int net_request_ex(const char *url, const NetOpts *o, Buf *out)
{
    memset(out, 0, sizeof *out);
    InterlockedIncrement(&fetches);
    EnterCriticalSection(&req_cs);
    snprintf(last_url, sizeof last_url, "%s", url);
    if (n_seen < 256) {
        snprintf(seen[n_seen].url, sizeof seen[0].url, "%s", url);
        seen[n_seen].prio = o ? (int)o->prio : -1;
        seen[n_seen].timeout = o ? o->timeout_ms : -1;
        n_seen++;
    }
    LeaveCriticalSection(&req_cs);
    LONG f = InterlockedIncrement(&in_flight);
    for (LONG m = max_flight; f > m; m = max_flight) InterlockedCompareExchange(&max_flight, f, m);
    if (slow_ms && !strstr(url, "recent-messages") && !strstr(url, "/cached/emotes/global") &&
        !strstr(url, "/emote-sets/global") && !strstr(url, "/set/global"))
        Sleep((DWORD)slow_ms);
    InterlockedDecrement(&in_flight);
    const char *a = answer(url);
    if (!a) {
        out->status = 404;
        return 0;
    }
    out->len = strlen(a);
    out->data = malloc(out->len + 1);
    memcpy(out->data, a, out->len + 1);
    out->status = 200;
    return 0;
}
void buf_free(Buf *b) { free(b->data); b->data = NULL; }

int acc_signed_in(void) { return 1; }   /* the badge lists are asked signed in only */
int tapi_helix(const TapiOpts *o, const char *path_query, Sj **root)
{
    (void)o;
    InterlockedIncrement(&helix_calls);
    if (!strcmp(path_query, "chat/badges/global"))
        *root = sj_parse("{\"data\":[{\"set_id\":\"vip\",\"versions\":[{\"id\":\"1\",\"image_url_1x\":\"g1\","
                         "\"image_url_2x\":\"g2\"}]},{\"set_id\":\"subscriber\",\"versions\":[{\"id\":\"0\","
                         "\"image_url_1x\":\"gsub1\"}]}]}");
    else
        *root = sj_parse("{\"data\":[{\"set_id\":\"subscriber\",\"versions\":[{\"id\":\"0\",\"image_url_1x\":\"c1\","
                         "\"image_url_2x\":\"c2\"}]}]}");
    return 200;
}

static char hist_login[64], hist_first[200];
static volatile LONG hist_n;
void chat_add_history(const char *login, const char *const *lines, int n)
{
    snprintf(hist_login, sizeof hist_login, "%s", login ? login : "");
    snprintf(hist_first, sizeof hist_first, "%s", n ? lines[0] : "");
    hist_n = n;
}

static const Emote *named(const EmoteList *l, const char *name)
{
    for (int i = 0; i < l->n; i++)
        if (!strcmp(l->v[i].name, name)) return &l->v[i];
    return NULL;
}

/* one emote of provider p into l */
static void put(EmoteList *l, int p, const char *name, int zero_width)
{
    Emote e;
    memset(&e, 0, sizeof e);
    snprintf(e.name, sizeof e.name, "%s", name);
    snprintf(e.url, sizeof e.url, "u/%d/%s", p, name);
    snprintf(e.id, sizeof e.id, "%s", name);
    e.provider = (unsigned char)p;
    e.zero_width = (unsigned char)zero_width;
    l->v = realloc(l->v, (size_t)(l->n + 1) * sizeof *l->v);
    l->v[l->n++] = e;
}

static void free_lists(EmoteList *l)
{
    for (int p = 0; p < EMOTES_PROVIDERS; p++) emote_list_free(&l[p]);
}

/* text of the placements: "name@start/base" joined */
static const char *places(const char *text, const char *user, unsigned providers)
{
    static char out[512];
    EmotePlace p[32];
    int n = emotes_match(text, user, providers, p, 32);
    out[0] = 0;
    for (int i = 0; i < n; i++) {
        size_t l = strlen(out);
        if (p[i].base >= 0)
            snprintf(out + l, sizeof out - l, "%s%s@%d/%d:%d", i ? " " : "", p[i].e.name, p[i].start, p[i].base,
                     p[i].e.provider);
        else
            snprintf(out + l, sizeof out - l, "%s%s@%d:%d", i ? " " : "", p[i].e.name, p[i].start, p[i].e.provider);
    }
    return out;
}

static void wait_for(volatile LONG *v, LONG want)
{
    for (int i = 0; i < 300 && *v < want; i++) Sleep(10);
}

static int starts(const char *name, const char *q) { return strncmp(name, q, strlen(q)) ? -1 : 0; }

int main(void)
{
    InitializeCriticalSection(&req_cs);
    EmoteList g[EMOTES_PROVIDERS] = { { 0 } }, c[EMOTES_PROVIDERS] = { { 0 } };
    const Emote *e;
    EmotesConfig cfg = { 50, 32, 0, EMOTES_ALL, 1 };
    emotes_configure(&cfg);

    /* 7TV: the smallest file at least as high as the emote (50 px -> 2x, 64 px), as PNG; the first frame of an
     * animated one; zero-width by flags 1 or data.flags 256; an entry without files is skipped */
    const char *seven =
        "{\"id\":\"g\",\"emotes\":["
        "{\"id\":\"a\",\"name\":\"RainTime\",\"flags\":1,\"data\":{\"animated\":true,\"host\":{\"url\":"
        "\"//cdn.7tv.app/emote/A1\",\"files\":[{\"name\":\"1x.webp\",\"width\":32,\"height\":32,\"format\":\"WEBP\"},"
        "{\"name\":\"2x.webp\",\"width\":64,\"height\":64,\"format\":\"WEBP\"},{\"name\":\"4x.webp\",\"width\":128,"
        "\"height\":128,\"format\":\"WEBP\"},{\"name\":\"1x.avif\",\"width\":32,\"height\":32,\"format\":\"AVIF\"}]}}},"
        "{\"id\":\"b\",\"name\":\"ppL\",\"data\":{\"animated\":false,\"flags\":256,\"host\":{\"url\":\"//cdn.7tv.app/emote/B2\","
        "\"files\":[{\"name\":\"1x.webp\",\"width\":84,\"height\":32,\"format\":\"WEBP\"},{\"name\":\"2x.webp\",\"width\":168,"
        "\"height\":64,\"format\":\"WEBP\"}]}}},"
        "{\"id\":\"c\",\"name\":\"NoHeight\",\"data\":{\"animated\":false,\"host\":{\"url\":\"//cdn.7tv.app/emote/C3\","
        "\"files\":[{\"name\":\"1x.webp\",\"format\":\"WEBP\"},{\"name\":\"3x.webp\",\"height\":96,\"format\":\"WEBP\"}]}}},"
        "{\"id\":\"x\",\"name\":\"Broken\",\"data\":{}}]}";
    CHECK(emotes_parse_7tv(seven, &g[EMOTES_7TV]) == 3);
    e = named(&g[EMOTES_7TV], "RainTime");
    CHECK(e && !strcmp(e->url, "https://cdn.7tv.app/emote/A1/2x_static.png") && e->w == 64 && e->h == 64);
    CHECK(e && e->zero_width && e->animated && e->provider == EMOTES_7TV && !strcmp(e->id, "a"));
    e = named(&g[EMOTES_7TV], "ppL");
    CHECK(e && !strcmp(e->url, "https://cdn.7tv.app/emote/B2/2x.png") && e->w == 168 && e->zero_width && !e->animated);
    e = named(&g[EMOTES_7TV], "NoHeight");
    CHECK(e && !strcmp(e->url, "https://cdn.7tv.app/emote/C3/3x.png"));     /* a height missing: the last file */
    CHECK(!named(&g[EMOTES_7TV], "Broken"));
    EmoteList t = { 0 };
    cfg.emote_px = 32;
    emotes_configure(&cfg);
    emotes_parse_7tv(seven, &t);
    CHECK(!strcmp(named(&t, "RainTime")->url, "https://cdn.7tv.app/emote/A1/1x_static.png"));
    emote_list_free(&t);
    cfg.emote_px = 200;
    emotes_configure(&cfg);
    emotes_parse_7tv(seven, &t);
    CHECK(!strcmp(named(&t, "RainTime")->url, "https://cdn.7tv.app/emote/A1/4x_static.png"));   /* none high enough */
    emote_list_free(&t);
    CHECK(emotes_parse_7tv("{\"id\":\"1\",\"emote_set\":null}", &t) == 0);
    CHECK(emotes_parse_7tv("not json", &t) == -1);

    /* BTTV: 2x pictures, gif = animated, the zero-width list; the channel's own before the shared ones */
    cfg.emote_px = 50;
    emotes_configure(&cfg);
    CHECK(emotes_parse_bttv("[{\"id\":\"54fa8f1401e468494b85b537\",\"code\":\":tf:\",\"imageType\":\"png\"},"
        "{\"id\":\"566ca38765dbbdab32ec0560\",\"code\":\"SourPls\",\"imageType\":\"gif\"},"
        "{\"id\":\"t\",\"code\":\"TopHat\",\"imageType\":\"png\"},"
        "{\"id\":\"z\",\"code\":\"two words\"}]", &g[EMOTES_BTTV]) == 3);
    e = named(&g[EMOTES_BTTV], "SourPls");
    CHECK(e && !strcmp(e->url, "https://cdn.betterttv.net/emote/566ca38765dbbdab32ec0560/2x") && e->animated);
    CHECK(named(&g[EMOTES_BTTV], "TopHat")->zero_width && !named(&g[EMOTES_BTTV], "SourPls")->zero_width);
    CHECK(emotes_parse_bttv("{\"channelEmotes\":[{\"id\":\"c1\",\"code\":\"Clap\"}],"
        "\"sharedEmotes\":[{\"id\":\"s1\",\"code\":\"Clap\"},{\"id\":\"s2\",\"code\":\"catJAM\"}]}", &c[EMOTES_BTTV]) == 3);
    CHECK(!strcmp(c[EMOTES_BTTV].v[0].id, "c1"));

    /* FFZ: only the room's set; "2" first up to 64 px, else "4"; 404 = none */
    const char *ffz = "{\"room\":{\"set\":166907},\"sets\":{\"166907\":{\"emoticons\":["
        "{\"id\":246878,\"name\":\"WideHard\",\"height\":20,\"width\":50,\"urls\":{\"1\":"
        "\"https://cdn.frankerfacez.com/emote/246878/1\",\"2\":\"https://cdn.frankerfacez.com/emote/246878/2\","
        "\"4\":\"https://cdn.frankerfacez.com/emote/246878/4\"}},"
        "{\"id\":7,\"name\":\"catJAM\",\"height\":32,\"width\":32,\"urls\":{\"1\":\"//cdn.frankerfacez.com/emote/7/1\"}}"
        "]},\"9\":{\"emoticons\":[{\"id\":1,\"name\":\"OtherSet\",\"urls\":{\"1\":\"x\"}}]}}}";
    CHECK(emotes_parse_ffz(ffz, &c[EMOTES_FFZ]) == 2);
    e = named(&c[EMOTES_FFZ], "WideHard");
    CHECK(e && !strcmp(e->url, "https://cdn.frankerfacez.com/emote/246878/2") && e->w == 100 && e->h == 40 &&
          !strcmp(e->id, "FFZ246878"));
    CHECK(!strcmp(named(&c[EMOTES_FFZ], "catJAM")->url, "https://cdn.frankerfacez.com/emote/7/1"));
    CHECK(!named(&c[EMOTES_FFZ], "OtherSet"));
    cfg.emote_px = 80;
    emotes_configure(&cfg);
    emotes_parse_ffz(ffz, &t);
    CHECK(!strcmp(named(&t, "WideHard")->url, "https://cdn.frankerfacez.com/emote/246878/4"));
    emote_list_free(&t);
    cfg.emote_px = 50;
    emotes_configure(&cfg);
    CHECK(emotes_parse_ffz("{\"status\":404,\"error\":\"Not Found\"}", &t) == 0);
    CHECK(emotes_parse_ffz("{\"sets\":{\"3\":{\"emoticons\":[{\"id\":9,\"name\":\"NoRoom\",\"urls\":{\"1\":\"x\"}}]}}}", &t) == 0);
    free_lists(g);
    free_lists(c);

    /* ---- precedence ---- */
    int counts[2][EMOTES_PROVIDERS];
    Emote f;
    CHECK(!emote_find("Same", &f) && !emote_url("Same"));
    put(&g[EMOTES_7TV], EMOTES_7TV, "Same", 0);
    put(&g[EMOTES_FFZ], EMOTES_FFZ, "Same", 0);
    put(&g[EMOTES_BTTV], EMOTES_BTTV, "Same", 0);
    put(&g[EMOTES_FFZ], EMOTES_FFZ, "FfzOr7", 0);
    put(&g[EMOTES_7TV], EMOTES_7TV, "FfzOr7", 0);
    put(&g[EMOTES_7TV], EMOTES_7TV, "Glob", 0);
    put(&g[EMOTES_BTTV], EMOTES_BTTV, ":tf:", 0);
    put(&g[EMOTES_BTTV], EMOTES_BTTV, "<3", 0);
    put(&g[EMOTES_7TV], EMOTES_7TV, "Gr\xc3\xb6\xc3\x9f" "e", 0);
    put(&g[EMOTES_7TV], EMOTES_7TV, "Hat", 1);
    put(&g[EMOTES_7TV], EMOTES_7TV, "Hat2", 1);
    put(&c[EMOTES_7TV], EMOTES_7TV, "Glob", 0);        /* a global name: the global one wins */
    put(&c[EMOTES_7TV], EMOTES_7TV, "Chan", 0);
    put(&c[EMOTES_BTTV], EMOTES_BTTV, "Chan", 0);      /* channel: BTTV before 7TV */
    put(&c[EMOTES_FFZ], EMOTES_FFZ, "OnlyFfz", 0);
    put(&c[EMOTES_7TV], EMOTES_7TV, "KEKW", 0);
    emotes_use(0, g);
    emotes_use(1, c);
    {   /* suggestions: both maps, the better rank, then the shorter name */
        Emote sg[4];
        CHECK(emotes_suggest("Hat", starts, 0, EMOTES_ALL, sg, 4) == 2 && !strcmp(sg[0].name, "Hat") && !strcmp(sg[1].name, "Hat2"));
        CHECK(emotes_suggest("Glob", starts, 0, EMOTES_ALL, sg, 4) == 1);              /* in both, once */
        CHECK(emotes_suggest("Only", starts, 0, EMOTES_MASK(EMOTES_7TV), sg, 4) == 0);  /* that service is off */
        CHECK(emotes_suggest("", starts, 0, EMOTES_ALL, sg, 3) == 3 && strlen(sg[0].name) <= strlen(sg[2].name));
    }
    emotes_counts(counts);
    CHECK(counts[0][EMOTES_BTTV] == 3 && counts[0][EMOTES_FFZ] == 1 && counts[0][EMOTES_7TV] == 4);
    CHECK(counts[1][EMOTES_BTTV] == 1 && counts[1][EMOTES_FFZ] == 1 && counts[1][EMOTES_7TV] == 1);
    CHECK(emote_find("Same", &f) && f.provider == EMOTES_BTTV);
    CHECK(emote_find("FfzOr7", &f) && f.provider == EMOTES_FFZ);
    CHECK(emote_find("Glob", &f) && !strcmp(f.url, "u/0/Glob"));
    CHECK(emote_find("Chan", &f) && f.provider == EMOTES_BTTV);
    CHECK(emote_url("KEKW") && !strcmp(emote_url("KEKW"), "u/0/KEKW"));
    CHECK(!emote_find("kekw", &f) && !emote_find("KEKW,", &f) && !emote_find("", &f) && !emote_find(NULL, &f));

    /* ---- matching like \b(code|...)\b|colon-codes ---- */
    CHECK(!strcmp(places("KEKW, (KEKW) KEKWW xKEKW KEKW_ KEKW", NULL, EMOTES_ALL), "KEKW@0:0 KEKW@7:0 KEKW@31:0"));
    CHECK(!strcmp(places("a:tf:b :tf:", NULL, EMOTES_ALL), ":tf:@1:1 :tf:@7:1"));      /* no boundaries for ':' codes */
    CHECK(!strcmp(places("a <3 b", NULL, EMOTES_ALL), ""));         /* \b before '<' needs a word character */
    CHECK(!strcmp(places("a<3 x", NULL, EMOTES_ALL), "<3@1:1"));
    CHECK(!strcmp(places("Gr\xc3\xb6\xc3\x9f" "e! gr\xc3\xb6\xc3\x9f" "e", NULL, EMOTES_ALL), "Gr\xc3\xb6\xc3\x9f" "e@0:0"));
    CHECK(!strcmp(places("\xc3\xa4KEKW KEKW\xc3\xa4 \xe4\xb8\xadKEKW", NULL, EMOTES_ALL), ""));   /* Unicode letters are \w */
    CHECK(!strcmp(places("Same Chan OnlyFfz", NULL, EMOTES_ALL), "Same@0:1 Chan@5:1 OnlyFfz@10:2"));
    /* switches: a provider off still holds its global name (FfzOr7 is FFZ's, so 7TV's never shows) */
    CHECK(!strcmp(places("Same FfzOr7 Glob", NULL, EMOTES_MASK(EMOTES_7TV)), "Glob@12:0"));
    CHECK(emote_find("Glob", &f));
    cfg.providers = EMOTES_MASK(EMOTES_BTTV);
    emotes_configure(&cfg);
    CHECK(!emote_find("Glob", &f) && emote_find("Same", &f));
    cfg.providers = EMOTES_ALL;
    emotes_configure(&cfg);

    /* zero-width: over the emote before with only whitespace between; at the start or after text a normal one */
    CHECK(!strcmp(places("KEKW Hat Hat2 x Hat", NULL, EMOTES_ALL), "KEKW@0:0 Hat@5/0:0 Hat2@9/0:0 Hat@16:0"));
    CHECK(!strcmp(places("Hat Hat2", NULL, EMOTES_ALL), "Hat@0:0 Hat2@4/0:0"));
    EmotePlace pl[16];
    ChatMsg m;
    memset(&m, 0, sizeof m);
    snprintf(m.text, sizeof m.text, "KEKW Hat");
    CHECK(emotes_place(&m, EMOTES_ALL, 0, pl, 16) == 2 && pl[1].base == -1);       /* setting off */
    CHECK(emotes_place(&m, EMOTES_ALL, 1, pl, 16) == 2 && pl[1].base == 0);

    /* personal 7TV emotes first; channel and global skip the codes they took; not for history lines */
    EmoteList pers = { 0 };
    put(&pers, EMOTES_7TV, "KEKW", 0);
    snprintf(pers.v[0].url, sizeof pers.v[0].url, "p/KEKW");
    put(&pers, EMOTES_7TV, "Mine", 0);
    emotes_personal_set("42", &pers);
    emote_list_free(&pers);
    {
        EmotePlace pp[8];
        int k = emotes_match("KEKW Mine KEKW", "42", EMOTES_ALL, pp, 8);
        CHECK(k == 3 && !strcmp(pp[0].e.url, "p/KEKW") && !strcmp(pp[1].e.name, "Mine") && pp[2].start == 10 &&
              !strcmp(pp[2].e.url, "p/KEKW"));
        CHECK(!strcmp(places("Mine", "7", EMOTES_ALL), ""));
    }
    snprintf(m.text, sizeof m.text, "Mine");
    snprintf(m.user_id, sizeof m.user_id, "42");
    CHECK(emotes_place(&m, EMOTES_ALL, 1, pl, 16) == 1);
    m.flags = CHAT_HISTORY;
    CHECK(emotes_place(&m, EMOTES_ALL, 1, pl, 16) == 0);
    emotes_personal_set("42", NULL);
    CHECK(!strcmp(places("Mine", "42", EMOTES_ALL), ""));

    /* Twitch's own emotes from the fragments, by position; on an overlap the Twitch one (set last) is drawn */
    memset(&m, 0, sizeof m);
    snprintf(m.text, sizeof m.text, "Kappa KEKW Hat");
    m.nfrags = 3;
    m.frags[0].start = 0; m.frags[0].len = 5; snprintf(m.frags[0].emote, sizeof m.frags[0].emote, "25");
    m.frags[1].start = 5; m.frags[1].len = 1;
    m.frags[2].start = 6; m.frags[2].len = 4; snprintf(m.frags[2].emote, sizeof m.frags[2].emote, "emotesv2_abc");
    int k = emotes_place(&m, EMOTES_ALL, 1, pl, 16);
    CHECK(k == 3 && pl[0].e.provider == EMOTES_TWITCH && !strcmp(pl[0].e.id, "25") && !strcmp(pl[0].e.name, "Kappa"));
    CHECK(pl[1].e.provider == EMOTES_TWITCH && !strcmp(pl[1].e.id, "emotesv2_abc") && pl[2].base == 1);
    char url[200];
    CHECK(!strcmp(emote_twitch_url("emotesv2_abc", 1, url, sizeof url),
                  "https://static-cdn.jtvnw.net/emoticons/v2/emotesv2_abc/default/dark/3.0"));
    CHECK(!strcmp(emote_twitch_url("emotesv2_abc", 0, url, sizeof url),
                  "https://static-cdn.jtvnw.net/emoticons/v2/emotesv2_abc/static/dark/3.0"));
    CHECK(!strcmp(emote_twitch_url("25", 1, url, sizeof url), "https://static-cdn.jtvnw.net/emoticons/v2/25/static/dark/3.0"));

    /* many names: the hash finds each one */
    EmoteList big[EMOTES_PROVIDERS] = { { 0 } };
    char *json = malloc(64 * 5000 + 64);
    int n = sprintf(json, "[");
    for (int i = 0; i < 5000; i++)
        n += sprintf(json + n, "%s{\"id\":\"i%d\",\"code\":\"E%d\"}", i ? "," : "", i, i);
    sprintf(json + n, "]");
    CHECK(emotes_parse_bttv(json, &big[EMOTES_BTTV]) == 5000);
    free(json);
    emotes_use(1, big);
    int found = 0;
    char word[16], want[64];
    for (int i = 0; i < 5000; i++) {
        snprintf(word, sizeof word, "E%d", i);
        snprintf(want, sizeof want, "https://cdn.betterttv.net/emote/i%d/2x", i);
        found += emote_find(word, &f) && !strcmp(f.url, want);
    }
    CHECK(found == 5000 && !emote_find("E5000", &f));
    free_lists(big);

    /* badges: 2x else 1x; the channel set overrides the global one */
    CHECK(emotes_parse_badges("{\"data\":[{\"set_id\":\"vip\",\"versions\":[{\"id\":\"1\",\"image_url_1x\":\"a1\","
                              "\"image_url_2x\":\"a2\"}]},{\"set_id\":\"subscriber\",\"versions\":[{\"id\":\"0\","
                              "\"image_url_1x\":\"s1\"},{\"id\":\"12\",\"image_url_2x\":\"s12\"}]}]}", 0) == 3);
    CHECK(emotes_parse_badges("{\"data\":[{\"set_id\":\"subscriber\",\"versions\":[{\"id\":\"0\",\"image_url_2x\":"
                              "\"chan0\"}]}]}", 1) == 1);
    CHECK(emotes_badge_url("vip", "1", url, sizeof url) && !strcmp(url, "a2"));
    CHECK(emotes_badge_url("subscriber", "0", url, sizeof url) && !strcmp(url, "chan0"));
    CHECK(emotes_badge_url("subscriber", "12", url, sizeof url) && !strcmp(url, "s12"));
    CHECK(!emotes_badge_url("moderator", "1", url, sizeof url) && url[0] == 0);
    CHECK(emotes_parse_badges("nope", 0) == -1);

    /* history: the IRC lines in order to chat_add_history, with the login */
    CHECK(emotes_parse_history("{\"messages\":[\"@id=1 :a!a@a PRIVMSG #chan :one\",\"@id=2 :b!b@b PRIVMSG #chan "
                               ":two\"],\"error\":null}", "chan") == 2);
    CHECK(hist_n == 2 && !strcmp(hist_login, "chan") && !strcmp(hist_first, "@id=1 :a!a@a PRIVMSG #chan :one"));
    hist_n = -1;
    CHECK(emotes_parse_history("{\"messages\":[],\"error\":\"channel_not_joined\"}", "chan") == 0 && hist_n == -1);

    /* ---- the loader and the channel cache (canned answers) ---- */
    emotes_enter(NULL, NULL, 0);    /* forgets the channel, starts nothing */
    CHECK(!emote_find("KEKW", &f) && emote_find("Same", &f));
    hist_n = 0;
    LONG e0 = emitted, f0 = fetches;
    emotes_enter("1001", "Some_Chan", 1);
    wait_for(&emitted, e0 + 2);                     /* BTTV and 7TV channel answers (FFZ: 404) */
    Sleep(100);
    CHECK(emote_find("ChanB", &f) && emote_find("Chan7", &f) && !strcmp(f.url, "https://cdn.7tv.app/emote/C7/1x.png"));
    CHECK(hist_n == 1 && !strcmp(hist_login, "some_chan"));
    char set_id[32], user_id[32];
    emotes_7tv_ids(set_id, user_id);
    CHECK(!strcmp(set_id, "SET1") && !strcmp(user_id, "USR1"));
    CHECK(emotes_badge_url("subscriber", "0", url, sizeof url) && !strcmp(url, "c2"));
    CHECK(emotes_badge_url("vip", "1", url, sizeof url) && !strcmp(url, "g2"));
    LONG per_enter = fetches - f0;
    CHECK(per_enter >= 4);                          /* history + 3 channel providers (+ failed globals) */
    /* the same channel again (opened once more, another text size): only the history is loaded, the lists stay */
    f0 = fetches;
    hist_n = 0;
    emotes_enter("1001", "Some_Chan", 1);
    CHECK(emote_find("ChanB", &f) && emote_find("Chan7", &f));
    wait_for(&hist_n, 1);
    Sleep(100);
    CHECK(fetches == f0 + 1 && hist_n == 1 && !strcmp(hist_login, "some_chan"));
    emotes_enter("1001", "Some_Chan", 0);           /* a recording of the channel: no history */
    Sleep(100);
    CHECK(fetches == f0 + 1);
    /* another channel, then back within 10 minutes: the providers come from the cache, the history is loaded again */
    emotes_enter("1002", "other", 0);
    Sleep(300);
    LONG h0 = helix_calls;
    f0 = fetches;
    e0 = emitted;
    emotes_enter("1001", "Some_Chan", 1);
    wait_for(&emitted, e0 + 2);
    Sleep(100);
    CHECK(emote_find("ChanB", &f) && emote_find("Chan7", &f));
    LONG cached_fetches = fetches - f0;
    CHECK(cached_fetches < per_enter);              /* BTTV and 7TV came from the cache */
    CHECK(helix_calls == h0);                       /* both badge sets fresh: global 1 h, channel cached */
    emotes_7tv_ids(set_id, user_id);
    CHECK(!strcmp(set_id, "SET1"));                 /* the cache keeps the 7TV ids too */
    /* after 10 minutes the entry is stale: loaded again */
    now += 11 * 60000LL;
    emotes_enter("1002", "other", 0);
    Sleep(300);
    f0 = fetches;
    e0 = emitted;
    emotes_enter("1001", "Some_Chan", 0);
    wait_for(&emitted, e0 + 2);
    Sleep(100);
    CHECK(fetches - f0 >= 3);
    /* the history URL: lower case login, hide_moderation_messages; an odd login loads none */
    emotes_enter("1003", "Bad-Login", 1);
    Sleep(300);
    emotes_enter("1004", "GoodLogin", 1);
    Sleep(300);
    CHECK(hist_n == 1);
    {
        /* the last history request seen */
        hist_n = 0;
        emotes_enter("1005", "x_y_z", 1);
        wait_for(&hist_n, 1);
        CHECK(hist_n == 1 && !strcmp(hist_login, "x_y_z"));
    }
    emotes_enter(NULL, NULL, 0);
    Sleep(300);

    /* requests: 5 s timeout; the BTTV list on disk refreshes in the background, the others ask
     * as visible; the three providers run side by side */
    {
        int prio = -1;
        long timeout = -1;
        EnterCriticalSection(&req_cs);
        n_seen = 0;
        LeaveCriticalSection(&req_cs);
        max_flight = 0;
        slow_ms = 150;
        e0 = emitted;
        emotes_enter("1010", "disk_chan", 1);
        wait_for(&emitted, e0 + 3);                 /* DiskB from disk, then BTTV and 7TV from the network */
        Sleep(400);
        slow_ms = 0;
        CHECK(seen_find("betterttv.net/3/cached/users/twitch/1010", &prio, &timeout));
        CHECK(prio == NETP_BACKGROUND && timeout == 5000);
        CHECK(seen_find("7tv.io/v3/users/twitch/1010", &prio, &timeout));
        CHECK(prio == NETP_VISIBLE && timeout == 5000);
        CHECK(seen_find("frankerfacez.com/v1/room/id/1010", &prio, &timeout));
        CHECK(prio == NETP_VISIBLE && timeout == 5000);
        CHECK(seen_find("recent-messages", &prio, &timeout));
        CHECK(prio == NETP_VISIBLE && timeout == 5000);
        CHECK(max_flight >= 3);                     /* 7TV, BTTV and FFZ (and the history) in flight together */
        CHECK(emote_find("ChanB", &f));             /* the network answer replaced the disk copy */
        emotes_enter(NULL, NULL, 0);
        Sleep(300);
    }

    free_lists(g);
    free_lists(c);
    printf("test_emotes: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
