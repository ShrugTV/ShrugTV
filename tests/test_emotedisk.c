/* LINK: fsutil.c fslist.c */
/*
 * Unit test of the animated emotes on disk (src/chat/emotedisk.c): the sheet and its times come
 * back as they were put, per URL and height; a cut, foreign or implausible file is no sheet and goes; over 32 MB the
 * longest unused go first; "clear" leaves nothing. The folder's name has letters outside ASCII, as a user name may
 * (src/base/fslist.c).
 */
#define SDL_MAIN_HANDLED
#include "emotedisk.h"
#include "fslist.h"
#include "fsutil.h"
#include "jobs.h"
#include "log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static char home[64], folder[96];
const char *app_data_dir(void) { return home; }
void io_submit(void (*fn)(void *ud), void *ud) { fn(ud); }
void log_write(int level, const char *tag, const char *fmt, ...) { (void)level; (void)tag; (void)fmt; }

/* surfaces whose rows are wider than their pixels, so a copy of the whole block would show */
SDL_Surface *SDL_CreateRGBSurfaceWithFormat(Uint32 flags, int w, int h, int depth, Uint32 format)
{
    (void)flags; (void)depth; (void)format;
    SDL_Surface *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->w = w;
    s->h = h;
    s->pitch = w * 4 + 16;
    s->pixels = calloc((size_t)h, (size_t)s->pitch);
    return s;
}
void SDL_FreeSurface(SDL_Surface *s)
{
    if (s) free(s->pixels);
    free(s);
}

/* files in the folder, their bytes, the last one's path; every file but "used" was last used at .aged */
static struct { int n; long long bytes, aged; char path[400]; } seen;
static void see(const char *name, const FsInfo *fi, void *ud)
{
    (void)ud;
    seen.n++;
    seen.bytes += fi->size;
    fs_join(seen.path, sizeof seen.path, folder, name);
    size_t len;
    char *c = seen.aged ? fs_read_all(seen.path, &len) : NULL;
    if (c && len > 40 && strcmp(c + 20, "https://x.test/used")) fs_set_mtime(seen.path, seen.aged);
    free(c);
}
static int listed(long long aged)
{
    memset(&seen, 0, sizeof seen);
    seen.aged = aged;
    fs_list(folder, see, NULL);
    return seen.n;
}

static SDL_Surface *sheet(int w, int h, Uint32 seed)
{
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    for (int y = 0; s && y < h; y++)
        for (int x = 0; x < w; x++) ((Uint32 *)((char *)s->pixels + y * s->pitch))[x] = seed + (Uint32)(y * w + x);
    return s;
}

static int fw, fh, cols, n, *ends;
static SDL_Surface *get(const char *url, int px, int max_tex)
{
    free(ends);
    ends = NULL;
    return emote_disk_get(url, px, max_tex, &fw, &fh, &cols, &n, &ends);
}

/* the one file with byte at (from the end when negative) replaced or cut there, then asked for: refused and gone */
static void broken(const char *url, const SDL_Surface *s, const int *t, long at, int value, const char *what)
{
    emote_disk_put(url, 48, s, 40, 48, 4, 7, t);
    CHECK(listed(0) == 1, "%s: not written", what);
    size_t len;
    char *d = fs_read_all(seen.path, &len);
    if (!d) return;
    if (at < 0) at += (long)len;
    if (value < 0) len = (size_t)at;
    else d[at] = (char)value;
    fs_write_atomic(seen.path, d, len);
    free(d);
    SDL_Surface *g = get(url, 48, 4096);
    CHECK(!g && listed(0) == 0, "%s was taken", what);
    if (g) SDL_FreeSurface(g);
}

int main(void)
{
    snprintf(home, sizeof home, "build/tmp/emotedisk_\xC3\xBC\xD0\x96_%lld", (long long)time(NULL));   /* u umlaut, Zhe */
    snprintf(folder, sizeof folder, "%s/anims", home);
    const char *url = "https://cdn.7tv.app/emote/01ABC/2x.gif";
    const int t[7] = { 40, 80, 120, 200, 240, 280, 400 };
    SDL_Surface *s = sheet(160, 96, 0x80102030u), *g;

    CHECK(!get(url, 48, 4096), "a sheet out of nothing");
    emote_disk_clear();                          /* before there is a folder: the next one is kept all the same */
    emote_disk_put(url, 48, s, 40, 48, 4, 7, t);
    g = get(url, 48, 4096);
    CHECK(g && g->w == 160 && g->h == 96 && fw == 40 && fh == 48 && cols == 4 && n == 7, "sizes");
    CHECK(g && ends && !memcmp(ends, t, sizeof t), "times");
    int same = g != NULL;
    for (int y = 0; same && y < 96; y++)
        same = !memcmp((char *)g->pixels + y * g->pitch, (char *)s->pixels + y * s->pitch, 160 * 4);
    CHECK(same, "pixels");
    if (g) SDL_FreeSurface(g);
    CHECK(!get(url, 56, 4096), "another height has its own sheet");
    CHECK(!get("https://cdn.7tv.app/emote/01ABD/2x.gif", 48, 4096), "another emote");

    /* not kept: no https, a URL that does not fit */
    char lng[260];
    memset(lng, 'a', sizeof lng);
    memcpy(lng, "https://", 8);
    lng[250] = 0;
    emote_disk_put("http://192.168.0.2/a.gif", 48, s, 40, 48, 4, 7, t);
    emote_disk_put(lng, 48, s, 40, 48, 4, 7, t);
    CHECK(listed(0) == 1, "kept what it must not");
    /* a renderer with smaller textures cannot use it */
    CHECK(!get(url, 48, 128), "larger than a texture may be");

    enum { HEAD = 20 + 200 };
    broken(url, s, t, 0, 'X', "a foreign file");
    broken(url, s, t, 100, -1, "a cut head");
    broken(url, s, t, HEAD + 7 * 4 + 1000, -1, "a cut picture");
    broken(url, s, t, 6, 200, "a wrong width");
    broken(url, s, t, 14, 0, "no columns");
    broken(url, s, t, 16, 200, "more frames than cells");
    broken(url, s, t, HEAD + 3, 0x7F, "a first frame of days");
    broken(url, s, t, 30, 'Z', "another emote's name");
    broken(url, s, t, -1, 0, "a file whose end was never written");

    /* 40 sheets of 1 MB: at most 32 MB stay, and the one used today outlives younger files */
    SDL_Surface *mb = sheet(512, 512, 7);
    const int t1[1] = { 100 };
    char u[80];
    long long now = (long long)time(NULL), most = 0;
    FsInfo fi = { 0, 0 };
    emote_disk_clear();
    emote_disk_put("https://x.test/used", 512, mb, 512, 512, 1, 1, t1);
    CHECK(listed(0) == 1 && fs_info(seen.path, &fi) == 0 && fi.size > 1 << 20, "first, %lld bytes", fi.size);
    CHECK(fi.mtime >= now - 5 && fi.mtime <= now + 60, "written %lld s ago", now - fi.mtime);
    CHECK(fs_set_mtime(seen.path, now - 9 * 86400) == 0 && fs_info(seen.path, &fi) == 0 && fi.mtime == now - 9 * 86400,
          "nine days back");
    g = get("https://x.test/used", 512, 4096);
    CHECK(g != NULL, "nine days old is still good");
    if (g) SDL_FreeSurface(g);
    CHECK(fs_info(seen.path, &fi) == 0 && fi.mtime >= now, "its use is not noted");
    for (int i = 0; i < 40; i++) {
        snprintf(u, sizeof u, "https://x.test/%d", i);
        emote_disk_put(u, 512, mb, 512, 512, 1, 1, t1);
        listed(now - 3 * 86400);                 /* everything so far but "used" was last used three days ago */
        if (seen.bytes > most) most = seen.bytes;
    }
    CHECK(most <= 32LL << 20 && seen.bytes > 20LL << 20, "most %lld KB, now %lld KB", most >> 10, seen.bytes >> 10);
    g = get("https://x.test/used", 512, 4096);
    CHECK(g != NULL, "the one used today went first");
    if (g) SDL_FreeSurface(g);

    emote_disk_clear();
    CHECK(listed(0) == 0, "clear leaves files");
    emote_disk_put(url, 48, s, 40, 48, 4, 7, t);
    CHECK(listed(0) == 1, "nothing is kept after a clear");
    emote_disk_clear();
    SDL_FreeSurface(s);
    SDL_FreeSurface(mb);
    free(ends);
    printf("test_emotedisk: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
