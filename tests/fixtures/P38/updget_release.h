/* A release for tests/test_updget.c: 5 000 000 bytes, byte i = i * 7 + (i >> 11), signed with the test key of
 * tests/net/P38/install/make.py. NOSIZE: the signed comment names no sizes. SMALL: the first 1000 bytes. */
#define REL_KEY "RWRURVNULS0tLXIwCizIsvVm3X6ao6sffZEBRD1QxYycCoTi6T2lXDV/"
#define REL_SUMS \
    "e75e1e33902992c3de4c797553354a79c0449ded94a8361ead0798b0f8af85bd  app.bin\n" \
    "e75e1e33902992c3de4c797553354a79c0449ded94a8361ead0798b0f8af85bd  gone.bin\n"
#define REL_SIG \
    "untrusted comment: signature from the ShrugTV release key\n" \
    "RURURVNULS0tLc1rBNF3RqFHvB6ucyBy3G4/n2gncs6idgs7PkVGOmVk6jogrW6kQmJUCiNihPwr9iOhFIq+C/mIZcBWI5dAvAI=\n" \
    "trusted comment: ShrugTV 9 app.bin=5000000 gone.bin=5000000\n" \
    "ujY/f4u1gJL42AiNMgnwSWreOxgqD2YgfftWNKxIe1AS3loaZU+YkxBHMhVCFh9DQWKcKEGkW7s22NVS8s9EBw==\n"
#define REL_SUMS_NOSIZE \
    "e75e1e33902992c3de4c797553354a79c0449ded94a8361ead0798b0f8af85bd  app.bin\n"
#define REL_SIG_NOSIZE \
    "untrusted comment: signature from the ShrugTV release key\n" \
    "RURURVNULS0tLdBtBiA9uqF6Jvgj/oQQSKYPyS+KEwVqk/kSCm8Flj54JNcW7D9TtgRjGrhGX5gE1jKxCkZDIlVvjA13DYkmsAo=\n" \
    "trusted comment: ShrugTV 9\n" \
    "J3M47yh2ZNn7AUhopuhrbsW03nl5OVE9gUiWv6xVsiQkbsR+3CS4jyTVDXdOf0tGn61lgf5IK9v8oiEIIkNHAw==\n"
#define REL_SUMS_SMALL \
    "89f4ff56a25dd1db06a4ce6033603775d705fb96f30f8693733fef602a1ca532  app.bin\n"
#define REL_SIG_SMALL \
    "untrusted comment: signature from the ShrugTV release key\n" \
    "RURURVNULS0tLQcMsjdb/EYnuAmUFc1wdPSEu4+aHiBsFxD97+l9eo4buOZnecDCYnobAuBvPFwCaxhPDrw61KFC/UtZWEjpMQw=\n" \
    "trusted comment: ShrugTV 9 app.bin=1000\n" \
    "HqqQAyuE9HRk15XZG6ZO0ZiPSWRVxmHzTryLU2fwBDEP2BC4wuQTn9UIFwKp1+XW0TWU1WPLZM8hZJTm+Dz3Dg==\n"
