/* The POSIX crash handler on its own (src/services/crash.c): one deliberate fault per mode,
 * tools/test_crash_posix.py checks exit code and last_crash.txt. Usage: harness <mode> <dir> [chain] */
#include "crash.h"
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static pthread_t mainth;
static const char *dir;
const char *app_data_dir(void) { return dir; }
const char *app_version(void) { return "t"; }
int app_is_tv(void) { return 0; }
int app_is_main_thread(void) { return pthread_equal(pthread_self(), mainth); }
char *fs_join(char *out, size_t n, const char *d, const char *name) { snprintf(out, n, "%s/%s", d, name); return out; }
int crash_init(void);

__attribute__((noinline)) void boom(void) { volatile int *volatile p = 0; *p = 1; }
__attribute__((noinline)) int recurse(int n)
{
    volatile char buf[1024];
    buf[0] = (char)n;
    return recurse(n + 1) + buf[0];
}
static void *thr_overflow(void *a) { (void)a; crash_thread_enter(); recurse(0); return NULL; }
static void *thr_freeze(void *a) { (void)a; usleep(200000); crash_write_freeze(5000); return NULL; }
__attribute__((noinline)) void busy_main(void) { for (int i = 0; i < 40; i++) usleep(20000); }
static void old_handler(int s) { (void)s; _exit(42); }   /* stands in for debuggerd: must still run after us */

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    dir = argv[2];
    mainth = pthread_self();
    const char *m = argv[1];
    if (argc > 3) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = old_handler;
        sa.sa_flags = SA_ONSTACK;
        sigaction(SIGSEGV, &sa, NULL);
    }
    crash_init();
    if (!strcmp(m, "segv")) boom();
    if (!strcmp(m, "overflow")) recurse(0);
    if (!strcmp(m, "abort")) abort();
    if (!strcmp(m, "thread_overflow")) {
        pthread_t t;
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setstacksize(&at, 256 * 1024);
        pthread_create(&t, &at, thr_overflow, NULL);
        pthread_join(t, NULL);
    }
    if (!strcmp(m, "freeze")) {
        pthread_t t;
        pthread_create(&t, NULL, thr_freeze, NULL);
        busy_main();
        pthread_join(t, NULL);
        crash_freeze_ended(5100);
        return 0;
    }
    return 3;
}
