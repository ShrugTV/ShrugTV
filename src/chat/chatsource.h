/* The other channels of a shared chat: their profile pictures, by channel id. Main thread. */
#ifndef SHRUG_CHATSOURCE_H
#define SHRUG_CHATSOURCE_H

/* The picture's URL, NULL while it is unknown; the first question for a channel asks Twitch (one job, once a minute at
 * most when it failed). */
const char *csrc_avatar(const char *channel_id);
unsigned csrc_changes(void);        /* counts every picture learnt: the rows are laid out again */

#endif
