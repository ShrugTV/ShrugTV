/*
 * The other channels of a shared chat (chatsource.h). A shared chat joins at most a handful of
 * channels, so 16 are kept; a new one takes the place of the one asked for longest ago.
 */
#include "chatsource.h"
#include "app.h"
#include "jobs.h"
#include "model.h"
#include "tapi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KEEP 16
#define AGAIN_MS 60000

typedef struct { char id[24]; char url[256]; int asking, tried; Uint32 at; } Source;
typedef struct { char id[24]; char url[256]; } Ask;

static Source src[KEEP];
static unsigned changes;

static Source *find(const char *id)
{
    for (int i = 0; i < KEEP; i++)
        if (src[i].id[0] && !strcmp(src[i].id, id)) return &src[i];
    return NULL;
}

static void run(void *ud)
{
    Ask *a = ud;
    ItemList l;
    memset(&l, 0, sizeof l);
    Item *it = items_add(&l);
    if (!it) return;
    snprintf(it->user_id, sizeof it->user_id, "%s", a->id);
    TapiOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_VISIBLE;
    if (tapi_users_fill(&o, &l) == 0) snprintf(a->url, sizeof a->url, "%s", l.v[0].avatar);
    items_free(&l);
}

static void done(void *ud, int dropped)
{
    Ask *a = ud;
    Source *s = find(a->id);
    if (s) {
        s->asking = 0;
        if (!dropped && a->url[0]) {
            memcpy(s->url, a->url, sizeof s->url);
            changes++;
            app_dirty();
        }
    }
    free(a);
}

const char *csrc_avatar(const char *id)
{
    if (!id || !id[0]) return NULL;
    Uint32 now = app_now();
    Source *s = find(id);
    if (!s) {
        s = &src[0];
        for (int i = 0; i < KEEP; i++) {
            if (!src[i].id[0]) { s = &src[i]; break; }
            if ((Sint32)(src[i].at - s->at) < 0) s = &src[i];
        }
        memset(s, 0, sizeof *s);
        snprintf(s->id, sizeof s->id, "%s", id);
    }
    if (s->url[0]) return s->url;
    if (s->asking || (s->tried && now - s->at < AGAIN_MS)) return NULL;
    Ask *a = calloc(1, sizeof *a);
    if (!a) return NULL;
    snprintf(a->id, sizeof a->id, "%s", id);
    s->asking = s->tried = 1;
    s->at = now;
    if (!jobs_submit(JP_VISIBLE, 0, NULL, run, done, a)) {
        s->asking = 0;
        free(a);
    }
    return NULL;
}

unsigned csrc_changes(void) { return changes; }
