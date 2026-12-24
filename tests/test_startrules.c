/* LINK: health.c */
/* The start path's decisions (startrules.c). */
#include "startrules.h"

#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

#define URL "https://usher/x.m3u8?token=%7B%22expires%22%3A1000500%2C%22a%22%3A1%7D"

static void kept(void)
{
    CHECK(sr_token_expires(URL) == 1000500 && sr_token_expires("https://x") == 0);
    /* 50 s for every start, the token's own deadline only for a quality change of the item that plays */
    CHECK(sr_token_usable(URL, 49999, 0, 1000000) && !sr_token_usable(URL, 50000, 0, 1000000));
    CHECK(sr_token_usable(URL, 50000, 1, 1000000));
    CHECK(sr_token_usable(URL, 50000, 1, 1000379) && !sr_token_usable(URL, 50000, 1, 1000380));
    CHECK(!sr_token_usable("https://x", 50000, 1, 1000000));
    /* a clip's URL: just issued whatever the clock says, then its deadline, without one ten minutes */
    CHECK(sr_clip_usable(URL, 89999, 9000000) && !sr_clip_usable(URL, 90000, 9000000));
    CHECK(sr_clip_usable(URL, 700000, 1000439) && !sr_clip_usable(URL, 90000, 1000440));
    CHECK(sr_clip_usable("https://x", 599999, 5) && !sr_clip_usable("https://x", 600000, 5));
    CHECK(sr_prepared_usable(60000, 0) && !sr_prepared_usable(60001, 0) && sr_prepared_usable(60001, 1));
    CHECK(sr_prefetch_holds(54999, 0) && !sr_prefetch_holds(55000, 0));
    CHECK(sr_prefetch_holds(599999, 1) && !sr_prefetch_holds(600000, 1));
}

static void refused(void)
{
    char s[80];
    CHECK(sr_refused_status("!http 403 geoblock") == 403 && sr_refused_status("https://x") == 0);
    sr_refusal_text("!http 403 geoblock", 403, s, sizeof s);
    CHECK(!strcmp(s, "master HTTP 403 geoblock"));
    sr_refusal_text("!http 500", 500, s, sizeof s);
    CHECK(!strcmp(s, "master HTTP 500"));
    CHECK(!strcmp(sr_token_failure(-2), "no network") && !strcmp(sr_token_failure(-1), "token refused"));
    CHECK(sr_master(0, 0) == SR_START && sr_master(404, 0) == SR_OFFLINE && sr_master(404, 1) == SR_OFFLINE);
    CHECK(sr_master(403, 0) == SR_NEW_TOKEN && sr_master(401, 1) == SR_REFUSED);
    CHECK(sr_master(503, 0) == SR_TRY_LATER && sr_master(400, 0) == SR_TRY_LATER);
}

static void failed(void)
{
    Retry r = { 0 };
    uint32_t since = 0;
    long wait;
    /* two retries, 2 s and 4 s, then the message */
    CHECK(sr_failed(0, -1, &since, &r, 100, &wait) == SR_RETRY && wait == 2000);
    CHECK(sr_failed(0, -1, &since, &r, 5000, &wait) == SR_RETRY && wait == 4000);
    CHECK(sr_failed(0, -1, &since, &r, 12000, &wait) == SR_GIVE_UP);
    /* final: none */
    r.attempts = 0;
    CHECK(sr_failed(1, 100, &since, &r, 100, &wait) == SR_GIVE_UP && r.attempts == 0 && since == 0);
    /* the picture waits on purpose: again each second without using a retry, for ten minutes */
    CHECK(sr_failed(0, 4999, &since, &r, 1000, &wait) == SR_HOLD && wait == 1000 && since == 1000 && r.attempts == 0);
    CHECK(sr_failed(0, 0, &since, &r, 600999, &wait) == SR_HOLD && since == 1000);
    CHECK(sr_failed(0, 0, &since, &r, 601000, &wait) == SR_RETRY && r.attempts == 1);
    since = 0;
    CHECK(sr_failed(0, 5000, &since, &r, 1000, &wait) == SR_RETRY && since == 0);
}

static void ahead(void)
{
    CHECK(!sr_neighbour_due(2999, 0, 9000) && sr_neighbour_due(3000, 0, 0));
    CHECK(!sr_neighbour_due(299, 1, 9000) && sr_neighbour_due(300, 1, 2000) && !sr_neighbour_due(300, 1, 1999));
    CHECK(sr_neighbour_due(300, 1, -1) && sr_neighbour_due(3000, 1, 0));
    CHECK(sr_second_cap(0) == 720 && sr_second_cap(1080) == 720 && sr_second_cap(480) == 480 && sr_second_cap(-1) == 720);
    CHECK(!sr_pause_lost(27999, 1) && sr_pause_lost(28000, 1) && !sr_pause_lost(23999, 0) && sr_pause_lost(24000, 0));
}

int main(void)
{
    kept();
    refused();
    failed();
    ahead();
    printf("test_startrules: %s\n", failures ? "failed" : "ok");
    return failures ? 1 : 0;
}
