/* IMPLEMENTED-BY: hlsbridge.c hlsbridge_windows.c */
/* hlsbridge.h for the PC build, where build.py leaves hlsbridge.c out (FFmpeg and the local server are TV-only): the
 * master playlist passes through unchanged, like media_desktop.c's own media_prepare. Never in the TV build. */
#include "hlsbridge.h"

#include <stdio.h>

int  bridge_init(void) { return -1; }

int bridge_resolve(const char *master_url, char *out, int n, int ahead, int slot)
{
    (void)ahead;
    (void)slot;
    snprintf(out, (size_t)n, "%s", master_url);
    return 0;
}

void bridge_halt(int slot) { (void)slot; }
size_t bridge_mem_bytes(void) { return 0; }
size_t bridge_release_halted(void) { return 0; }
int bridge_pieces(int slot, double *secs) { (void)slot; if (secs) *secs = 0; return 0; }
int bridge_held_ms(void) { return -1; }
void bridge_set_quality(int max_height) { (void)max_height; }
void bridge_stop(int slot) { (void)slot; }
void bridge_set_playlist_hook(BridgePlaylistHook hook) { (void)hook; }
const volatile int *bridge_cancel_flag(void) { return NULL; }
void bridge_set_master_hook(BridgeMasterHook hook) { (void)hook; }

int bridge_resolve_vod(const char *master_url, char *out, int n, long start_ms, int slot)
{
    (void)start_ms;
    return bridge_resolve(master_url, out, n, 0, slot);
}

int bridge_prepare_vod(const char *key, const char *master_url) { (void)key; (void)master_url; return -1; }
int bridge_refresh_prepared_vod(const char *key) { (void)key; return -1; }
int bridge_prepare_live(const char *master_url, int cap) { (void)master_url; (void)cap; return -1; }
int bridge_halts(int slot) { (void)slot; return 0; }
void bridge_expect_halts(int n) { (void)n; }
int bridge_prepare_vod_cap(const char *key, const char *master_url, int cap) { (void)cap; return bridge_prepare_vod(key, master_url); }

int bridge_resolve_prepared_vod(const char *key, long start_ms, int slot, char *out, int n)
{
    (void)key; (void)start_ms; (void)slot; (void)out; (void)n;
    return -1;
}
void bridge_set_live_lead(int n) { (void)n; }
