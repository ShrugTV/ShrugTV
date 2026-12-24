/*
 * Twitch's answer to a chat message (sendresult.h).
 *  - 2xx: {"data":[{"is_sent":false,"drop_reason":{"code":"...","message":"..."}}]} when the message was dropped.
 *    Twitch publishes no list of the codes. Known: "automod_held" (its docs), "followers_only_mode" (developer forum)
 *    and the names of its IRC notices ("msg_slowmode", "msg_duplicate", ...). So a code is read by the word in it.
 *  - anything else: {"error":"Forbidden","status":403,"message":"..."}.
 */
#include "sendresult.h"
#include "sj.h"

#include <stdio.h>
#include <string.h>

int send_body(char *out, size_t n, const char *broadcaster, const char *sender, const char *text, const char *reply)
{
    char esc[3100], re[100];
    sj_escape(text, esc, sizeof esc);
    int k = snprintf(out, n, "{\"broadcaster_id\":\"%s\",\"sender_id\":\"%s\",\"message\":\"%s\"", broadcaster, sender, esc);
    if (k < 0 || (size_t)k + 2 > n) return 0;
    if (reply && reply[0]) {
        sj_escape(reply, re, sizeof re);
        int m = snprintf(out + k, n - (size_t)k, ",\"reply_parent_message_id\":\"%s\"", re);
        if (m < 0 || (size_t)(k + m) + 2 > n) return 0;
        k += m;
    }
    memcpy(out + k, "}", 2);
    return 1;
}

/* the first hit counts: the closer words come first */
static const struct { const char *in; SendWhy why; } CODES[] = {
    { "rejected_mandatory", SEND_BLOCKED },     /* "conflicts with the channel's moderation settings" */
    { "held", SEND_HELD }, { "rejected", SEND_HELD },               /* "is being checked by mods" */
    { "slow", SEND_SLOW }, { "follow", SEND_FOLLOWERS }, { "emote", SEND_EMOTES }, { "duplicate", SEND_DUPLICATE },
    { "r9k", SEND_UNIQUE }, { "unique", SEND_UNIQUE },
    { "timedout", SEND_TIMED_OUT }, { "timed_out", SEND_TIMED_OUT }, { "timeout", SEND_TIMED_OUT },
    { "banned", SEND_BANNED }, { "ratelimit", SEND_TOO_FAST }, { "rate_limit", SEND_TOO_FAST },
    { "verif", SEND_VERIFY }, { "phone", SEND_VERIFY }, { "email", SEND_VERIFY },
    { "subs", SEND_SUBS },
    { "automod", SEND_BLOCKED }, { "blocked", SEND_BLOCKED }, { "settings", SEND_BLOCKED },
};

static SendWhy by_code(const char *code)
{
    for (size_t i = 0; i < sizeof CODES / sizeof CODES[0]; i++)
        if (strstr(code, CODES[i].in)) return CODES[i].why;
    return SEND_OTHER;
}

static SendWhy by_status(int st, const char *words)
{
    if (st <= 0) return SEND_NETWORK;
    if (st >= 500) return SEND_SERVER;
    switch (st) {
    case 401: return SEND_SIGN_IN;
    case 403: return strstr(words, "banned") ? SEND_BANNED : strstr(words, "timed out") ? SEND_TIMED_OUT : SEND_FORBIDDEN;
    case 422: return SEND_TOO_LONG;
    case 429: return SEND_TOO_FAST;
    default:  return SEND_OTHER;
    }
}

void send_result_read(SendResult *r, int status, const char *body, size_t len)
{
    memset(r, 0, sizeof *r);
    r->status = status;
    Sj *root = body && len ? sj_parse_n(body, len) : NULL;
    if (status >= 200 && status < 300) {
        const Sj *d = root ? sj_at(sj_get(root, "data"), 0) : NULL;
        if (d && !sj_bool(d, "is_sent", 1)) {
            const Sj *why = sj_get(d, "drop_reason");
            snprintf(r->code, sizeof r->code, "%s", sj_str(why, "code"));
            snprintf(r->words, sizeof r->words, "%s", sj_str(why, "message"));
            r->why = by_code(r->code);
        }
    } else {
        if (root) snprintf(r->words, sizeof r->words, "%s", sj_str(root, "message"));
        r->why = by_status(status, r->words);
    }
    sj_free(root);
}
