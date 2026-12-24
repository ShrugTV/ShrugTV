/* LINK: fsutil.c */
/* NEEDS-CONTRACT: app.h fsutil.h toast.h tr.h */
/*
 * Unit test of the hint after a failed save (src/services/savewarn.c) with real files: a full disk
 * and a data folder that takes nothing show it once per run; caches, the second copy and files elsewhere do not.
 */
#define SDL_MAIN_HANDLED
#include "app.h"
#include "fsutil.h"
#include "toast.h"
#include "tr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

int savewarn_init(void);
extern long long fs__room;

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static char dir[700];
const char *app_data_dir(void) { return dir; }
static int posts, hints;
void app_post(void (*fn)(void *), void *ud) { posts++; fn(ud); }
AppTimer app_timer(Uint32 ms, void (*fn)(void *), void *ud) { CHECK(ms > 0); fn(ud); return 1; }
const char *tr(StrId id) { (void)id; return "text"; }
void toast_hint(const char *text, int ms) { CHECK(!strcmp(text, "text") && ms >= 3500); hints++; }

static int save(const char *name, int cache)
{
    char p[900];
    fs_join(p, sizeof p, dir, name);
    return cache ? fs_write_cache(p, "0123456789", 10) : fs_write_atomic(p, "0123456789", 10);
}

int main(void)
{
    char base[600], p[900];
    snprintf(base, sizeof base, "%s/shrug_test_savewarn_%lu/", getenv("TEMP"), (unsigned long)GetCurrentProcessId());
    snprintf(dir, sizeof dir, "%sdata/", base);
    fs_mkdirs(dir);
    snprintf(p, sizeof p, "%scopy/", dir);
    fs_mkdirs(p);
    savewarn_init();
    CHECK(save("a.json", 0) == 0 && hints == 0);
    fs__room = 3;
    CHECK(save("img", 1) != 0 && hints == 0);
    CHECK(save("copy/a.json", 0) != 0 && hints == 0);
    snprintf(p, sizeof p, "%selsewhere.json", base);
    CHECK(fs_write_atomic(p, "0123456789", 10) != 0 && hints == 0);
    CHECK(save("a.json", 0) != 0 && hints == 1 && posts == 1);
    CHECK(save("b.json", 0) != 0 && hints == 1 && posts == 1);        /* once per run */
    fs__room = -1;
    snprintf(p, sizeof p, "%sa.json", dir);
    fs_remove(p);
    snprintf(p, sizeof p, "%scopy", dir);
    fs_remove(p);
    dir[strlen(dir) - 1] = 0;
    CHECK(fs_remove(dir) == 0);
    fs_remove(base);
    printf("test_savewarn: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
