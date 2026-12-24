/*
 * Back to the channel watched before, like the recall key of a television: one key hops between
 * two live streams. 0 on a remote with digits, Tab on the keyboard (0 is mute there). The Fire TV's remote has no key
 * left for it, so the channel before is also the card left of the one the switcher starts on: Up, Left, OK
 * (pl_switcher.c). On the pages the key opens the channel watched last (colorkeys.c).
 *
 * Two marks for this run of the app: the live channel that plays (or played last) and the one before it. A channel whose
 * picture ran for less than SEEN_MS does not count, so zapping through a row keeps the channel it began with; the key
 * itself always swaps the two. Recordings and clips change nothing: from the recording of a channel (live rewind) the
 * key goes to the channel before it, from any other one to the live channel watched last.
 * The channel before gets its zapping row back (the row it was opened from), and its start is prepared: after a jump it
 * takes the neighbour's place, else its token and, on the LG, its playlists are fetched ahead (pl_zap.c).
 */
#include "player_int.h"

#include "app.h"
#include "playstart.h"
#include "reg.h"
#include "strings_ids.h"
#include "toast.h"
#include "tr.h"

#include <stdio.h>
#include <string.h>

#define SEEN_MS 3000

typedef struct { ItemList l; int fixed; } Row;       /* a zapping row and its NAVF_ROW_FIXED */

static struct {
    Item now, before;
    int n;                       /* 0 none, 1 = now, 2 = both */
    Uint32 playing_at;           /* since when the picture of now runs, 0 = not yet */
    int jumping, jumped;         /* a start by the key is under way / made what plays now */
    Row left, row;               /* the row the player left last (now's), the row of before */
} lc;

static void row_free(Row *r) { items_free(&r->l); memset(r, 0, sizeof *r); }

static int row_find(const Row *r, const Item *it)
{
    for (int i = 0; i < r->l.n; i++) if (pl_same_channel(&r->l.v[i], it)) return i;
    return -1;
}

/* The marks follow what plays (also asked in the middle of a start, before its event) */
static void follow_play(void)
{
    if (!pl.has_item || !pl_is_live() || (!pl.cur.login[0] && !pl.cur.user_id[0])) return;
    if (!lc.n || !pl_same_channel(&lc.now, &pl.cur)) {
        int seen = lc.playing_at && app_now() - lc.playing_at >= SEEN_MS;
        if (lc.n == 1 || lc.jumping || seen || (lc.n == 2 && pl_same_channel(&lc.before, &pl.cur))) {
            lc.before = lc.now;
            lc.n = 2;
        }
        if (!lc.n) lc.n = 1;
        if (row_find(&lc.left, &lc.before) >= 0) {
            row_free(&lc.row);
            lc.row = lc.left;
            memset(&lc.left, 0, sizeof lc.left);
        }
        lc.jumped = lc.jumping;
        lc.playing_at = 0;
    }
    lc.now = pl.cur;             /* again and again: the lookups add its name, category and title */
    if (lc.now.row == ROW_NONE) lc.now.row = pl.row;
}

void pl_last_keep_row(void)
{
    if (!pl.queue.n) return;
    row_free(&lc.left);
    lc.left.l = pl.queue;
    lc.left.fixed = pl.row_fixed;
    memset(&pl.queue, 0, sizeof pl.queue);
}

/* What the key goes to: from the live channel (or its recording) the one before, from another recording and on a page
 * the one watched last. NULL = none */
const Item *pl_last_item(void)
{
    if (pl.open) follow_play();
    int away = pl.open ? pl.has_item && !pl_is_live() && !pl_same_channel(&lc.now, &pl.cur) : !mini_on();
    if (away) return lc.n ? &lc.now : NULL;
    return lc.n == 2 ? &lc.before : NULL;
}

int pl_last_jumped(void) { return lc.jumped && lc.n == 2; }

int last_channel_key(const KeyEv *k)
{
    return k->code == K_LAST || (k->code == K_0 && keys_profile() != KP_KEYBOARD);
}

int last_channel(void) { return pl_last_item() != NULL; }

void last_channel_open(void)
{
    const Item *t = pl_last_item();
    if (!t) {
        if (pl.open && !pl.covered) pl_hud(tr(S_webos_last_none), PL_HUD_NOTE_MS);
        else toast_hint(tr(S_webos_last_none), PL_HUD_NOTE_MS);
        return;
    }
    Item it = *t;
    /* its own row again, unless it is in the row that plays; taken out first, the start keeps the current one there */
    Row r;
    memset(&r, 0, sizeof r);
    Row cur = { pl.queue, 0 };
    Row *from = pl.open && row_find(&cur, &it) >= 0 ? NULL : row_find(&lc.row, &it) >= 0 ? &lc.row
                : row_find(&lc.left, &it) >= 0 ? &lc.left : NULL;
    if (from) { r = *from; memset(from, 0, sizeof *from); }
    fprintf(stderr, "player: back to %s\n", it.login);
    if (pl.open && !pl.covered && (pl.ov == OV_CONTROLS || pl.ov == OV_SWITCHER)) pl_dismiss_overlay();
    lc.jumping = 1;
    if (pl.open && !pl.covered) {
        pl_play_item(&it, r.l.n ? &r.l : NULL, r.l.n ? row_find(&r, &it) : 0);
        if (r.l.n) pl.row_fixed = r.fixed;
        pl_zap_info();
    } else {
        NavArg a;
        memset(&a, 0, sizeof a);
        a.item = &it;
        a.queue = r.l.n ? &r.l : NULL;
        a.index = r.l.n ? row_find(&r, &it) : 0;
        a.row = it.row;
        a.start_ms = -1;
        a.flags = r.fixed ? NAVF_ROW_FIXED : 0;
        nav_go(NAV_PLAYER, &a);
    }
    lc.jumping = 0;
    row_free(&r);
}

static int last_key(const KeyEv *k)
{
    if (!last_channel_key(k) || pl.ov == OV_CHAT || pl.ov == OV_QUALITY || pl_multi_on()) return 0;
    if (k->act == KA_DOWN) last_channel_open();
    return 1;
}

static void last_event(int pev, const Item *it)
{
    (void)it;
    switch (pev) {
    case PEV_CLOSED:
        follow_play();
        pl_last_keep_row();
        break;
    case PEV_PLAYING:
        follow_play();
        if (pl_is_live() && !lc.playing_at) { lc.playing_at = app_now(); if (!lc.playing_at) lc.playing_at = 1; }
        break;
    case PEV_OPENED: case PEV_ITEM_CHANGED: case PEV_CHECKPOINT:
        follow_play();
        break;
    default: break;
    }
}

static const PlayerExt last_ext = { .name = "last", .order = 90, .key = last_key, .event = last_event };

REGISTER_INIT(pl_last_init, INIT_SERVICES + 68);
int pl_last_init(void)
{
    player_register_ext(&last_ext);
    return 0;
}

#ifdef SHRUG_DESKTOP
#include "testdrive.h"
/* last_is target|now|before <login or -> : what the key goes to now, and the two marks */
REGISTER_TD("last_is", td_last_is);
int td_last_is(const char *td_args_)
{
    char buf[128], *argv[2];
    if (td_args(td_args_, argv, 2, buf, sizeof buf) != 2) return 1;
    const Item *t = pl_last_item();
    const char *have = !strcmp(argv[0], "target") ? (t ? t->login : "-") : !strcmp(argv[0], "now") ? (lc.n ? lc.now.login : "-")
                       : !strcmp(argv[0], "before") ? (lc.n == 2 ? lc.before.login : "-") : NULL;
    if (!have) return 1;
    if (strcmp(have, argv[1])) td_fail("last_is %s: \"%s\", expected \"%s\"", argv[0], have, argv[1]);
    else td_log("last_is %s %s ok", argv[0], have);
    return 0;
}
#endif
