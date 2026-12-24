package com.shrug.shrugtv.c;

import android.app.Activity;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.ViewGroup;
import android.widget.RelativeLayout;

import androidx.media3.common.AudioAttributes;
import androidx.media3.common.C;
import androidx.media3.common.Format;
import androidx.media3.common.MediaItem;
import androidx.media3.common.PlaybackException;
import androidx.media3.common.PlaybackParameters;
import androidx.media3.common.Player;
import androidx.media3.common.Timeline;
import androidx.media3.common.VideoSize;
import androidx.media3.common.text.Cue;
import androidx.media3.common.text.CueGroup;
import androidx.media3.common.util.Util;
import androidx.media3.datasource.DefaultHttpDataSource;
import androidx.media3.datasource.HttpDataSource;
import androidx.media3.exoplayer.DefaultLoadControl;
import androidx.media3.exoplayer.DecoderCounters;
import androidx.media3.exoplayer.ExoPlayer;
import androidx.media3.exoplayer.hls.HlsManifest;
import androidx.media3.exoplayer.hls.HlsMediaSource;
import androidx.media3.exoplayer.hls.playlist.HlsMediaPlaylist;
import androidx.media3.exoplayer.source.DefaultMediaSourceFactory;
import androidx.media3.exoplayer.source.MediaSource;
import androidx.media3.exoplayer.trackselection.AdaptiveTrackSelection;
import androidx.media3.exoplayer.trackselection.DefaultTrackSelector;
import androidx.media3.exoplayer.upstream.DefaultBandwidthMeter;

import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.Map;

/**
 * The video of the C core on Android: ExoPlayer in a SurfaceView under SDL's surface, driven by
 * src/sys/media_android.c over JNI. ExoPlayer lives on the main thread, so every command is posted there; the state
 * the core reads each frame sits in volatile fields that a 200 ms poll and the listener keep current.
 * Tuning as in the Kotlin app's PlayerFactory (start estimate, load control, Twitch headers).
 */
public final class ShrugPlayer {
    /* MEDIA_* of src/sys/media.h */
    static final int IDLE = 0, LOADING = 1, PLAYING = 2, ERROR = 3, PAUSED = 4, ENDED = 5;

    public static volatile int state = IDLE;
    public static volatile long position = -1, duration = -1, buffered = -1, liveOffset = -1;
    public static volatile int seekable = 1;
    public static volatile String error = "", stats = "";
    /** ms from the last play() to the first rendered frame, -1 before (probe measurement) */
    public static volatile long firstFrameMs = -1;

    private static final String TAG = "ShrugPlayer";
    private static Activity activity;
    private static SurfaceView view;
    private static Handler main;
    private static ExoPlayer player;
    private static DefaultTrackSelector selector;
    private static boolean userPaused, held;
    private static DefaultHttpDataSource.Factory http;
    private static boolean recording;       /* media_play_at: a recording or clip, even while its stream is live */
    private static long playStarted;
    private static int maxHeight = 1080;
    private static float winX = 0, winY = 0, winW = 1920, winH = 1080;   /* the core's rect, 1920x1080 */
    private static float aspect = 16f / 9f;

    private static int volume = 100;
    private static boolean muted;           /* the preview on the pages */

    /* The second video of multiview: its own player and surface, built when it starts and released when it ends */
    public static volatile int state2 = IDLE;
    private static ExoPlayer player2;
    private static SurfaceView view2;
    private static ViewGroup parent2;
    private static float win2X, win2Y, win2W = 960, win2H = 540, aspect2 = 16f / 9f;

    private ShrugPlayer() {}

    /** From ShrugActivity.onCreate: the video surface goes under SDL's. */
    static void attach(Activity a, ViewGroup layout) {
        activity = a;
        parent2 = layout;
        main = new Handler(Looper.getMainLooper());
        view = new SurfaceView(a);
        layout.addView(view, 0, new RelativeLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));
        /* The player is built while the core starts on its own thread, not only when the core asks for a stream */
        view.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override public void surfaceCreated(SurfaceHolder h) { main.post(ShrugPlayer::build); }
            @Override public void surfaceChanged(SurfaceHolder h, int format, int w, int ht) {}
            @Override public void surfaceDestroyed(SurfaceHolder h) {}
        });
    }

    private static void build() {
        if (player != null) return;
        selector = new DefaultTrackSelector(activity, new AdaptiveTrackSelection.Factory(1_000, 2_000, 2_000, 0.85f));
        selector.setParameters(selector.buildUponParameters().setMaxVideoSize(1920, maxHeight)
                .setForceHighestSupportedBitrate(true)
                /* CEA-608 captions have no language; decoded always, only then the core learns that there are some */
                .setSelectUndeterminedTextLanguage(true));
        DefaultBandwidthMeter meter = new DefaultBandwidthMeter.Builder(activity)
                .setInitialBitrateEstimate(12_000_000L).build();
        Map<String, String> headers = new HashMap<>();
        headers.put("Referer", "https://player.twitch.tv");
        headers.put("Origin", "https://player.twitch.tv");
        http = new DefaultHttpDataSource.Factory().setUserAgent("ShrugTV")
                .setDefaultRequestProperties(headers).setTransferListener(meter);
        applied = null;
        player = new ExoPlayer.Builder(activity)
                .setTrackSelector(selector)
                .setBandwidthMeter(meter)
                .setLoadControl(new DefaultLoadControl.Builder().setBufferDurationsMs(10_000, 30_000, 1_200, 2_000).build())
                .setMediaSourceFactory(new DefaultMediaSourceFactory(http))
                .setHandleAudioBecomingNoisy(true)
                .build();
        applyAudio();
        player.setVideoSurfaceView(view);
        player.addListener(new Player.Listener() {
            @Override public void onPlaybackStateChanged(int s) { sync(); }
            @Override public void onCues(CueGroup g) { reportCaption(g); }
            @Override public void onTimelineChanged(Timeline t, int reason) { reportMuted(); }
            @Override public void onIsPlayingChanged(boolean p) {
                view.setKeepScreenOn(p && !muted);   /* the screen saver waits while a picture plays, not for a preview */
                sync();
            }
            @Override public void onPlayWhenReadyChanged(boolean ready, int reason) {
                /* paused by the system (another app took the audio focus, the audio device went): the core sees PAUSED */
                if (reason == Player.PLAY_WHEN_READY_CHANGE_REASON_AUDIO_FOCUS_LOSS
                        || reason == Player.PLAY_WHEN_READY_CHANGE_REASON_AUDIO_BECOMING_NOISY) userPaused = !ready;
                sync();
            }
            @Override public void onVideoSizeChanged(VideoSize v) {
                if (v.width > 0 && v.height > 0) {
                    aspect = v.width * v.pixelWidthHeightRatio / v.height;
                    layout();
                }
            }
            @Override public void onRenderedFirstFrame() {
                if (firstFrameMs < 0) {
                    firstFrameMs = SystemClock.elapsedRealtime() - playStarted;
                    Log.i(TAG, "first frame " + firstFrameMs + " ms" + (recording ? ""
                            : ", " + player.getCurrentLiveOffset() + " ms behind live"));
                }
            }
            @Override public void onPlayerError(PlaybackException e) {
                error = e.getErrorCodeName() + (e.getMessage() != null ? ": " + e.getMessage() : "");
                /* usher refused the master: "usher HTTP 404" is the core's sign for an offline channel (playstart.c) */
                if (e.getCause() instanceof HttpDataSource.InvalidResponseCodeException) {
                    HttpDataSource.InvalidResponseCodeException h = (HttpDataSource.InvalidResponseCodeException) e.getCause();
                    String host = h.dataSpec.uri.getHost();
                    if (host != null && host.startsWith("usher.")) error = "usher HTTP " + h.responseCode;
                }
                state = ERROR;
                Log.w(TAG, "error " + error);
            }
        });
        main.postDelayed(POLL, 200);
    }

    private static Boolean applied;

    /** Volume, mute and audio focus: a muted preview must not stop the music of another app. */
    private static void applyAudio() {
        if (player == null) return;
        player.setVolume(muted ? 0f : volume / 100f);
        if (applied == null || applied != muted) {
            applied = muted;
            player.setAudioAttributes(new AudioAttributes.Builder().setUsage(C.USAGE_MEDIA)
                    .setContentType(C.AUDIO_CONTENT_TYPE_MOVIE).build(), /* handleAudioFocus = */ !muted);
        }
        view.setKeepScreenOn(player.isPlaying() && !muted);
    }

    private static void sync() {
        if (player == null || state == ERROR) return;
        switch (player.getPlaybackState()) {
            case Player.STATE_BUFFERING: state = userPaused ? PAUSED : LOADING; break;
            case Player.STATE_READY: state = userPaused ? PAUSED : PLAYING; break;
            case Player.STATE_ENDED: state = ENDED; break;
            default: break;
        }
    }

    private static native void nativeCaption(String text);
    private static String captionSent = "";

    /** The captions' text now, top line first: the core draws it, no view of ExoPlayer does. */
    private static void reportCaption(CueGroup g) {
        ArrayList<Cue> cues = new ArrayList<>(g.cues);
        Collections.sort(cues, (a, b) -> Float.compare(line(a), line(b)));
        StringBuilder t = new StringBuilder();
        for (Cue c : cues) {
            if (c.text == null || c.text.toString().trim().isEmpty()) continue;
            if (t.length() > 0) t.append('\n');
            t.append(c.text.toString().trim());
        }
        String s = t.toString();
        if (s.equals(captionSent)) return;
        captionSent = s;
        nativeCaption(s);
    }

    /* a line counted from the bottom (-1 the last one) comes after those counted from the top */
    private static float line(Cue c) { return c.line == Cue.DIMEN_UNSET ? 0 : c.line < 0 ? c.line + 1000 : c.line; }

    private static native void nativeMuted(String url, String parts);
    private static String vodUrl = "", mutedSent;

    /** The parts of a finished recording Twitch muted, out of the playlist ExoPlayer read anyway
     *  (TwitchPlaylistParser turned "-unmuted" into "-muted"): "from-to,from-to" in ms, to src/play/mutedparts.c. */
    private static void reportMuted() {
        Object m = recording && player != null ? player.getCurrentManifest() : null;
        if (!(m instanceof HlsManifest) || vodUrl.equals(mutedSent)) return;
        HlsMediaPlaylist p = ((HlsManifest) m).mediaPlaylist;
        if (!p.hasEndTag) return;
        mutedSent = vodUrl;
        StringBuilder b = new StringBuilder();
        long from = -1, to = -1;
        for (HlsMediaPlaylist.Segment s : p.segments) {
            if (!s.url.contains("muted.")) continue;
            long a = s.relativeStartTimeUs / 1000, e = a + s.durationUs / 1000;
            if (from >= 0 && a - to < 1000) { to = e; continue; }
            if (from >= 0) b.append(from).append('-').append(to).append(',');
            from = a;
            to = e;
        }
        if (from >= 0) b.append(from).append('-').append(to);
        nativeMuted(vodUrl, b.toString());
    }

    private static final Runnable POLL = new Runnable() {
        @Override public void run() {
            ExoPlayer p = player;
            if (p == null) return;
            position = p.getCurrentPosition();
            long d = p.getDuration();
            boolean live = p.isCurrentMediaItemLive() && !recording;
            duration = live || d == C.TIME_UNSET ? -1 : d;
            buffered = Math.max(0, p.getBufferedPosition() - position);
            long off = live ? p.getCurrentLiveOffset() : C.TIME_UNSET;
            liveOffset = off == C.TIME_UNSET ? -1 : off;
            seekable = p.isCurrentMediaItemSeekable() ? 1 : 0;
            Format f = p.getVideoFormat();
            DecoderCounters c = p.getVideoDecoderCounters();
            stats = f == null ? "" : "width=" + f.width + ";height=" + f.height + ";fps=" + Math.round(f.frameRate)
                    + ";bitrate=" + f.bitrate + ";dropped=" + (c == null ? 0 : c.droppedBufferCount) + ";";
            main.postDelayed(this, 200);
        }
    };

    /** ShrugActivity.onStop/onStart (main thread): nothing plays behind the launcher, even if the core did not get to
     *  pause first. The state stays what it was, or the core would take it for the viewer's pause and never resume. */
    static void background(boolean on) {
        if (player2 != null) player2.setPlayWhenReady(!on);
        if (player == null) return;
        if (on) {
            held = player.getPlayWhenReady();
            if (held) player.setPlayWhenReady(false);
        } else if (held) {
            held = false;
            if (!userPaused) player.setPlayWhenReady(true);
        }
    }

    /* ---- called from media_android.c on the SDL thread ---- */

    public static void play(final String url, final long startMs, final boolean at) {
        main.post(() -> {
            build();
            userPaused = false;
            error = "";
            state = LOADING;
            position = buffered = liveOffset = -1;
            firstFrameMs = -1;
            playStarted = SystemClock.elapsedRealtime();
            MediaItem.Builder b = new MediaItem.Builder().setUri(url);
            /* Low latency (the core's pref_low_latency adds the flag): 3 s behind live with slight speed changes, the
             * Kotlin app's values. Without it the picture, and with it the chat, was 20 s behind (Fire TV, 2026-12-12). */
            if (!at && url.contains("fast_bread=true"))
                b.setLiveConfiguration(new MediaItem.LiveConfiguration.Builder().setTargetOffsetMs(3_000)
                        .setMinOffsetMs(1_500).setMaxOffsetMs(12_000).setMinPlaybackSpeed(0.97f)
                        .setMaxPlaybackSpeed(1.03f).build());
            MediaItem item = b.build();
            MediaSource source = (Util.inferContentType(Uri.parse(url)) == C.CONTENT_TYPE_HLS
                    ? new HlsMediaSource.Factory(http).setPlaylistParserFactory(new TwitchPlaylistParser())
                    : new DefaultMediaSourceFactory(http)).createMediaSource(item);
            recording = at;
            vodUrl = at ? url : "";
            mutedSent = null;
            captionSent = "";
            /* The recording of a stream that is still live would start at its live end. ExoPlayer takes 0 for "no
             * position given" here (it equals the placeholder's default position), so the start is 1 ms. */
            if (at) player.setMediaSource(source, Math.max(1, startMs));
            else player.setMediaSource(source);
            player.prepare();
            player.setPlayWhenReady(true);
        });
    }

    public static void stop() {
        main.post(() -> {
            if (player != null) { player.stop(); player.clearMediaItems(); }
            state = IDLE;
            position = duration = buffered = liveOffset = -1;
            stats = "";
        });
    }

    public static void pause() {
        main.post(() -> { userPaused = true; if (player != null) player.setPlayWhenReady(false); sync(); });
    }

    public static void resume() {
        main.post(() -> { userPaused = false; if (player != null) player.setPlayWhenReady(true); sync(); });
    }

    public static void seek(final long ms) {
        main.post(() -> {
            if (player == null) return;
            /* The core's live edge is now (position + live offset), where no segment exists yet: ExoPlayer would
             * buffer until the stream got there. From the window's default position on, go to that position. */
            Timeline t = player.getCurrentTimeline();
            if (player.isCurrentMediaItemLive() && !recording && !t.isEmpty() && ms >= t.getWindow(
                    player.getCurrentMediaItemIndex(), new Timeline.Window()).getDefaultPositionMs()) {
                player.seekToDefaultPosition();
            } else {
                player.seekTo(ms);
            }
            if (state == ENDED) sync();
        });
    }

    public static void rate(final float r) {
        main.post(() -> { if (player != null) player.setPlaybackParameters(new PlaybackParameters(r)); });
    }

    public static void volume(final int pct) {
        main.post(() -> { volume = pct; applyAudio(); });
    }

    public static void muted(final boolean on) {
        main.post(() -> { muted = on; applyAudio(); });
    }

    public static void quality(final int h) {
        main.post(() -> {
            maxHeight = h > 0 ? h : 1080;
            if (selector != null)
                selector.setParameters(selector.buildUponParameters().setMaxVideoSize(1920, maxHeight));
        });
    }

    /** The video rect in the core's 1920x1080 coordinates. */
    public static void window(final float x, final float y, final float w, final float h) {
        main.post(() -> { winX = x; winY = y; winW = w; winH = h; layout(); });
    }

    private static void layout() { layout(view, winX, winY, winW, winH, aspect); }

    /** Fits the picture into the window with its aspect ratio (a SurfaceView would stretch it to fill). */
    private static void layout(SurfaceView v, float x, float y, float ww, float wh, float ar) {
        ViewGroup parent = (ViewGroup) v.getParent();
        if (parent == null || parent.getWidth() == 0) return;
        float s = parent.getWidth() / 1920f, t = parent.getHeight() / 1080f;
        float w = ww * s, h = wh * t, vw = w, vh = w / ar;
        if (vh > h) { vh = h; vw = h * ar; }
        RelativeLayout.LayoutParams lp = new RelativeLayout.LayoutParams(Math.round(vw), Math.round(vh));
        lp.leftMargin = Math.round(x * s + (w - vw) / 2);
        lp.topMargin = Math.round(y * t + (h - vh) / 2);
        /* a window that reaches below the screen (the hero's preview) keeps its size: RelativeLayout would cut it */
        lp.bottomMargin = Math.min(0, parent.getHeight() - lp.topMargin - lp.height);
        v.setLayoutParams(lp);
    }

    /* ---- the second video of multiview (Kotlin: PlayerFactory.createMultiviewPlayer) ---- */

    public static void play2(final String url, final float x, final float y, final float w, final float h, final int pct) {
        main.post(() -> {
            release2();
            state2 = LOADING;
            win2X = x; win2Y = y; win2W = w; win2H = h;
            view2 = new SurfaceView(activity);
            parent2.addView(view2, 0, new RelativeLayout.LayoutParams(2, 2));
            layout(view2, win2X, win2Y, win2W, win2H, aspect2);
            DefaultTrackSelector sel = new DefaultTrackSelector(activity,
                    new AdaptiveTrackSelection.Factory(1_000, 2_000, 2_000, 0.85f));
            /* half the screen is 960 px wide: 720 lines are more than it shows, and the box decodes two streams */
            sel.setParameters(sel.buildUponParameters().setMaxVideoSize(1280, 720).setForceHighestSupportedBitrate(true));
            Map<String, String> headers = new HashMap<>();
            headers.put("Referer", "https://player.twitch.tv");
            headers.put("Origin", "https://player.twitch.tv");
            DefaultHttpDataSource.Factory src = new DefaultHttpDataSource.Factory().setUserAgent("ShrugTV")
                    .setDefaultRequestProperties(headers);
            final ExoPlayer p = new ExoPlayer.Builder(activity)
                    .setTrackSelector(sel)
                    .setLoadControl(new DefaultLoadControl.Builder().setBufferDurationsMs(5_000, 15_000, 1_200, 2_000).build())
                    .build();
            player2 = p;
            p.setVolume(pct / 100f);
            p.setVideoSurfaceView(view2);
            p.addListener(new Player.Listener() {
                @Override public void onPlaybackStateChanged(int s) {
                    if (p != player2 || state2 == ERROR) return;
                    if (s == Player.STATE_BUFFERING) state2 = LOADING;
                    else if (s == Player.STATE_READY) state2 = PLAYING;
                    else if (s == Player.STATE_ENDED) state2 = ENDED;
                }
                @Override public void onVideoSizeChanged(VideoSize v) {
                    if (p != player2 || v.width <= 0 || v.height <= 0) return;
                    aspect2 = v.width * v.pixelWidthHeightRatio / v.height;
                    layout(view2, win2X, win2Y, win2W, win2H, aspect2);
                }
                @Override public void onRenderedFirstFrame() { Log.i(TAG, "second video: first frame"); }
                @Override public void onPlayerError(PlaybackException e) {
                    if (p != player2) return;
                    state2 = ERROR;
                    Log.w(TAG, "second video: " + e.getErrorCodeName());
                }
            });
            p.setMediaSource(new HlsMediaSource.Factory(src).setPlaylistParserFactory(new TwitchPlaylistParser())
                    .createMediaSource(MediaItem.fromUri(Uri.parse(url))));
            p.prepare();
            p.setPlayWhenReady(true);
        });
    }

    private static void release2() {
        ExoPlayer p = player2;
        player2 = null;
        if (p != null) p.release();
        if (view2 != null) { parent2.removeView(view2); view2 = null; }
        aspect2 = 16f / 9f;
        state2 = IDLE;
    }

    public static void stop2() { main.post(ShrugPlayer::release2); }

    public static void volume2(final int pct) {
        main.post(() -> { if (player2 != null) player2.setVolume(pct / 100f); });
    }

    public static void window2(final float x, final float y, final float w, final float h) {
        main.post(() -> {
            win2X = x; win2Y = y; win2W = w; win2H = h;
            if (view2 != null) layout(view2, x, y, w, h, aspect2);
        });
    }

    public static void quit() {
        main.post(() -> {
            main.removeCallbacks(POLL);
            release2();
            if (player != null) { player.release(); player = null; }
            state = IDLE;
        });
    }
}
