/*
 * Chat delay (P28, chat-16, chat-v4): ChatDelay.kt and LiveChatController.kt 1:1 (chat.md 2.4). Live chat arrives in
 * real time, the picture several seconds later; every live event (message, deletion, clear, room state, client line)
 * is held back so the chat matches the picture. History lines and their end marker are never held.
 *
 *  - auto (default): target = smoothed live offset - 2000 ms, never below 0. The offset (media_live_offset_ms: wall
 *    clock minus the playing position's PROGRAM-DATE-TIME on the TV, chat-16 is TV-only) is sampled per event, used
 *    only within 0..60000 ms, smoothed s = (3 s + m) / 4 in integer ms, the first sample taken as it is. Until the
 *    first sane sample the delay is 0.
 *  - fixed: the stored ms (1000..5000), never below 0; "0" switches it off.
 *  - due = max(now + target, last due): events never overtake each other when the latency shrinks.
 *
 * Pure (times passed in); the queue of held events lives in chatpanel.c. Interface below, see chatlayout.c's head.
 */
#ifndef CHATDELAY_DECLS
#define CHATDELAY_DECLS

#define CHATDELAY_VIEWER_LEAD_MS 2000
#define CHATDELAY_MAX_MS 60000

typedef struct {
    int is_auto;
    long long fixed_ms;
    long long smoothed;     /* -1 = no sane sample yet */
    long long last_due;
} ChatDelay;

void chatdelay_init(ChatDelay *d, int is_auto, long long fixed_ms);
/* delayFor: the due time of an event that arrives at now_ms; offset_ms is the live offset of the moment (-1 none) */
long long chatdelay_due(ChatDelay *d, long long now_ms, long offset_ms);
/* currentMs: the delay in use now (statistics overlay) */
long long chatdelay_current_ms(const ChatDelay *d);

#endif

#ifndef CHATDELAY_DECLS_ONLY

void chatdelay_init(ChatDelay *d, int is_auto, long long fixed_ms)
{
    d->is_auto = is_auto;
    d->fixed_ms = fixed_ms;
    d->smoothed = -1;
    d->last_due = 0;
}

long long chatdelay_current_ms(const ChatDelay *d)
{
    if (!d->is_auto) return d->fixed_ms > 0 ? d->fixed_ms : 0;
    long long v = d->smoothed - CHATDELAY_VIEWER_LEAD_MS;
    return v > 0 ? v : 0;
}

long long chatdelay_due(ChatDelay *d, long long now_ms, long offset_ms)
{
    if (d->is_auto && offset_ms >= 0 && offset_ms <= CHATDELAY_MAX_MS)
        d->smoothed = d->smoothed < 0 ? offset_ms : (d->smoothed * 3 + offset_ms) / 4;
    long long due = now_ms + chatdelay_current_ms(d);
    if (due < d->last_due) due = d->last_due;
    d->last_due = due;
    return due;
}

#endif
