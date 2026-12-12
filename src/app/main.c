/* ShrugTV for LG webOS: the entry point only. Boot, loop and screens live in app.c and scr.c (ARCHITECTURE.md 1.1). */
#define SDL_MAIN_HANDLED
#include "app.h"

int main(int argc, char **argv) { return app_run(argc, argv); }
