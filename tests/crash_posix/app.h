/* Stand-ins for the app's headers: tools/test_crash_posix.py builds src/services/crash.c alone with gcc in WSL */
#pragma once
int app_is_main_thread(void);
const char *app_data_dir(void);
const char *app_version(void);
int app_is_tv(void);
