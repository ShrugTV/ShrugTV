#include "hlsbridge.h"
#include "crash.h"
#include "net.h"
#include "playerr.h"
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

/* FFmpeg's own messages (warnings and worse) into the app's log */
static void ff_log(void *ctx, int level, const char *fmt, va_list ap)
{
    (void)ctx;
    if (level > AV_LOG_WARNING) return;
    fprintf(stderr, "ffmpeg: ");
    vfprintf(stderr, fmt, ap);
}

int bridge_init(void)
{
    void *u = dlopen("libavutil.so.58", RTLD_NOW | RTLD_GLOBAL);
    void *c = dlopen("libavcodec.so.60", RTLD_NOW | RTLD_GLOBAL);
    void *f = dlopen("libavformat.so.60", RTLD_NOW | RTLD_GLOBAL);
    if (!u || !c || !f) {
        fprintf(stderr, "bridge: no FFmpeg 6: %s\n", dlerror());
        return -1;
    }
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
    F.log_set_callback(ff_log);
#undef SYM
    ff_ready = 1;
    fprintf(stderr, "bridge: FFmpeg 6 loaded\n");
    return 0;
}

/* ---- Fragments shared between the remuxer and the server -------------------------------------------------------- */

#define RING 16
/* Source segments fed in before the TV loads: with the endless stream four started 8 of 8 at 1.8 to 2.2 s; two were slower (2.2 to 2.8 s) and the player buffered again */
#define START_SEGMENTS 4
/* With low latency the live start joins this many segments before the edge instead (bridge_set_live_lead,
 *): Twitch's prefetch segments keep the TV fed, so the lead of four cost 8 s behind live for nothing */
static int live_lead = START_SEGMENTS;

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
    int listen_fd_, port_;
    char variant_url_[4400];
    Bytes *write_target_;        /* where the muxer's output goes right now */
    AVFormatContext *oc_;
    AVIOContext *out_pb_;
    int out_video_, out_audio_;
    int64_t ts_offset_;          /* first video dts, in 90 kHz: output starts near 0 */
    int64_t last_dts_[2];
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
    int64_t vod_first_dts_;      /* first video dts of the first segment (90 kHz) */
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
#define listen_fd (self->listen_fd_)
#define port (self->port_)
#define variant_url (self->variant_url_)
#define write_target (self->write_target_)
#define oc (self->oc_)
#define out_pb (self->out_pb_)
#define out_video (self->out_video_)
#define out_audio (self->out_audio_)
#define ts_offset (self->ts_offset_)
#define last_dts (self->last_dts_)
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
#define vod_first_dts (self->vod_first_dts_)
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
    NetOpts o = { slot_prio(), 20000, NULL, NULL, NULL, 0 };
    net_request_cancel(url, &o, t_cancel, out);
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

/* The first round's start segments after the first (indices lo+1 .. complete, as produce counts them) go to the
 * pool; returns how many jobs were queued */
static int start_jobs(const char *text, int complete, SegJob *jobs)
{
    int lo = complete - (live_lead - 1);
    if (lo < 1) lo = 1;
    int n = 0, index = 0;
    NetPrio prio = slot_prio();
    for (const char *p = text; *p && n < live_lead - 1;) {
        size_t len = strcspn(p, "\r\n");
        if (len && p[0] != '#' && ++index > lo && index <= complete) {
            SegJob *j = &jobs[n];
            memset(j, 0, sizeof *j);
            j->index = index;
            j->url = malloc(len + 1);
            if (j->url) {
                memcpy(j->url, p, len);
                j->url[len] = 0;
                NetOpts o = { prio, 20000, NULL, NULL, NULL, 0 };
                j->o = o;
                j->cancel = &cancel_now;
                if (pool_submit(j)) n++;
                else { free(j->url); break; }
            }
        }
        p += len;
        p += strspn(p, "\r\n");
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

/* The URI of the playlist's EXT-X-MAP into out; 0 = none */
static int map_uri(const char *text, char *out, size_t n)
{
    const char *p = strstr(text, "#EXT-X-MAP:URI=\"");
    if (!p) return 0;
    p += 16;
    size_t len = strcspn(p, "\"\r\n");
    if (p[len] != '"' || len == 0 || len >= n) return 0;
    memcpy(out, p, len);
    out[len] = 0;
    return 1;
}

/* First round of a passthrough start: the init segment kept (stored at once, 0) or queued on the pool (1, *job set);
 * without a pool thread it is fetched here (0) */
static int init_start(const char *text, SegJob *job)
{
    char uri[2048];
    if (!map_uri(text, uri, sizeof uri)) return 0;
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
    NetOpts o = { slot_prio(), 20000, NULL, NULL, NULL, 0 };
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
        ts_offset = AV_NOPTS_VALUE;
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
    if (write_target) bytes_add(write_target, buf, (size_t)size);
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
    ts_offset = AV_NOPTS_VALUE;
}

/* ADTS header length (7, or 9 with CRC) when p starts with one, else 0 */
static int adts_len(const uint8_t *p, int size)
{
    if (size < 7 || p[0] != 0xFF || (p[1] & 0xF6) != 0xF0) return 0;
    return (p[1] & 1) ? 7 : 9;
}


/* The MP4 audio track needs the AudioSpecificConfig, which TS carries only in each packet's ADTS header */
static void take_asc(const uint8_t *p)
{
    int profile = (p[2] >> 6) & 3, sf = (p[2] >> 2) & 15, ch = ((p[2] & 1) << 2) | (p[3] >> 6);
    asc[0] = (uint8_t)(((profile + 1) << 3) | (sf >> 1));
    asc[1] = (uint8_t)(((sf & 1) << 7) | (ch << 3));
    have_asc = 1;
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
            if (ic->streams[pkt->stream_index]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && adts_len(pkt->data, pkt->size))
                take_asc(pkt->data);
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
    if (ts_pos > 0 && ts_pos == ts_in.len) ts_in.len = ts_pos = 0;          /* all read: start over */
    else if (ts_pos > (8u << 20)) {                                          /* drop what was read */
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

/* "2026-11-30T18:22:08.035Z" <-> seconds since 1970 */
static double pdt_secs(const char *s)
{
    struct tm tm = { 0 };
    double frac = 0;
    if (sscanf(s, "%d-%d-%dT%d:%d:%lfZ", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min, &frac) < 6)
        return 0;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
    tm.tm_sec = (int)frac;
    return (double)timegm(&tm) + (frac - (int)frac);
}

static void pdt_text(double secs, char *out, size_t n)
{
    time_t whole = (time_t)secs;
    struct tm tm;
    gmtime_r(&whole, &tm);
    snprintf(out, n, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
             tm.tm_min, tm.tm_sec, (int)((secs - (double)whole) * 1000));
}

/* ---- Remux: TS stream -> fMP4 segments cut at the video key frames --------------------------------------------- */

static void store_fragment(Bytes *b, double duration, double start)
{
    char pdt[40] = "";
    if (first_pdt[0]) pdt_text(first_pdt_secs + start, pdt, sizeof pdt);
    pthread_mutex_lock(&lock);
    Fragment *f = &ring[next_seq % RING];
    free(f->bytes.data);
    f->bytes = *b;
    f->seq = next_seq++;
    f->duration = duration;
    f->start = start;
    snprintf(f->pdt, sizeof f->pdt, "%s", pdt);
    pthread_cond_broadcast(&frag_more);
    pthread_mutex_unlock(&lock);
}

static void *remux(void *arg)
{
    self = arg;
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
        Bytes seg = { 0 };
        int64_t seg_start = AV_NOPTS_VALUE; /* pts of the key frame the current segment began with (90 kHz) */
        int64_t key_pts = 0;                /* pts of the first key frame, before the offset */
        write_target = &seg;
        while (running && F.read_frame(ic, pkt) >= 0) {
            AVStream *is = ic->streams[pkt->stream_index];
            int t = is->codecpar->codec_type;
            int o = t == AVMEDIA_TYPE_VIDEO ? out_video : t == AVMEDIA_TYPE_AUDIO ? out_audio : -1;
            if (o < 0 || pkt->dts == AV_NOPTS_VALUE) { F.packet_unref(pkt); continue; }
            AVRational tb90 = { 1, 90000 };
            int64_t dts = F.rescale_q(pkt->dts, is->time_base, tb90);
            int64_t pts = pkt->pts == AV_NOPTS_VALUE ? dts : F.rescale_q(pkt->pts, is->time_base, tb90);
            /* The stream begins with the first video key frame: what comes before it cannot be decoded, and with it
             * the TV's player sometimes buffered at position 0 for good (1 of 4 starts, measured on the C3).
             * The first segment starts at exactly 0, so the timestamps match the position in the playlist as in
             * Twitch's own fMP4; offset by one second the player buffered but never played. */
            if (ts_offset == AV_NOPTS_VALUE) {
                if (vod_remux && o == out_video && vod_first_dts == AV_NOPTS_VALUE) vod_first_dts = dts;
                if (o != out_video || !(pkt->flags & AV_PKT_FLAG_KEY)) { F.packet_unref(pkt); continue; }
                if (vod_remux) {
                    /* a recording starts at the first key frame at or after the start inside its first segment */
                    if (dts - vod_first_dts < vod_skip) { F.packet_unref(pkt); continue; }
                    pthread_mutex_lock(&lock);
                    vod_base = vod_segs[vod_first].start + (double)(dts - vod_first_dts) / 90000.0;
                    pthread_mutex_unlock(&lock);
                }
                ts_offset = dts;
                key_pts = pts;
            }
            if (o == out_audio && pts < key_pts) { F.packet_unref(pkt); continue; } /* audio before the picture */
            dts -= ts_offset;
            pts -= ts_offset;
            int k = o == out_video ? 0 : 1;
            if (dts <= last_dts[k] && last_dts[k]) dts = last_dts[k] + 1; /* the muxer refuses going back */
            if (pts < dts) pts = dts;
            last_dts[k] = dts;
            /* A video key frame after at least a second closes the segment: it holds whole GOPs, like Twitch's */
            if (o == out_video && (pkt->flags & AV_PKT_FLAG_KEY)) {
                if (seg_start == AV_NOPTS_VALUE) {
                    seg_start = pts;
                } else if (pts - seg_start >= 90000) {
                    F.interleaved_write_frame(oc, NULL);
                    F.write_frame(oc, NULL);
                    F.avio_flush(out_pb);
                    store_fragment(&seg, (double)(pts - seg_start) / 90000.0, (double)seg_start / 90000.0);
                    memset(&seg, 0, sizeof seg);
                    seg_start = pts;
                }
            }
            pkt->dts = F.rescale_q(dts, tb90, oc->streams[o]->time_base);
            pkt->pts = F.rescale_q(pts, tb90, oc->streams[o]->time_base);
            pkt->duration = pkt->duration > 0 ? F.rescale_q(pkt->duration, is->time_base, oc->streams[o]->time_base) : 0;
            if (o == out_audio) {
                /* The TV's FFmpeg does not insert aac_adtstoasc itself ("Malformed AAC bitstream"): cut the header */
                int h = adts_len(pkt->data, pkt->size);
                if (h) { pkt->data += h; pkt->size -= h; }
            }
            pkt->stream_index = o;
            pkt->pos = -1;
            int wr = F.interleaved_write_frame(oc, pkt);
            if (wr < 0 && write_errors++ < 5) {
                char why[96] = "";
                F.strerror(wr, why, sizeof why);
                fprintf(stderr, "bridge: packet of stream %d refused: %s\n", o, why);
            }
        }
        if (ended && running && seg_start != AV_NOPTS_VALUE && last_dts[0] > seg_start) {
            /* the stream ended: its last segment has no key frame after it */
            F.interleaved_write_frame(oc, NULL);
            F.write_frame(oc, NULL);
            F.avio_flush(out_pb);
            store_fragment(&seg, (double)(last_dts[0] - seg_start) / 90000.0, (double)seg_start / 90000.0);
            memset(&seg, 0, sizeof seg);
        }
        write_target = NULL;
        free(seg.data);
        F.packet_free(&pkt);
    }
    if (ic) F.close_input(&ic);
    F.free(pb->buffer);
    F.avio_context_free(&pb);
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

static void *produce(void *arg)
{
    self = arg;
    t_cancel = &cancel_now;
    long done = -1;              /* last Twitch media sequence handled */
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
        long seq = 0;
        char pdt[40] = "";
        double dur = 2.0;
        /* Count the segments first (strtok cuts the text up); the prefetch segments come last and are still being
         * made, so the join point counts only the complete ones (the start keeps its measured lead) */
        int total = 0;
        for (const char *p = text; p && (p = strstr(p, "#EXTINF")); p++) total++;
        int complete = total - prefetches;
        SegJob jobs[START_SEGMENTS], init_job;
        int njobs = 0, init_pending = 0;
        long t_first = mono_ms(), t_complete = -1;
        /* the init segment first on the pool: it runs beside this thread's first segment */
        if (done < 0 && passthrough && !init_segment.len) init_pending = init_start(text, &init_job);
        if (done < 0) njobs = start_jobs(text, complete, jobs);
        char *save, *line = strtok_r(text, "\r\n", &save);
        int index = 0;
        for (; line && running; line = strtok_r(NULL, "\r\n", &save)) {
            if (!strncmp(line, "#EXT-X-MEDIA-SEQUENCE:", 22)) { seq = atol(line + 22); continue; }
            if (!strncmp(line, "#EXT-X-PROGRAM-DATE-TIME:", 25)) { snprintf(pdt, sizeof pdt, "%s", line + 25); continue; }
            if (!strncmp(line, "#EXTINF:", 8)) { dur = atof(line + 8); continue; }
            if (passthrough && !init_segment.len && !init_pending && !strncmp(line, "#EXT-X-MAP:URI=\"", 16)) {
                char uri[2048];
                snprintf(uri, sizeof uri, "%s", line + 16);
                char *q = strchr(uri, '"');
                if (q) *q = 0;
                Buf in;
                fetch(uri, &in);
                if (in.status == 200) {
                    pthread_mutex_lock(&lock);
                    bytes_add(&init_segment, in.data, in.len);
                    pthread_mutex_unlock(&lock);
                }
                buf_free(&in);
                continue;
            }
            if (line[0] == '#' || !line[0]) continue;
            long this_seq = seq++;
            index++;
            if (this_seq <= done) continue;
            /* First round: join START_SEGMENTS before the live edge */
            if (done < 0 && index < complete - (live_lead - 1)) continue;
            int prefetch = index > complete;
            if (!first_pdt[0] && pdt[0]) {
                snprintf(first_pdt, sizeof first_pdt, "%s", pdt);
                first_pdt_secs = pdt_secs(pdt);
            }
            Buf s;
            SegJob *job = NULL;
            for (int k = 0; k < njobs; k++) if (jobs[k].index == index && jobs[k].url) job = &jobs[k];
            if (job) {
                pool_wait(job);
                s = job->out;
                free(job->url);
                job->url = NULL;
            } else {
                fetch(line, &s);
            }
            if (init_pending) {
                /* before the first fragment is stored: /live.mp4 sends the init segment ahead of them */
                init_finish(&init_job);
                init_pending = 0;
            }
            if (prefetch && !(s.status == 200 && s.len > 0)) {
                /* not there yet: it comes again as a complete segment with the next playlist */
                buf_free(&s);
                break;
            }
            if (s.status == 200 && s.len > 0 && passthrough) {
                Bytes frag = { 0 };
                bytes_add(&frag, s.data, s.len);
                store_fragment(&frag, dur, passthrough_start);
                passthrough_start += dur;
            } else if (s.status == 200 && s.len > 0) {
                feed(s.data, s.len);
            } else {
                fprintf(stderr, "bridge: segment %ld HTTP %ld\n", this_seq, s.status);
            }
            buf_free(&s);
            done = this_seq;
            if (njobs && index == complete) t_complete = mono_ms() - t_first;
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
 * the TV has read (the ring holds RING; one segment of 10 s adds about five), then the end of the stream.
 */
#define VOD_AHEAD 4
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
        while (running && next_seq - sent_seq > VOD_AHEAD) pthread_cond_wait(&frag_more, &lock);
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
                NetOpts o = { slot_prio(), 20000, hd, NULL, NULL, 0 };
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
    /* A live start hands its URL over before the fragments are there (resolve_live): the header above is out, the body
     * waits for the init segment and the fragments a start begins with, as the TV got them before */
    if (!vod_remux)
        while (running && next_seq < live_lead - 1 && !(ended && (passthrough || remux_done)))
            pthread_cond_wait(&frag_more, &lock);
    Bytes init = { 0 };
    bytes_add(&init, init_segment.data, init_segment.len);
    /* From START_SEGMENTS - 1 fragments before the newest: the same lead as on a fresh start, also when the bridge was
     * prepared long before (from the oldest fragment held it would start up to 28 s behind) */
    long s = next_seq - (live_lead - 1) > 0 ? next_seq - (live_lead - 1) : 0;
    /* a recording from its start, or from the oldest fragment still held when the TV connects again */
    if (vod_remux) s = next_seq > RING - 1 ? next_seq - (RING - 1) : 0;
    served_from = s < next_seq && ring[s % RING].seq == s ? ring[s % RING].start : 0;
    pthread_mutex_unlock(&lock);
    int ok = send(fd, init.data, init.len, MSG_NOSIGNAL) == (ssize_t)init.len;
    free(init.data);
    while (ok && running) {
        pthread_mutex_lock(&lock);
        while (running && s >= next_seq && !(ended && (passthrough || remux_done))) pthread_cond_wait(&frag_more, &lock);
        if (!running || s >= next_seq || ring[s % RING].seq != s) {
            /* why the TV's connection ends (it reports endOfStream): halted, ended, or fell behind the ring */
            fprintf(stderr, "bridge %d: live.mp4 closed at %ld (running %d, next %ld, ring %ld, ended %d)\n",
                    (int)(self - bridges), s, running, next_seq, ring[s % RING].seq, ended);
            pthread_mutex_unlock(&lock);
            break;
        }
        Bytes copy = { 0 };
        bytes_add(&copy, ring[s % RING].bytes.data, ring[s % RING].bytes.len);
        pthread_mutex_unlock(&lock);
        size_t sent = 0;
        while (sent < copy.len) {
            ssize_t k = send(fd, copy.data + sent, copy.len - sent, MSG_NOSIGNAL);
            if (k <= 0) { ok = 0; fprintf(stderr, "bridge %d: live.mp4 send failed at %ld\n", (int)(self - bridges), s); break; }
            sent += (size_t)k;
        }
        free(copy.data);
        s++;
        if (vod_remux) {
            pthread_mutex_lock(&lock);
            if (s > sent_seq) sent_seq = s;
            pthread_cond_broadcast(&frag_more);   /* the producer of a recording fetches on */
            pthread_mutex_unlock(&lock);
        }
    }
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
        long first = next_seq - RING + 2 > 0 ? next_seq - RING + 2 : 0; /* leave the oldest out: it is overwritten next */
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
        sum += b->ts_in_.cap + b->init_segment_.cap;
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
    if (!vod_mode) {
        pthread_join(producer, NULL);
        if (!passthrough) pthread_join(remuxer, NULL);
    }
    /* wakes the server thread out of its select at once (it waited up to 200 ms) */
    if (listen_fd >= 0) shutdown(listen_fd, SHUT_RDWR);
    pthread_join(server, NULL);
    close(listen_fd);
    listen_fd = -1;
    close_output();
    have_asc = 0;
    free(ts_in.data);
    memset(&ts_in, 0, sizeof ts_in);
    ts_pos = 0;
    first_pdt[0] = 0;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < RING; i++) { free(ring[i].bytes.data); memset(&ring[i], 0, sizeof ring[i]); }
    free(init_segment.data);
    memset(&init_segment, 0, sizeof init_segment);
    next_seq = 0;
    last_dts[0] = last_dts[1] = 0;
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

static volatile int max_height;   /* settings: 0 = the best, -1 = audio only */

void bridge_set_quality(int h) { max_height = h; }
void bridge_set_live_lead(int n) { live_lead = n < 2 ? 2 : n > START_SEGMENTS ? START_SEGMENTS : n; }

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

static int resolve_live(const char *master_url, char *out, int n, int ahead, int slot)
{
    if (!ahead) playing_slot = slot;
    Buf m;
    fetch(master_url, &m);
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
    Buf v;
    fetch(variant_url, &v);
    long v_at = mono_ms();
    if (v.status == 200) keep_playlist_host(variant_url);
    int fmp4 = v.data && strstr(v.data, "#EXT-X-MAP") != NULL;
    if ((fmp4 && !ahead && !playlist_hook) || (!fmp4 && !ff_ready)) {
        buf_free(&v);
        /* The TV plays fMP4 itself (and without FFmpeg there is nothing better to try); with a quality limit it gets
         * the chosen variant, so its own bitrate switching cannot go above it. A playlist hook (P32's seamless
         * playback) must see every live playlist, so with one set fMP4 is passed on through the bridge instead */
        snprintf(out, (size_t)n, "%s", top ? master_url : variant_url);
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
    pthread_create(&producer, NULL, produce, self);
    if (!passthrough) pthread_create(&remuxer, NULL, remux, self);
    pthread_create(&server, NULL, serve_loop, self);
    /* A start hands the URL over now: the TV's player sets up while the start segments
     * download, and stream_mp4 holds the body back until the fragments to start with are there. From the body to the
     * picture took 210-266 ms on the C3 instead of 295-316 ms from a late load (2026-12-11). A prepared slot still waits for them here: its URL counts as ready only
     * with the start in hand. 10 ms steps: a 100 ms poll cost up to 100 ms of the start (as in start_vod_remux) */
    for (int i = 0; ahead && i < 3000; i++) {
        pthread_mutex_lock(&lock);
        long have = next_seq;
        pthread_mutex_unlock(&lock);
        if (have >= live_lead - 1) break; /* the last segment fed in stays open until the next key frame */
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
    int first = pl_seg_at(sg, ns, start_ms > 0 ? (double)start_ms / 1000.0 : 0, &skip);
    if (first < 0 || open_server() != 0) { pl_segs_free(sg, ns); return -1; }
    pthread_mutex_lock(&lock);
    vod_segs = sg;
    vod_nsegs = ns;
    vod_first = first;
    vod_skip = (int64_t)(skip * 90000.0);
    vod_first_dts = AV_NOPTS_VALUE;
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
    pthread_create(&producer, NULL, produce_vod, self);
    pthread_create(&remuxer, NULL, remux, self);
    pthread_create(&server, NULL, serve_loop, self);
    int idx = (int)(self - bridges), aborted = 0;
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
    free(sg);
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
    if (!strstr(v.data, "unmuted")) {
        snprintf(out, (size_t)n, "%s", url);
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
    buf_free(&v);
    pthread_mutex_lock(&lock);
    vod_text = text;
    pthread_mutex_unlock(&lock);
    running = 1;
    started = 1;
    vod_mode = 1;
    passthrough = 0;
    pthread_create(&server, NULL, serve_loop, self);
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

/* the deadline of a master URL's token (mono ms): "expires" of the URL-encoded token JSON, else PREP_MAX_MS */
static long prep_until(const char *master_url, long now)
{
    const char *e = strstr(master_url, "%22expires%22%3A");
    long long exp = e ? strtoll(e + 16, NULL, 10) : 0;
    long max = now + PREP_MAX_MS;
    if (exp <= 0) return max;
    long long left = exp - (long long)time(NULL) - PREP_MARGIN_S;
    if (left < 90) left = 90;       /* a TV clock ahead of the token: 90 s still hold, as the clip cache does */
    return left * 1000 < PREP_MAX_MS * 50 ? now + (long)(left * 1000) : now + PREP_MAX_MS * 50;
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
    p->until = prep_until(master_url, now);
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
    for (long q = next_seq - 1; q >= 0 && q > next_seq - RING; q--) {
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
