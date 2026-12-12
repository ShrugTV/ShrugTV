package com.shrug.shrugtv.c;

import android.content.Intent;
import android.graphics.PixelFormat;
import android.net.Uri;
import android.os.Bundle;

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
    }
}
