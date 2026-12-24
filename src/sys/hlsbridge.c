#include "hlsbridge.h"
#include "app.h"
#include "bridgeutil.h"
#include "crash.h"
#include "fsutil.h"
#include "minutelog.h"
#include "net.h"
#include "playerr.h"
#include "captions.h"
#include "mutedparts.h"
#include "playlist.h"
#include "quality.h"

#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>

#include <arpa/inet.h>
#include <dlfcn.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

/* ---- FFmpeg from the TV, opened at run time --------------------------------------------------------------------- */

static struct {
    AVFormatContext *(*alloc_context)(void);
    int (*open_input)(AVFormatContext **, const char *, const AVInputFormat *, AVDictionary **);
    int (*find_stream_info)(AVFormatContext *, AVDictionary **);
    int (*read_frame)(AVFormatContext *, AVPacket *);
    void (*close_input)(AVFormatContext **);
    int (*alloc_output_context2)(AVFormatContext **, const AVOutputFormat *, const char *, const char *);
    AVStream *(*new_stream)(AVFormatContext *, const AVCodec *);
    int (*write_header)(AVFormatContext *, AVDictionary **);
    int (*interleaved_write_frame)(AVFormatContext *, AVPacket *);
    int (*write_frame)(AVFormatContext *, AVPacket *);
    void (*free_context)(AVFormatContext *);
    AVIOContext *(*avio_alloc_context)(unsigned char *, int, int, void *, int (*)(void *, uint8_t *, int),
                                       int (*)(void *, const uint8_t *, int), int64_t (*)(void *, int64_t, int));
    void (*avio_context_free)(AVIOContext **);
    void (*avio_flush)(AVIOContext *);
    const AVInputFormat *(*find_input_format)(const char *);
    int (*parameters_copy)(AVCodecParameters *, const AVCodecParameters *);
    AVPacket *(*packet_alloc)(void);
    void (*packet_free)(AVPacket **);
    void (*packet_unref)(AVPacket *);
    void *(*malloc)(size_t);
    void (*free)(void *);
    int (*dict_set)(AVDictionary **, const char *, const char *, int);
    void (*dict_free)(AVDictionary **);
    int64_t (*rescale_q)(int64_t, AVRational, AVRational);
    int (*strerror)(int, char *, size_t);
    void (*log_set_callback)(void (*)(void *, int, const char *, va_list));
} F;

static int ff_ready;
static unsigned ff_version;

static long mono_ms(void);

/* FFmpeg's own messages (warnings and worse) into the app's log: the first of a kind each minute, the rest as one line
 * with their number (3888 of a run's 3889 were the same two, one pair per segment) */
static MinuteLog ff_min = { .what = "ffmpeg", .lines = 1 };
static pthread_mutex_t ff_lock = PTHREAD_MUTEX_INITIALIZER;

static void ff_sum(int end)
{
    char sum[512];
    pthread_mutex_lock(&ff_lock);
    int over = minutelog_sum(&ff_min, (uint32_t)mono_ms(), end, sum, sizeof sum);
    pthread_mutex_unlock(&ff_lock);
    if (over) fprintf(stderr, "%s\n", sum);
}

static void ff_log(void *ctx, int level, const char *fmt, va_list ap)
{
    (void)ctx;
    if (level > AV_LOG_WARNING) return;
    char line[300], kind[MINUTELOG_NAME];
    vsnprintf(line, sizeof line, fmt, ap);
    line[strcspn(line, "\r\n")] = 0;
    if (!line[0]) return;
    minutelog_shape(line, kind, sizeof kind);
    ff_sum(0);
    pthread_mutex_lock(&ff_lock);
    int own = minutelog_add(&ff_min, (uint32_t)mono_ms(), kind, 0);
    pthread_mutex_unlock(&ff_lock);
    if (own) fprintf(stderr, "ffmpeg: %s\n", line);
}

/* The last two TS streams handed to the TV's player as they are, for bridge__no_lib */
static pthread_mutex_t no_lib_lock = PTHREAD_MUTEX_INITIALIZER;
static char no_lib_url[2][4400];

static void note_no_lib(const char *url)
{
    pthread_mutex_lock(&no_lib_lock);
    if (strcmp(url, no_lib_url[0])) {
        memcpy(no_lib_url[1], no_lib_url[0], sizeof no_lib_url[1]);
        snprintf(no_lib_url[0], sizeof no_lib_url[0], "%s", url);
    }
    pthread_mutex_unlock(&no_lib_lock);
}

/* The functions of F from the three libraries (one file when they are the app's own); 0 = all there */
static int ff_load(void *u, void *c, void *f)
{
#define SYM(lib, field, name) if (!(*(void **)&F.field = dlsym(lib, name))) { fprintf(stderr, "bridge: %s missing\n", name); return -1; }
    SYM(f, alloc_context, "avformat_alloc_context");
    SYM(f, open_input, "avformat_open_input");
    SYM(f, find_stream_info, "avformat_find_stream_info");
    SYM(f, read_frame, "av_read_frame");
    SYM(f, close_input, "avformat_close_input");
    SYM(f, alloc_output_context2, "avformat_alloc_output_context2");
    SYM(f, new_stream, "avformat_new_stream");
    SYM(f, write_header, "avformat_write_header");
    SYM(f, interleaved_write_frame, "av_interleaved_write_frame");
    SYM(f, write_frame, "av_write_frame");
    SYM(f, free_context, "avformat_free_context");
    SYM(f, avio_alloc_context, "avio_alloc_context");
    SYM(f, avio_context_free, "avio_context_free");
    SYM(f, avio_flush, "avio_flush");
    SYM(f, find_input_format, "av_find_input_format");
    SYM(c, parameters_copy, "avcodec_parameters_copy");
    SYM(c, packet_alloc, "av_packet_alloc");
    SYM(c, packet_free, "av_packet_free");
    SYM(c, packet_unref, "av_packet_unref");
    SYM(u, malloc, "av_malloc");
    SYM(u, free, "av_free");
    SYM(u, dict_set, "av_dict_set");
    SYM(u, dict_free, "av_dict_free");
    SYM(u, rescale_q, "av_rescale_q");
    SYM(u, strerror, "av_strerror");
    SYM(u, log_set_callback, "av_log_set_callback");
#undef SYM
    F.log_set_callback(ff_log);
    unsigned (*version)(void) = (unsigned (*)(void))dlsym(f, "avformat_version");
    ff_version = version ? version() : 0;
    ff_ready = 1;
    return 0;
}

/* The app's own small FFmpeg first (lib/libshrugff.so, tools/ffmpeg_lg.py): only webOS 26 has
 * FFmpeg 6 (libavformat.so.60), older ones 58 or 59, and the next may have another. Then the TV's. Without either a TS
 * stream goes to the TV's player as it is (bridge__no_lib). The file "dev_ffmpeg" with "tv" in it (developer switch, in
 * the app folder) takes the TV's first, to compare the start times. */
int bridge_init(void)
{
    char path[600];
    char *t = fs_read_all(fs_join(path, sizeof path, app_data_dir(), "dev_ffmpeg"), NULL);
    int tv_first = t && !strncmp(t, "tv", 2);
    free(t);
    for (int i = 0; i < 2 && !ff_ready; i++) {
        long at = mono_ms();
        int own = i == tv_first;
        if (own) {
            void *lib = dlopen("libshrugff.so", RTLD_NOW | RTLD_LOCAL);
            if (!lib) fprintf(stderr, "bridge: no FFmpeg of our own: %s\n", dlerror());
            else ff_load(lib, lib, lib);
        } else {
            void *u = dlopen("libavutil.so.58", RTLD_NOW | RTLD_GLOBAL);
            void *c = dlopen("libavcodec.so.60", RTLD_NOW | RTLD_GLOBAL);
            void *f = dlopen("libavformat.so.60", RTLD_NOW | RTLD_GLOBAL);
            if (!u || !c || !f) fprintf(stderr, "bridge: no FFmpeg 6 on this TV: %s\n", dlerror());
            else ff_load(u, c, f);
        }
        if (ff_ready)
            fprintf(stderr, "bridge: %s FFmpeg (libavformat %u.%u.%u) loaded in %ld ms\n", own ? "own" : "the TV's",
                    ff_version >> 16, ff_version >> 8 & 255, ff_version & 255, mono_ms() - at);
    }
    return ff_ready ? 0 : -1;
}

/* ---- Fragments shared between the remuxer and the server -------------------------------------------------------- */

#define RING 48                  /* places; how many are used: ring_keep */
#define KEEP 16                  /* fragments held at most, about 32 s */
/* Source segments fed in before the TV loads: with the endless stream four started 8 of 8 at 1.8 to 2.2 s; two were slower (2.2 to 2.8 s) and the player buffered again */
#define START_SEGMENTS 4
/* With low latency the live start joins this many segments before the edge instead (bridge_set_live_lead,
 *): Twitch's prefetch segments keep the TV fed, and the lead of four cost 8 s behind live */
static int live_lead = START_SEGMENTS;
/* Developer switch for measurements on the TV: the file dev_lead in the app folder, read at every
 * live start. "2", "3" or "4" = exactly that lead (a prepared start gets no second fragment); "whole" in it = complete
 * fragments only, as until 3.8.0; "pieces" = the segments still being made are handed on while they download, and the
 * buffers count seconds instead of fragments (read for a recording too). No file = the normal start */
static volatile int dev_lead, dev_whole, dev_pieces;
static int lead_now(void) { return dev_lead ? dev_lead : live_lead; }

typedef struct {
    unsigned char *data;
    size_t len, cap;
} Bytes;

static void bytes_add(Bytes *b, const void *p, size_t n)
{
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 65536;
        while (cap < b->len + n) cap *= 2;
        unsigned char *grown = realloc(b->data, cap);
        if (!grown) return;
        b->data = grown;
        b->cap = cap;
    }
    memcpy(b->data + b->len, p, n);
    b->len += n;
}

typedef struct {
    long seq;
    double duration;
    double start;       /* media time of the fragment (s) */
    char pdt[40];       /* EXT-X-PROGRAM-DATE-TIME of the source segment */
    Bytes bytes;
} Fragment;


/* ---- Remux: TS segment in memory -> fMP4 fragment ---------------------------------------------------------------- */

/*
 * Two bridges: one carries the stream that plays, the other prepares the next one (the card in focus, or the neighbour
 * to zap to). All their state lives in one struct; every thread and every public call sets `self` to its instance, so
 * the code below reads the fields by their plain names (macros after the struct).
 */
#define BRIDGES 2
#define LIVE_KEEP 8              /* fragments a live bridge keeps for its TV (trim); a recording keeps the ring */
#define CONNS 4
typedef struct Bridge {
    pthread_mutex_t lock_;
    pthread_cond_t ts_more_, frag_more_;
    Bytes init_segment_;
    Fragment ring_[RING];
    long next_seq_;              /* sequence number the next fragment gets */
    volatile int running_;
    volatile int halts_;         /* bridge_halt calls so far (bridge_halts) */
    int started_;
    pthread_t producer_, server_, remuxer_;
    int has_producer_, has_server_, has_remuxer_;    /* bridge_stop has it to join (start_threads) */
    int listen_fd_, port_;
    char variant_url_[4400];
    Bytes *write_target_;        /* where the muxer's output goes right now */
    AVFormatContext *oc_;
    AVIOContext *out_pb_;
    int out_video_, out_audio_;
    int write_errors_;
    uint8_t asc_[2];
    int have_asc_;
    Bytes ts_in_;                /* downloaded TS bytes not read yet, from ts_pos on */
    size_t ts_pos_;
    char first_pdt_[40];         /* program date of the first segment fed in */
    double first_pdt_secs_;
    int passthrough_;
    double passthrough_start_;
    volatile int ended_;         /* the playlist had EXT-X-ENDLIST: the stream ends after the last fragment (live-v1) */
    volatile int remux_done_;    /* the remuxer stored its last fragment */
    int vod_mode_;               /* bridge_resolve_vod: only the server, with vod_text_ at /vod.m3u8 */
    char *vod_text_;
    /* Remuxing VOD mode: the C3 plays no TS recording directly, so a recording runs through
     * the live path, from the segment that holds the start, paced by what the TV has read */
    int vod_remux_;
    PlSeg *vod_segs_;
    int vod_nsegs_, vod_first_;
    int64_t vod_skip_;           /* 90 kHz to drop at the start of the first segment (the start inside it) */
    double vod_base_;            /* recording time (s) of the stream's media time 0 */
    long sent_seq_;              /* next fragment /live.mp4 sends: what the TV has read */
    char vod_master_[4400];
    char vod_variant_[4400];     /* the recording's media playlist, reloaded while it grows */
    int vod_growing_;
    double served_from_;         /* media time (s) of the first fragment /live.mp4 sent on its latest connection */
    long vod_seg_ms_;            /* fetch time of the first segment (measurement) */
    /* Set by bridge_halt and bridge_stop, cleared when the slot starts again: the slot's downloads end at once
     * (net_request_cancel) instead of running into their 20 s timeout */
    volatile int cancel_;
    /* The media playlist bridge_resolve fetched to tell TS from fMP4, handed to the producer's first round: it was
     * fetched again right after (312 ms and 61 ms on the C3, 2026-12-09) */
    char *first_pl_;
    size_t first_pl_len_;
    long first_pl_at_;
    /* The fragment the remuxer still writes. It closes at the next key frame, which only the next
     * segment brings, about 2 s later; its half-second parts (moof + mdat) are complete long before, and a live TV gets
     * them at once: the same bytes in the same order, 1.5 s earlier, so the TV holds that much more at the same distance
     * to live. The remuxer adds to it under the lock. */
    Bytes open_;
    size_t open_len_;            /* of it: whole parts */
    double open_until_;          /* media time (s) they reach up to */
    unsigned run_;               /* starts of this slot: a connection of an earlier one ends */
    long conn_[CONNS];           /* live connections: the fragment each sends next, + 1; 0 = free (trim) */
    int stored_;                 /* fragments since the last "holds" line */
} Bridge;

static Bridge bridges[BRIDGES];
static __thread Bridge *self;

#define lock (self->lock_)
#define ts_more (self->ts_more_)
#define frag_more (self->frag_more_)
#define init_segment (self->init_segment_)
#define ring (self->ring_)
#define next_seq (self->next_seq_)
#define running (self->running_)
#define started (self->started_)
#define producer (self->producer_)
#define server (self->server_)
#define remuxer (self->remuxer_)
#define has_producer (self->has_producer_)
#define has_server (self->has_server_)
#define has_remuxer (self->has_remuxer_)
#define listen_fd (self->listen_fd_)
#define port (self->port_)
#define variant_url (self->variant_url_)
#define write_target (self->write_target_)
#define oc (self->oc_)
#define out_pb (self->out_pb_)
#define out_video (self->out_video_)
#define out_audio (self->out_audio_)
#define write_errors (self->write_errors_)
#define asc (self->asc_)
#define have_asc (self->have_asc_)
#define ts_in (self->ts_in_)
#define ts_pos (self->ts_pos_)
#define first_pdt (self->first_pdt_)
#define first_pdt_secs (self->first_pdt_secs_)
#define passthrough (self->passthrough_)
#define passthrough_start (self->passthrough_start_)
#define ended (self->ended_)
#define remux_done (self->remux_done_)
#define vod_mode (self->vod_mode_)
#define vod_text (self->vod_text_)
#define vod_remux (self->vod_remux_)
#define vod_segs (self->vod_segs_)
#define vod_nsegs (self->vod_nsegs_)
#define vod_first (self->vod_first_)
#define vod_skip (self->vod_skip_)
#define vod_base (self->vod_base_)
#define sent_seq (self->sent_seq_)
#define vod_master (self->vod_master_)
#define vod_variant (self->vod_variant_)
#define vod_growing (self->vod_growing_)
#define served_from (self->served_from_)
#define vod_seg_ms (self->vod_seg_ms_)
#define cancel_now (self->cancel_)
#define first_pl (self->first_pl_)
#define first_pl_len (self->first_pl_len_)
#define first_pl_at (self->first_pl_at_)
#define open_frag (self->open_)
#define open_len (self->open_len_)
#define open_until (self->open_until_)
#define run_no (self->run_)
#define conn (self->conn_)

/* The slot the TV plays (bridge__set_playing); its fetches go first through the net gate */
static volatile int playing_slot = -1;
static volatile BridgePlaylistHook playlist_hook;
static volatile BridgeMasterHook master_hook;

static NetPrio slot_prio(void)
{
    return (int)(self - bridges) == playing_slot ? NETP_PLAY : NETP_PREFETCH;
}

/* A bridge request through the priority gate: the playing slot at NETP_PLAY, the prepared one at NETP_PREFETCH
 * (cr_P07.md 1); 20 s as the legacy form had (a 10 s total could cut a segment download on the TV) */
static long mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* The abort flag of the bridge this thread works for (its producer, or bridge_resolve while it runs); NULL on other
 * threads (bridge_prepare_vod on a worker), whose requests nobody aborts */
static __thread const volatile int *t_cancel;

/* bridge_expect_halts: the slot's halt count the caller's request was made at, -1 = not given */
static __thread int t_halts = -1;

static void fetch(const char *url, Buf *out)
{
    NetOpts o = { slot_prio(), 20000, NULL, NULL, NULL, NET_MAX_MEDIA };
    net_request_cancel(url, &o, t_cancel, out);
}

/* ---- A segment while it is still being made (developer switch "pieces") ----
 * Twitch lists the next two segments before they are complete ("prefetch") and sends their bytes as they are made: the
 * first after 18 ms, the last 995 ms later (median of 18,844 on the C3). Handed on as they come, the TV has them up to
 * a segment earlier at the same distance to live. Not measured on the C3 yet, so off. */
static void feed(const char *data, size_t len);

typedef struct {
    size_t skip;                 /* what an earlier try already fed */
    size_t got;                  /* bytes of the segment so far */
    long asked, first, fed;      /* mono_ms: asked for, first byte, last hand-over */
    Bytes wait;                  /* collected: 64 KB or 100 ms at a time */
} Piece;

static void piece_out(Piece *p)
{
    if (p->wait.len) feed((const char *)p->wait.data, p->wait.len);
    p->wait.len = 0;
    p->fed = mono_ms();
}

static int piece_in(void *ud, const char *data, size_t n)
{
    Piece *p = ud;
    if (!p->first) p->first = mono_ms();
    size_t over = p->got < p->skip ? p->skip - p->got : 0;
    p->got += n;
    if (over >= n) return 0;
    bytes_add(&p->wait, data + over, n - over);
    if (p->wait.len >= 65536 || mono_ms() - p->fed >= 100) piece_out(p);
    return 0;
}

static void fetch_pieces(const char *url, Piece *p, Buf *out)
{
    NetOpts o = { slot_prio(), 20000, NULL, NULL, NULL, NET_MAX_MEDIA };
    p->asked = mono_ms();
    if (net_request_stream(url, &o, t_cancel, piece_in, p, out) != 0) out->status = 0;   /* broke off */
    piece_out(p);
    free(p->wait.data);
}

/* ---- Start segments in parallel ----
 * The first round fed its START_SEGMENTS one after another (443, 132, 136 and 92 ms on the C3, 2026-12-09). The
 * producer now fetches the first itself and hands the others to a small pool of threads that live as long as the
 * app: each keeps its libcurl handle, so the connection to the segment host stays warm from one start to the next.
 * The producer still feeds them in playlist order. A job still queued when the producer needs it runs on the
 * producer itself, so a busy pool (the other slot's start) never makes it wait longer than fetching it alone. */
#define POOL_THREADS (START_SEGMENTS - 1)

typedef struct SegJob {
    int index;                   /* the segment's place in the playlist (produce's count) */
    char *url;
    NetOpts o;
    const volatile int *cancel;
    Buf out;
    int state;                   /* 0 queued, 1 running, 2 done */
    struct SegJob *next;
} SegJob;

static pthread_mutex_t pool_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pool_work = PTHREAD_COND_INITIALIZER, pool_done = PTHREAD_COND_INITIALIZER;
static SegJob *pool_head;
static int pool_threads;

static void *pool_main(void *arg)
{
    (void)arg;
    crash_thread_enter();   /* */
    for (;;) {
        pthread_mutex_lock(&pool_lock);
        while (!pool_head) pthread_cond_wait(&pool_work, &pool_lock);
        SegJob *j = pool_head;
        pool_head = j->next;
        j->state = 1;
        pthread_mutex_unlock(&pool_lock);
        net_request_cancel(j->url, &j->o, j->cancel, &j->out);
        pthread_mutex_lock(&pool_lock);
        j->state = 2;
        pthread_cond_broadcast(&pool_done);
        pthread_mutex_unlock(&pool_lock);
    }
    return NULL;
}

/* 1 = queued; 0 = no pool thread (the caller fetches it itself) */
static int pool_submit(SegJob *j)
{
    pthread_mutex_lock(&pool_lock);
    while (pool_threads < POOL_THREADS) {
        pthread_t th;
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&at, 256 * 1024);
        int rc = pthread_create(&th, &at, pool_main, NULL);
        pthread_attr_destroy(&at);
        if (rc != 0) break;
        pool_threads++;
    }
    if (!pool_threads) { pthread_mutex_unlock(&pool_lock); return 0; }
    j->state = 0;
    j->next = NULL;
    SegJob **pp = &pool_head;
    while (*pp) pp = &(*pp)->next;
    *pp = j;
    pthread_cond_signal(&pool_work);
    pthread_mutex_unlock(&pool_lock);
    return 1;
}

/* Until j is done; a job no pool thread has taken yet is fetched here */
static void pool_wait(SegJob *j)
{
    pthread_mutex_lock(&pool_lock);
    if (j->state == 0) {
        for (SegJob **pp = &pool_head; *pp; pp = &(*pp)->next)
            if (*pp == j) { *pp = j->next; break; }
        j->state = 1;
        pthread_mutex_unlock(&pool_lock);
        net_request_cancel(j->url, &j->o, j->cancel, &j->out);
        pthread_mutex_lock(&pool_lock);
        j->state = 2;
    }
    while (j->state != 2) pthread_cond_wait(&pool_done, &pool_lock);
    pthread_mutex_unlock(&pool_lock);
}

/* The first round's start segments after the first (bu_join, up to the last complete one) go to the
 * pool; returns how many jobs were queued */
static int start_jobs(const char *text, int prefetches, SegJob *jobs)
{
    int n = 0;
    NetPrio prio = slot_prio();
    BuWalk w;
    bu_walk(&w, text, prefetches);
    int first = bu_join(w.complete, lead_now());
    while (n < lead_now() - 1 && bu_walk_next(&w) && !w.prefetch) {
        if (w.index <= first) continue;
        SegJob *j = &jobs[n];
        memset(j, 0, sizeof *j);
        j->index = w.index;
        j->url = strndup(w.url, w.len);
        if (!j->url) break;
        NetOpts o = { prio, 20000, NULL, NULL, NULL, NET_MAX_MEDIA };
        j->o = o;
        j->cancel = &cancel_now;
        if (pool_submit(j)) n++;
        else { free(j->url); break; }
    }
    return n;
}

/* ---- Init segment beside the start segments ----
 * A passthrough start fetched the init segment (EXT-X-MAP) first and only then its first segment, 40-70 ms in a row on
 * the C3 (2026-12-11). Now the first round hands it to the pool before the start segments and fetches its first
 * segment meanwhile; the init segment is needed only when the first fragment is stored. The last few init segments are
 * kept by their URI (one per variant): a start of the same variant again (a reload, a zap back, a quality change back)
 * takes it without a request. */
#define INIT_KEEP 4

static pthread_mutex_t init_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { char uri[2048]; Bytes data; long at; } init_kept[INIT_KEEP];

/* The kept init segment of uri into out (the slot's lock is taken by the caller); 1 = found */
static int init_take(const char *uri, Bytes *out)
{
    int found = 0;
    pthread_mutex_lock(&init_lock);
    for (int i = 0; i < INIT_KEEP && !found; i++)
        if (init_kept[i].data.len && !strcmp(init_kept[i].uri, uri)) {
            bytes_add(out, init_kept[i].data.data, init_kept[i].data.len);
            init_kept[i].at = mono_ms();
            found = 1;
        }
    pthread_mutex_unlock(&init_lock);
    return found;
}

static void init_keep(const char *uri, const void *data, size_t len)
{
    if (strlen(uri) >= sizeof init_kept[0].uri || !len) return;
    pthread_mutex_lock(&init_lock);
    int k = -1;
    for (int i = 0; i < INIT_KEEP && k < 0; i++) if (!strcmp(init_kept[i].uri, uri)) k = i;
    for (int i = 0; i < INIT_KEEP && k < 0; i++) if (!init_kept[i].data.len) k = i;
    if (k < 0) {
        k = 0;
        for (int i = 1; i < INIT_KEEP; i++) if (init_kept[i].at - init_kept[k].at < 0) k = i;
    }
    init_kept[k].data.len = 0;
    bytes_add(&init_kept[k].data, data, len);
    snprintf(init_kept[k].uri, sizeof init_kept[k].uri, "%s", uri);
    init_kept[k].at = mono_ms();
    pthread_mutex_unlock(&init_lock);
}

/* First round of a passthrough start: the init segment kept (stored at once, 0) or queued on the pool (1, *job set);
 * without a pool thread it is fetched here (0) */
static int init_start(const char *text, SegJob *job)
{
    char uri[2048];
    if (!bu_map_uri(text, uri, sizeof uri)) return 0;
    pthread_mutex_lock(&lock);
    int kept = init_take(uri, &init_segment);
    pthread_mutex_unlock(&lock);
    if (kept) {
        fprintf(stderr, "bridge %d: init segment kept\n", (int)(self - bridges));
        return 0;
    }
    memset(job, 0, sizeof *job);
    job->url = strdup(uri);
    if (!job->url) return 0;
    NetOpts o = { slot_prio(), 20000, NULL, NULL, NULL, NET_MAX_MEDIA };
    job->o = o;
    job->cancel = &cancel_now;
    if (pool_submit(job)) return 1;
    net_request_cancel(job->url, &job->o, job->cancel, &job->out);
    job->state = 2;
    if (job->out.status == 200 && job->out.len) {
        pthread_mutex_lock(&lock);
        bytes_add(&init_segment, job->out.data, job->out.len);
        pthread_mutex_unlock(&lock);
        init_keep(job->url, job->out.data, job->out.len);
    }
    buf_free(&job->out);
    free(job->url);
    job->url = NULL;
    return 0;
}

/* The queued init segment: waited for, stored and kept */
static void init_finish(SegJob *job)
{
    pool_wait(job);
    if (job->out.status == 200 && job->out.len) {
        pthread_mutex_lock(&lock);
        if (!init_segment.len) bytes_add(&init_segment, job->out.data, job->out.len);
        pthread_mutex_unlock(&lock);
        init_keep(job->url, job->out.data, job->out.len);
    } else if (running) {
        fprintf(stderr, "bridge: init segment HTTP %ld\n", job->out.status);
    }
    buf_free(&job->out);
    free(job->url);
    job->url = NULL;
}

static pthread_once_t bridges_once = PTHREAD_ONCE_INIT;

static void setup_bridges(void)
{
    for (int i = 0; i < BRIDGES; i++) {
        self = &bridges[i];
        pthread_mutex_init(&lock, NULL);
        pthread_cond_init(&ts_more, NULL);
        pthread_cond_init(&frag_more, NULL);
        listen_fd = -1;
        out_video = out_audio = -1;
    }
}

/* Every public call works on the instance of its slot */
static void pick(int slot)
{
    pthread_once(&bridges_once, setup_bridges);
    self = &bridges[slot < 0 || slot >= BRIDGES ? 0 : slot];
}

typedef struct {
    const unsigned char *data;
    size_t len, pos;
} Reader;

static int read_cb(void *opaque, uint8_t *buf, int size)
{
    Reader *r = opaque;
    size_t left = r->len - r->pos;
    if (!left) return AVERROR_EOF;
    if ((size_t)size > left) size = (int)left;
    memcpy(buf, r->data + r->pos, (size_t)size);
    r->pos += (size_t)size;
    return size;
}


static int write_cb(void *opaque, const uint8_t *buf, int size)
{
    (void)opaque;
    if (write_target == &open_frag) {
        pthread_mutex_lock(&lock);      /* stream_mp4 reads it */
        bytes_add(&open_frag, buf, (size_t)size);
        pthread_mutex_unlock(&lock);
    } else if (write_target) {
        bytes_add(write_target, buf, (size_t)size);
    }
    return size;
}


static void close_output(void)
{
    if (oc) {
        oc->pb = NULL;
        F.free_context(oc);
        oc = NULL;
    }
    if (out_pb) {
        F.free(out_pb->buffer);
        F.avio_context_free(&out_pb);
    }
    out_video = out_audio = -1;
}

/* Reads the segment once up to the first audio packet, for the AudioSpecificConfig */
static void find_asc(const unsigned char *data, size_t len);

static int open_output(AVFormatContext *ic)
{
    if (F.alloc_output_context2(&oc, NULL, "mp4", NULL) < 0 || !oc) return -1;
    for (unsigned i = 0; i < ic->nb_streams; i++) {
        AVCodecParameters *par = ic->streams[i]->codecpar;
        int *slot = par->codec_type == AVMEDIA_TYPE_VIDEO ? &out_video
                  : par->codec_type == AVMEDIA_TYPE_AUDIO ? &out_audio : NULL;
        if (!slot || *slot >= 0) continue;
        AVStream *os = F.new_stream(oc, NULL);
        if (!os) return -1;
        F.parameters_copy(os->codecpar, par);
        os->codecpar->codec_tag = 0;
        if (par->codec_type == AVMEDIA_TYPE_AUDIO && par->codec_id == AV_CODEC_ID_AAC && have_asc &&
            !os->codecpar->extradata_size) {
            os->codecpar->extradata = F.malloc(2 + AV_INPUT_BUFFER_PADDING_SIZE);
            memset(os->codecpar->extradata, 0, 2 + AV_INPUT_BUFFER_PADDING_SIZE);
            memcpy(os->codecpar->extradata, asc, 2);
            os->codecpar->extradata_size = 2;
        }
        if (par->codec_type == AVMEDIA_TYPE_AUDIO && have_asc && !os->codecpar->sample_rate) {
            /* our own FFmpeg has no AAC decoder to tell them */
            int rate, channels;
            bu_asc_read(asc, &rate, &channels);
            os->codecpar->sample_rate = rate;
            os->codecpar->ch_layout.nb_channels = channels;     /* order: unspecified */
            os->codecpar->frame_size = 1024;
        }
        os->time_base = (AVRational){ 1, 90000 };
        *slot = os->index;
    }
    if (out_video < 0) return -1;
    unsigned char *buf = F.malloc(65536);
    out_pb = F.avio_alloc_context(buf, 65536, 1, NULL, NULL, write_cb, NULL);
    oc->pb = out_pb;
    AVDictionary *opt = NULL;
    /* Fragments where the app says so (segment ends) and every half second, the moov without samples up front */
    F.dict_set(&opt, "movflags", "frag_custom+empty_moov+default_base_moof", 0);
    /* No edit list: Twitch's own fMP4 init has none, and with one the TV's player buffered but never started */
    F.dict_set(&opt, "use_editlist", "0", 0);
    /* Small fragments of half a second inside each segment, as Twitch's own fMP4 has: with one fragment per
     * segment the TV's player waited about 17 s after the load before it played (measured on the C3) */
    F.dict_set(&opt, "frag_duration", "500000", 0);
    pthread_mutex_lock(&lock);
    init_segment.len = 0;
    write_target = &init_segment;
    int rc = F.write_header(oc, &opt);
    F.avio_flush(out_pb);
    write_target = NULL;
    pthread_mutex_unlock(&lock);
    F.dict_free(&opt);
    if (rc < 0) { fprintf(stderr, "bridge: write_header %d\n", rc); return -1; }
    fprintf(stderr, "bridge: init segment %zu bytes, video %d audio %d\n", init_segment.len, out_video, out_audio);
    return 0;
}

static void find_asc(const unsigned char *data, size_t len)
{
    Reader r = { data, len, 0 };
    unsigned char *buf = F.malloc(32768);
    AVIOContext *pb = F.avio_alloc_context(buf, 32768, 0, &r, read_cb, NULL, NULL);
    AVFormatContext *ic = F.alloc_context();
    ic->pb = pb;
    if (F.open_input(&ic, NULL, F.find_input_format("mpegts"), NULL) >= 0) {
        AVPacket *pkt = F.packet_alloc();
        while (!have_asc && F.read_frame(ic, pkt) >= 0) {
            if (ic->streams[pkt->stream_index]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && bu_adts_cut(pkt->data, pkt->size))
                bu_adts_config(pkt->data, asc), have_asc = 1;
            F.packet_unref(pkt);
        }
        F.packet_free(&pkt);
        F.close_input(&ic);
    }
    F.free(pb->buffer);
    F.avio_context_free(&pb);
    fprintf(stderr, "bridge: AudioSpecificConfig %02x %02x (%s)\n", asc[0], asc[1], have_asc ? "from ADTS" : "none");
}

/* ---- TS in: one byte stream of all downloaded segments ---------------------------------------------------------- */

/*
 * All segments go through one demuxer as one stream: demuxed one by one, every join gave a negative duration and a
 * packet without pts ("Packet duration: -60", "pts has no value"), and the TV's player then sometimes never started
 * (2 of 3 starts with ten segments, 1 of 3 with six; measured on the C3, 2026-11-30).
 */

static void feed(const char *data, size_t len)
{
    pthread_mutex_lock(&lock);
    if (ts_pos > 0 && ts_pos == ts_in.len) {                                 /* all read: start over */
        ts_in.len = ts_pos = 0;
        if (ts_in.cap > 3 * len && ts_in.cap > (256u << 10)) {      /* the size of the start's burst of segments: give it back */
            free(ts_in.data);
            memset(&ts_in, 0, sizeof ts_in);
        }
    } else if (ts_pos > (8u << 20)) {                                        /* drop what was read */
        memmove(ts_in.data, ts_in.data + ts_pos, ts_in.len - ts_pos);
        ts_in.len -= ts_pos;
        ts_pos = 0;
    }
    bytes_add(&ts_in, data, len);
    pthread_cond_broadcast(&ts_more);
    pthread_mutex_unlock(&lock);
}

static int stream_read(void *opaque, uint8_t *buf, int size)
{
    (void)opaque;
    pthread_mutex_lock(&lock);
    while (running && !ended && ts_pos == ts_in.len) pthread_cond_wait(&ts_more, &lock);
    if (!running || ts_pos == ts_in.len) { pthread_mutex_unlock(&lock); return AVERROR_EOF; }
    size_t left = ts_in.len - ts_pos;
    if ((size_t)size > left) size = (int)left;
    memcpy(buf, ts_in.data + ts_pos, (size_t)size);
    ts_pos += (size_t)size;
    pthread_mutex_unlock(&lock);
    return size;
}

/* ---- Remux: TS stream -> fMP4 segments cut at the video key frames --------------------------------------------- */

/* The newest fragments that cover secs, at least `least` of them; with the developer switch "pieces" off, count
 * (fragments are as long as Twitch's segments, 2 s nearly always). lock held */
static int keep_for(int count, double secs, int least)
{
    if (!dev_pieces) return count;
    double len[RING];
    int n = 0;
    for (long q = next_seq - 1; q >= 0 && n < RING - 1 && ring[q % RING].seq == q; q--) len[n++] = ring[q % RING].duration;
    int k = bu_keep(len, n, secs, least);
    return k < RING - 1 ? k : RING - 1;
}

static int ring_keep(void) { return keep_for(KEEP, 32, 4); }

/* Frees the fragments no live connection needs any more (bu_live_first), and what falls out of the ring. A recording
 * keeps the whole ring: its TV may connect again at the oldest fragment held. lock held */
static void trim(void)
{
    long at = -1;
    for (int i = 0; i < CONNS; i++) if (conn[i] && (at < 0 || conn[i] - 1 < at)) at = conn[i] - 1;
    long first = next_seq - ring_keep();
    if (!vod_remux) {
        long live = bu_live_first(next_seq, at, at < 0 ? START_SEGMENTS : keep_for(LIVE_KEEP, 2 * LIVE_KEEP, START_SEGMENTS));
        if (live > first) first = live;
    }
    for (long q = next_seq > RING ? next_seq - RING : 0; q < first; q++) {
        Fragment *f = &ring[q % RING];
        if (f->seq != q) continue;
        free(f->bytes.data);
        memset(f, 0, sizeof *f);
        f->seq = -1;
    }
}

/* About once a minute what the slot holds, reserved beside used. lock held */
static void log_held(void)
{
    if (++self->stored_ % 30) return;
    size_t used = ts_in.len + init_segment.len + open_frag.len, cap = ts_in.cap + init_segment.cap + open_frag.cap;
    int n = 0;
    for (int i = 0; i < RING; i++) {
        n += ring[i].bytes.data != NULL;
        used += ring[i].bytes.len;
        cap += ring[i].bytes.cap;
    }
    fprintf(stderr, "bridge %d: holds %d fragments, %zu kB used of %zu kB\n", (int)(self - bridges), n, used >> 10,
            cap >> 10);
}

/* Takes *b over; the open fragment turns into the newest one in one step, so a connection in the middle of it goes on
 * in the ring */
static void store_fragment(Bytes *b, double duration, double start)
{
    char pdt[40] = "";
    if (first_pdt[0]) bu_pdt_text(first_pdt_secs + start, pdt, sizeof pdt);
    pthread_mutex_lock(&lock);
    Fragment *f = &ring[next_seq % RING];
    free(f->bytes.data);
    f->bytes = *b;
    memset(b, 0, sizeof *b);
    /* bytes_add reserves up to twice of it */
    unsigned char *fit = f->bytes.len ? realloc(f->bytes.data, f->bytes.len) : NULL;
    if (fit) {
        f->bytes.data = fit;
        f->bytes.cap = f->bytes.len;
    }
    open_len = 0;
    f->seq = next_seq++;
    f->duration = duration;
    f->start = start;
    snprintf(f->pdt, sizeof f->pdt, "%s", pdt);
    trim();
    log_held();
    pthread_cond_broadcast(&frag_more);
    pthread_mutex_unlock(&lock);
}

/* What repackaging costs: the CPU time of this thread per segment, without the waits for the
 * network. "bridge <n>: first segment remuxed in <ms> ms (CPU)", then once a minute and at the end "bridge <n>: <n>
 * segments remuxed, <ms> ms each, <ms> ms at most (CPU)". */
typedef struct { int64_t at, sum, max; int n, first; long since; } RemuxCost;

static int64_t cpu_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void remux_cost(RemuxCost *c, int end)
{
    int64_t now = cpu_us(), us = now - c->at;
    c->at = now;
    if (!end && !c->first) {
        c->first = 1;
        c->since = mono_ms();
        fprintf(stderr, "bridge %d: first segment remuxed in %.1f ms (CPU)\n", (int)(self - bridges), (double)us / 1000);
        return;
    }
    if (!end) {
        c->n++;
        c->sum += us;
        if (us > c->max) c->max = us;
    }
    if (!c->n || (!end && mono_ms() - c->since < 60000)) return;
    fprintf(stderr, "bridge %d: %d segments remuxed, %.1f ms each, %.1f ms at most (CPU)\n", (int)(self - bridges), c->n,
            (double)c->sum / c->n / 1000, (double)c->max / 1000);
    c->n = 0;
    c->sum = c->max = 0;
    c->since = mono_ms();
}

static void *remux(void *arg)
{
    self = arg;
    RemuxCost cost = { .at = cpu_us() };
    /* The AudioSpecificConfig from the first segment, before the stream is opened */
    pthread_mutex_lock(&lock);
    while (running && ts_in.len < 188 * 100) pthread_cond_wait(&ts_more, &lock);
    Bytes first = { 0 };
    bytes_add(&first, ts_in.data, ts_in.len);
    pthread_mutex_unlock(&lock);
    if (!running) { free(first.data); return NULL; }
    find_asc(first.data, first.len);
    free(first.data);

    unsigned char *buf = F.malloc(32768);
    AVIOContext *pb = F.avio_alloc_context(buf, 32768, 0, NULL, stream_read, NULL, NULL);
    AVFormatContext *ic = F.alloc_context();
    ic->pb = pb;
    /* A short probe: with FFmpeg's 5 MB / 5 s the first fragment came only after about three
     * 2 MB start segments, then all three within 30 ms. Twitch's TS carries H.264 and AAC with an SPS at every key
     * frame and ADTS headers, so the first megabyte tells everything */
    AVDictionary *probe = NULL;
    F.dict_set(&probe, "probesize", "1000000", 0);
    F.dict_set(&probe, "analyzeduration", "1000000", 0);
    int rc = F.open_input(&ic, NULL, F.find_input_format("mpegts"), &probe);
    F.dict_free(&probe);
    if (rc >= 0) rc = F.find_stream_info(ic, NULL);
    if (rc >= 0) rc = open_output(ic);
    if (rc < 0) {
        fprintf(stderr, "bridge: could not open the TS stream (%d)\n", rc);
    } else {
        AVPacket *pkt = F.packet_alloc();
        BuTs ts;                        /* which packets, their times, where a fragment ends (bridgeutil.h) */
        double start = 0, secs = 0;
        bu_ts_reset(&ts, vod_remux ? vod_skip : -1);
        write_target = &open_frag;
        while (running && F.read_frame(ic, pkt) >= 0) {
            AVStream *is = ic->streams[pkt->stream_index];
            int t = is->codecpar->codec_type;
            int o = t == AVMEDIA_TYPE_VIDEO ? out_video : t == AVMEDIA_TYPE_AUDIO ? out_audio : -1;
            if (o < 0 || pkt->dts == AV_NOPTS_VALUE) { F.packet_unref(pkt); continue; }
            AVRational tb90 = { 1, 90000 };
            int64_t dts = F.rescale_q(pkt->dts, is->time_base, tb90);
            int64_t pts = pkt->pts == AV_NOPTS_VALUE ? dts : F.rescale_q(pkt->pts, is->time_base, tb90);
            int begun = ts.offset != BU_NONE;
            BuTsWhat what = bu_ts_packet(&ts, o == out_video, (pkt->flags & AV_PKT_FLAG_KEY) != 0, &dts, &pts, &start, &secs);
            if (!begun && ts.offset != BU_NONE && vod_remux) {
                pthread_mutex_lock(&lock);
                vod_base = vod_segs[vod_first].start + (double)(ts.offset - ts.first) / 90000.0;
                pthread_mutex_unlock(&lock);
            }
            if (what == BU_DROP) { F.packet_unref(pkt); continue; }
            if (o == out_video)
                captions_h264((int)(self - bridges), pkt->data, (size_t)pkt->size, 0, (long)(pts / 90), (long)(dts / 90));
            if (what == BU_CUT) {
                F.interleaved_write_frame(oc, NULL);
                F.write_frame(oc, NULL);
                F.avio_flush(out_pb);
                store_fragment(&open_frag, secs, start);
                remux_cost(&cost, 0);
            }
            pkt->dts = F.rescale_q(dts, tb90, oc->streams[o]->time_base);
            pkt->pts = F.rescale_q(pts, tb90, oc->streams[o]->time_base);
            pkt->duration = pkt->duration > 0 ? F.rescale_q(pkt->duration, is->time_base, oc->streams[o]->time_base) : 0;
            if (o == out_audio) {
                /* The TV's FFmpeg does not insert aac_adtstoasc itself ("Malformed AAC bitstream"): cut the header */
                int h = bu_adts_cut(pkt->data, pkt->size);
                if (h < 0) { F.packet_unref(pkt); continue; }   /* a damaged stream: a header with no sound */
                pkt->data += h;
                pkt->size -= h;
            }
            pkt->stream_index = o;
            pkt->pos = -1;
            int wr = F.interleaved_write_frame(oc, pkt);
            if (wr < 0 && write_errors++ < 5) {
                char why[96] = "";
                F.strerror(wr, why, sizeof why);
                fprintf(stderr, "bridge: packet of stream %d refused: %s\n", o, why);
            }
            /* the muxer writes only when a half-second part is complete: hand it on */
            F.avio_flush(out_pb);
            if (open_frag.len != open_len) {
                pthread_mutex_lock(&lock);
                open_len = open_frag.len;
                open_until = (double)dts / 90000.0;
                pthread_cond_broadcast(&frag_more);
                pthread_mutex_unlock(&lock);
            }
        }
        if (ended && running && bu_ts_end(&ts, &start, &secs)) {
            /* the stream ended: its last segment has no key frame after it */
            F.interleaved_write_frame(oc, NULL);
            F.write_frame(oc, NULL);
            F.avio_flush(out_pb);
            store_fragment(&open_frag, secs, start);
        }
        write_target = NULL;
        F.packet_free(&pkt);
    }
    if (ic) F.close_input(&ic);
    F.free(pb->buffer);
    F.avio_context_free(&pb);
    remux_cost(&cost, 1);
    ff_sum(1);
    pthread_mutex_lock(&lock);
    remux_done = 1;
    pthread_cond_broadcast(&frag_more);
    pthread_mutex_unlock(&lock);
    return NULL;
}

/* ---- Producer: follows the variant playlist and feeds the segments in ------------------------------------------ */

/*
 * Passthrough: a channel Twitch already serves as fMP4 is handed on as it is, init segment and fragments, without
 * FFmpeg. Only for a stream prepared ahead: started from the bridge it plays 0.25 s after OK, loaded directly from
 * Twitch 0.6 to 0.75 s (measured on the C3, 2026-11-30); without preparing, direct is quicker.
 */

/* Once a minute: how long the segments taken in pieces took */
typedef struct { int n; long first, whole, most; } PieceLog;

static void piece_log(PieceLog *l, long first, long whole)
{
    l->first += first;
    l->whole += whole;
    if (whole > l->most) l->most = whole;
    if (++l->n < 30) return;
    fprintf(stderr, "bridge %d: %d segments in pieces, first byte after %ld ms, the last after %ld ms (%ld at most)\n",
            (int)(self - bridges), l->n, l->first / l->n, l->whole / l->n, l->most);
    memset(l, 0, sizeof *l);
}

static void *produce(void *arg)
{
    self = arg;
    t_cancel = &cancel_now;
    long done = -1;              /* last Twitch media sequence handled */
    long part_seq = -1;          /* a segment that broke off after part_len bytes were fed (Piece) */
    size_t part_len = 0;
    PieceLog pieces = { 0 };
    while (running) {
        Buf raw;
        char *kept = first_pl;
        first_pl = NULL;
        if (kept && mono_ms() - first_pl_at < 1000) {
            /* the playlist bridge_resolve fetched a moment ago (a 2 s segment: at most one behind, the next
             * reload follows in a second anyway) */
            raw.data = kept;
            raw.len = first_pl_len;
            raw.status = 200;
        } else {
            free(kept);
            fetch(variant_url, &raw);
        }
        if (raw.status != 200) {
            /* status 0 after a halt is the aborted request, not an error. The wait watches running: a plain
             * sleep(2) kept this thread alive after a halt, and the slot's next start joined it for up to 2 s
             * */
            if (running) fprintf(stderr, "bridge: playlist HTTP %ld\n", raw.status);
            buf_free(&raw);
            for (int i = 0; i < 20 && running; i++) usleep(100000);
            continue;
        }
        /* The rewrites of the Android parser, in its order: unmuted -> muted, the playlist hook (P32's seamless
         * playback), then the prefetch lines of low latency as segments (player_live-v3) */
        size_t cap = raw.len + raw.len / 2 + 4096;
        char *text = malloc(cap);
        if (!text) {
            buf_free(&raw);
            for (int i = 0; i < 10 && running; i++) usleep(100000);
            continue;
        }
        memcpy(text, raw.data, raw.len);
        text[raw.len] = 0;
        buf_free(&raw);
        size_t len = pl_unmute(text, strlen(text));
        BridgePlaylistHook hook = playlist_hook;
        if (hook) {
            len = hook((int)(self - bridges), text, len, cap);
            if (len >= cap) len = cap - 1;
            text[len] = 0;
        }
        int prefetches = 0;
        len = pl_prefetch_to_segments(text, len, cap, &prefetches);
        int end_of_stream = pl_has_endlist(text);
        /* the join point counts only the complete segments, the start keeps its measured lead */
        BuWalk w;
        bu_walk(&w, text, prefetches);
        SegJob jobs[START_SEGMENTS], init_job;
        int njobs = 0, init_pending = 0;
        long t_first = mono_ms(), t_complete = -1;
        /* the init segment first on the pool: it runs beside this thread's first segment */
        if (done < 0 && passthrough && !init_segment.len) init_pending = init_start(text, &init_job);
        if (done < 0) njobs = start_jobs(text, prefetches, jobs);
        char map[2048];
        if (passthrough && !init_segment.len && !init_pending && bu_map_uri(text, map, sizeof map)) {
            Buf in;
            fetch(map, &in);
            if (in.status == 200) {
                pthread_mutex_lock(&lock);
                bytes_add(&init_segment, in.data, in.len);
                pthread_mutex_unlock(&lock);
            }
            buf_free(&in);
        }
        while (running && bu_walk_next(&w)) {
            if (w.seq <= done) continue;
            if (done < 0 && w.index < bu_join(w.complete, lead_now())) continue;
            if (!first_pdt[0] && w.pdt[0]) {
                snprintf(first_pdt, sizeof first_pdt, "%s", w.pdt);
                first_pdt_secs = bu_pdt_secs(w.pdt);
            }
            Buf s;
            SegJob *job = NULL;
            for (int k = 0; k < njobs; k++) if (jobs[k].index == w.index && jobs[k].url) job = &jobs[k];
            if (job) {
                pool_wait(job);
                s = job->out;
                free(job->url);
                job->url = NULL;
            } else {
                char *url = strndup(w.url, w.len);
                if (!url) break;
                if (dev_pieces && w.prefetch && !passthrough) {
                    Piece p = { .skip = part_seq == w.seq ? part_len : 0 };
                    if (init_pending) { init_finish(&init_job); init_pending = 0; }
                    fetch_pieces(url, &p, &s);
                    free(url);
                    int ok = s.status == 200 && p.got > 0;
                    buf_free(&s);
                    if (!ok) {
                        /* not there yet, or it broke off: the rest comes with the complete segment */
                        if (p.got > p.skip) {
                            part_seq = w.seq;
                            part_len = p.got;
                            fprintf(stderr, "bridge %d: segment %ld broke off after %zu bytes\n", (int)(self - bridges),
                                    w.seq, p.got);
                        }
                        break;
                    }
                    piece_log(&pieces, p.first - p.asked, mono_ms() - p.asked);
                    done = w.seq;
                    continue;
                }
                fetch(url, &s);
                free(url);
            }
            if (init_pending) {
                /* before the first fragment is stored: /live.mp4 sends the init segment ahead of them */
                init_finish(&init_job);
                init_pending = 0;
            }
            if (w.prefetch && !(s.status == 200 && s.len > 0)) {
                /* not there yet: it comes again as a complete segment with the next playlist */
                buf_free(&s);
                break;
            }
            if (s.status == 200 && s.len > 0 && passthrough) {
                captions_mp4((int)(self - bridges), init_segment.data, init_segment.len, (const uint8_t *)s.data, s.len,
                             (long)(passthrough_start * 1000));
                Bytes frag = { 0 };
                bytes_add(&frag, s.data, s.len);
                store_fragment(&frag, w.dur, passthrough_start);
                passthrough_start += w.dur;
            } else if (s.status == 200 && s.len > 0) {
                size_t had = part_seq == w.seq && !w.prefetch ? part_len : 0;    /* its beginning went out already */
                if (had < s.len) feed(s.data + had, s.len - had);
            } else {
                fprintf(stderr, "bridge: segment %ld HTTP %ld\n", w.seq, s.status);
            }
            buf_free(&s);
            done = w.seq;
            if (njobs && w.index == w.complete) t_complete = mono_ms() - t_first;
        }
        /* jobs the loop did not reach (halted): wait for them, they end at once on the abort flag */
        if (init_pending) init_finish(&init_job);
        int parallel = 0;
        for (int k = 0; k < njobs; k++) {
            if (!jobs[k].url) { parallel++; continue; }
            pool_wait(&jobs[k]);
            buf_free(&jobs[k].out);
            free(jobs[k].url);
        }
        if (njobs && running && t_complete >= 0)    /* the complete ones; prefetch segments are still being made */
            fprintf(stderr, "bridge %d: start segments in %ld ms (%d of them in parallel)\n",
                    (int)(self - bridges), t_complete, parallel);
        free(text);
        if (end_of_stream && running) {
            /* The stream ended (EXT-X-ENDLIST): the TV gets the rest and then the end of the file, which it reports
             * as endOfStream -> MEDIA_ENDED, not as an error (player_live-v1) */
            fprintf(stderr, "bridge %d: end of the stream\n", (int)(self - bridges));
            pthread_mutex_lock(&lock);
            ended = 1;
            pthread_cond_broadcast(&ts_more);
            pthread_cond_broadcast(&frag_more);
            pthread_mutex_unlock(&lock);
            break;
        }
        for (int i = 0; i < 10 && running; i++) usleep(100000);
    }
    return NULL;
}

/*
 * Remuxing VOD mode: the segments of the recording in order from vod_first, at most VOD_AHEAD fragments ahead of what
 * the TV has read (the ring holds KEEP; one segment of 10 s adds about five), then the end of the stream.
 */
#define VOD_AHEAD 4
/* 1 = the TV has enough unread; with "pieces" 8 s of it instead of a number of fragments. lock held */
static int vod_enough(void)
{
    if (!dev_pieces) return next_seq - sent_seq > VOD_AHEAD;
    double secs = 0;
    for (long q = sent_seq; q < next_seq; q++) if (ring[q % RING].seq == q) secs += ring[q % RING].duration;
    return secs > 2 * VOD_AHEAD;
}
#define VOD_CHUNK (512L * 1024)

/*
 * The recording of a stream that is still live grows (no EXT-X-ENDLIST): at its end the playlist is fetched again and
 * the new segments are appended, as a standard HLS player reloads an EVENT playlist. 0 = nothing new (yet).
 */
static int vod_reload(void)
{
    Buf v;
    fetch(vod_variant, &v);
    int added = 0;
    if (v.status == 200 && v.data) {
        PlSeg *sg = NULL;
        int ns = pl_vod_segments(v.data, vod_variant, &sg);
        int done = pl_has_endlist(v.data);
        pthread_mutex_lock(&lock);
        if (ns > vod_nsegs) {
            PlSeg *g = realloc(vod_segs, (size_t)ns * sizeof *g);
            if (g) {
                vod_segs = g;
                for (int i = vod_nsegs; i < ns; i++) { vod_segs[i] = sg[i]; sg[i].url = NULL; }
                added = ns - vod_nsegs;
                vod_nsegs = ns;
            }
        }
        if (done) vod_growing = 0;
        pthread_mutex_unlock(&lock);
        pl_segs_free(sg, ns > 0 ? ns : 0);
    }
    buf_free(&v);
    return added;
}

static void *produce_vod(void *arg)
{
    self = arg;
    t_cancel = &cancel_now;
    for (int i = vod_first; running; i++) {
        pthread_mutex_lock(&lock);
        while (running && vod_enough()) pthread_cond_wait(&frag_more, &lock);
        int have = i < vod_nsegs, growing = vod_growing;
        pthread_mutex_unlock(&lock);
        if (!running) break;
        if (!have) {
            if (!growing) break;
            /* wait for the next segment of the live recording (Twitch adds one every 10 s) */
            int got = 0;
            while (running && !got && vod_growing) {
                got = vod_reload() > 0;
                for (int k = 0; !got && running && k < 20; k++) usleep(100000);
            }
            i--;
            continue;
        }
        pthread_mutex_lock(&lock);
        char *url = strdup(vod_segs[i].url);
        pthread_mutex_unlock(&lock);
        if (!url) break;
        long ts = mono_ms();
        if (i == vod_first) {
            /* the first segment in pieces: the remux starts on the first 512 KiB instead of the whole 10 s
             * (about 0.4 s on the C3); a server that ignores Range answers 200 with all of it */
            for (long off = 0; running; ) {
                char range[64];
                /* the first piece alone, then the rest in one request: piece by piece cost 1.6 s for a start 9.5 s
                 * into the segment (16 requests in a row), the whole rest about as long as one */
                if (off == 0) snprintf(range, sizeof range, "Range: bytes=0-%ld", VOD_CHUNK - 1);
                else snprintf(range, sizeof range, "Range: bytes=%ld-", off);
                const char *hd[] = { range, NULL };
                NetOpts o = { slot_prio(), 20000, hd, NULL, NULL, NET_MAX_MEDIA };
                Buf s;
                net_request_cancel(url, &o, t_cancel, &s);
                if (!vod_seg_ms) vod_seg_ms = mono_ms() - ts;
                int ok = (s.status == 206 || s.status == 200) && s.len > 0;
                if (ok) feed(s.data, s.len);
                else if (s.status != 416) fprintf(stderr, "bridge %d: recording segment %d HTTP %ld\n", (int)(self - bridges), i, s.status);
                long got = (long)s.len;
                long st = s.status;
                buf_free(&s);
                if (!ok || st == 200 || off > 0 || got < VOD_CHUNK) break;
                off += got;
            }
            free(url);
            continue;
        }
        Buf s;
        fetch(url, &s);
        free(url);
        if (s.status == 200 && s.len > 0) feed(s.data, s.len);
        else fprintf(stderr, "bridge %d: recording segment %d HTTP %ld\n", (int)(self - bridges), i, s.status);
        buf_free(&s);
    }
    if (running) {
        fprintf(stderr, "bridge %d: end of the recording\n", (int)(self - bridges));
        pthread_mutex_lock(&lock);
        ended = 1;
        pthread_cond_broadcast(&ts_more);
        pthread_cond_broadcast(&frag_more);
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

/* ---- Server on 127.0.0.1 ------------------------------------------------------------------------------------------ */

static void reply(int fd, const char *type, const void *body, size_t len)
{
    char head[256];
    int n = snprintf(head, sizeof head, "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-cache\r\nConnection: close\r\n\r\n", type, len);
    send(fd, head, (size_t)n, MSG_NOSIGNAL);
    size_t sent = 0;
    while (sent < len) {
        ssize_t k = send(fd, (const char *)body + sent, len - sent, MSG_NOSIGNAL);
        if (k <= 0) break;
        sent += (size_t)k;
    }
}

static void not_found(int fd)
{
    static const char r[] = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    send(fd, r, sizeof r - 1, MSG_NOSIGNAL);
}

typedef struct { long at; int n; double sum, least, most; } EdgeLog;

/* Once a minute and at the end how old the newest picture is when the TV has it (its program date against the TV's clock, so a clock
 * that is off shifts all of them alike): what the distance to live could be at best. until: the program date sent */
static void edge_line(EdgeLog *e)
{
    if (e->n >= 10)
        fprintf(stderr, "bridge %d: the newest part is %.2f s old at the TV (%.2f to %.2f, %d parts%s)\n",
                (int)(self - bridges), e->sum / e->n, e->least, e->most, e->n, dev_pieces ? ", pieces" : "");
    e->n = 0;
    e->sum = 0;
}

static void edge_log(EdgeLog *e, double until)
{
    struct timeval t;
    gettimeofday(&t, NULL);
    double old = (double)t.tv_sec + (double)t.tv_usec / 1e6 - until;
    long now = mono_ms();
    if (!e->n++) { e->at = now; e->least = e->most = old; }
    e->sum += old;
    if (old < e->least) e->least = old;
    if (old > e->most) e->most = old;
    if (now - e->at >= 60000) edge_line(e);
}

/*
 * /live.mp4: the init segment and then every fragment as it is made, over one connection without a length, like a file
 * still being downloaded. The TV's player then has no live start to work out: through the HLS playlist it wanted far
 * more lead than the bridge has at the start (Twitch's own playlists offer 30 s) and about every second start hung.
 */
static void stream_mp4(int fd)
{
    static const char head[] = "HTTP/1.1 200 OK\r\nContent-Type: video/mp4\r\nCache-Control: no-cache\r\n"
                               "Connection: close\r\n\r\n";
    if (send(fd, head, sizeof head - 1, MSG_NOSIGNAL) <= 0) return;
    pthread_mutex_lock(&lock);
    unsigned run = run_no;
    /* A live start hands its URL over before the fragments are there (resolve_live): the header above is out, the body
     * waits for the init segment and the fragments a start begins with, as the TV got them before */
    if (!vod_remux)
        while (running && run_no == run && next_seq < lead_now() - 1 && !(ended && (passthrough || remux_done)))
            pthread_cond_wait(&frag_more, &lock);
    Bytes init = { 0 };
    bytes_add(&init, init_segment.data, init_segment.len);
    /* Near the newest one: the same lead as on a fresh start, also when the bridge was prepared long before (from the
     * oldest fragment held it would start up to 28 s behind) */
    long s = bu_live_start(next_seq, lead_now(), dev_lead != 0);
    int parts = !vod_remux && !passthrough && !dev_whole;
    /* a recording from its start, or from the oldest fragment still held when the TV connects again */
    int back = ring_keep() - 1;
    if (vod_remux) s = next_seq > back ? next_seq - back : 0;
    int c = 0;      /* trim keeps what this connection has not been sent */
    while (c < CONNS && conn[c]) c++;
    if (c < CONNS && run_no == run) conn[c] = s + 1;
    else c = -1;
    served_from = s < next_seq && ring[s % RING].seq == s ? ring[s % RING].start : 0;
    if (!vod_remux) {
        double secs = 0;
        for (long q = s; q < next_seq; q++) if (ring[q % RING].seq == q) secs += ring[q % RING].duration;
        /* what the TV gets at once, to compare with "playing after N ms" (#677) */
        fprintf(stderr, "bridge %d: live.mp4 from fragment %ld, %.1f s complete + %.1f s of the open one (lead %d%s, %ld "
                "made)\n", (int)(self - bridges), s, secs, parts && open_len ? open_until - (served_from + secs) : 0.0,
                lead_now(), dev_lead ? " set by hand" : "", next_seq);
    }
    pthread_mutex_unlock(&lock);
    int ok = send(fd, init.data, init.len, MSG_NOSIGNAL) == (ssize_t)init.len;
    free(init.data);
    size_t off = 0;     /* bytes of fragment s already sent */
    EdgeLog edge = { 0 };
    while (ok) {
        pthread_mutex_lock(&lock);
        if (c >= 0 && run_no == run && conn[c] != s + 1) {
            conn[c] = s + 1;
            trim();
        }
        while (running && run_no == run && s >= next_seq && !(parts && s == next_seq && open_len > off) &&
               !(ended && (passthrough || remux_done)))
            pthread_cond_wait(&frag_more, &lock);
        int whole = s < next_seq;
        if (!running || run_no != run || (whole ? ring[s % RING].seq != s : !(parts && s == next_seq && open_len > off))) {
            /* why the TV's connection ends (it reports endOfStream): halted, ended, or fell behind the ring */
            fprintf(stderr, "bridge %d: live.mp4 closed at %ld (running %d, next %ld, ring %ld, ended %d)\n",
                    (int)(self - bridges), s, running, next_seq, ring[s % RING].seq, ended);
            pthread_mutex_unlock(&lock);
            break;
        }
        const Bytes *from = whole ? &ring[s % RING].bytes : &open_frag;
        double upto = whole ? ring[s % RING].start + ring[s % RING].duration : open_until;
        double pdt0 = vod_remux || !first_pdt[0] ? 0 : first_pdt_secs;
        size_t end = whole ? from->len : open_len;
        Bytes copy = { 0 };
        if (end > off) bytes_add(&copy, from->data + off, end - off);
        pthread_mutex_unlock(&lock);
        size_t sent = 0;
        while (sent < copy.len) {
            ssize_t k = send(fd, copy.data + sent, copy.len - sent, MSG_NOSIGNAL);
            if (k <= 0) { ok = 0; fprintf(stderr, "bridge %d: live.mp4 send failed at %ld\n", (int)(self - bridges), s); break; }
            sent += (size_t)k;
        }
        free(copy.data);
        if (ok && pdt0 > 0) edge_log(&edge, pdt0 + upto);
        off = end;
        if (!whole) continue;       /* the rest of it once there is more */
        s++;
        off = 0;
        if (vod_remux) {
            pthread_mutex_lock(&lock);
            if (s > sent_seq) sent_seq = s;
            pthread_cond_broadcast(&frag_more);   /* the producer of a recording fetches on */
            pthread_mutex_unlock(&lock);
        }
    }
    edge_line(&edge);
    pthread_mutex_lock(&lock);
    if (c >= 0 && run_no == run) conn[c] = 0;
    pthread_mutex_unlock(&lock);
}

static void serve(int fd)
{
    char req[2048];
    ssize_t n = recv(fd, req, sizeof req - 1, 0);
    if (n <= 0) return;
    req[n] = 0;
    char path[256] = "";
    sscanf(req, "GET %255s", path);

    if (!strcmp(path, "/live.mp4")) {
        const char *rg = strcasestr(req, "\nRange:");
        fprintf(stderr, "bridge %d: GET live.mp4%s%.40s\n", (int)(self - bridges), rg ? " " : "", rg ? rg + 1 : "");
        stream_mp4(fd);
        return;
    }
    pthread_mutex_lock(&lock);
    if (!strcmp(path, "/vod.m3u8") && vod_text) {
        char *copy = strdup(vod_text);
        pthread_mutex_unlock(&lock);
        if (copy) reply(fd, "application/vnd.apple.mpegurl", copy, strlen(copy));
        else not_found(fd);
        free(copy);
        return;
    }
    if (!strcmp(path, "/live.m3u8")) {
        char pl[8192];
        int o = 0;
        long first = next_seq - ring_keep() + 2 > 0 ? next_seq - ring_keep() + 2 : 0; /* leave the oldest out: it is overwritten next */
        while (first < next_seq && ring[first % RING].seq != first) first++;    /* trim */
        /* The real segment length as target duration: with Twitch's 6 for 2 s segments the player waited for a window
         * of three target durations (18 s) that the bridge never had, and buffered without ever starting */
        double longest = 1.0;
        for (long s = first; s < next_seq; s++) if (ring[s % RING].duration > longest) longest = ring[s % RING].duration;
        o += snprintf(pl + o, sizeof pl - (size_t)o, "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:%d\n"
                      "#EXT-X-MEDIA-SEQUENCE:%ld\n#EXT-X-MAP:URI=\"init.mp4\"\n",
                      (int)(longest + 0.999), first);
        for (long s = first; s < next_seq; s++)
        {
            /* The TV's player starts live streams by the program date (Twitch's own fMP4 playlists carry it) */
            if (ring[s % RING].pdt[0])
                o += snprintf(pl + o, sizeof pl - (size_t)o, "#EXT-X-PROGRAM-DATE-TIME:%s\n", ring[s % RING].pdt);
            o += snprintf(pl + o, sizeof pl - (size_t)o, "#EXTINF:%.3f,\nseg/%ld.m4s\n", ring[s % RING].duration, s);
        }
        pthread_mutex_unlock(&lock);
        reply(fd, "application/vnd.apple.mpegurl", pl, (size_t)o);
        return;
    }
    if (!strcmp(path, "/init.mp4") && init_segment.len) {
        Bytes copy = { 0 };
        bytes_add(&copy, init_segment.data, init_segment.len);
        pthread_mutex_unlock(&lock);
        reply(fd, "video/mp4", copy.data, copy.len);
        free(copy.data);
        return;
    }
    long s;
    if (sscanf(path, "/seg/%ld.m4s", &s) == 1 && s < next_seq && s >= 0 && ring[s % RING].seq == s) {
        Bytes copy = { 0 };
        bytes_add(&copy, ring[s % RING].bytes.data, ring[s % RING].bytes.len);
        pthread_mutex_unlock(&lock);
        reply(fd, "video/mp4", copy.data, copy.len);
        free(copy.data);
        return;
    }
    pthread_mutex_unlock(&lock);
    fprintf(stderr, "bridge: 404 %s\n", path);
    not_found(fd);
}

typedef struct { Bridge *b; int fd; } Conn;

static void *serve_thread(void *arg)
{
    Conn *c = arg;
    self = c->b;
    int fd = c->fd;
    free(c);
    serve(fd);
    close(fd);
    return NULL;
}

static void *serve_loop(void *arg)
{
    self = arg;
    while (running) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(listen_fd, &fds);
        struct timeval tv = { 0, 200000 };
        if (select(listen_fd + 1, &fds, NULL, NULL, &tv) <= 0) continue;
        int fd = accept(listen_fd, NULL, NULL);
        if (fd < 0) continue;
        struct timeval to = { 5, 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof to);
        pthread_t th;
        Conn *c = malloc(sizeof *c);
        if (c) { c->b = self; c->fd = fd; }
        if (c && pthread_create(&th, NULL, serve_thread, c) == 0) pthread_detach(th);
        else { free(c); close(fd); }
    }
    return NULL;
}

/* ---- Start and stop ------------------------------------------------------------------------------------------------ */

static int open_server(void)
{
    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) return -1;
    int one = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    for (port = 18430; port < 18440; port++) {
        a.sin_port = htons((unsigned short)port);
        if (bind(listen_fd, (struct sockaddr *)&a, sizeof a) == 0 && listen(listen_fd, 8) == 0) return 0;
    }
    close(listen_fd);
    listen_fd = -1;
    return -1;
}

int bridge_held_ms(void) { return -1; }   /* the TV's stream stays open while it waits (#656) */

size_t bridge_mem_bytes(void)
{
    pthread_once(&bridges_once, setup_bridges);
    size_t sum = 0;
    for (int i = 0; i < BRIDGES; i++) {
        Bridge *b = &bridges[i];
        pthread_mutex_lock(&b->lock_);
        sum += b->ts_in_.cap + b->init_segment_.cap + b->open_.cap;
        for (int k = 0; k < RING; k++) sum += b->ring_[k].bytes.cap;
        pthread_mutex_unlock(&b->lock_);
    }
    return sum;
}

void bridge_halt(int slot)
{
    pick(slot);
    if (running) fprintf(stderr, "bridge %d: halt\n", (int)(self - bridges));
    self->halts_++;
    cancel_now = 1; /* running downloads end now (net_request_cancel), not at their 20 s timeout */
    running = 0; /* the threads end within a request; bridge_stop collects them */
    pthread_mutex_lock(&lock);
    pthread_cond_broadcast(&ts_more);
    pthread_cond_broadcast(&frag_more);
    pthread_mutex_unlock(&lock);
}


void bridge_stop(int slot)
{
    pick(slot);
    if (!started) return;
    fprintf(stderr, "bridge %d: stop\n", (int)(self - bridges));
    started = 0;
    cancel_now = 1;
    running = 0;
    pthread_mutex_lock(&lock);
    pthread_cond_broadcast(&ts_more);
    pthread_cond_broadcast(&frag_more);
    pthread_mutex_unlock(&lock);
    if (has_producer) pthread_join(producer, NULL);
    if (has_remuxer) pthread_join(remuxer, NULL);
    /* wakes the server thread out of its select at once (it waited up to 200 ms) */
    if (listen_fd >= 0) shutdown(listen_fd, SHUT_RDWR);
    if (has_server) pthread_join(server, NULL);
    has_producer = has_remuxer = has_server = 0;
    close(listen_fd);
    listen_fd = -1;
    close_output();
    captions_slot_reset(slot);
    have_asc = 0;
    free(ts_in.data);
    memset(&ts_in, 0, sizeof ts_in);
    ts_pos = 0;
    first_pdt[0] = 0;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < RING; i++) { free(ring[i].bytes.data); memset(&ring[i], 0, sizeof ring[i]); }
    free(init_segment.data);
    memset(&init_segment, 0, sizeof init_segment);
    free(open_frag.data);
    memset(&open_frag, 0, sizeof open_frag);
    open_len = 0;
    run_no++;
    memset(conn, 0, sizeof conn);
    next_seq = 0;
    ended = 0;
    remux_done = 0;
    vod_mode = 0;
    free(vod_text);
    vod_text = NULL;
    vod_remux = 0;
    pl_segs_free(vod_segs, vod_nsegs);
    vod_segs = NULL;
    vod_nsegs = 0;
    vod_growing = 0;
    sent_seq = 0;
    free(first_pl);
    first_pl = NULL;
    pthread_mutex_unlock(&lock);
}

int bridge_pieces(int slot, double *secs)
{
    if (secs) *secs = 0;
    if (slot < 0 || slot >= BRIDGES) return 0;
    pthread_once(&bridges_once, setup_bridges);
    Bridge *b = &bridges[slot];
    pthread_mutex_lock(&b->lock_);
    long n = !b->started_ ? 0 : b->next_seq_ < RING ? b->next_seq_ : RING;
    int held = 0;
    for (long i = b->next_seq_ - n; i < b->next_seq_; i++) {
        if (b->ring_[i % RING].seq != i) continue;      /* trim */
        held++;
        if (secs) *secs += b->ring_[i % RING].duration;
    }
    pthread_mutex_unlock(&b->lock_);
    return held;
}

size_t bridge_release_halted(void)
{
    size_t before = bridge_mem_bytes();
    for (int i = 0; i < BRIDGES; i++) {
        pick(i);
        if (started && !running) bridge_stop(i);
    }
    size_t after = bridge_mem_bytes();
    return before > after ? before - after : 0;
}

/* The slot's threads: the server, and what it needs besides (NULL = not). When the system has none left the slot is
 * stopped again and the start fails; before, bridge_stop joined a thread that never was. 0 = they run */
static int start_threads(int slot, void *(*produce_fn)(void *), void *(*remux_fn)(void *))
{
    int rc = 0;
    if (produce_fn) has_producer = (rc = pthread_create(&producer, NULL, produce_fn, self)) == 0;
    if (!rc && remux_fn) has_remuxer = (rc = pthread_create(&remuxer, NULL, remux_fn, self)) == 0;
    if (!rc) has_server = (rc = pthread_create(&server, NULL, serve_loop, self)) == 0;
    if (!rc) return 0;
    fprintf(stderr, "bridge %d: no thread left (%s)\n", slot, strerror(rc));
    bridge_stop(slot);
    return -1;
}

static volatile int max_height;   /* settings: 0 = the best, -1 = audio only */

void bridge_set_quality(int h) { max_height = h; }
void bridge_set_live_lead(int n) { live_lead = n < 2 ? 2 : n > START_SEGMENTS ? START_SEGMENTS : n; }

/* dev_lead, see above */
static void read_dev_lead(void)
{
    char path[600];
    char *t = fs_read_all(fs_join(path, sizeof path, app_data_dir(), "dev_lead"), NULL);
    int n = t ? atoi(t) : 0;
    dev_lead = n >= 2 && n <= START_SEGMENTS ? n : 0;
    dev_whole = t && strstr(t, "whole") != NULL;
    dev_pieces = t && strstr(t, "pieces") != NULL;
    free(t);
}

/* bridge_prepare_vod_cap's cap on its own thread: a start on the play lane sets max_height at the same time */
static __thread int t_cap_set, t_cap;
static int cap_now(void) { return t_cap_set ? t_cap : max_height; }

/*
 * The variant of a master playlist to play under the height cap, into out (quality.c: the highest bitrate within the
 * cap, as the Android app's player; -1 = audio only). *top = 1 when it is also the best variant without a cap, so
 * the TV may get the master itself. 0 = ok.
 */
static int best_variant(const char *master, const char *master_url, char *out, size_t n, int *top)
{
    QVariant *v = calloc(QUALITY_MAX, sizeof *v);
    if (!v) return -1;
    int nv = quality_from_master(master, master_url, v, QUALITY_MAX);
    int cap = cap_now();
    int pick = quality_pick(v, nv, cap);
    int rc = -1;
    if (pick > 0 && strlen(v[pick].url) < n) {
        snprintf(out, n, "%s", v[pick].url);
        if (top) *top = cap != -1 && pick == quality_pick(v, nv, 0);
        rc = 0;
    }
    free(v);
    return rc;
}

/* bridge_resolve on the picked, stopped slot; its requests abort when the slot is halted meanwhile */
static pthread_mutex_t host_lock = PTHREAD_MUTEX_INITIALIZER;
enum { PLAYLIST_HOSTS = 3 };
static char playlist_hosts[PLAYLIST_HOSTS][100];      /* newest first */

static void add_playlist_host(const char *host, int n)       /* host_lock held */
{
    char h[100];
    if (n <= 0 || n >= (int)sizeof h) return;
    snprintf(h, sizeof h, "%.*s", n, host);
    int at = 0;
    while (at < PLAYLIST_HOSTS - 1 && strcmp(playlist_hosts[at], h) != 0) at++;
    memmove(playlist_hosts[1], playlist_hosts[0], (size_t)at * sizeof playlist_hosts[0]);
    snprintf(playlist_hosts[0], sizeof playlist_hosts[0], "%s", h);
}

static void keep_playlist_host(const char *url)
{
    const char *p = strstr(url, "://");
    const char *e = p ? strchr(p + 3, '/') : NULL;
    if (!e) return;
    pthread_mutex_lock(&host_lock);
    add_playlist_host(url, (int)(e + 1 - url));
    pthread_mutex_unlock(&host_lock);
}

void bridge_playlist_hosts(char *out, int n)
{
    pthread_mutex_lock(&host_lock);
    int len = 0;
    out[0] = 0;
    for (int i = 0; i < PLAYLIST_HOSTS && len < n; i++)
        if (playlist_hosts[i][0]) len += snprintf(out + len, (size_t)(n - len), "%s\n", playlist_hosts[i]);
    pthread_mutex_unlock(&host_lock);
}

void bridge_set_playlist_hosts(const char *hosts)
{
    pthread_mutex_lock(&host_lock);
    for (const char *p = hosts; p && *p;) {
        int n = (int)strcspn(p, "\n");
        if (!strncmp(p, "https://", 8)) add_playlist_host(p, n);
        p += n + (p[n] == '\n');
    }
    pthread_mutex_unlock(&host_lock);
}

/* ---- a master playlist fetched ahead ----
 * For a channel the next zap may go to without a bridge of its own (the row's other side, the channel before): its master
 * playlist is kept and its media playlist asked for once, which opens the connection to that host. The start takes the
 * master (once) and fetches only the media playlist, which moves on every 2 s: both together took 343 ms (median, C3). */
#define MASTER_KEEP 3
#define MASTER_MAX_MS 60000

static pthread_mutex_t master_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { char *url, *text; long at; } master_kept[MASTER_KEEP];

static void master_drop(int i)      /* master_lock held */
{
    free(master_kept[i].url);
    free(master_kept[i].text);
    memset(&master_kept[i], 0, sizeof master_kept[i]);
}

/* The kept master of url into *m as if it was fetched now; 1 = taken */
static int master_take(const char *url, Buf *m)
{
    memset(m, 0, sizeof *m);
    pthread_mutex_lock(&master_lock);
    for (int i = 0; i < MASTER_KEEP; i++) {
        if (!master_kept[i].url || strcmp(master_kept[i].url, url)) continue;
        long age = mono_ms() - master_kept[i].at;
        if (age < MASTER_MAX_MS) {
            m->data = master_kept[i].text;
            m->len = strlen(m->data);
            m->status = 200;
            master_kept[i].text = NULL;
            fprintf(stderr, "bridge %d: master kept (%ld ms old)\n", (int)(self - bridges), age);
        }
        master_drop(i);
    }
    pthread_mutex_unlock(&master_lock);
    return m->data != NULL;
}

int bridge_prepare_live(const char *master_url, int cap)
{
    if (!master_url || !master_url[0]) return -1;
    long t0 = mono_ms();
    int have = 0;
    pthread_mutex_lock(&master_lock);
    for (int i = 0; i < MASTER_KEEP; i++) {
        if (master_kept[i].url && t0 - master_kept[i].at >= MASTER_MAX_MS) master_drop(i);
        have |= master_kept[i].url && !strcmp(master_kept[i].url, master_url);
    }
    pthread_mutex_unlock(&master_lock);
    if (have) return 0;
    char variant[4400];
    Buf m, v;
    fetch(master_url, &m);
    long t1 = mono_ms();
    t_cap = cap;
    t_cap_set = 1;
    int ok = m.status == 200 && m.data && best_variant(m.data, master_url, variant, sizeof variant, NULL) == 0;
    t_cap_set = 0;
    if (ok) {
        fetch(variant, &v);
        ok = v.status == 200;
        if (ok) keep_playlist_host(variant);
        buf_free(&v);
    }
    char *url = ok ? strdup(master_url) : NULL;
    if (!url) { buf_free(&m); return -1; }
    pthread_mutex_lock(&master_lock);
    int k = 0;
    for (int i = 1; i < MASTER_KEEP; i++)
        if (master_kept[k].url && (!master_kept[i].url || master_kept[i].at - master_kept[k].at < 0)) k = i;
    master_drop(k);
    master_kept[k].url = url;
    master_kept[k].text = m.data;
    master_kept[k].at = mono_ms();
    pthread_mutex_unlock(&master_lock);
    fprintf(stderr, "bridge: playlists ahead in %ld ms (master %ld)\n", mono_ms() - t0, t1 - t0);
    return 0;
}

static int resolve_live(const char *master_url, char *out, int n, int ahead, int slot)
{
    if (!ahead) playing_slot = slot;
    Buf m, v;
    int kept = master_take(master_url, &m);
from_master:
    if (!kept) fetch(master_url, &m);
    int top = 0;
    if (m.status != 200 || best_variant(m.data, master_url, variant_url, sizeof variant_url, &top) != 0) {
        long st = m.status;
        /* usher refused: 404 = the channel is offline or unknown, 401/403 = the token. Returned
         * as -status, so media_prepare hands no URL on: the TV loaded the master itself, got the same 404 (40404) and
         * the start path retried twice, 7.4 s to the message (C3, 2026-12-11). out gets usher's error_code
         * (content_geoblocked, ...), the error card's cause */
        if (st >= 400 && st < 600) {
            perr_usher_code(m.data, out, (size_t)n);
            fprintf(stderr, "bridge %d: master HTTP %ld %s\n", slot, st, out);
            buf_free(&m);
            return -(int)st;
        }
        buf_free(&m);
        return -1;
    }
    BridgeMasterHook mh = master_hook;
    if (mh) mh(slot, master_url, m.data, variant_url);
    buf_free(&m);
    fetch(variant_url, &v);
    long v_at = mono_ms();
    if (kept && v.status != 200 && !cancel_now) {
        /* the kept master's playlist is gone: from a new one */
        fprintf(stderr, "bridge %d: kept master refused (HTTP %ld)\n", slot, v.status);
        buf_free(&v);
        kept = 0;
        goto from_master;
    }
    if (v.status == 200) keep_playlist_host(variant_url);
    int fmp4 = v.data && strstr(v.data, "#EXT-X-MAP") != NULL;
    if ((fmp4 && !ahead && !playlist_hook) || (!fmp4 && !ff_ready)) {
        buf_free(&v);
        /* The TV plays fMP4 itself (and without FFmpeg there is nothing better to try); with a quality limit it gets
         * the chosen variant, so its own bitrate switching cannot go above it. A playlist hook (P32's seamless
         * playback) must see every live playlist, so with one set fMP4 is passed on through the bridge instead */
        snprintf(out, (size_t)n, "%s", top ? master_url : variant_url);
        if (!fmp4) note_no_lib(out);
        fprintf(stderr, "bridge: %s, direct\n", fmp4 ? "fMP4" : "TS but no FFmpeg");
        return 0;
    }
    if (cancel_now) {
        /* halted while it resolved (the focus left the card, or Back): start nothing */
        buf_free(&v);
        fprintf(stderr, "bridge %d: halted while resolving\n", slot);
        return -1;
    }
    if (open_server() != 0) {
        buf_free(&v);
        fprintf(stderr, "bridge: no local port\n");
        snprintf(out, (size_t)n, "%s", master_url);
        return 0;
    }
    if (v.status == 200 && v.data) {
        /* the producer's first round takes it instead of fetching it again */
        first_pl = v.data;
        first_pl_len = v.len;
        first_pl_at = v_at;
        v.data = NULL;
    }
    buf_free(&v);
    running = 1;
    if (cancel_now) running = 0;   /* a halt between the check above and here still counts */
    started = 1;
    vod_mode = 0;
    ended = 0;
    remux_done = 0;
    passthrough = fmp4;
    passthrough_start = 0;
    if (start_threads(slot, produce, passthrough ? NULL : remux) != 0) return -1;
    /* A start hands the URL over now: the TV's player sets up while the start segments
     * download, and stream_mp4 holds the body back until the fragments to start with are there. From the body to the
     * picture took 210-266 ms on the C3 instead of 295-316 ms from a late load (2026-12-11). A prepared slot still waits for them here: its URL counts as ready only
     * with the start in hand. 10 ms steps: a 100 ms poll cost up to 100 ms of the start (as in start_vod_remux) */
    for (int i = 0; ahead && i < 3000; i++) {
        pthread_mutex_lock(&lock);
        long have = next_seq;
        pthread_mutex_unlock(&lock);
        if (have >= lead_now() - 1) break; /* the last segment fed in stays open until the next key frame */
        if (!running || cancel_now) break;
        usleep(10000);
    }
    if (cancel_now) {
        /* halted while the threads started or the start segments came: no URL, the start is
         * given up; returning 0 handed the caller a live.mp4 whose bridge was already ending. The threads end on the
         * flag, the slot's next bridge_stop collects them */
        fprintf(stderr, "bridge %d: halted while resolving\n", slot);
        return -1;
    }
    snprintf(out, (size_t)n, "http://127.0.0.1:%d/live.mp4", port);
    char lu[64];
    net_log_url(variant_url, lu, sizeof lu);   /* the playlist path is signed */
    fprintf(stderr, "bridge %d: %s %s -> %s (%ld fragments ready)\n", (int)(self - bridges),
            passthrough ? "fMP4, passing on" : "TS, remuxing", lu, out, next_seq);
    return 0;
}

int bridge_resolve(const char *master_url, char *out, int n, int ahead, int slot)
{
    bridge_stop(slot);
    pick(slot);
    cancel_now = 0;
    /* A halt that came before this point was meant for this start too, when the caller says so: clearing it built
     * the whole bridge for a start nobody waited for (2.7 s for a double zap on the C3) */
    if (t_halts >= 0 && self->halts_ != t_halts) cancel_now = 1;
    t_cancel = &cancel_now;
    read_dev_lead();
    int rc = resolve_live(master_url, out, n, ahead, slot);
    t_cancel = NULL;
    return rc;
}

/* ---- v1 additions ---------------------------------------------------------------------------------------------- */

void bridge_set_playlist_hook(BridgePlaylistHook hook) { playlist_hook = hook; }
const volatile int *bridge_cancel_flag(void) { return t_cancel; }
void bridge_set_master_hook(BridgeMasterHook hook) { master_hook = hook; }

/*
 * VOD mode (player_vod-v1): a recording is a finished playlist the TV's own player can seek in, so nothing is
 * remuxed. The variant within the cap is handed over directly; only when it has muted parts ("-unmuted.ts", which
 * Twitch answers with 403 under that name) the bridge serves the rewritten playlist (muted names, absolute URIs) at
 * http://127.0.0.1:<port>/vod.m3u8, and the TV fetches the segments from Twitch itself. Whether the C3 plays TS
 * recordings this way at all is measured by P37 (player_vod.md 13.1a); start_ms is applied by media_play_at.
 */
/*
 * Starts the remuxing VOD mode of the current slot (already stopped) on a segment list it takes over: from the segment
 * that holds start_ms, until the first fragment is ready (the TV starts on it; the rest follows while it plays).
 */
/* bridge_vod_seek_abort: a newer seek of the slot is on its way. A reseek remembers the count it
 * started with (t_seek_epoch, -1 = not a reseek) and stops waiting for its first fragment once it moved on: the play
 * lane then runs the newer seek at once instead of after 0.37-1.2 s. The stale run's threads end with the newer
 * seek's bridge_stop. */
static volatile int vod_epoch[BRIDGES];
static __thread int t_seek_epoch = -1;

void bridge_vod_seek_abort(int slot)
{
    if (slot < 0 || slot >= BRIDGES) return;
    __sync_fetch_and_add(&vod_epoch[slot], 1);
}

static int start_vod_remux(PlSeg *sg, int ns, int growing, const char *master_url, const char *variant, long start_ms,
                           char *out, int n)
{
    double skip = 0;
    read_dev_lead();
    int first = pl_seg_at(sg, ns, start_ms > 0 ? (double)start_ms / 1000.0 : 0, &skip);
    if (first < 0 || open_server() != 0) { pl_segs_free(sg, ns); return -1; }
    muted_put_segs(master_url, sg, ns);
    pthread_mutex_lock(&lock);
    vod_segs = sg;
    vod_nsegs = ns;
    vod_first = first;
    vod_skip = (int64_t)(skip * 90000.0);
    vod_base = sg[first].start;
    sent_seq = 0;
    vod_seg_ms = 0;
    if (master_url != vod_master) snprintf(vod_master, sizeof vod_master, "%s", master_url);
    if (variant != vod_variant) snprintf(vod_variant, sizeof vod_variant, "%s", variant);
    vod_growing = growing;
    vod_remux = 1;
    pthread_mutex_unlock(&lock);
    cancel_now = 0;
    running = 1;
    started = 1;
    vod_mode = 0;
    ended = 0;
    remux_done = 0;
    passthrough = 0;
    int idx = (int)(self - bridges), aborted = 0;
    if (start_threads(idx, produce_vod, remux) != 0) return -1;
    for (int i = 0; i < 1500; i++) {        /* 10 ms steps: a 100 ms poll cost up to 100 ms of the start */
        pthread_mutex_lock(&lock);
        int ready = next_seq >= 1 || remux_done;
        pthread_mutex_unlock(&lock);
        if (ready || !running) break;
        if (t_seek_epoch >= 0 && vod_epoch[idx] != t_seek_epoch) { aborted = 1; break; }
        usleep(10000);
    }
    if (aborted) {
        fprintf(stderr, "bridge %d: seek to segment %d given up, a newer seek follows\n", idx, first);
        snprintf(out, (size_t)n, "http://127.0.0.1:%d/live.mp4", port);
        return 0;
    }
    snprintf(out, (size_t)n, "http://127.0.0.1:%d/live.mp4", port);
    fprintf(stderr, "bridge %d: recording, remuxing from segment %d of %d at %.1f s -> %s (%ld fragments ready)\n",
            (int)(self - bridges), first, ns, vod_base, out, next_seq);
    return 0;
}

static pthread_mutex_t direct_lock = PTHREAD_MUTEX_INITIALIZER;
static char direct_url[4400];
static double direct_total;
static long direct_at;                  /* mono_ms() of the playlist; 0 = the recording is complete */

static void note_direct(const char *served, const char *playlist, const char *variant)
{
    PlSeg *sg = NULL;
    int ns = pl_vod_segments(playlist, variant, &sg);
    pthread_mutex_lock(&direct_lock);
    snprintf(direct_url, sizeof direct_url, "%s", served);
    direct_total = ns > 0 ? sg[ns - 1].start + sg[ns - 1].dur : -1;
    direct_at = pl_has_endlist(playlist) ? 0 : mono_ms();
    pthread_mutex_unlock(&direct_lock);
    pl_segs_free(sg, ns > 0 ? ns : 0);
}

double bridge__vod_direct_total(const char *url)
{
    pthread_mutex_lock(&direct_lock);
    double t = direct_total > 0 && !strcmp(url, direct_url) ? direct_total : -1;
    if (t > 0 && direct_at) t += (double)(mono_ms() - direct_at) / 1000.0;
    pthread_mutex_unlock(&direct_lock);
    return t;
}

int bridge__vod_direct_growing(const char *url)
{
    pthread_mutex_lock(&direct_lock);
    int g = direct_at != 0 && !strcmp(url, direct_url);
    pthread_mutex_unlock(&direct_lock);
    return g;
}

int bridge_resolve_vod(const char *master_url, char *out, int n, long start_ms, int slot)
{
    (void)start_ms;
    long t0 = mono_ms();
    bridge_stop(slot);
    pick(slot);
    playing_slot = slot;
    Buf m;
    fetch(master_url, &m);
    long t_master = mono_ms() - t0;
    if (m.status >= 400 && m.status < 500) {
        /* usher refused the recording (404 gone; 403 subscribers only, restricted): -status, its error_code in out
         * */
        long st = m.status;
        perr_usher_code(m.data, out, (size_t)n);
        fprintf(stderr, "bridge %d: recording master HTTP %ld %s\n", slot, st, out);
        buf_free(&m);
        return -(int)st;
    }
    if (m.status != 200 || !m.data) { buf_free(&m); return -1; }
    char url[4400];
    int top = 0;
    Buf v = { 0 };
    if (strstr(m.data, "#EXTINF")) {
        /* already a media playlist */
        snprintf(url, sizeof url, "%s", master_url);
        v = m;
        memset(&m, 0, sizeof m);
    } else if (best_variant(m.data, master_url, url, sizeof url, &top) == 0) {
        fetch(url, &v);
    } else {
        buf_free(&m);
        return -1;
    }
    buf_free(&m);
    if (v.status != 200 || !v.data) { buf_free(&v); return -1; }
    if (!strstr(v.data, "#EXT-X-MAP") && ff_ready) {
        /* TS: the C3 buffers it but never plays it directly */
        long t_variant = mono_ms() - t0;
        size_t vlen = v.len;
        PlSeg *sg = NULL;
        int ns = pl_vod_segments(v.data, url, &sg);
        int growing = !pl_has_endlist(v.data);
        buf_free(&v);
        if (ns <= 0) { free(sg); return -1; }
        if (start_vod_remux(sg, ns, growing, master_url, url, start_ms, out, n) != 0) return -1;
        fprintf(stderr, "bridge %d: recording ready after %ld ms (master %ld, variant %ld with %zu bytes, segment %ld)\n",
                slot, mono_ms() - t0, t_master, t_variant, vlen, vod_seg_ms);
        return 0;
    }
    muted_put_text(master_url, v.data);
    int no_lib = !strstr(v.data, "#EXT-X-MAP");
    if (!strstr(v.data, "unmuted")) {
        snprintf(out, (size_t)n, "%s", url);
        if (no_lib) note_no_lib(out);
        note_direct(out, v.data, url);
        buf_free(&v);
        char lu[64];
        net_log_url(url, lu, sizeof lu);
        fprintf(stderr, "bridge %d: recording, direct %s\n", slot, lu);
        return 0;
    }
    char *text = pl_vod_serveable(v.data, url);
    if (!text) { buf_free(&v); return -1; }
    if (open_server() != 0) { buf_free(&v); free(text); return -1; }
    char served[64];
    snprintf(served, sizeof served, "http://127.0.0.1:%d/vod.m3u8", port);
    note_direct(served, v.data, url);
    if (no_lib) note_no_lib(served);
    buf_free(&v);
    pthread_mutex_lock(&lock);
    vod_text = text;
    pthread_mutex_unlock(&lock);
    running = 1;
    started = 1;
    vod_mode = 1;
    passthrough = 0;
    if (start_threads(slot, NULL, NULL) != 0) return -1;
    snprintf(out, (size_t)n, "http://127.0.0.1:%d/vod.m3u8", port);
    fprintf(stderr, "bridge %d: recording with muted parts, served as %s\n", slot, out);
    return 0;
}

/* ---- internals for media_webos.c (playlist.h) ---- */

int bridge__slot_of(const char *url)
{
    int p = 0;
    if (!url || sscanf(url, "http://127.0.0.1:%d/", &p) != 1) return -1;
    pthread_once(&bridges_once, setup_bridges);
    for (int i = 0; i < BRIDGES; i++) if (bridges[i].started_ && bridges[i].port_ == p) return i;
    return -1;
}

void bridge__set_playing(int slot) { playing_slot = slot; }

/* 1 = url is a TS stream this TV got as it is, because no FFmpeg could be loaded: the C3 never plays one (stays at
 * "percent 10"), other models were not tried */
int bridge__no_lib(const char *url)
{
    pthread_mutex_lock(&no_lib_lock);
    int hit = url[0] && (!strcmp(url, no_lib_url[0]) || !strcmp(url, no_lib_url[1]));
    pthread_mutex_unlock(&no_lib_lock);
    return hit;
}

double bridge__pdt_at_zero(int slot)
{
    pick(slot);
    pthread_mutex_lock(&lock);
    /* passed-on fMP4 too: its fragments are counted from 0 at the first segment like the remuxed ones (#475) */
    double d = !vod_mode && first_pdt[0] ? first_pdt_secs : 0;
    pthread_mutex_unlock(&lock);
    return d;
}

int bridge__live_streaming(int slot)
{
    if (slot < 0 || slot >= BRIDGES) return 0;
    pick(slot);
    pthread_mutex_lock(&lock);
    /* a remuxed recording too: the TV reports endOfStream whenever the next segment is late */
    int on = started && running && !vod_mode && !ended;
    pthread_mutex_unlock(&lock);
    return on;
}

double bridge__ready_until(int slot)
{
    pick(slot);
    pthread_mutex_lock(&lock);
    double u = -1;
    if (!vod_mode && next_seq > 0) {
        Fragment *f = &ring[(next_seq - 1) % RING];
        if (f->seq == next_seq - 1) u = f->start + f->duration;
        if (!vod_remux && !dev_whole && open_len && open_until > u) u = open_until;     /* the TV has these parts too */
    }
    pthread_mutex_unlock(&lock);
    return u;
}

double bridge__vod_base(int slot)
{
    if (slot < 0 || slot >= BRIDGES) return -1;
    pick(slot);
    pthread_mutex_lock(&lock);
    double b = started && vod_remux ? vod_base : -1;
    pthread_mutex_unlock(&lock);
    return b;
}

double bridge__vod_total(int slot)
{
    if (slot < 0 || slot >= BRIDGES) return -1;
    pick(slot);
    pthread_mutex_lock(&lock);
    double t = started && vod_remux && vod_nsegs > 0 ? vod_segs[vod_nsegs - 1].start + vod_segs[vod_nsegs - 1].dur : -1;
    pthread_mutex_unlock(&lock);
    return t;
}

int bridge__vod_reseek(int slot, long ms, char *out, int n)
{
    if (slot < 0 || slot >= BRIDGES) return -1;
    pick(slot);
    /* the segment list of the running recording is taken over: no playlist fetch (200-550 ms on the C3) */
    char master[4400], variant[4400];
    pthread_mutex_lock(&lock);
    int ok = vod_remux && vod_master[0] && vod_nsegs > 0;
    int ns = ok ? vod_nsegs : 0, growing = vod_growing;
    PlSeg *sg = ok ? calloc((size_t)ns, sizeof *sg) : NULL;
    for (int i = 0; sg && i < ns; i++) {
        sg[i] = vod_segs[i];
        sg[i].url = strdup(vod_segs[i].url);
        if (!sg[i].url) { pl_segs_free(sg, i); sg = NULL; }
    }
    snprintf(master, sizeof master, "%s", vod_master);
    snprintf(variant, sizeof variant, "%s", vod_variant);
    pthread_mutex_unlock(&lock);
    if (!ok) return -1;
    if (!sg) return bridge_resolve_vod(master, out, n, ms, slot);
    long t0 = mono_ms();
    int epoch = vod_epoch[slot];
    bridge_stop(slot);
    pick(slot);
    playing_slot = slot;
    t_seek_epoch = epoch;
    int rc = start_vod_remux(sg, ns, growing, master, variant, ms, out, n);
    t_seek_epoch = -1;
    if (rc != 0) return -1;
    fprintf(stderr, "bridge %d: seek ready after %ld ms (segment %ld)\n", slot, mono_ms() - t0, vod_seg_ms);
    return 0;
}

/* ---- prepared recordings ----
 * PREP_N recordings are kept at once: the live stream's archive, the card the focus rests on and the next recording of
 * the end card must not push each other out (with one place the focus on a card cost the countdown its preparation).
 * The oldest one goes first. A finished recording's entry is valid until its token runs out ("expires" in the master
 * URL, with PREP_MARGIN_S to spare; without one PREP_MAX_MS): past it, it counts as not kept and a start takes the full
 * way. A growing one (the archive) has no such limit: the open control bar keeps its list fresh (bridge_refresh_prepared_vod),
 * a use fetches it again when it is too old, and a refused one falls back to the full way there. Each entry remembers the height cap it picked its variant with:
 * a start with another cap does not take it. */
#define PREP_N 3
#define PREP_MARGIN_S 120
#define PREP_MAX_MS (20L * 60 * 1000)
#define PREP_REFRESH_MS 8000        /* a growing list younger than this is fresh */
#define PREP_KEEP_MS 30000          /* ... and older than this it is fetched again before its use */

static pthread_mutex_t prep_lock = PTHREAD_MUTEX_INITIALIZER;
typedef struct {
    char key[64];
    char master[4400], variant[4400];
    PlSeg *segs;
    int n, growing, cap;
    long at, until;
} Prep;
static Prep prep[PREP_N];

static PlSeg *segs_dup(const PlSeg *s, int n)
{
    PlSeg *d = calloc((size_t)(n > 0 ? n : 1), sizeof *d);
    for (int i = 0; d && i < n; i++) {
        d[i] = s[i];
        d[i].url = strdup(s[i].url);
        if (!d[i].url) { pl_segs_free(d, i); d = NULL; }
    }
    return d;
}

static void prep_free(Prep *p)   /* prep_lock held */
{
    pl_segs_free(p->segs, p->n);
    memset(p->key, 0, sizeof p->key);
    p->segs = NULL;
    p->n = 0;
}

/* the entry of key, valid now (prep_lock held); an expired one is dropped */
static Prep *prep_find(const char *key, long now)
{
    for (int i = 0; i < PREP_N; i++) {
        Prep *p = &prep[i];
        if (!p->segs || strcmp(p->key, key)) continue;
        if (!p->growing && now - p->until >= 0) {
            fprintf(stderr, "bridge: prepared recording %s expired (%ld s old)\n", key, (now - p->at) / 1000);
            prep_free(p);
            return NULL;
        }
        return p;
    }
    return NULL;
}

/* master -> variant within the cap -> its text; 0 = a TS media playlist in *v, its URL in variant */
static int fetch_media_playlist(const char *master_url, char *variant, size_t vn, Buf *v)
{
    memset(v, 0, sizeof *v);
    Buf m;
    fetch(master_url, &m);
    if (m.status != 200 || !m.data) { buf_free(&m); return -1; }
    int top = 0;
    if (strstr(m.data, "#EXTINF")) {
        snprintf(variant, vn, "%s", master_url);
        *v = m;
        return 0;
    }
    int rc = best_variant(m.data, master_url, variant, vn, &top);
    buf_free(&m);
    if (rc != 0) return -1;
    fetch(variant, v);
    return v->status == 200 && v->data ? 0 : -1;
}

int bridge_prepare_vod(const char *key, const char *master_url)
{
    if (!ff_ready || !key || !master_url) return -1;
    long t0 = mono_ms();
    /* locals, not static: thread-local arrays sat in the TLS block of every thread of the app,
     * the segment pool's included */
    char variant[4400];
    Buf v;
    if (fetch_media_playlist(master_url, variant, sizeof variant, &v) != 0 || strstr(v.data, "#EXT-X-MAP")) {
        buf_free(&v);
        return -1;
    }
    PlSeg *sg = NULL;
    int ns = pl_vod_segments(v.data, variant, &sg);
    int growing = !pl_has_endlist(v.data);
    buf_free(&v);
    if (ns <= 0) { free(sg); return -1; }
    long now = mono_ms();
    pthread_mutex_lock(&prep_lock);
    /* the entry of this key, else a free one, else the oldest */
    Prep *p = NULL;
    for (int i = 0; i < PREP_N && !p; i++) if (prep[i].segs && !strcmp(prep[i].key, key)) p = &prep[i];
    for (int i = 0; i < PREP_N && !p; i++) if (!prep[i].segs) p = &prep[i];
    if (!p) {
        p = &prep[0];
        for (int i = 1; i < PREP_N; i++) if (prep[i].at - p->at < 0) p = &prep[i];
        fprintf(stderr, "bridge: prepared recording %s replaced by %s\n", p->key, key);
    }
    prep_free(p);
    snprintf(p->key, sizeof p->key, "%s", key);
    snprintf(p->master, sizeof p->master, "%s", master_url);
    snprintf(p->variant, sizeof p->variant, "%s", variant);
    p->segs = sg;
    p->n = ns;
    p->growing = growing;
    p->cap = cap_now();
    p->at = now;
    p->until = bu_token_until(master_url, (long long)time(NULL), now, PREP_MARGIN_S, PREP_MAX_MS);
    long valid = (p->until - now) / 1000;
    pthread_mutex_unlock(&prep_lock);
    fprintf(stderr, "bridge: recording %s prepared, %d segments in %ld ms (valid %ld s)\n", key, ns, mono_ms() - t0, valid);
    return 0;
}

int bridge_halts(int slot) { return bridges[slot ? 1 : 0].halts_; }
void bridge_expect_halts(int n) { t_halts = n; }

int bridge_prepare_vod_cap(const char *key, const char *master_url, int cap)
{
    t_cap = cap;
    t_cap_set = 1;
    int rc = bridge_prepare_vod(key, master_url);
    t_cap_set = 0;
    return rc;
}

/* The media playlist of a kept, growing recording again: its new segments take the place of the kept list.
 * The URL stays valid. 0 = the list is fresh now. */
static int prep_reload(const char *key, const char *variant)
{
    Buf v;
    fetch(variant, &v);
    PlSeg *sg = NULL;
    int ns = v.status == 200 && v.data ? pl_vod_segments(v.data, variant, &sg) : 0;
    int growing = v.data ? !pl_has_endlist(v.data) : 1;
    buf_free(&v);
    if (ns <= 0) { free(sg); return -1; }
    pthread_mutex_lock(&prep_lock);
    Prep *p = prep_find(key, mono_ms());
    if (p && !strcmp(p->variant, variant)) {
        pl_segs_free(p->segs, p->n);
        p->segs = sg;
        p->n = ns;
        p->growing = growing;
        p->at = mono_ms();
        sg = NULL;
    }
    pthread_mutex_unlock(&prep_lock);
    if (sg) pl_segs_free(sg, ns);
    return 0;
}

int bridge_refresh_prepared_vod(const char *key)
{
    if (!key) return -1;
    char variant[4400];
    long now = mono_ms();
    pthread_mutex_lock(&prep_lock);
    Prep *p = prep_find(key, now);
    int due = p && p->growing && now - p->at > PREP_REFRESH_MS;
    if (due) snprintf(variant, sizeof variant, "%s", p->variant);
    pthread_mutex_unlock(&prep_lock);
    return due ? prep_reload(key, variant) : p ? 0 : -1;
}

int bridge_resolve_prepared_vod(const char *key, long start_ms, int slot, char *out, int n)
{
    if (!key) return -1;
    long t0 = mono_ms();
    char master[4400], variant[4400];
    int cap = cap_now();
    pthread_mutex_lock(&prep_lock);
    Prep *p = prep_find(key, t0);
    int ok = p != NULL, other_cap = p && p->cap != cap;
    /* the archive grew since: the kept list still does while it reaches the start position (the producer fetches the
     * next segments itself at its end, vod_reload); an old one is replaced for the recording's length */
    int stale = 0;
    if (ok && p->growing && t0 - p->at > PREP_REFRESH_MS) {
        const PlSeg *last = &p->segs[p->n - 1];
        stale = t0 - p->at > PREP_KEEP_MS || (double)start_ms / 1000.0 >= last->start + last->dur;
    }
    if (ok) {
        snprintf(master, sizeof master, "%s", p->master);
        snprintf(variant, sizeof variant, "%s", p->variant);
    }
    pthread_mutex_unlock(&prep_lock);
    if (other_cap) {
        fprintf(stderr, "bridge: prepared recording %s has another quality, not taken\n", key);
        return -1;
    }
    if (!ok) return -1;
    if (stale && prep_reload(key, variant) != 0) return -1;
    pthread_mutex_lock(&prep_lock);
    p = prep_find(key, mono_ms());
    int ns = p ? p->n : 0, growing = p ? p->growing : 0;
    PlSeg *sg = ns ? segs_dup(p->segs, ns) : NULL;
    pthread_mutex_unlock(&prep_lock);
    if (!sg) return -1;
    bridge_stop(slot);
    pick(slot);
    playing_slot = slot;
    if (start_vod_remux(sg, ns, growing, master, variant, start_ms, out, n) != 0) return -1;
    fprintf(stderr, "bridge %d: prepared recording ready after %ld ms (list %s, segment %ld)\n", slot, mono_ms() - t0,
            stale ? "fetched again" : "kept", vod_seg_ms);
    return 0;
}

double bridge__bitrate(int slot)
{
    if (slot < 0 || slot >= BRIDGES) return -1;
    pick(slot);
    pthread_mutex_lock(&lock);
    double bytes = 0, secs = 0;
    for (long q = next_seq - 1; q >= 0 && q > next_seq - ring_keep(); q--) {
        Fragment *f = &ring[q % RING];
        if (f->seq != q) break;
        bytes += (double)f->bytes.len;
        secs += f->duration;
    }
    pthread_mutex_unlock(&lock);
    return secs > 0.5 ? bytes * 8.0 / secs : -1;
}

double bridge__served_from(int slot)
{
    if (slot < 0 || slot >= BRIDGES) return -1;
    pick(slot);
    pthread_mutex_lock(&lock);
    double t = started ? served_from : -1;
    pthread_mutex_unlock(&lock);
    return t;
}
