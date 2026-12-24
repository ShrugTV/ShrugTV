/*
 * Unit test of src/chat/sendresult.c: the reason a chat message was not sent, from the HTTP status
 * and from the code of a dropped message.
 */
#include "sendresult.h"

#include <stdio.h>
#include <string.h>

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static SendResult r;
static SendWhy http(int status, const char *body)
{
    send_result_read(&r, status, body, body ? strlen(body) : 0);
    return r.why;
}
static SendWhy dropped(const char *code)
{
    char b[300];
    snprintf(b, sizeof b, "{\"data\":[{\"message_id\":\"\",\"is_sent\":false,\"drop_reason\":{\"code\":\"%s\","
                          "\"message\":\"Twitch says so.\"}}]}", code);
    return http(200, b);
}

int main(void)
{
    CHECK(http(200, "{\"data\":[{\"message_id\":\"abc\",\"is_sent\":true,\"drop_reason\":null}]}") == SEND_OK);
    CHECK(http(204, NULL) == SEND_OK && http(200, "no json") == SEND_OK);

    CHECK(http(0, NULL) == SEND_NETWORK && http(-1, NULL) == SEND_NETWORK);
    CHECK(http(503, "<html>") == SEND_SERVER && r.status == 503 && !r.words[0]);
    CHECK(http(401, "{\"error\":\"Unauthorized\",\"status\":401,\"message\":\"Invalid OAuth token\"}") == SEND_SIGN_IN);
    CHECK(!strcmp(r.words, "Invalid OAuth token"));
    CHECK(http(403, "{\"message\":\"The sender is not permitted to send chat messages\"}") == SEND_FORBIDDEN);
    CHECK(http(403, "{\"message\":\"The sender is banned from the chat room\"}") == SEND_BANNED);
    CHECK(http(403, "{\"message\":\"The sender has been timed out\"}") == SEND_TIMED_OUT);
    CHECK(http(422, "{}") == SEND_TOO_LONG && http(429, NULL) == SEND_TOO_FAST);
    CHECK(http(400, "{\"message\":\"The message is empty\"}") == SEND_OTHER && !strcmp(r.words, "The message is empty"));

    /* named in Twitch's docs, seen by developers, the names of the IRC notices */
    CHECK(dropped("automod_held") == SEND_HELD && !strcmp(r.code, "automod_held") && !strcmp(r.words, "Twitch says so."));
    CHECK(dropped("followers_only_mode") == SEND_FOLLOWERS && dropped("msg_followersonly_zero") == SEND_FOLLOWERS);
    CHECK(dropped("msg_rejected") == SEND_HELD && dropped("msg_rejected_mandatory") == SEND_BLOCKED);
    CHECK(dropped("msg_slowmode") == SEND_SLOW && dropped("msg_subsonly") == SEND_SUBS);
    CHECK(dropped("subscribers_only_mode") == SEND_SUBS && dropped("msg_emoteonly") == SEND_EMOTES);
    CHECK(dropped("msg_duplicate") == SEND_DUPLICATE && dropped("msg_r9k") == SEND_UNIQUE);
    CHECK(dropped("msg_timedout") == SEND_TIMED_OUT && dropped("msg_banned") == SEND_BANNED);
    CHECK(dropped("msg_ratelimit") == SEND_TOO_FAST && dropped("msg_requires_verified_phone_number") == SEND_VERIFY);
    CHECK(dropped("msg_verified_email") == SEND_VERIFY && dropped("channel_settings") == SEND_BLOCKED);
    CHECK(dropped("something_new") == SEND_OTHER && !strcmp(r.words, "Twitch says so."));
    CHECK(http(200, "{\"data\":[{\"is_sent\":false}]}") == SEND_OTHER && !r.words[0]);

    char b[400];
    CHECK(send_body(b, sizeof b, "1", "2", "say \"hi\"", NULL));
    CHECK(!strcmp(b, "{\"broadcaster_id\":\"1\",\"sender_id\":\"2\",\"message\":\"say \\\"hi\\\"\"}"));
    CHECK(send_body(b, sizeof b, "1", "2", "yes", "ab-12"));
    CHECK(!strcmp(b, "{\"broadcaster_id\":\"1\",\"sender_id\":\"2\",\"message\":\"yes\",\"reply_parent_message_id\":\"ab-12\"}"));
    CHECK(!send_body(b, 40, "1", "2", "yes", "ab-12"));

    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
