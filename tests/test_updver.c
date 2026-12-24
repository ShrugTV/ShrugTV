/* Unit test of the update notice's pure parts (src/services/updver.c): the version compare and the
 * reader of the release's apps.json (the shape tools/publish.py packages writes).
 * python tools/build.py test --pkg P38 --only test_updver */
#define SDL_MAIN_HANDLED
#include "update.h"

#include <stdio.h>
#include <string.h>

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

int main(void)
{
    /* number by number, not as text */
    CHECK(upd_vercmp("3.10.0", "3.9.9") > 0);
    CHECK(upd_vercmp("3.1.0", "3.1.0") == 0);
    CHECK(upd_vercmp("3.1.0", "3.2.0") < 0);
    CHECK(upd_vercmp("4.0.0", "3.99.99") > 0);
    /* missing parts count 0, a suffix ends the number */
    CHECK(upd_vercmp("3.1", "3.1.0") == 0);
    CHECK(upd_vercmp("3.0.0-r2", "3.0.0") == 0);
    CHECK(upd_vercmp("3.0.1", "3.0.0-r2") > 0);
    /* the PC build's "dev" and empty input are 0.0.0 */
    CHECK(upd_vercmp("3.1.0", "dev") > 0);
    CHECK(upd_vercmp("", NULL) == 0);
    /* a lower major is older whatever follows */
    CHECK(upd_vercmp("3.1.0", "1.0.0") > 0);

    char v[32];
    const char *apps =
        "{\"paging\":{\"page\":1,\"count\":1,\"maxPage\":1,\"itemsAvailable\":1},\"packages\":[{\"id\":"
        "\"com.shrug.shrugtv.webos\",\"title\":\"ShrugTV\",\"manifestUrl\":\"https://github.com/ShrugTV/ShrugTV/releases/"
        "download/v3.2.0/com.shrug.shrugtv.webos.manifest.json\",\"manifest\":{\"id\":\"com.shrug.shrugtv.webos\","
        "\"version\":\"3.2.0\",\"type\":\"native\",\"ipkUrl\":\"https://github.com/ShrugTV/ShrugTV/releases/download/"
        "v3.2.0/com.shrug.shrugtv.webos_3.2.0_arm.ipk\",\"ipkHash\":{\"sha256\":\"00\"},\"ipkSize\":1}}]}";
    CHECK(upd_parse_apps(apps, v, sizeof v) == 0 && !strcmp(v, "3.2.0"));
    /* the package's own version when the manifest has none */
    CHECK(upd_parse_apps("{\"packages\":[{\"version\":\"3.3.1\"}]}", v, sizeof v) == 0 && !strcmp(v, "3.3.1"));
    /* broken or unexpected answers: no version (an HTML error page, an empty list, a non-numeric version) */
    CHECK(upd_parse_apps("<html>Not Found</html>", v, sizeof v) != 0 && !v[0]);
    CHECK(upd_parse_apps("{\"packages\":[]}", v, sizeof v) != 0);
    CHECK(upd_parse_apps("{\"packages\":[{\"manifest\":{\"version\":\"latest\"}}]}", v, sizeof v) != 0);
    CHECK(upd_parse_apps(NULL, v, sizeof v) != 0);
    /* too long for the buffer: refused, not cut */
    char small[4];
    CHECK(upd_parse_apps(apps, small, sizeof small) != 0);

    /* the checksum list of a release: the line of exactly that file */
    unsigned char sha[32];
    const char *sums = "00000000000000000000000000000000000000000000000000000000000000aa  shrugtv-3.9.0.apk\n"
                       "1F000000000000000000000000000000000000000000000000000000000000bb *shrugtv-setup-3.9.0.exe\r\n"
                       "00000000000000000000000000000000000000000000000000000000000000cc  shrugtv.apk";
    CHECK(upd_sums_find(sums, "shrugtv-3.9.0.apk", sha) == 0 && !sha[0] && sha[31] == 0xaa);
    CHECK(upd_sums_find(sums, "shrugtv-setup-3.9.0.exe", sha) == 0 && sha[0] == 0x1f && sha[31] == 0xbb);
    CHECK(upd_sums_find(sums, "shrugtv.apk", sha) == 0 && sha[31] == 0xcc);
    CHECK(upd_sums_find(sums, "shrugtv-3.10.0.apk", sha) != 0);         /* an older list names no newer version */
    CHECK(upd_sums_find(sums, "apk", sha) != 0 && upd_sums_find(sums, "", sha) != 0 && upd_sums_find(NULL, "a", sha) != 0);
    CHECK(upd_sums_find("zz000000000000000000000000000000000000000000000000000000000000aa  a", "a", sha) != 0);
    CHECK(upd_sums_find("0000aa  a", "a", sha) != 0);
    /* the sizes in its signed comment */
    const char *c = "ShrugTV 3.9.0 shrugtv-setup-3.9.0.exe=46204827 shrugtv-3.9.0.apk=16279412";
    CHECK(upd_comment_size(c, "shrugtv-setup-3.9.0.exe") == 46204827 && upd_comment_size(c, "shrugtv-3.9.0.apk") == 16279412);
    CHECK(upd_comment_size(c, "3.9.0.apk") == 0 && upd_comment_size(c, "") == 0 && upd_comment_size("", "a") == 0);
    CHECK(upd_comment_size("a=-5", "a") == 0 && upd_comment_size("a=x", "a") == 0);

    printf("test_updver: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
