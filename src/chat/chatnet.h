/* The line to Twitch's chat server: IRC over TLS on irc.chat.twitch.tv, a blocking byte stream
 * for the connection thread of chat.c. Nothing personal goes over it: the chat is read anonymously, sending and the
 * sign-in run over HTTPS (chatsend.c). */
#ifndef SHRUG_CHATNET_H
#define SHRUG_CHATNET_H

typedef struct ChatNet ChatNet;

/* Connects; blocks for up to a few seconds. TLS on port 443, else 6697 (the one that worked last goes first). Plain text
 * (80, else 6667) only when TLS provably does not work here: both TLS ports failed, a plain port answers, and TLS
 * failed once more right after that. Never after a certificate that does not verify, and never without a line in the
 * log. stopped(ud) != 0 ends it between two attempts. NULL = no connection. */
ChatNet *chatnet_open(int (*stopped)(void *ud), void *ud);
int  chatnet_port(const ChatNet *n);
int  chatnet_secure(const ChatNet *n);                       /* 1 = TLS, 0 = plain text */
int  chatnet_send(ChatNet *n, const char *text);             /* 0 = sent, -1 = the line is down */
int  chatnet_recv(ChatNet *n, char *buf, int cap, int ms);   /* bytes; 0 = nothing within ms; -1 = the line is down */
void chatnet_close(ChatNet *n);
/* The port answered, but not as a chat server: the next chatnet_open starts with the other TLS port. */
void chatnet_wrong_port(const ChatNet *n);

#endif
