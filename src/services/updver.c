/*
 * The pure parts of the update notice (P38): the version compare, the apps.json reader and the
 * reader of a release's checksum list, apart from update.c so tests/test_updver.c links them alone.
 */
#include "update.h"

#include "sj.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int upd_vercmp(const char *a, const char *b)
{
    a = a ? a : "";
    b = b ? b : "";
    for (int part = 0; part < 4; part++) {
        long x = 0, y = 0;
        while (isdigit((unsigned char)*a)) x = x * 10 + (*a++ - '0');
        while (isdigit((unsigned char)*b)) y = y * 10 + (*b++ - '0');
        if (x != y) return x < y ? -1 : 1;
        a = (*a == '.') ? a + 1 : "";        /* anything else ends the number ("-r2", "dev") */
        b = (*b == '.') ? b + 1 : "";
        if (!*a && !*b) break;
    }
    return 0;
}

int upd_parse_apps(const char *json, char *ver, size_t n)
{
    if (!ver || !n) return -1;
    ver[0] = 0;
    Sj *o = sj_parse(json ? json : "");
    Sj *p = sj_at(sj_get(o, "packages"), 0);
    const char *v = sj_str(sj_get(p, "manifest"), "version");
    if (!*v) v = sj_str(p, "version");
    int ok = *v && isdigit((unsigned char)*v) && strlen(v) < n;
    if (ok) snprintf(ver, n, "%s", v);
    sj_free(o);
    return ok ? 0 : -1;
}

static int hex_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

int upd_sums_find(const char *sums, const char *name, unsigned char sha[32])
{
    size_t k = strlen(name);
    for (const char *p = sums ? sums : ""; *p;) {
        size_t n = strcspn(p, "\r\n");
        if (k && n == 66 + k && p[64] == ' ' && (p[65] == ' ' || p[65] == '*') && !memcmp(p + 66, name, k)) {
            int bad = 0;
            for (int i = 0; i < 32; i++) {
                int hi = hex_digit(p[2 * i]), lo = hex_digit(p[2 * i + 1]);
                bad |= hi < 0 || lo < 0;
                sha[i] = (unsigned char)((hi & 15) << 4 | (lo & 15));
            }
            return bad ? -1 : 0;
        }
        p += n;
        p += strspn(p, "\r\n");
    }
    return -1;
}

long upd_comment_size(const char *comment, const char *name)
{
    size_t k = strlen(name);
    for (const char *p = comment; k && p && *p; p = strchr(p, ' ')) {
        p += strspn(p, " ");
        if (!strncmp(p, name, k) && p[k] == '=') {
            long v = strtol(p + k + 1, NULL, 10);
            return v > 0 ? v : 0;
        }
    }
    return 0;
}
