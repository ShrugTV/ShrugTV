/* CONTRACT v1 - owner: P00b. Destination: src/app/reg.h.
 * Build-time registration: no package edits main.c, app.c, scr.c or a shared table. tools/gen_registry.py scans the
 * markers below in every compiled .c file (one marker per line, at file scope, followed by ';') and writes
 * build/<out>/gen/registry_gen.c with the tables declared at the end of this file.
 * Each marker expands to a real declaration, so the compiler checks the handler's signature.
 * The generator fails the build on: duplicate screen names, two routes of equal priority, a REGISTER_HTTP path that
 * is not in Android's route list (companion.md 4), a REGISTER_ACTION key that is not an action node of the
 * generated settings tree, duplicate hub command or testdrive words. */
#ifndef SHRUG_REG_H
#define SHRUG_REG_H

#include <stddef.h>

struct ScreenDef; struct NavArg; struct HttpReq; struct HttpResp; struct WsConn; struct Sj; struct HubCmd;

/* A screen or overlay definition (scr.h). testdrive "open", deep links and the hub look it up by def_.name (unique,
 * checked by the generator); the variable name only has to be unique as a C symbol. */
#define REGISTER_SCREEN(def_)                 extern const struct ScreenDef def_
/* Opens a NavRoute (scr.h). prio_: screens 10; the highest wins; none = "not ported yet" screen. */
#define REGISTER_ROUTE(route_, fn_, prio_)    void fn_(const struct NavArg *nav_arg_)
/* Boot sequence of app.c (fixed, not registered): log_init, clock, prefs_load(app_data_dir()), net_init, jobs_init,
 * media_init (bridge_init on the TV) before SDL_Init (contracts.md, measured on the C3), SDL window/renderer,
 * gfx_init; then every REGISTER_INIT in ascending order_ (ties: file
 * name). Foundation modules use the INIT_* values below so nobody guesses an order. */
enum {
    INIT_TR = 10,          /* tr_init: language from prefs */
    INIT_THEME = 20,       /* theme_init (migration, skins) */
    INIT_TEXT = 25,        /* text_init (needs theme_font_gen) */
    INIT_ICONS = 26,
    INIT_STORE = 30,       /* store_init, filters */
    INIT_SETTINGS = 35,    /* settings model */
    INIT_ACCOUNT = 40,     /* acc_init (needs store priv files) */
    INIT_SERVICES = 100,   /* 100-199: hub, notify, companion (httpd_start), stats tracking, player modes */
    INIT_SCREENS = 200     /* 200+: screens that need start-up work */
};
/* Start-up, main thread, ascending order_ (0-99 foundation, 100-199 services, 200+ screens); != 0 = fatal. */
#define REGISTER_INIT(fn_, order_)            int fn_(void)
#define REGISTER_QUIT(fn_, order_)            void fn_(void)                 /* descending order_ */
/* Companion route on the httpd thread; flags_: HTTP_* of httpd.h (auth, same-origin, body). Returns HTTP_DONE (0) when
 * resp_ is filled, or HTTP_DEFERRED after http_defer() (answer later from any thread; httpd.h). */
#define REGISTER_HTTP(method_, path_, fn_, flags_) int fn_(const struct HttpReq *req_, struct HttpResp *resp_)
/* Companion WebSocket message type ("key", "text", "cmd", "chat", ...), httpd thread. Pseudo types "_open" (after
 * the socket is authorised) and "_close" (msg_ NULL; the WsConn is freed right after) let a package track sockets. */
#define REGISTER_WS(type_, fn_)               void fn_(struct WsConn *conn_, const struct Sj *msg_)
/* Settings action row (settings tree key), main thread; msg_ gets the hint toast text (may stay ""). 1 = handled. */
#define REGISTER_ACTION(key_, fn_)            int fn_(const char *akey_, char *msg_, size_t msg_n_)
/* Hub command sink (companion, MQTT), main thread. 1 = handled. */
#define REGISTER_HUB(name_, fn_)              int fn_(const struct HubCmd *hcmd_)
/* PC-build only: REGISTER_TD and REGISTER_GALLERY markers and their handlers must sit in dev_*.c files (compiled only
 * in the PC build) or inside #ifdef SHRUG_DESKTOP; gen_registry.py cannot evaluate the preprocessor, so it emits the
 * reg_td/reg_gallery tables inside #ifdef SHRUG_DESKTOP and the TV build never references their handlers. */
/* testdrive script word (PC build); 0 = ok, else the script fails with that code. */
#define REGISTER_TD(word_, fn_)               int fn_(const char *td_args_)
/* Component gallery page (PC build, testdrive "gallery <name> <page>"). */
#define REGISTER_GALLERY(name_, fn_)          void fn_(int gallery_page_)

/* ---- generated tables (registry_gen.c) ---- */
typedef struct { const char *name; int order; int (*fn)(void); } RegInit;
typedef struct { const char *name; int order; void (*fn)(void); } RegQuit;
typedef struct { const char *name; const struct ScreenDef *def; } RegScreen;
typedef struct { int route; int prio; void (*fn)(const struct NavArg *); const char *file; } RegRoute;
typedef struct { const char *method, *path; int flags; int (*fn)(const struct HttpReq *, struct HttpResp *); } RegHttp;
typedef struct { const char *type; void (*fn)(struct WsConn *, const struct Sj *); } RegWs;
typedef struct { const char *key; int (*fn)(const char *, char *, size_t); } RegAction;
typedef struct { const char *name; int (*fn)(const struct HubCmd *); } RegHub;
typedef struct { const char *word; int (*fn)(const char *); } RegTd;
typedef struct { const char *name; void (*fn)(int); } RegGallery;

extern const RegInit    reg_inits[];     extern const int reg_n_inits;
extern const RegQuit    reg_quits[];     extern const int reg_n_quits;
extern const RegScreen  reg_screens[];   extern const int reg_n_screens;
extern const RegRoute   reg_routes[];    extern const int reg_n_routes;   /* one per NavRoute: the winner */
extern const RegHttp    reg_http[];      extern const int reg_n_http;
extern const RegWs      reg_ws[];        extern const int reg_n_ws;
extern const RegAction  reg_actions[];   extern const int reg_n_actions;
extern const RegHub     reg_hub[];       extern const int reg_n_hub;
#ifdef SHRUG_DESKTOP
extern const RegTd      reg_td[];        extern const int reg_n_td;
extern const RegGallery reg_gallery[];   extern const int reg_n_gallery;
#endif

const struct ScreenDef *reg_screen_by_name(const char *name);   /* testdrive "open", deep links, hub */

#endif
