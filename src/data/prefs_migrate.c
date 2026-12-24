/*
 * One-time moves of stored preferences (P02, data-1, settings-2, login_misc-28):
 *
 * 1. prefs.txt of 0.6.x -> prefs.json, run by prefs_load() when there is no prefs.json yet. The port's own keys get
 *    the Android key and value scheme (data.md 6 and 7.2):
 *      quality (0/1080/720/480/360/160/-1)  -> prefs_video_quality_v3 and prefs_VOD_video_quality_v3,
 *                                              "0" auto, "1" up to 1080p, "2" up to 720p, "3" up to 480p
 *                                              (arrays.xml value_video_quality: "4" = source has no 0.6.x value).
 *                                              360p, 160p and audio only have no Android value: "3", the next
 *                                              smaller step (data.md 7.2 proposal); the exact 0.6.x value stays in
 *                                              the unknown key "quality".
 *      pref_chat (1/0)                      -> pref_show_chat (boolean)
 *      pref_lang (0/1/2)                    -> pref_app_language "system" / "en" / "de"
 *      1/0 of every boolean in the schema   -> true/false (pref_prefetch included, settings-24)
 *    Every other line is kept as a string under its key. prefs.txt is left as it is.
 * 2. Android's PrefsMigration.run (prefs/PrefsMigration.kt): pref_filter_predit_bots on -> pref_filter_bots on, then
 *    the old key goes. Run after every load; nothing happens while the old key is absent.
 * 3. The clock of the player is one list since: "Show clock" or "Show local time" switched off
 *    becomes the value "off" of pref_clock_time_format, then the old switches go. Run with 2.
 */
#include "prefs.h"
#include "prefs_schema.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* prefs.c */
void prefs__put_bool(const char *key, int v);
void prefs__put_str(const char *key, const char *v);
void prefs__remove(const char *key);
int  prefs__get_text(const char *key, char *out, size_t n, int *is_bool);

#define Q_LIVE "prefs_video_quality_v3"
#define Q_VOD  "prefs_VOD_video_quality_v3"
#define Q_OLD  "quality"

/* 0.6.x maximum height -> the Android list value; *exact = 0 when Android has no such step */
static const char *quality_value(int h, int *exact)
{
    *exact = 1;
    switch (h) {
    case 0: return "0";
    case 1080: return "1";
    case 720: return "2";
    case 480: return "3";
    default: *exact = 0; return "3";
    }
}

static const char *lang_value(int l) { return l == 1 ? "en" : l == 2 ? "de" : "system"; }

static int is_bool_key(const char *key)
{
    PrefId id = pref_id(key);
    return id != PREF_NONE && pref_def(id)->type == PT_BOOL;
}

/* Writes one 0.6.x key/value in the Android scheme */
static void migrate_set(const char *key, const char *value)
{
    if (!strcmp(key, Q_OLD)) {
        int exact;
        const char *v = quality_value(atoi(value), &exact);
        prefs__put_str(Q_LIVE, v);
        prefs__put_str(Q_VOD, v);
        if (exact) prefs__remove(Q_OLD);
        else prefs__put_str(Q_OLD, value);
    } else if (!strcmp(key, "pref_chat")) {
        prefs__put_bool("pref_show_chat", atoi(value) != 0 || !strcmp(value, "true"));
    } else if (!strcmp(key, "pref_lang")) {
        prefs__put_str("pref_app_language", lang_value(atoi(value)));
    } else if (is_bool_key(key) && (!strcmp(value, "1") || !strcmp(value, "true"))) {
        prefs__put_bool(key, 1);
    } else if (is_bool_key(key) && (!strcmp(value, "0") || !strcmp(value, "false"))) {
        prefs__put_bool(key, 0);
    } else {
        prefs__put_str(key, value);
    }
}

int prefs__migrate_txt(const char *text)
{
    int n = 0;
    const char *p = text;
    while (p && *p) {
        const char *end = strchr(p, '\n');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        char *line = malloc(len + 1);
        if (!line) break;
        memcpy(line, p, len);
        line[len] = 0;
        if (len && line[len - 1] == '\r') line[len - 1] = 0;
        char *eq = strchr(line, '=');
        if (eq && eq != line) {
            *eq = 0;
            migrate_set(line, eq + 1);
            n++;
        }
        free(line);
        p = end ? end + 1 : NULL;
    }
    return n;
}

static int migrate_clock(void)
{
    static const char *const OLD[] = { "pref_clock_showclock", "pref_clock_showlocal" };
    int n = 0;
    for (size_t i = 0; i < sizeof OLD / sizeof OLD[0]; i++) {
        char v[16];
        int is_bool = 0;
        if (!prefs__get_text(OLD[i], v, sizeof v, &is_bool)) continue;
        if (is_bool && !strcmp(v, "false")) prefs__put_str("pref_clock_time_format", "off");
        prefs__remove(OLD[i]);
        n = 1;
    }
    return n;
}

int prefs__migrate_android(void)
{
    char v[16];
    int is_bool = 0, clock = migrate_clock();
    if (!prefs__get_text("pref_filter_predit_bots", v, sizeof v, &is_bool)) return clock;
    /* getBoolean on another stored type throws; PrefsMigration's runCatching makes that "false" */
    if (is_bool && !strcmp(v, "true")) prefs__put_bool("pref_filter_bots", 1);
    prefs__remove("pref_filter_predit_bots");
    return 1;
}
