/* Package-local header of the tour and the "What's new" card (P29). Not a contract: only the
 * files of src/screens/tour include it. The pure rules (tour_rules.c) are unit-tested by tests/test_tour_rules.c. */
#ifndef SHRUG_TOUR_INT_H
#define SHRUG_TOUR_INT_H

#include "types.h"

#include <stddef.h>

/* the private marker file priv/tour.json: {"tour":"<version the tour was shown in>","seen":"<last version started>"} */
#define TOUR_PRIV "tour"

typedef enum {
    TD_NOTHING,          /* same version as last time */
    TD_TOUR,             /* no marker: the first start (or the first start of a version with the tour) */
    TD_NEWS,             /* a new minor or major version: the "What's new" card */
    TD_QUIET             /* a patch (or a downgrade): only the marker follows */
} TourDecision;

/* Compares two versions number by number ("3.10.0" > "3.9.9"); a part ends at its first non-digit, a missing part is 0,
 * NULL or text without digits is 0.0.0. <0, 0, >0 like strcmp. */
int  tour_vercmp(const char *a, const char *b);
/* 1 when major.minor of cur is above that of seen (3.2.0 after 3.1.4; not 3.1.5 after 3.1.4) */
int  tour_minor_newer(const char *cur, const char *seen);
/* What the start shows, from the marker's text (NULL = no file) and the running version; seen and tour_ver (n bytes
 * each) get the marker's "seen" and "tour" versions ("" without one). */
TourDecision tour_decide(const char *marker_json, const char *cur, char *seen, char *tour_ver, size_t n);
/* The marker's JSON for a tour shown in tour_ver and the version seen; versions are kept to [0-9A-Za-z.-]. */
void tour_marker(const char *tour_ver, const char *seen_ver, char *out, size_t n);
/* The first sentence of a changelog bullet (up to and including the first '.', '!' or '?' followed by a space or the
 * end); a ** or ` pair cut open by the cut is closed again, so the rich text shows no stray marks. */
void tour_first_sentence(const char *in, char *out, size_t n);

/* tour.c */
const char *tour_version(void);       /* the running version (app_version; a drive script may set another) */
void tour_open(void);                 /* the tour, card 1 (Settings -> App -> About -> "Tour") */
void tour_start_check(void);          /* the start rule: marker, decision, the tour or the card once home is on top */

/* tour_size.c: the card "text size", three steps for the app's text and the chat's together */
enum { TOUR_SIZES = 3 };
int  tour_size_now(void);             /* the step both settings stand at, -1 = own values */
void tour_size_set(int step);         /* writes both settings */
const char *tour_size_name(int step);
void tour_size_preview(int step, Rectf a);     /* cards and chat at the step's real size; -1 = as they are now */
unsigned tour_size_key(int step);     /* what the preview's look depends on besides theme and language */

#endif
