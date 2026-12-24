/* What the search page suggests before and beside Twitch's answers: the last searches, kept in
 * pref_search_recent, and the followed channels that fit the typed text. Pure (tests/test_suggest.c). */
#ifndef SHRUG_SUGGEST_H
#define SHRUG_SUGGEST_H

#include <stddef.h>

#define SUGGEST_MAX 8             /* searches remembered */
#define SUGGEST_LEN 97            /* bytes with the NUL; a longer text is not remembered: too long for a pill */

/* Search i (0 = the latest) of a saved value (one search per line) into out; 0 = no such one. */
int  suggest_recent(const char *saved, int i, char *out, size_t n);
/* The value after a search for text: it comes to the front, the same text further back goes (upper and lower case
 * alike), and so does everything behind SUGGEST_MAX. out holds SUGGEST_MAX * SUGGEST_LEN bytes. */
void suggest_remember(const char *saved, const char *text, char *out, size_t n);
/* How well a followed channel fits the text: 2 = login or name begins with it (or the text is empty), 1 = one of them
 * contains it (from two characters on), 0 = not. Upper and lower case, spaces and underscores do not count. */
int  suggest_match(const char *text, const char *login, const char *name);

#endif
