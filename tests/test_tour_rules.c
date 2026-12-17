/* Unit test of the tour's pure rules (src/screens/tour/tour_rules.c): version compare, the
 * start decision from priv/tour.json, the marker text and the first sentence of a changelog bullet.
 * python tools/build.py test --pkg P29 --only test_tour_rules */
#define SDL_MAIN_HANDLED
#include "tour_int.h"

#include <stdio.h>
#include <string.h>

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static const char *first(const char *in)
{
    static char out[256];
    tour_first_sentence(in, out, sizeof out);
    return out;
}

int main(void)
{
    /* compare number by number */
    CHECK(tour_vercmp("3.10.0", "3.9.9") > 0);
    CHECK(tour_vercmp("3.2.0", "3.2.0") == 0);
    CHECK(tour_vercmp("3.2", "3.2.0") == 0);
    CHECK(tour_vercmp("3.0.0-r2", "3.0.0") == 0);
    CHECK(tour_vercmp(NULL, "0.0.1") < 0);
    CHECK(tour_vercmp("4.0.0", "3.99.99") > 0);

    /* minor/major steps only */
    CHECK(tour_minor_newer("3.2.0", "3.1.4"));
    CHECK(tour_minor_newer("4.0.0", "3.9.9"));
    CHECK(!tour_minor_newer("3.1.5", "3.1.4"));
    CHECK(!tour_minor_newer("3.1.0", "3.2.0"));
    CHECK(!tour_minor_newer("3.2.0", "3.2.0"));

    char seen[32], tv[32];
    /* no file, a broken file, an empty marker: the tour */
    CHECK(tour_decide(NULL, "3.2.0", seen, tv, sizeof seen) == TD_TOUR);
    CHECK(tour_decide("{oops", "3.2.0", seen, tv, sizeof seen) == TD_TOUR);
    CHECK(tour_decide("{}", "3.2.0", seen, tv, sizeof seen) == TD_TOUR);
    /* the same version: nothing */
    CHECK(tour_decide("{\"tour\":\"3.2.0\",\"seen\":\"3.2.0\"}", "3.2.0", seen, tv, sizeof seen) == TD_NOTHING);
    CHECK(!strcmp(seen, "3.2.0") && !strcmp(tv, "3.2.0"));
    /* a patch: only the marker */
    CHECK(tour_decide("{\"tour\":\"3.2.0\",\"seen\":\"3.2.0\"}", "3.2.1", seen, tv, sizeof seen) == TD_QUIET);
    /* a downgrade: only the marker */
    CHECK(tour_decide("{\"tour\":\"3.2.0\",\"seen\":\"3.3.0\"}", "3.2.0", seen, tv, sizeof seen) == TD_QUIET);
    /* minor and major: the news card */
    CHECK(tour_decide("{\"tour\":\"3.2.0\",\"seen\":\"3.2.4\"}", "3.3.0", seen, tv, sizeof seen) == TD_NEWS);
    CHECK(!strcmp(seen, "3.2.4"));
    CHECK(tour_decide("{\"tour\":\"3.2.0\",\"seen\":\"3.9.0\"}", "4.0.0", seen, tv, sizeof seen) == TD_NEWS);
    /* a tour seen but no version: the marker follows quietly */
    CHECK(tour_decide("{\"tour\":\"3.2.0\"}", "3.3.0", seen, tv, sizeof seen) == TD_QUIET);

    /* the marker text, cleaned */
    char m[128];
    tour_marker("3.2.0", "3.3.0", m, sizeof m);
    CHECK(!strcmp(m, "{\"tour\":\"3.2.0\",\"seen\":\"3.3.0\"}"));
    tour_marker("3.2\"x", NULL, m, sizeof m);
    CHECK(!strcmp(m, "{\"tour\":\"3.2x\",\"seen\":\"\"}"));
    CHECK(tour_decide(m, "3.2.0", seen, tv, sizeof seen) == TD_QUIET);

    /* first sentences */
    CHECK(!strcmp(first("One. Two."), "One."));
    CHECK(!strcmp(first("No end"), "No end"));
    CHECK(!strcmp(first("**Mini player**: **Back** asks. OK keeps it."), "**Mini player**: **Back** asks."));
    CHECK(!strcmp(first("**Bold. still bold** rest."), "**Bold.**"));
    CHECK(!strcmp(first("Use `a. b` now. Later."), "Use `a.`"));
    CHECK(!strcmp(first("Grid (icon. below) here. Next."), "Grid (icon. below) here."));
    CHECK(!strcmp(first("Version 3.1 is here! Yes."), "Version 3.1 is here!"));
    CHECK(!strcmp(first("e.g. this works. End."), "e.g. this works."));
    CHECK(!strcmp(first(""), ""));
    char small[8];
    tour_first_sentence("**abcdefgh**", small, sizeof small);
    CHECK(strlen(small) < sizeof small);

    printf("test_tour_rules: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
