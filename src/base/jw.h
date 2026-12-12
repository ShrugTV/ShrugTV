/* CONTRACT v1 - owner: P00b, implemented by P06. Destination: src/base/jw.h.
 * JSON writer, byte-compatible with Gson 2.x JsonObject.toString() (compact) and JSON.stringify(x, null, 2) (pretty).
 * Escaping (companion.md 9, data.md 2.1): '"' -> \", '\\' -> \\, \n \t \b \f \r short forms, other C0 controls as
 * \u00xx lowercase, U+2028/U+2029 escaped (compact; pretty mode writes them raw like JSON.stringify, and jw_num
 * writes the JS number form there), '<' '>' '&' '=' '\'' and '/' raw, other UTF-8 raw.
 * Null rule (companion-18): jw_str(w, NULL) writes null; the caller decides whether a member is written at all. */
#ifndef SHRUG_JW_H
#define SHRUG_JW_H

#include <stddef.h>

typedef struct JsonW {
    char *buf;
    size_t len, cap;
    int depth, pretty, oom;
    unsigned char first[64];      /* per depth: no member written yet */
} JsonW;

void  jw_init(JsonW *w, int pretty);      /* 0 = compact (Gson), 2 = two-space indent */
void  jw_obj(JsonW *w);
void  jw_arr(JsonW *w);
void  jw_end(JsonW *w);                   /* closes the innermost object or array */
void  jw_key(JsonW *w, const char *k);
void  jw_str(JsonW *w, const char *utf8); /* NULL -> null */
void  jw_str_n(JsonW *w, const char *utf8, size_t n);
void  jw_bool(JsonW *w, int b);
void  jw_int(JsonW *w, long long v);
void  jw_num(JsonW *w, double v);         /* Gson number form: integers without ".0" only if the source was integral */
void  jw_null(JsonW *w);
void  jw_raw(JsonW *w, const char *json); /* already valid JSON (cached fragments) */
/* key + value shorthands */
void  jw_kstr(JsonW *w, const char *k, const char *v);   /* v NULL -> "k":null */
void  jw_kint(JsonW *w, const char *k, long long v);
void  jw_kbool(JsonW *w, const char *k, int v);
void  jw_knull(JsonW *w, const char *k);
const char *jw_cstr(const JsonW *w);      /* current text, NUL-terminated ("" after oom) */
char *jw_take(JsonW *w, size_t *len);     /* hands the buffer to the caller (free()); w is empty afterwards */
void  jw_free(JsonW *w);

#endif
