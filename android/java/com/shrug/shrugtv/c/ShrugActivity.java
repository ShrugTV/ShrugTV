package com.shrug.shrugtv.c;

import android.content.Intent;
import android.content.Context;
import android.graphics.PixelFormat;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.Uri;
import android.os.Bundle;
import android.view.KeyEvent;

import org.libsdl.app.SDLActivity;

/**
 * The C core in SDL's activity: libmain.so holds the app, SDL_main is in src/app/android_main.c.
 * The video plays in ShrugPlayer's SurfaceView under SDL's: SDL's surface is translucent and sits above it as a media
 * overlay, so where the core punches alpha 0 (gfx_punch) the picture shows through, as on the TV.
 */
public class ShrugActivity extends SDLActivity {
    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL2", "SDL2_image", "SDL2_ttf", "curl", "main" };
    }

    /**
     * The start parameters as webOS hands them (argv[1], src/services/launch.c): {"target":"<uri>"} from the intent's
     * data URI (shrugtv://..., channel://...) or its "target" extra. A start from the launcher has none.
     */
    @Override
    protected String[] getArguments() {
        String p = params(getIntent());
        return p == null ? new String[0] : new String[] { p };
    }

    private static String params(Intent i) {
        String target = i == null ? null : i.getStringExtra("target");
        Uri data = i == null ? null : i.getData();
        if (target == null && data != null) target = data.toString();
        if (target == null || target.isEmpty()) return null;
        return "{\"target\":\"" + target.replace("\\", "\\\\").replace("\"", "\\\"") + "\"}";
    }

    /** A new link for the running app: webOS' "relaunch" (EV_LAUNCH, src/app/android_main.c). */
    private static native void nativeLaunch(String params);

    @Override
    protected void onNewIntent(Intent i) {
        super.onNewIntent(i);
        setIntent(i);
        String p = params(i);
        if (p != null) nativeLaunch(p);
    }

    /**
     * The network link for the core's status service (src/sys/netstat.c): 1 the default network
     * is there again, 0 it is gone. The first onAvailable right after registering is the state at start, no news.
     */
    private static native void nativeNetwork(int up);

    private boolean netSeen;

    private void watchNetwork() {
        try {
            ConnectivityManager cm = (ConnectivityManager) getSystemService(Context.CONNECTIVITY_SERVICE);
            if (cm == null) return;
            cm.registerDefaultNetworkCallback(new ConnectivityManager.NetworkCallback() {
                @Override
                public void onAvailable(Network n) {
                    if (netSeen) nativeNetwork(1);
                    netSeen = true;
                }

                @Override
                public void onLost(Network n) {
                    netSeen = true;
                    nativeNetwork(0);
                }
            });
        } catch (RuntimeException e) {
            /* no permission or no service: the core's probe decides alone */
        }
    }

    /**
     * Remote keys SDL 2.32 reports as SDL_SCANCODE_UNKNOWN: the colour keys of Android TV
     * remotes, P+/P-, Play and Pause; Play/Pause too, so all media keys take one path. The core turns them into the
     * LG remote's key events (src/app/keys.c keys_feed_android); true = taken, SDL does not see them.
     */
    private static native boolean nativeKey(int keyCode, int down, int repeat);

    private static boolean remoteKey(int k) {
        switch (k) {
        case KeyEvent.KEYCODE_PROG_RED: case KeyEvent.KEYCODE_PROG_GREEN:
        case KeyEvent.KEYCODE_PROG_YELLOW: case KeyEvent.KEYCODE_PROG_BLUE:
        case KeyEvent.KEYCODE_CHANNEL_UP: case KeyEvent.KEYCODE_CHANNEL_DOWN:
        case KeyEvent.KEYCODE_MEDIA_PLAY: case KeyEvent.KEYCODE_MEDIA_PAUSE: case KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE:
            return true;
        default:
            return false;
        }
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent ev) {
        int a = ev.getAction();
        if (!mBrokenLibraries && remoteKey(ev.getKeyCode()) && (a == KeyEvent.ACTION_DOWN || a == KeyEvent.ACTION_UP)
                && nativeKey(ev.getKeyCode(), a == KeyEvent.ACTION_DOWN ? 1 : 0, ev.getRepeatCount()))
            return true;
        return super.dispatchKeyEvent(ev);
    }

    /** The update from inside the app (src/sys/updinst.c). */
    public boolean updateAllowed() { return UpdateInstaller.allowed(this); }
    public boolean updatePermit() { return UpdateInstaller.permit(this); }
    public String updateInstall(String path, String sha256) { return UpdateInstaller.install(this, path, sha256); }

    @Override
    protected void onStop() {
        ShrugPlayer.background(true);
        super.onStop();
    }

    @Override
    protected void onStart() {
        super.onStart();
        ShrugPlayer.background(false);
    }

    /**
     * Android runs short of memory while the app is in front: the core halves its caches as for
     * SDL's onLowMemory, which comes only when the system is already ending other processes (src/app/membudget.c).
     */
    @Override
    public void onTrimMemory(int level) {
        super.onTrimMemory(level);
        if (!mBrokenLibraries && (level == TRIM_MEMORY_RUNNING_LOW || level == TRIM_MEMORY_RUNNING_CRITICAL))
            nativeLowMemory();
    }

    /** The core's statics live as long as the process: a start after Back needs a new one. */
    @Override
    protected void onDestroy() {
        super.onDestroy();
        if (isFinishing()) System.exit(0);
    }

    @Override
    protected void onCreate(Bundle state) {
        OldAppImport.run(this);            /* before SDL starts the core, which reads the files */
        super.onCreate(state);
        if (mSurface == null || mLayout == null) return;   /* SDL showed an error dialog instead */
        mSurface.setZOrderMediaOverlay(true);
        mSurface.getHolder().setFormat(PixelFormat.TRANSLUCENT);
        ShrugPlayer.attach(this, mLayout);
        watchNetwork();
    }
}
