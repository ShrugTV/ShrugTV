/* LINK: fsutil.c */
/* The diagnostic log never gets secrets or what a user typed: every call of the area log
 * (LOGA, LOGAD, LOGAI, LOGAT, log_area, LOG_MEDIA_CALL) in src/ is read up to its closing parenthesis, and its
 * arguments must not name a token, OAuth, password, secret, cookie, authorization header, bearer or a text field's
 * content. The redaction of log.c still runs on every line; this keeps such values from being passed at all.
 * python tools/build.py test (runs in the tree: cwd = the tree's root) */
#include "fsutil.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

static int failures, calls;

/* a trailing '$' means the name must end there ("->text" but not "->text_bytes"); a leading '^' that it starts a word */
static const char *const BANNED[] = {
    "token", "oauth", "passw", "secret", "cookie", "authoriz", "bearer", "utf8", "text.text", "->text$", ".text$",
    "client_id", "^sid$", NULL,
};

static int ident(char c) { return isalnum((unsigned char)c) || c == '_'; }

/* the first match of pattern b in arg, with the '^' / '$' rules */
static const char *find_banned(const char *arg, const char *b)
{
    int start = b[0] == '^';
    char word[32];
    snprintf(word, sizeof word, "%s", b + start);
    size_t n = strlen(word);
    int end = n && word[n - 1] == '$';
    if (end) word[--n] = 0;
    for (const char *h = strstr(arg, word); h; h = strstr(h + 1, word)) {
        if (start && h > arg && ident(h[-1])) continue;
        if (end && ident(h[n])) continue;
        return h;
    }
    return NULL;
}

/* the call's text from the opening parenthesis to the matching closing one, strings included */
static size_t call_end(const char *s)
{
    int depth = 0;
    for (size_t i = 0; s[i]; i++) {
        if (s[i] == '"' || s[i] == '\'') {
            char q = s[i];
            for (i++; s[i] && s[i] != q; i++)
                if (s[i] == '\\' && s[i + 1]) i++;
            if (!s[i]) return i;
            continue;
        }
        if (s[i] == '(') depth++;
        else if (s[i] == ')' && --depth == 0) return i + 1;
    }
    return strlen(s);
}

static int word_start(const char *base, const char *p) { return p == base || !(isalnum((unsigned char)p[-1]) || p[-1] == '_'); }

static void check_file(const char *path)
{
    static const char *const NAMES[] = { "LOGA(", "LOGAD(", "LOGAI(", "LOGAT(", "log_area(", "LOG_MEDIA_CALL(", NULL };
    char *s = fs_read_all(path, NULL);
    if (!s) return;
    for (int k = 0; NAMES[k]; k++) {
        for (const char *p = strstr(s, NAMES[k]); p; p = strstr(p + 1, NAMES[k])) {
            if (!word_start(s, p)) continue;
            /* skip the definitions: "#define LOGA(" and "void log_area(" */
            const char *line = p;
            while (line > s && line[-1] != '\n') line--;
            if (!strncmp(line, "#define", 7) || strstr(line, "void log_area(") == line) continue;
            const char *open = p + strlen(NAMES[k]) - 1;
            size_t n = call_end(open);
            char *arg = malloc(n + 1);
            if (!arg) continue;
            for (size_t i = 0; i < n; i++) arg[i] = (char)tolower((unsigned char)open[i]);
            arg[n] = 0;
            calls++;
            for (int b = 0; BANNED[b]; b++) {
                if (find_banned(arg, BANNED[b])) {
                    int lineno = 1;
                    for (const char *q = s; q < p; q++) lineno += *q == '\n';
                    printf("FAIL %s:%d: a log call names \"%s\": %.*s\n", path, lineno, BANNED[b], (int)(n > 160 ? 160 : n), open);
                    failures++;
                }
            }
            free(arg);
        }
    }
    free(s);
}

static int is_c(const char *name)
{
    size_t n = strlen(name);
    return (n > 2 && !strcmp(name + n - 2, ".c")) || (n > 2 && !strcmp(name + n - 2, ".h"));
}

static void walk(const char *dir)
{
#ifdef _WIN32
    char pat[600];
    snprintf(pat, sizeof pat, "%s/*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.') continue;
        char p[600];
        snprintf(p, sizeof p, "%s/%s", dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) walk(p);
        else if (is_c(fd.cFileName)) check_file(p);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[600];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) walk(p);
        else if (is_c(e->d_name)) check_file(p);
    }
    closedir(d);
#endif
}

int main(void)
{
    walk("src");
    if (calls < 20) {   /* the scan found the calls at all (cwd = the tree) */
        printf("FAIL only %d log calls found under src/\n", calls);
        failures++;
    }
    printf("test_logscan: %s (%d calls)\n", failures ? "FAILED" : "ok", calls);
    return failures != 0;
}
