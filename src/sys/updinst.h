/*
 * Installing a checked release file where the system lets an app do that. Android: the APK
 * goes to the system's PackageInstaller, which asks the user (android/java/.../UpdateInstaller.java). Windows: the
 * setup runs silently over a copy it installed itself; a portable copy is replaced by hand. PC test build: plays
 * either, see the word "update_ui" in update.c. Nothing on the LG.
 */
#ifndef SHRUG_UPDINST_H
#define SHRUG_UPDINST_H

#include <stddef.h>

int  updinst_can(void);                                     /* 1 = this copy of the app can be updated from inside */
int  updinst_asks(void);                                    /* 1 = the system asks the user before it installs (Android) */
int  updinst_name(const char *version, char *out, size_t n);   /* the release file of this system, 1 = fits */
const char *updinst_path(void);                             /* where the download goes, always the same file */
void updinst_drop(void);                                    /* deletes it; any thread */
int  updinst_allowed(void);                                 /* Android's "Install unknown apps" for this app */
int  updinst_permit(void);                                  /* opens the system page of it, 1 = opened */
/* Worker thread: compares the file with sha once more and gives it to the system. 0 = handed over (Windows: the setup
 * runs and waits for this app to end; Android: the answer comes as update_card_answer), else err names the reason. */
int  updinst_start(const unsigned char sha[32], char *err, size_t n);

#if defined(SHRUG_DESKTOP) && !defined(SHRUG_WINDOWS)
#define UPDINST_TEST 1          /* the PC test build */
extern int updinst_test;        /* 0 = as the LG, 1 = Windows, 2 = Android */
extern int updinst_test_ok;     /* Android's switch: 1 = on, 0 = off, -1 = off and the TV has no page for it */
#endif

#endif
