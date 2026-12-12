/* CONTRACT v1 - owner: P00b, implemented by P06 (sj.c exists; additions are append-only).
 * Destination: src/base/sj.h. A small JSON reader, same code on the TV and the PC.
 * Gson semantics: in an object with a duplicate key the LAST member wins (sj_get returns it; data-17). */
#ifndef SHRUG_SJ_H
#define SHRUG_SJ_H

#include <stddef.h>

enum { SJ_NULL, SJ_BOOL, SJ_NUM, SJ_STR, SJ_ARR, SJ_OBJ };

typedef struct Sj {
    int type;
    char *key;          /* member name inside an object */
    char *str;          /* SJ_STR; SJ_NUM: the number's source text (exact integer/decimal form) */
    double num;         /* SJ_NUM, SJ_BOOL (0/1) */
    struct Sj *child;   /* first element / member */
    struct Sj *next;
} Sj;

Sj *sj_parse(const char *text);         /* NULL on a syntax error */
Sj *sj_parse_n(const char *text, size_t n);
void sj_free(Sj *v);
Sj *sj_get(const Sj *obj, const char *key);           /* last member with that key, NULL if none */
Sj *sj_at(const Sj *arr, int i);
int sj_len(const Sj *arr);
const char *sj_str(const Sj *obj, const char *key);   /* "" when missing or not a string */
long long sj_num(const Sj *obj, const char *key);     /* 0 when missing */
/* additions (v1) */
int sj_has(const Sj *obj, const char *key);           /* member present (also when null) */
int sj_is_null(const Sj *obj, const char *key);       /* present and null */
int sj_bool(const Sj *obj, const char *key, int def); /* true/false; def when missing or another type */
long long sj_ll(const Sj *obj, const char *key, long long def);   /* number, or a string holding an integer */
double sj_dbl(const Sj *obj, const char *key, double def);
const char *sj_str_or_null(const Sj *obj, const char *key);       /* NULL when missing, null or not a string */

/* Writes s as the inside of a JSON string (quotes, backslashes and control characters escaped). */
void sj_escape(const char *s, char *out, size_t n);

#endif
