/*
 * Unit test of the portable mode's path and name rules (src/sys/portable.c): data folder and
 * marker beside the exe (backslash, slash, a UTF-8 folder), the cache inside the data folder, no folder or no room
 * gives -1 and an empty string, the installed app keeps the names of 3.5.0, a portable folder gets its own mutex and
 * window class that ignore case and separators, and two folders never share them.
 */
#include "portable.h"

#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(void)
{
    char out[200], m1[64], c1[40], m2[64], c2[40];

    CHECK(portable_data_dir("C:\\Tools\\ShrugTV\\shrugtv.exe", out, sizeof out) == 0);
    CHECK(!strcmp(out, "C:\\Tools\\ShrugTV\\data\\"));
    CHECK(portable_marker("C:\\Tools\\ShrugTV\\shrugtv.exe", out, sizeof out) == 0);
    CHECK(!strcmp(out, "C:\\Tools\\ShrugTV\\portable.txt"));
    CHECK(portable_data_dir("E:/stick/ShrugTV/shrugtv.exe", out, sizeof out) == 0);
    CHECK(!strcmp(out, "E:/stick/ShrugTV/data\\"));
    CHECK(portable_data_dir("D:\\Gr\xc3\xbc\xc3\x9f\xe5\x90\x8d/x\\shrugtv.exe", out, sizeof out) == 0);   /* UTF-8 folder */
    CHECK(!strcmp(out, "D:\\Gr\xc3\xbc\xc3\x9f\xe5\x90\x8d/x\\data\\"));
    CHECK(portable_cache_dir("C:\\Tools\\ShrugTV\\data\\", out, sizeof out) == 0);
    CHECK(!strcmp(out, "C:\\Tools\\ShrugTV\\data\\cache\\"));

    /* no folder, no room, no input */
    CHECK(portable_data_dir("shrugtv.exe", out, sizeof out) == -1);
    char small[12];
    CHECK(portable_data_dir("C:\\Tools\\ShrugTV\\shrugtv.exe", small, sizeof small) == -1 && small[0] == 0);
    CHECK(portable_cache_dir("C:\\Tools\\ShrugTV\\data\\", small, sizeof small) == -1 && small[0] == 0);
    CHECK(portable_data_dir(NULL, out, sizeof out) == -1);

    /* installed app: the names of 3.5.0 */
    portable_instance_names(NULL, m1, sizeof m1, c1, sizeof c1);
    CHECK(!strcmp(m1, "Local\\ShrugTV.app") && !strcmp(c1, "ShrugTV"));
    portable_instance_names("", m1, sizeof m1, c1, sizeof c1);
    CHECK(!strcmp(m1, "Local\\ShrugTV.app") && !strcmp(c1, "ShrugTV"));

    /* portable: its own names, the same for one folder however it is spelt */
    portable_instance_names("C:\\Tools\\ShrugTV\\data\\", m1, sizeof m1, c1, sizeof c1);
    CHECK(!strncmp(m1, "Local\\ShrugTV.app.", 18) && strlen(m1) == 26);
    CHECK(!strncmp(c1, "ShrugTV.", 8) && strlen(c1) == 16);
    CHECK(strcmp(c1, "ShrugTV") != 0);
    portable_instance_names("c:/tools/shrugtv/DATA/", m2, sizeof m2, c2, sizeof c2);
    CHECK(!strcmp(m1, m2) && !strcmp(c1, c2));
    portable_instance_names("D:\\Other\\ShrugTV\\data\\", m2, sizeof m2, c2, sizeof c2);
    CHECK(strcmp(m1, m2) != 0 && strcmp(c1, c2) != 0);
    /* mutex and class carry the same hash */
    CHECK(!strcmp(m1 + 18, c1 + 8));

    if (fails) return 1;
    printf("test_portable: all checks passed\n");
    return 0;
}
