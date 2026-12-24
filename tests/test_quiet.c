/* LINK: utf.c unicode_tables.c */
/* Unit test of P31's pure notice rules (src/services/quiet.c): QuietHoursTest and LiveCardGateTest of the Android app
 * (app/src/test/java/com/shrug/shrugtv/notification/QuietHoursTest.kt, ui/tv/player/LiveCardGateTest.kt), plus the
 * clamping of stored hours outside 0..23, the 120 s gate on a fake monotonic clock and "Only for these categories".
 * python tools/build.py test --pkg P31 --only test_quiet */
#define SDL_MAIN_HANDLED
#include "livecard.h"

#include <stdio.h>

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

int main(void)
{
    /* off is never quiet */
    CHECK(!quiet_is_quiet(0, 22, 7, 23));
    /* a window across midnight covers evening and early morning */
    CHECK(quiet_is_quiet(1, 22, 7, 23));
    CHECK(quiet_is_quiet(1, 22, 7, 3));
    CHECK(quiet_is_quiet(1, 22, 7, 22));
    CHECK(!quiet_is_quiet(1, 22, 7, 7));
    CHECK(!quiet_is_quiet(1, 22, 7, 15));
    /* a window inside one day */
    CHECK(quiet_is_quiet(1, 9, 17, 9));
    CHECK(!quiet_is_quiet(1, 9, 17, 17));
    CHECK(!quiet_is_quiet(1, 9, 17, 8));
    /* equal ends mean the whole day */
    CHECK(quiet_is_quiet(1, 5, 5, 12));
    CHECK(quiet_is_quiet(1, 0, 0, 0));
    /* coerceIn(0, 23): 30 -> 23, -4 -> 0 */
    CHECK(quiet_is_quiet(1, 30, 7, 23));
    CHECK(!quiet_is_quiet(1, 30, 7, 22));
    CHECK(quiet_is_quiet(1, -4, 6, 0));
    CHECK(quiet_is_quiet(1, 23, 23, 5));
    /* every hour of the default window 22..7 */
    int quiet_hours = 0;
    for (int h = 0; h < 24; h++) quiet_hours += quiet_is_quiet(1, 22, 7, h);
    CHECK(quiet_hours == 9);

    /* LiveCardGateTest */
    CHECK(livecard_gate(5000, 0, 7, 3, 0));             /* first card for another channel is shown */
    CHECK(!livecard_gate(5000, 0, 3, 3, 0));            /* not for the channel that is playing */
    CHECK(!livecard_gate(5000, 0, 0, 3, 0));            /* not without an id */
    CHECK(!livecard_gate(5000, 0, 7, 3, 1));            /* not while another card is up */
    CHECK(!livecard_gate(100000, 1000, 7, 3, 0));       /* at most one card per two minutes */
    CHECK(livecard_gate(121000, 1000, 7, 3, 0));
    /* the edge on a fake clock: 119 999 ms refused, 120 000 ms shown */
    long long last = 50000;
    CHECK(!livecard_gate(last + LIVECARD_GAP_MS - 1, last, 9, 0, 0));
    CHECK(livecard_gate(last + LIVECARD_GAP_MS, last, 9, 0, 0));
    CHECK(livecard_gate(5000, 0, 7, 0, 0));             /* nothing plays (id 0) */
    CHECK(LIVECARD_SHOW_MS == 10000 && NOTIFY_POLL_MS == 60000 && COMPANION_LINGER_MS == 120000);

    /* only for these categories: nothing written = every category */
    CHECK(category_wanted("", "Chess") && category_wanted(NULL, "Chess") && category_wanted(" , ;", "Chess"));
    CHECK(category_wanted("Minecraft, Dota 2", "Dota 2") && category_wanted("Minecraft, Dota 2", "Minecraft"));
    CHECK(!category_wanted("Minecraft, Dota 2", "Chess"));
    CHECK(category_wanted("dota", "Dota 2") && category_wanted("CHATTING", "Just Chatting"));
    CHECK(category_wanted("minecraft;chess", "Chess"));          /* the app's other lists use semicolons */
    CHECK(!category_wanted("art", "Smart Living"));              /* in the middle of a word */
    CHECK(category_wanted("art", "Makers: Art") && category_wanted("strike", "Counter-Strike"));
    CHECK(category_wanted("pokemon", "Pokemon Go") && category_wanted("\xC3\x9C" "bung", "\xC3\xBC" "bung"));
    CHECK(category_wanted("\xE5\xAF\x8C", "\xE8\xB1\xAA\xE5\xAF\x8C"));     /* no word gaps in Chinese */
    CHECK(!category_wanted("Chess", "") && !category_wanted("Chess", NULL));

    printf("test_quiet: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
