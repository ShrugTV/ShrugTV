/* What became of a chat message: Twitch's answer to POST chat/messages (chatsend.c). Pure. */
#ifndef SHRUG_SENDRESULT_H
#define SHRUG_SENDRESULT_H

#include <stddef.h>

typedef enum {
    SEND_OK,
    SEND_NETWORK,       /* no answer (status 0): net_last_error() knows more */
    SEND_SERVER,        /* 5xx */
    SEND_SIGN_IN,       /* 401: the sign-in or its scope is gone */
    SEND_FORBIDDEN,     /* 403 without a closer reason */
    SEND_BANNED, SEND_TIMED_OUT,
    SEND_TOO_FAST,      /* 429 or Twitch's message limit */
    SEND_TOO_LONG,
    SEND_DUPLICATE,
    SEND_HELD,          /* a moderator has to approve it */
    SEND_BLOCKED,       /* AutoMod, blocked terms, the channel's settings */
    SEND_VERIFY,        /* verified phone number or e-mail wanted */
    SEND_SLOW, SEND_FOLLOWERS, SEND_SUBS, SEND_EMOTES, SEND_UNIQUE,     /* the room's modes (ROOMSTATE) */
    SEND_OTHER          /* words, else the status */
} SendWhy;

typedef struct {
    SendWhy why;
    int status;         /* HTTP, 0 = no answer */
    char code[48];      /* drop_reason.code, "" = none */
    char words[256];    /* Twitch's own sentence (English), "" = none */
} SendResult;

/* The body of POST chat/messages; reply = the id of the message it answers, NULL or "" = none.
 * 0 = too long for out. */
int send_body(char *out, size_t n, const char *broadcaster, const char *sender, const char *text, const char *reply);

void send_result_read(SendResult *r, int status, const char *body, size_t len);

#endif
