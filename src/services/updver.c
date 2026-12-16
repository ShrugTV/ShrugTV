/*
 * The pure parts of the update notice (P38): the version compare and the apps.json reader, apart
 * from update.c so tests/test_updver.c links them alone.
 */
#include "update.h"

#include "sj.h"

#include <ctype.h>
#include <stdio.h>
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
