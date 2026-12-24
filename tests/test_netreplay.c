/* NEEDS-CONTRACT: net.h */
/* Tests for the net record/replay of the PC build (src/sys/netreplay.c): python tools/build.py test */
#include "net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

int netreplay_real_requests(void);   /* netreplay.c */

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    static char buf[65536];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = 0;
    fclose(f);
    return buf;
}

int main(void)
{
    char dir[MAX_PATH];
    GetTempPathA(sizeof dir, dir);
    snprintf(dir + strlen(dir), sizeof dir - strlen(dir), "shrug_netreplay_%lu", (unsigned long)GetCurrentProcessId());

    /* off until switched on: nothing answered, nothing stored */
    Buf b = { 0 };
    NetOpts get = { NETP_VISIBLE, 0, NULL, NULL, NULL, 0 };
    CHECK(!net_replaying());
    CHECK(netreplay_lookup("https://api.example.test/x", &get, &b) == 0);

    /* record: secrets in the query never reach the disk, secrets and addresses in answers are replaced */
    net_set_replay(dir, 1);
    CHECK(!net_replaying());
    const char *url = "https://usher.example.test/api/channel/hls/a.m3u8?sig=abcdef0123&token=%7B%22user_ip%22%7D&p=7";
    const char *answer = "{\"access_token\":\"abcdefghijklmnop\",\"user_ip\":\"203.0.113.77\",\"v\":\"1.2.3\"}";
    Buf in = { (char *)answer, strlen(answer), 200 };
    netreplay_store(url, &get, &in);
    NetOpts post = { NETP_PLAY, 0, NULL, "{\"query\":\"q\"}", NULL, 0 };
    Buf in2 = { "{\"data\":1}", 10, 200 };
    netreplay_store("https://gql.example.test/gql", &post, &in2);
    Buf none = { NULL, 0, 0 };
    netreplay_store("https://api.example.test/failed", &get, &none);   /* no answer: not recorded */

    char idx[MAX_PATH + 32];
    snprintf(idx, sizeof idx, "%s/index.tsv", dir);
    const char *text = slurp(idx);
    CHECK(text != NULL);
    CHECK(text && strstr(text, "sig=REDACTED&token=REDACTED&p=7"));
    CHECK(text && !strstr(text, "abcdef0123"));
    CHECK(text && !strstr(text, "failed"));

    /* replay: the same answer, redacted; the POST body is part of the key */
    net_set_replay(dir, 0);
    CHECK(net_replaying());
    memset(&b, 0, sizeof b);
    CHECK(netreplay_lookup(url, &get, &b) == 1);
    CHECK(b.status == 200);
    CHECK(b.data && !strcmp(b.data, "{\"access_token\":\"REDACTED\",\"user_ip\":\"0.0.0.0\",\"v\":\"1.2.3\"}"));
    free(b.data);
    b.data = NULL;
    /* other secret values still find the recording */
    CHECK(netreplay_lookup("https://usher.example.test/api/channel/hls/a.m3u8?sig=zzz&token=yyy&p=7", &get, &b) == 1);
    CHECK(b.status == 200);
    free(b.data);
    b.data = NULL;
    /* so does another random digit in "&p=" of the usher address */
    CHECK(netreplay_lookup("https://usher.example.test/api/channel/hls/a.m3u8?sig=zzz&token=yyy&p=2", &get, &b) == 1);
    CHECK(b.status == 200);
    free(b.data);
    b.data = NULL;
    CHECK(netreplay_lookup("https://gql.example.test/gql", &post, &b) == 1 && b.status == 200 && b.len == 10);
    free(b.data);
    b.data = NULL;
    NetOpts post2 = { NETP_PLAY, 0, NULL, "{\"query\":\"other\"}", NULL, 0 };
    CHECK(netreplay_lookup("https://gql.example.test/gql", &post2, &b) == 1 && b.status == 0);   /* miss */
    free(b.data);
    b.data = NULL;
    /* default.tsv answers by the start of the key, a recorded answer stays */
    char def[MAX_PATH * 2];
    snprintf(def, sizeof def, "%s/default.tsv", dir);
    FILE *df = fopen(def, "wb");
    CHECK(df != NULL);
    if (df) {
        fputs("200\tGET https://clips.example.test/?c=\t[]\n204\tPOST https://gql.example.test/\t{}\r\n", df);
        fclose(df);
    }
    CHECK(netreplay_lookup("https://clips.example.test/?c=5", &get, &b) == 1 && b.status == 200 && !strcmp(b.data, "[]"));
    free(b.data);
    b.data = NULL;
    CHECK(netreplay_lookup("https://gql.example.test/gql", &post2, &b) == 1 && b.status == 204 && !strcmp(b.data, "{}"));
    free(b.data);
    b.data = NULL;
    CHECK(netreplay_lookup("https://gql.example.test/gql", &post, &b) == 1 && b.status == 200 && b.len == 10);
    free(b.data);
    b.data = NULL;

    net_set_replay(NULL, 0);
    CHECK(!net_replaying());

    /* an offline script (build.py drive): a request outside a replay is refused and counted, recording still works */
    CHECK(netreplay_real_requests() == 0);
    putenv("SHRUG_NET_OFFLINE=1");
    CHECK(netreplay_lookup(url, &get, &b) == 1 && b.status == 0 && b.data && !b.len);
    free(b.data);
    b.data = NULL;
    CHECK(netreplay_real_requests() == 1);
    net_set_replay(dir, 1);
    CHECK(netreplay_lookup(url, &get, &b) == 0);
    net_set_replay(dir, 0);
    CHECK(netreplay_lookup(url, &get, &b) == 1 && b.status == 200);
    free(b.data);
    b.data = NULL;
    CHECK(netreplay_real_requests() == 1);
    net_set_replay(NULL, 0);
    putenv("SHRUG_NET_OFFLINE=0");
    CHECK(netreplay_lookup(url, &get, &b) == 0);

    /* clean up */
    char pat[MAX_PATH + 8], path[MAX_PATH * 2];
    snprintf(pat, sizeof pat, "%s/*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            snprintf(path, sizeof path, "%s/%s", dir, fd.cFileName);
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileA(path);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir);

    printf("test_netreplay: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
