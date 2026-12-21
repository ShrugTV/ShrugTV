/* See portable.h. Pure string work, compiled everywhere (it is a few bytes); only the Windows app calls it. */
#include "portable.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* length of "<folder>\" of a full file path, 0 without a separator */
static size_t folder_len(const char *path)
{
    const char *a = strrchr(path, '\\'), *b = strrchr(path, '/');
    const char *s = a > b ? a : b;
    return s ? (size_t)(s - path) + 1 : 0;
}

static int beside(const char *exe, const char *name, char *out, size_t n)
{
    if (!exe || !out || !n) return -1;
    size_t k = folder_len(exe);
    if (!k) return -1;
    int w = snprintf(out, n, "%.*s%s", (int)k, exe, name);
    if (w < 0 || (size_t)w >= n) { out[0] = 0; return -1; }
    return 0;
}

int portable_data_dir(const char *exe, char *out, size_t n) { return beside(exe, "data\\", out, n); }

int portable_marker(const char *exe, char *out, size_t n) { return beside(exe, PORTABLE_MARKER, out, n); }

int portable_cache_dir(const char *data, char *out, size_t n)
{
    if (!data || !out || !n) return -1;
    int w = snprintf(out, n, "%scache\\", data);
    if (w < 0 || (size_t)w >= n) { out[0] = 0; return -1; }
    return 0;
}

void portable_instance_names(const char *data, char *mutex, size_t mn, char *cls, size_t cn)
{
    if (!data || !*data) {
        snprintf(mutex, mn, "Local\\ShrugTV.app");
        snprintf(cls, cn, "ShrugTV");
        return;
    }
    uint32_t h = 2166136261u;   /* FNV-1a of the folder, ASCII case folded, '/' as '\' */
    for (const unsigned char *p = (const unsigned char *)data; *p; p++) {
        unsigned c = *p == '/' ? '\\' : (*p >= 'A' && *p <= 'Z' ? *p + 32u : *p);
        h = (h ^ c) * 16777619u;
    }
    snprintf(mutex, mn, "Local\\ShrugTV.app.%08x", (unsigned)h);
    snprintf(cls, cn, "ShrugTV.%08x", (unsigned)h);
}
