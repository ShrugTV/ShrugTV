/* media.h on Android: ExoPlayer in android/java/.../ShrugPlayer.java, reached over JNI.
 * Commands are posted to the Java main thread; the getters read ShrugPlayer's volatile fields, so a frame's state
 * queries cost a few field reads and never wait on the player. No bridge: ExoPlayer plays Twitch's HLS itself, so
 * media_prepare hands the URL through. SHRUG_PROBE_VIDEO (env) replaces every URL with a fixed stream, for the
 * feasibility probe without a signed-in live network. Compiles to nothing outside the Android build. */
#ifdef SHRUG_ANDROID
#include "media.h"
#include "app.h"
#include "captions.h"
#include "log.h"
#include "health.h"
#include "mutedparts.h"
#include "quality.h"

#include <SDL2/SDL.h>
#include <jni.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static jclass cls;
static jmethodID m_play, m_stop, m_pause, m_resume, m_seek, m_rate, m_volume, m_quality, m_window, m_quit, m_muted;
static jmethodID m2_play, m2_stop, m2_window, m2_volume;
static jfieldID f_first, f2_state;
static jfieldID f_state, f_pos, f_dur, f_buf, f_live, f_seekable, f_error, f_stats;
static int forced = 0;              /* media_force_error until the next play/stop */
static char forced_why[200];
static char err[300];
static int volume = 100;

/* ShrugPlayer.reportMuted, on Java's main thread: "from-to,from-to" in ms */
JNIEXPORT void JNICALL Java_com_shrug_shrugtv_c_ShrugPlayer_nativeMuted(JNIEnv *e, jclass c, jstring url, jstring parts)
{
    (void)c;
    const char *u = (*e)->GetStringUTFChars(e, url, NULL), *p = (*e)->GetStringUTFChars(e, parts, NULL);
    PlRange r[MUTED_MAX];
    int n = 0;
    for (const char *s = p; u && s && *s && n < MUTED_MAX; n++) {
        char *end;
        r[n].from_ms = strtol(s, &end, 10);
        if (*end != '-') break;
        r[n].to_ms = strtol(end + 1, &end, 10);
        s = *end == ',' ? end + 1 : end;
    }
    if (u && p) muted_put(muted_vod_id(u), r, n);
    if (u) (*e)->ReleaseStringUTFChars(e, url, u);
    if (p) (*e)->ReleaseStringUTFChars(e, parts, p);
}

/* ShrugPlayer's cues, on Java's main thread: the captions' text now */
static void caption_post(void *ud) { captions_say(ud); free(ud); }
JNIEXPORT void JNICALL Java_com_shrug_shrugtv_c_ShrugPlayer_nativeCaption(JNIEnv *e, jclass c, jstring text)
{
    (void)c;
    const char *t = (*e)->GetStringUTFChars(e, text, NULL);
    char *copy = t ? strdup(t) : NULL;
    if (t) (*e)->ReleaseStringUTFChars(e, text, t);
    if (copy) app_post(caption_post, copy);
}

static JNIEnv *env(void) { return (JNIEnv *)SDL_AndroidGetJNIEnv(); }

static int bind(void)
{
    if (cls) return 1;
    JNIEnv *e = env();
    jobject act = (jobject)SDL_AndroidGetActivity();
    if (!e || !act) return 0;
    /* FindClass on a native thread sees only the system classes: load through the activity's class loader */
    jclass ac = (*e)->GetObjectClass(e, act);
    jobject loader = (*e)->CallObjectMethod(e, act,
        (*e)->GetMethodID(e, ac, "getClassLoader", "()Ljava/lang/ClassLoader;"));
    jclass lc = (*e)->GetObjectClass(e, loader);
    jstring name = (*e)->NewStringUTF(e, "com.shrug.shrugtv.c.ShrugPlayer");
    jclass c = (jclass)(*e)->CallObjectMethod(e, loader,
        (*e)->GetMethodID(e, lc, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;"), name);
    (*e)->DeleteLocalRef(e, name);
    (*e)->DeleteLocalRef(e, lc);
    (*e)->DeleteLocalRef(e, loader);
    (*e)->DeleteLocalRef(e, ac);
    (*e)->DeleteLocalRef(e, act);
    if ((*e)->ExceptionCheck(e) || !c) { (*e)->ExceptionClear(e); return 0; }
    m_play = (*e)->GetStaticMethodID(e, c, "play", "(Ljava/lang/String;JZ)V");
    m_stop = (*e)->GetStaticMethodID(e, c, "stop", "()V");
    m_pause = (*e)->GetStaticMethodID(e, c, "pause", "()V");
    m_resume = (*e)->GetStaticMethodID(e, c, "resume", "()V");
    m_seek = (*e)->GetStaticMethodID(e, c, "seek", "(J)V");
    m_rate = (*e)->GetStaticMethodID(e, c, "rate", "(F)V");
    m_volume = (*e)->GetStaticMethodID(e, c, "volume", "(I)V");
    m_quality = (*e)->GetStaticMethodID(e, c, "quality", "(I)V");
    m_window = (*e)->GetStaticMethodID(e, c, "window", "(FFFF)V");
    m_quit = (*e)->GetStaticMethodID(e, c, "quit", "()V");
    m_muted = (*e)->GetStaticMethodID(e, c, "muted", "(Z)V");
    m2_play = (*e)->GetStaticMethodID(e, c, "play2", "(Ljava/lang/String;FFFFI)V");
    m2_stop = (*e)->GetStaticMethodID(e, c, "stop2", "()V");
    m2_window = (*e)->GetStaticMethodID(e, c, "window2", "(FFFF)V");
    m2_volume = (*e)->GetStaticMethodID(e, c, "volume2", "(I)V");
    f_first = (*e)->GetStaticFieldID(e, c, "firstFrameMs", "J");
    f2_state = (*e)->GetStaticFieldID(e, c, "state2", "I");
    f_state = (*e)->GetStaticFieldID(e, c, "state", "I");
    f_pos = (*e)->GetStaticFieldID(e, c, "position", "J");
    f_dur = (*e)->GetStaticFieldID(e, c, "duration", "J");
    f_buf = (*e)->GetStaticFieldID(e, c, "buffered", "J");
    f_live = (*e)->GetStaticFieldID(e, c, "liveOffset", "J");
    f_seekable = (*e)->GetStaticFieldID(e, c, "seekable", "I");
    f_error = (*e)->GetStaticFieldID(e, c, "error", "Ljava/lang/String;");
    f_stats = (*e)->GetStaticFieldID(e, c, "stats", "Ljava/lang/String;");
    if ((*e)->ExceptionCheck(e)) { (*e)->ExceptionDescribe(e); (*e)->ExceptionClear(e); return 0; }
    cls = (jclass)(*e)->NewGlobalRef(e, c);
    (*e)->DeleteLocalRef(e, c);
    return 1;
}

#define CALL(m, ...) do { if (bind()) (*env())->CallStaticVoidMethod(env(), cls, m, ##__VA_ARGS__); } while (0)

static long jlong_field(jfieldID f) { return bind() ? (long)(*env())->GetStaticLongField(env(), cls, f) : -1; }

static int str_field(jfieldID f, char *out, int n)
{
    out[0] = 0;
    if (!bind()) return 0;
    JNIEnv *e = env();
    jstring s = (jstring)(*e)->GetStaticObjectField(e, cls, f);
    if (!s) return 0;
    const char *c = (*e)->GetStringUTFChars(e, s, NULL);
    if (c) { snprintf(out, (size_t)n, "%s", c); (*e)->ReleaseStringUTFChars(e, s, c); }
    (*e)->DeleteLocalRef(e, s);
    return (int)strlen(out);
}

int media_init(const char *app_id) { (void)app_id; return 0; }   /* bound on first use: the activity is up by then */

void media_prepare(const char *master_url, char *out, int n, int ahead, int slot)
{
    LOG_MEDIA_CALL(ahead ? "prepare ahead" : "prepare", master_url, slot, -1);
    (void)ahead;
    (void)slot;
    snprintf(out, (size_t)n, "%s", master_url);
}

void media_release(int slot) { LOG_MEDIA_CALL("release", NULL, slot, -1); (void)slot; }

static void load(const char *url, long start_ms, int at)
{
    const char *probe = getenv("SHRUG_PROBE_VIDEO");
    if (probe && *probe) url = probe;
    forced = 0;
    captions_reset();
    if (!bind()) { snprintf(forced_why, sizeof forced_why, "player not bound"); forced = 1; return; }
    JNIEnv *e = env();
    jstring s = (*e)->NewStringUTF(e, url);
    (*e)->CallStaticVoidMethod(e, cls, m_play, s, (jlong)start_ms, (jboolean)(at ? JNI_TRUE : JNI_FALSE));
    (*e)->DeleteLocalRef(e, s);
    fprintf(stderr, "media (android): play %.120s\n", url);
}

void media_play(const char *hls_url) { LOG_MEDIA_CALL("play", hls_url, -1, -1); load(hls_url, 0, 0); }
void media_play_at(const char *hls_url, long start_ms) { LOG_MEDIA_CALL("play at", hls_url, -1, start_ms); load(hls_url, start_ms, 1); }
void media_stop(void) { LOG_MEDIA_CALL("stop", NULL, -1, -1); forced = 0; CALL(m_stop); }
void media_pump(void) {}
void media_pause(void) { LOG_MEDIA_CALL("pause", NULL, -1, -1); CALL(m_pause); }
void media_resume(void) { LOG_MEDIA_CALL("resume", NULL, -1, -1); CALL(m_resume); }
void media_seek(long ms) { LOG_MEDIA_CALL("seek", NULL, -1, ms); CALL(m_seek, (jlong)ms); }
void media_set_rate(float rate) { CALL(m_rate, (jfloat)rate); }
int media_can_rate(void) { return 1; }
void media_quit(void) { CALL(m_quit); }

void media_set_quality(int max_height)
{
    quality_set_current(max_height);
    CALL(m_quality, (jint)max_height);
}

int media_state(void)
{
    if (forced) return MEDIA_ERROR;
    return bind() ? (*env())->GetStaticIntField(env(), cls, f_state) : MEDIA_IDLE;
}

const char *media_error(void)
{
    if (forced) return forced_why;
    str_field(f_error, err, sizeof err);
    return err;
}

void media_force_error(const char *why)
{
    snprintf(forced_why, sizeof forced_why, "%s", why ? why : "error");
    forced = 1;
    CALL(m_stop);
}

long media_position_ms(void) { return media_state() == MEDIA_IDLE ? -1 : jlong_field(f_pos); }
long media_duration_ms(void) { return jlong_field(f_dur); }
long media_live_offset_ms(void) { return jlong_field(f_live); }
long media_buffered_ms(void) { return jlong_field(f_buf); }
int  media_stats(char *out, int n) { return str_field(f_stats, out, n); }
int  media_live_seekable(void) { return bind() ? (*env())->GetStaticIntField(env(), cls, f_seekable) : 0; }

void media_set_window(Rectf r) { LOG_MEDIA_WINDOW(r); CALL(m_window, (jfloat)r.x, (jfloat)r.y, (jfloat)r.w, (jfloat)r.h); }

void media_set_volume(int pct)
{
    volume = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    CALL(m_volume, (jint)volume);
}

int  media_volume(void) { return volume; }
void media_sim(int what) { (void)what; }          /* PC only */

void media_set_muted(int on) { CALL(m_muted, (jboolean)(on ? JNI_TRUE : JNI_FALSE)); }
int  media_has_picture(void)
{
    int st = media_state();
    return (st == MEDIA_PLAYING || st == MEDIA_PAUSED || st == MEDIA_ENDED) && jlong_field(f_first) >= 0;
}
void media_stop_but(int slot) { LOG_MEDIA_CALL("stop but", NULL, slot, -1); (void)slot; media_stop(); }   /* no bridges here */

int  media2_supported(void) { return 1; }
void media2_play(const char *hls_url, Rectf r, int volume_pct)
{
    LOG_MEDIA_CALL("second play", hls_url, -1, volume_pct);
    if (!bind()) return;
    JNIEnv *e = env();
    jstring s = (*e)->NewStringUTF(e, hls_url);
    (*e)->CallStaticVoidMethod(e, cls, m2_play, s, (jfloat)r.x, (jfloat)r.y, (jfloat)r.w, (jfloat)r.h, (jint)volume_pct);
    (*e)->DeleteLocalRef(e, s);
}
void media2_stop(void) { LOG_MEDIA_CALL("second stop", NULL, -1, -1); CALL(m2_stop); }
int  media2_state(void) { return bind() ? (*env())->GetStaticIntField(env(), cls, f2_state) : MEDIA_IDLE; }
void media2_set_window(Rectf r) { CALL(m2_window, (jfloat)r.x, (jfloat)r.y, (jfloat)r.w, (jfloat)r.h); }
void media2_set_volume(int pct) { CALL(m2_volume, (jint)pct); }

#else
typedef int media_android_unused;   /* ISO C: no empty translation unit */
#endif
