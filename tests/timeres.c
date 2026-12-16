/* Linked into every test program by tools/build.py run_tests (not a test itself: no test_ prefix).
 * Windows sleeps in steps of its timer resolution, about 15.6 ms by default, so the tests' Sleep(1) and sleep_ms(1)
 * wait loops took 15 times longer than written: test_img alone ran 30 s (measured 2026-12-15).
 * timeBeginPeriod(1) is per process since Windows 10 2004 and ends with it. */
#ifdef _WIN32
#include <windows.h>
#include <timeapi.h>

__attribute__((constructor)) static void timeres_init(void) { timeBeginPeriod(1); }
#endif
