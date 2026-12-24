/*
 * The privacy texts name every fixed host the app talks to, and none it does not. Up to 3.8.0 they
 * named two chat servers of the old Kotlin app, but neither the real one nor the servers of the live video.
 * Compared: the string literals of src/ and android/java with PRIVACY.md, and PRIVACY.md with the app's privacy page in
 * its twelve languages. A new host therefore needs a word in all of them (or in a list below, with the reason).
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failed;
#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; printf("FAILED line %d: ", __LINE__); printf(__VA_ARGS__); \
    puts(""); } } while (0)

enum { MAX = 64 };
typedef struct { char host[MAX][80]; int n; } Hosts;

/* In the source, but nothing is asked there: an address behind a QR code or in the browser, and a request header */
static const char *const NOT_ASKED[] = { "www.twitch.tv", "player.twitch.tv", NULL };
/* In the texts, but not in the source: the link to Twitch's own text, and hosts that answers of the others name */
static const char *const FROM_ANSWERS[] = { "twitch.tv", "ttvnw.net", "cloudfront.net", "clips-media-assets2.twitch.tv",
    "cdn.7tv.app", "cdn.frankerfacez.com", "release-assets.githubusercontent.com", NULL };
/* the proxies of the private edition, which its settings page explains; the public one has no such file */
static const char *const SKIP_FILES[] = { "proxy.c", "proxy.h", NULL };

static int in_list(const char *const *l, const char *s)
{
    for (; *l; l++)
        if (!strcmp(*l, s)) return 1;
    return 0;
}

static int has(const Hosts *h, const char *s)
{
    for (int i = 0; i < h->n; i++)
        if (!strcmp(h->host[i], s)) return 1;
    return 0;
}

static int host_char(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.'; }

/* The host names in s[0..n). literal: only at its start or behind a slash ("https://host/..."), as an address stands */
static void find_hosts(const char *s, size_t n, int literal, Hosts *out)
{
    static const char *const ENDS[] = { "tv", "net", "com", "io", "app", "de", "org", NULL };
    for (size_t i = 0; i < n; i++) {
        size_t e = i;
        while (e < n && host_char((unsigned char)s[e])) e++;
        size_t len = e - i;
        while (len && s[i + len - 1] == '.') len--;
        char h[80];
        if (len && len < sizeof h && (!literal || !i || s[i - 1] == '/')) {
            memcpy(h, s + i, len);
            h[len] = 0;
            const char *dot = strrchr(h, '.');
            if (dot && in_list(ENDS, dot + 1) && !has(out, h) && out->n < MAX) strcpy(out->host[out->n++], h);
        }
        i = e;
    }
}

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *s = malloc((size_t)n + 1);
    if (s) s[fread(s, 1, (size_t)n, f)] = 0;
    fclose(f);
    return s;
}

/* The string literals of a C or Java file, without its comments */
static void source(const char *path, Hosts *out)
{
    char *s = slurp(path);
    for (char *p = s; p && *p; p++) {
        if (p[0] == '/' && p[1] == '/') p += strcspn(p, "\n") - 1;
        else if (p[0] == '/' && p[1] == '*') {
            p = strstr(p, "*/");
            if (!p) break;
            p++;
        } else if (*p == '"' || *p == '\'') {
            char q = *p, *b = ++p;
            while (*p && *p != q) p += *p == '\\' && p[1] ? 2 : 1;
            if (q == '"') find_hosts(b, (size_t)(p - b), 1, out);
            if (!*p) break;
        }
    }
    free(s);
}

static void walk(const char *dir, Hosts *out)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        const char *dot = strrchr(e->d_name, '.');
        char p[400];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (!dot) walk(p, out);
        else if (!strncmp(e->d_name, "dev_", 4) || in_list(SKIP_FILES, e->d_name)) continue;       /* dev_: test words */
        else if (!strcmp(dot, ".c") || !strcmp(dot, ".h") || !strcmp(dot, ".java")) source(p, out);
    }
    if (d) closedir(d);
}

/* The hosts of the app's own page in one language; the three paragraphs lie in either of two files */
static void page(const char *lang, Hosts *out)
{
    static const char *const FILES[] = { "strings_info.xml", "strings.xml" }, *const NAMES[] = {
        "\"info_privacy_twitch\">", "\"info_privacy_emotes\">", "\"info_privacy_optional\">" };
    int found = 0;
    for (int f = 0; f < 2; f++) {
        char p[200];
        snprintf(p, sizeof p, "tools/android_ref/app/src/main/res/values%s/%s", lang, FILES[f]);
        char *s = slurp(p);
        for (int k = 0; s && k < 3; k++) {
            const char *a = strstr(s, NAMES[k]), *b = a ? strstr(a, "</string>") : NULL;
            if (!b) continue;
            find_hosts(a, (size_t)(b - a), 0, out);
            found++;
        }
        free(s);
    }
    CHECK(found == 3, "values%s: %d of 3 paragraphs", lang, found);
}

int main(void)
{
    static const char *const LANGS[] = { "", "-de", "-es", "-fr", "-it", "-ja", "-ko", "-pl", "-pt", "-ru", "-tr", "-zh" };
    Hosts code = { .n = 0 }, text = { .n = 0 };
    walk("src", &code);
    walk("android/java", &code);
    CHECK(has(&code, "id.twitch.tv") && has(&code, "irc.chat.twitch.tv") && has(&code, "github.com") && code.n > 12,
          "the search in the source finds too little: %d hosts", code.n);
    char *md = slurp("publish/files/PRIVACY.md");
    if (!md) md = slurp("PRIVACY.md");         /* the exported tree */
    CHECK(md != NULL, "no PRIVACY.md");
    if (md) find_hosts(md, strlen(md), 0, &text);
    for (int i = 0; i < code.n; i++)
        CHECK(has(&text, code.host[i]) || in_list(NOT_ASKED, code.host[i]), "%s is in the source, but not in PRIVACY.md",
              code.host[i]);
    for (int i = 0; i < text.n; i++)
        CHECK(has(&code, text.host[i]) || in_list(FROM_ANSWERS, text.host[i]),
              "%s is in PRIVACY.md, but nothing in the source uses it", text.host[i]);
    for (int l = 0; l < 12; l++) {
        Hosts app = { .n = 0 };
        page(LANGS[l], &app);
        for (int i = 0; i < text.n; i++)
            CHECK(has(&app, text.host[i]), "values%s: the privacy page does not name %s", LANGS[l], text.host[i]);
        for (int i = 0; i < app.n; i++)
            CHECK(has(&text, app.host[i]), "values%s: %s is not in PRIVACY.md", LANGS[l], app.host[i]);
    }
    free(md);
    printf("test_privacy: %d checks, %d failed, %d hosts in the source, %d in the texts\n", checks, failed, code.n, text.n);
    return failed != 0;
}
