/* LINK: fsutil.c fslist.c */
/*
 * Unit test of the picture files (src/gfx/imgdisk.c): what comes back is what was put, the age
 * per kind (avatars and box art 7 days, others 1 day), an old copy is there but not fresh, only https and at most 1 MB,
 * a JPEG cut short (written without an fsync) or an empty file counts as missing,
 * and the oldest files go when the folder is over its size. The folder's name has letters outside ASCII, as a user name
 * may (src/base/fslist.c).
 */
#include "imgdisk.h"
#include "fslist.h"
#include "fsutil.h"
#include "jobs.h"
#include "log.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static char home[64];
static int64_t shift_s;
const char *app_data_dir(void) { return home; }
unsigned now_ms(void) { return 0; }
int64_t wall_ms(void) { return ((int64_t)time(NULL) + shift_s) * 1000; }
void io_submit(void (*fn)(void *ud), void *ud) { fn(ud); }
void log_write(int level, const char *tag, const char *fmt, ...) { (void)level; (void)tag; (void)fmt; }

static int has(const char *url, size_t want, int *fresh)
{
    size_t n = 0;
    char *d = img_disk_get(url, &n, fresh);
    int ok = d && n == want;
    free(d);
    return ok;
}

/* the picture file that is n bytes long */
static struct { size_t want; char *out; size_t cap; const char *dir; } find;
static void see(const char *name, const FsInfo *fi, void *ud)
{
    (void)ud;
    if ((size_t)fi->size == find.want) fs_join(find.out, find.cap, find.dir, name);
}
static void find_file(char *out, size_t cap, size_t n)
{
    char dir[96];
    out[0] = 0;
    find.want = n;
    find.out = out;
    find.cap = cap;
    find.dir = fs_join(dir, sizeof dir, home, "images");
    CHECK(fs_list(dir, see, NULL) == 0);
    CHECK(out[0]);
}

int main(void)
{
    snprintf(home, sizeof home, "build/tmp/imgdisk_\xC3\xBC_%lld", (long long)time(NULL));
    const char *thumb = "https://x.test/cf_vods/a/thumb0-800x450.jpg";
    const char *avatar = "https://static-cdn.jtvnw.net/jtv_user_pictures/a-300x300.png";
    int fresh = 1;
    CHECK(!has(thumb, 5, &fresh) && !fresh);
    img_disk_put(thumb, "hello", 5);
    img_disk_put(avatar, "picture", 7);
    CHECK(has(thumb, 5, &fresh) && fresh);
    CHECK(has(avatar, 7, &fresh) && fresh);
    size_t n;
    char *d = img_disk_get(thumb, &n, &fresh);
    CHECK(d && !memcmp(d, "hello", 5));
    free(d);
    shift_s = 2 * 86400;
    CHECK(has(thumb, 5, &fresh) && !fresh);
    CHECK(has(avatar, 7, &fresh) && fresh);
    shift_s = 8 * 86400;
    CHECK(has(avatar, 7, &fresh) && !fresh);
    shift_s = -86400;                                  /* a clock set back: ask the server */
    CHECK(has(avatar, 7, &fresh) && !fresh);
    shift_s = 0;
    img_disk_put("http://192.168.0.2/a.png", "x", 1);
    CHECK(!has("http://192.168.0.2/a.png", 1, &fresh));
    /* a power cut left the file short: not shown, loaded again */
    const char jpeg[] = "\xFF\xD8 picture data \xFF\xD9";
    const char *cut = "https://x.test/cut.jpg";
    img_disk_put(cut, jpeg, sizeof jpeg - 1);
    CHECK(has(cut, sizeof jpeg - 1, &fresh) && fresh);
    img_disk_put(cut, jpeg, sizeof jpeg);                /* a byte after the end mark */
    CHECK(has(cut, sizeof jpeg, &fresh));
    char path[128];
    find_file(path, sizeof path, sizeof jpeg);
    CHECK(fs_write_cache(path, jpeg, 9) == 0 && !has(cut, 9, &fresh) && !fresh);
    CHECK(fs_write_cache(path, "", 0) == 0 && !has(cut, 0, &fresh));
    img_disk_put("https://x.test/half.jpg", jpeg, 9);    /* a download cut short is not kept either */
    CHECK(!has("https://x.test/half.jpg", 9, &fresh));
    /* write 101 trims: 50 files of 1 MB are over 48, the oldest go until 40 are left */
    size_t mb = 1u << 20;
    char *big = calloc(1, mb + 1), url[64];
    img_disk_put("https://x.test/too_big", big, mb + 1);
    CHECK(!has("https://x.test/too_big", mb + 1, &fresh));
    for (int i = 0; i < 97; i++) {
        snprintf(url, sizeof url, "https://x.test/big%d", i);
        img_disk_put(url, big, i < 50 ? mb : 10);
    }
    int left = 0;
    for (int i = 0; i < 50; i++) {
        snprintf(url, sizeof url, "https://x.test/big%d", i);
        left += has(url, mb, &fresh);
    }
    CHECK(left > 0 && left <= 40);
    /* shrink the files: the test leaves no 40 MB behind */
    for (int i = 0; i < 99; i++) {
        snprintf(url, sizeof url, "https://x.test/big%d", i);
        img_disk_put(url, "", 1);
    }
    free(big);
    printf("test_imgdisk: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
