package com.shrug.shrugtv.c;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Build;
import android.provider.Settings;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.security.MessageDigest;

/**
 * Hands an update the core downloaded and checked (src/services/updget.c) to Android's PackageInstaller. Android takes
 * the APK only when it carries this app's signature, and asks the user before it installs.
 *
 * This class is also the receiver of the installer's answers, declared in the manifest as not exported: on every
 * Android version only the system and this app can reach it. A receiver registered at run time would be open to every
 * app before Android 13, and such an app could send "ask the user" with a window of its own
 * choice.
 */
public class UpdateInstaller extends BroadcastReceiver {
    private static final String TAG = "Update";
    private static final int GRANTS = Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION
            | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION | Intent.FLAG_GRANT_PREFIX_URI_PERMISSION;

    /** src/sys/updinst.c: the user said no, or it failed. */
    private static native void nativeAnswer(boolean cancelled, String text);

    /** "Install unknown apps" is on for this app; before Android 8 the installer itself asks for it. */
    static boolean allowed(Context c) {
        return Build.VERSION.SDK_INT < 26 || c.getPackageManager().canRequestPackageInstalls();
    }

    /** Opens the page with that switch; false when this device has none. */
    static boolean permit(Activity a) {
        try {
            a.startActivity(new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                    Uri.parse("package:" + a.getPackageName())));
            return true;
        } catch (RuntimeException e) {
            Log.w(TAG, "No page for \"Install unknown apps\": " + e);
            return false;
        }
    }

    /** Blocks while the APK is copied (worker thread). null = the system has it, else the reason. */
    static String install(Context c, String path, String sha256) {
        PackageInstaller pi = c.getPackageManager().getPackageInstaller();
        int id = -1;
        try {
            for (PackageInstaller.SessionInfo old : pi.getMySessions()) pi.abandonSession(old.getSessionId());
            File apk = new File(path);
            PackageInstaller.SessionParams p =
                    new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
            p.setAppPackageName(c.getPackageName());
            p.setSize(apk.length());
            if (Build.VERSION.SDK_INT >= 26) p.setInstallReason(PackageManager.INSTALL_REASON_USER);
            id = pi.createSession(p);
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            try (PackageInstaller.Session s = pi.openSession(id)) {
                try (InputStream in = new FileInputStream(apk); OutputStream out = s.openWrite("update", 0, apk.length())) {
                    byte[] b = new byte[1 << 16];
                    for (int n; (n = in.read(b)) > 0; ) {
                        out.write(b, 0, n);
                        md.update(b, 0, n);
                    }
                    s.fsync(out);
                }
                /* the bytes the system got are the ones on the signed list */
                if (!hex(md.digest()).equals(sha256)) throw new SecurityException("SHA-256");
                /* the system adds its answer to the intent, so it must stay changeable; it names this class */
                PendingIntent answer = PendingIntent.getBroadcast(c, id, new Intent(c, UpdateInstaller.class),
                        PendingIntent.FLAG_UPDATE_CURRENT | (Build.VERSION.SDK_INT >= 31 ? PendingIntent.FLAG_MUTABLE : 0));
                s.commit(answer.getIntentSender());
            }
            return null;
        } catch (Exception e) {
            Log.w(TAG, "Could not hand over the update", e);
            try {
                if (id >= 0) pi.abandonSession(id);
            } catch (RuntimeException gone) {
                /* closed with the error */
            }
            return e.getMessage() != null ? e.getMessage() : e.getClass().getSimpleName();
        }
    }

    private static String hex(byte[] b) {
        StringBuilder s = new StringBuilder();
        for (byte v : b) s.append(Character.forDigit(v >> 4 & 15, 16)).append(Character.forDigit(v & 15, 16));
        return s.toString();
    }

    @Override
    public void onReceive(Context c, Intent i) {
        int status = i.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
        String text = i.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE);
        Log.i(TAG, "Installer: status " + status + ", " + text);
        if (status == PackageInstaller.STATUS_PENDING_USER_ACTION) {
            Intent ask = i.getParcelableExtra(Intent.EXTRA_INTENT);
            if (ask != null && !toUs(c, ask) && (ask.getFlags() & GRANTS) == 0) {
                try {
                    c.startActivity(ask.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
                    return;
                } catch (RuntimeException e) {
                    text = e.getMessage();
                }
            }
            answer(false, text);
        } else if (status == PackageInstaller.STATUS_SUCCESS) {
            reopen(c);
        } else {
            answer(status == PackageInstaller.STATUS_FAILURE_ABORTED, text);
        }
    }

    /** The question leads to the system's window, never back into this app. */
    private static boolean toUs(Context c, Intent ask) {
        String p = ask.getComponent() != null ? ask.getComponent().getPackageName() : ask.getPackage();
        return c.getPackageName().equals(p);
    }

    private static void answer(boolean cancelled, String text) {
        try {
            nativeAnswer(cancelled, text == null ? "" : text);
        } catch (UnsatisfiedLinkError e) {
            /* the app was closed meanwhile */
        }
    }

    /** Runs in the new version. Since Android 10 an app may not open itself from here: the system ignores it then. */
    private static void reopen(Context c) {
        PackageManager pm = c.getPackageManager();
        Intent i = pm.getLeanbackLaunchIntentForPackage(c.getPackageName());
        if (i == null) i = pm.getLaunchIntentForPackage(c.getPackageName());
        if (i == null) return;
        try {
            c.startActivity(i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
        } catch (RuntimeException e) {
            Log.w(TAG, "The new version does not open itself: " + e);
        }
    }
}
