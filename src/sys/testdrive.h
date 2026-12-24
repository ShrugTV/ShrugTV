/* CONTRACT v1 - owner: P00a (tooling). Destination: src/sys/testdrive.h.
 * Scripted test driver of the PC build (the TV build has none of it). Scripts: tests/drive/<pkg>/<name>.td, one command
 * per line. Built-in words (P00a): key <name> [n] | hold <name> <ms> | long <name> | text <utf8> | wait <ms> |
 * until <state-expr> <timeout> | shot <name> | open <screen> | route <NavRoute> | gallery <name> <page> |
 * prefs <key> <value> | lang <code> | theme <skin> | media_sim <n> | net <scenario> | clock <+ms> |
 * assert <expr> (idle <ms> | text_renders 0 over <ms> | creations 0 over <n> frames | uploads_per_frame <= n |
 *        target_switches <= n | draw_calls <= n | frame_us < n | start_ms <= n | text "<s>" x=<n>+-<d> y=<n>+-<d> |
 *        screen <name> | pref <key> = <v>).
 * Packages add words with REGISTER_TD. Results: build/pc-<pkg>/shots/, build/pc-<pkg>/drawlog/, exit code. */
#ifndef SHRUG_TESTDRIVE_H
#define SHRUG_TESTDRIVE_H

#ifdef SHRUG_DESKTOP
#include <SDL2/SDL.h>

int  td_init(void);                   /* 1 = a script is set (SHRUG_SCRIPT / SHRUG_SCRIPT_FILE) */
int  td_active(void);
/* Once per loop pass: injects due keys through keys_inject(KS_SCRIPT) and runs commands; *quit = 1 at the end. */
int  td_step(int *quit);
int  td_wants_frame(void);            /* a shot or an assert needs a drawn frame now */
Uint32 td_sleep(Uint32 ms);           /* how long the loop may sleep; 0 after moving the test clock on instead */
void td_after_draw(SDL_Renderer *r);  /* after drawing, before presenting: shots, draw-log flush */
void td_fail(const char *fmt, ...);   /* marks the script failed (exit code 1) with a message */
void td_log(const char *fmt, ...);
int  td_args(const char *args, char *argv[], int max, char *buf, size_t n);   /* splits quoted words */

/* ---- appended 2026-12-01 (P00a) ---- */
/* Draw log (cr_P00a.md): gfx.c forwards every primitive here while the log is on (gfx_drawlog_enable), with the final
 * rect after transforms; td_after_draw closes the frame. "assert text" and "until text" read the last closed frame;
 * with SHRUG_DRAWLOG_DIR each shot also writes <name>.tsv (kind, x, y, w, h, colour, tag, text). */
void td_drawlog_add(const char *kind, float x, float y, float w, float h, Uint32 argb, const char *text,
                    const char *tag);
/* Named measurements for "assert <name> <op> <n>" and "until metric <name> <op> <n> <timeout>"; e.g. the start path
 * reports "start_ms" when the first picture plays (P18). Main thread. */
void td_metric(const char *name, double value);
/* v1 append: the middle of that text as the last frame drew it (frame px); 0 = not drawn */
int  td_text_at(const char *text, int *x, int *y);

#endif

#endif
