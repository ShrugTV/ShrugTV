/* Package-local header of P18 (ARCHITECTURE.md 8.4: included only by P18's own files). Destination:
 * src/play/quality.h. Stream qualities as the Android app has them (player_live.md 7.2, 7.3; player_live-v6):
 * the list of a master playlist (PlaybackUrlResolver.qualitiesFromMaster), the height cap of the quality setting
 * (QualityController.applyPreference), the variant played within it, and the menu names (QualityMatch). Pure C, unit
 * tested in tests/test_quality.c; only quality_set_current/quality_current keep state (an atomic int). */
#ifndef SHRUG_QUALITY_H
#define SHRUG_QUALITY_H

#include <stddef.h>

typedef struct {
    char name[48];          /* "Auto", "1080p60 (source)", "720p60", "audio_only" (Twitch's raw NAME) */
    char url[1200];         /* "Auto": the master itself; else the variant playlist */
    int height, fps;        /* RESOLUTION / FRAME-RATE, else from the name; 0 = none (audio only) */
    long bandwidth;         /* BANDWIDTH of the EXT-X-STREAM-INF, 0 = unknown */
    int audio_only;
} QVariant;

#define QUALITY_MAX 16

/* qualitiesFromMaster: [0] = "Auto" with master_url, then every NAME="..." with the next http...m3u8 URL after it,
 * PREMIUM_CONTENT skipped, "audio_only"/"Audio Only" moved to the end. An empty or error body gives only "Auto".
 * Returns the count (>= 1 unless max < 1). */
int  quality_from_master(const char *master, const char *master_url, QVariant *out, int max);
/* prefs_video_quality_v3 / prefs_VOD_video_quality_v3 value -> the height cap: "2" 720, "3" 480, every other value
 * ("0" auto, "1", "4" source, garbage) 1080 (QualityController.kt:177-188). */
int  quality_cap(int pref_value);
/* The variant to play under a cap (> 0: highest BANDWIDTH whose height is <= cap; 0: no cap; -1: audio only):
 * index into v (never 0, "Auto"), or -1 when v has no variant. Nothing within the cap: the smallest picture, like a
 * track selector that may exceed its constraints. Audio only without such a variant: the smallest picture. */
int  quality_pick(const QVariant *v, int n, int cap);
/* QualityMatch.parse: "(\d{3,4})p(\d{2,3})?" -> height, fps (30 when missing); 0 when the name has none. */
int  quality_parse_name(const char *name, int *height, int *fps);
int  quality_is_audio_only(const char *name);
/* QualityMatch.displayName: audio only -> audio_word; "(source)" (any case) -> "(<source_word>)"; else unchanged. */
void quality_display_name(const char *name, const char *source_word, const char *audio_word, char *out, size_t n);

/* The cap of the item that plays: set by media_set_quality (menu, audio only) and reset by the start path to the
 * setting's cap on every new item (the menu choice does not carry over, player_live.md 7.3). Any thread. */
void quality_set_current(int cap);
int  quality_current(void);

#endif
