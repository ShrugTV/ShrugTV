/* The pure half of the Home Assistant bridge (ha.c): names, topics, discovery configs, the state and the list of
 * followed channels. Used by mqtt.c and tests/test_mqtt.c, which each kept a copy of this until 2026-12-24. */
#ifndef SHRUG_HA_H
#define SHRUG_HA_H

#include "hub.h"
#include "jw.h"

#include <stddef.h>

enum { HA_INFO = 1, HA_AVATAR = 2, HA_PREVIEW = 4, HA_EVENTS = 8, HA_FOLLOWED = 16, HA_CONTROLS = 32, HA_ALL = 63 };

typedef struct HaDisc {
    char device_id[64], device_name[128], model[96], sw_version[40];
    int commands;
    char topic_prefix[72], discovery_prefix[72];
    unsigned groups;
    /* derived by ha_disc_init */
    char base[144], node_id[80];
    char owner_topic[160], discovery_root[176], availability_topic[176], state_topic[160], event_topic[160];
    char followed_topic[160], command_wildcard[160];
} HaDisc;

typedef struct HaFollowItem {
    const char *login, *name, *game, *title;
    long long viewers;
    int favorite;
} HaFollowItem;

typedef void (*HaConfigFn)(const char *topic, const char *payload, void *ud);

void ha_normalise_url(const char *raw, char *out, size_t n);
int  ha_url_usable(const char *url);
void ha_topic_prefix(const char *raw, char *out, size_t n);
void ha_discovery_prefix(const char *raw, char *out, size_t n);
void ha_device_id_from(const char *name, const char *hash, char *out, size_t n);
void ha_disc_init(HaDisc *d, const char *device_id, const char *device_name, const char *model, const char *sw_version,
                  int commands, const char *topic_prefix, const char *discovery_prefix, unsigned groups);
void ha_command_topic(const HaDisc *d, const char *name, char *out, size_t n);
int  ha_disc_configs(const HaDisc *d, const char (*qualities)[40], int n_qualities, HaConfigFn fn, void *ud);
void ha_disc_counts_json(const HaDisc *d, JsonW *w);
int  ha_disc_count(const HaDisc *d, unsigned group);
char *ha_followed_build(const HaFollowItem *live, int n_live, const HaFollowItem *followed, int n_followed,
                        long long now_ms);
int  ha_state_json(const HubState *s, long long now_ms, const char *app_version, JsonW *w);
int  ha_state_active(const HubState *s);
#define HA_FOLLOWED_MAX_BYTES 14000

#endif
