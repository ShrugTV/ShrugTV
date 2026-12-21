/* CONTRACT v1 - owner: P00b, implemented by P07. Destination: src/gfx/img.h.
 * Network and asset pictures (theme.md 5.9, home.md 8.3.15). Fetch at net priority NETP_IMAGE on the image thread,
 * decode with SDL_image, scale to the DISPLAYED size (crop), multiply alpha with the rounded-rect/circle coverage, and
 * hand the surface to the main thread. img_pump() uploads at most 3 surfaces and 4 ms per frame. LRU by bytes within
 * BUDGET_IMG. Live previews reload every minute, avatars/box art daily (key carries the time slot); the old texture
 * stays until the new one is there; a failed load shows the placeholder colour. */
#ifndef SHRUG_IMG_H
#define SHRUG_IMG_H

#include "types.h"

typedef enum { IMG_NONE, IMG_LOADING, IMG_READY, IMG_FAILED } ImgState;
typedef enum { IMG_TICK_NONE, IMG_TICK_MINUTE, IMG_TICK_DAY } ImgTick;

typedef struct {
    int w, h;                     /* decode size in px (crop to fill) */
    float radius;                 /* px, 0 = square */
    int circle;                   /* circular mask (avatars) */
    int crossfade_ms;             /* 0 = none; 150 on the hero (theme.md 5.9) */
    ImgTick tick;
    unsigned group;               /* job group (Screen.gen): dropped from the queue when the screen leaves */
    int visible;                  /* 1 = on screen now (fetched before preloads) */
} ImgReq;

/* tex/prev belong to the image cache: use them only within the current frame (the cache may trim or replace them at
 * frame end); never destroy them. */
typedef struct { ImgState state; SDL_Texture *tex; SDL_Texture *prev; float fade; int w, h; } ImgView;

ImgView  img_get(const char *url, const ImgReq *rq);          /* main thread; starts the load when needed */
/* Draws the picture into dst (placeholder fill until ready, cross-fade), returns the state. alpha 0..1. */
ImgState img_draw(const char *url, const ImgReq *rq, Rectf dst, Argb placeholder, float alpha);
void     img_preload(const char *url, const ImgReq *rq);
void     img_forget_group(unsigned group);                    /* drop queued, not yet fetched requests */
void     img_pump(void);                                      /* app.c: upload budget per frame */
void     img_clear_cache(void);                               /* settings "Clear caches" */
void     img_set_budget(size_t bytes);
unsigned img_version(void);                                   /* bumps when any picture arrived */
SDL_Texture *img_asset(const char *rel_path, int *w, int *h); /* local PNG under app_asset_dir(), cached */
/* v1 append: pictures asked for in the last drawn frame that are not on screen yet (queued,
 * fetching or waiting for the upload); app.c's "page ready" log waits for 0. Main thread. */
int      img_waiting(void);
/* v1 append: the pictures asked for (visible) between img_lead(1) and img_lead(0) are the
 * focused card's: fetched and uploaded before the rest of the screen. Only for the current frame. Main thread. */
void     img_lead(int on);
/* v1 append: a picture's dominant colour, computed once on the image worker right after the
 * decode by the hook (accent.c registers accent_dominant; none = no colour work at all). img_tone looks the picture
 * up like img_get without asking for it: 1 = decoded (*out = its colour, 0 when it has none), 0 = not there yet. */
void     img_tone_hook(Argb (*fn)(const Uint32 *px, int w, int h, int pitch));
int      img_tone(const char *url, const ImgReq *rq, Argb *out);

#endif
