package com.shrug.shrugtv.c;

import android.content.Context;
import android.content.SharedPreferences;
import android.database.Cursor;
import android.database.sqlite.SQLiteDatabase;
import android.media.tv.TvContract;
import android.os.Build;
import android.provider.Settings;
import android.util.Base64;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.security.KeyStore;
import java.security.MessageDigest;
import java.util.Map;
import java.util.Set;

import javax.crypto.Cipher;
import javax.crypto.SecretKey;
import javax.crypto.spec.GCMParameterSpec;

/**
 * The public edition is an update of the Kotlin app 2.x (same package and signing key), so its data lies in this app's
 * own folders. Once, before the core starts, this writes it as the files the core reads: settings, sign-in, favourites,
 * watched recordings, watch statistics, seen clips, remembered phones and the MQTT identity. Nothing of the old app is
 * changed or deleted except its rows on the Android home screen, which nobody would update any more.
 * prefs.json is written last: it marks the import as done. A part that fails is skipped and named in the log, never its
 * content.
 */
final class OldAppImport {
    private static final String TAG = "OldAppImport";
    private static final String MASK = "••••••••";   /* a stored MQTT password in the settings */

    private interface Part { void run() throws Exception; }

    private final Context ctx;
    private final File out;

    private OldAppImport(Context ctx, File out) {
        this.ctx = ctx;
        this.out = out;
    }

    static void run(Context c) {
        File out = new File(c.getFilesDir(), "home");
        File old = new File(c.getDataDir(), "shared_prefs/" + c.getPackageName() + "_preferences.xml");
        if (!old.exists() || new File(out, "prefs.json").exists()) return;
        long t0 = System.nanoTime();
        new OldAppImport(c, out).all();
        Log.i(TAG, "took over the data of the old app in " + (System.nanoTime() - t0) / 1000000 + " ms");
    }

    private void all() {
        new File(out, "priv").mkdirs();
        part("sign-in", this::signIn);
        part("favourites", this::favourites);
        part("recordings", () -> write("vod.json", table("database", "vod_info").toString()));
        part("statistics", () -> write("watch_stats.json", table("watch_stats", "watch_session").toString()));
        part("seen clips", this::seenClips);
        part("phones", this::phones);
        part("MQTT", this::mqttIdentity);
        part("home screen rows", this::removeRows);
        part("settings", this::settings);
    }

    private static void part(String name, Part p) {
        try {
            p.run();
        } catch (Exception e) {
            Log.w(TAG, name + " not taken over: " + e.getClass().getSimpleName());   /* no message: it may quote a value */
        }
    }

    private SharedPreferences prefs(String file) {
        return ctx.getSharedPreferences(file, Context.MODE_PRIVATE);
    }

    private void write(String name, String text) throws IOException {
        File f = new File(out, name), tmp = new File(out, name + ".import");
        try (FileOutputStream s = new FileOutputStream(tmp)) {
            s.write(text.getBytes(StandardCharsets.UTF_8));
            s.getFD().sync();
        }
        if (!tmp.renameTo(f)) throw new IOException("rename");
    }

    /** auth.json is the plain form src/twitch/account.c takes over into priv/auth.json and removes on the first start. */
    private void signIn() throws Exception {
        SharedPreferences u = prefs("User");
        String access = secret("User", "TOKEN");
        if (access.isEmpty() || u.getBoolean("USER_LOGGED_OUT", false)) return;
        String login = u.getString("USER_NAME", ""), name = u.getString("USER_DISPLAY_NAME", "");
        if (name.isEmpty() || !login.equalsIgnoreCase(u.getString("USER_DISPLAY_LOGIN", ""))) name = login;
        write("auth.json", new JSONObject().put("access", access).put("refresh", secret("User", "REFRESH_TOKEN"))
                .put("expiresAt", u.getLong("TOKEN_EXPIRES_AT", 0) / 1000).put("userId", u.getString("USER_ID", ""))
                .put("userName", name).toString());
    }

    /** A value of the old app's SecretStore: "v1:" + base64(IV, AES-GCM), key in the Android Keystore; "" = none. */
    private String secret(String file, String key) throws Exception {
        String plain = prefs(file).getString(key, "");
        if (!plain.isEmpty()) return plain;                       /* a device whose keystore failed */
        String stored = prefs(file).getString(key + "_ENC", "");
        if (!stored.startsWith("v1:")) return "";
        KeyStore ks = KeyStore.getInstance("AndroidKeyStore");
        ks.load(null);
        byte[] blob = Base64.decode(stored.substring(3), Base64.DEFAULT);
        Cipher c = Cipher.getInstance("AES/GCM/NoPadding");
        c.init(Cipher.DECRYPT_MODE, (SecretKey) ks.getKey("shrugtv_secrets_v1", null), new GCMParameterSpec(128, blob, 0, 12));
        c.updateAAD((file + "/" + key).getBytes(StandardCharsets.UTF_8));
        return new String(c.doFinal(blob, 12, blob.length - 12), StandardCharsets.UTF_8);
    }

    private void favourites() throws Exception {
        JSONArray rows = table("database", "favorite_info"), ids = new JSONArray();
        for (int i = 0; i < rows.length(); i++) ids.put(rows.getJSONObject(i).optString("channel_id"));
        write("favorites.json", ids.toString());
    }

    /** Every row with the column names as members: the core kept Room's names (src/data/store.h). */
    private JSONArray table(String db, String name) throws JSONException {
        JSONArray rows = new JSONArray();
        File f = ctx.getDatabasePath(db);
        if (!f.exists()) return rows;
        /* writable: the last changes may still sit in the write-ahead log */
        try (SQLiteDatabase d = SQLiteDatabase.openDatabase(f.getPath(), null, SQLiteDatabase.OPEN_READWRITE);
             Cursor c = d.rawQuery("SELECT * FROM " + name, null)) {
            while (c.moveToNext()) {
                JSONObject o = new JSONObject();
                for (int i = 0; i < c.getColumnCount(); i++) {
                    int type = c.getType(i);
                    o.put(c.getColumnName(i), type == Cursor.FIELD_TYPE_NULL ? JSONObject.NULL
                            : type == Cursor.FIELD_TYPE_INTEGER ? (Object) c.getLong(i) : c.getString(i));
                }
                rows.put(o);
            }
        }
        return rows;
    }

    private void seenClips() throws Exception {
        String slugs = prefs("clips_seen").getString("slugs", "");
        if (!slugs.isEmpty()) write("clips_seen.json", new JSONObject().put("slugs", slugs).toString());
    }

    private void phones() throws Exception {
        String json = prefs("CompanionDevices").getString("devices", "");
        if (!json.isEmpty()) write("priv/companion_devices.json", json);
    }

    /** The hash and the ids the TV has in Home Assistant, so it stays the same device there (src/services/mqtt.c). */
    private void mqttIdentity() throws Exception {
        String id = Settings.Secure.getString(ctx.getContentResolver(), Settings.Secure.ANDROID_ID);
        byte[] d = MessageDigest.getInstance("SHA-256").digest((id == null ? Build.MODEL : id).getBytes(StandardCharsets.UTF_8));
        JSONObject ids = new JSONObject();
        for (Map.Entry<String, ?> e : prefs("Mqtt").getAll().entrySet())
            if (e.getKey().startsWith("id_for_") && e.getValue() instanceof String) ids.put(e.getKey(), e.getValue());
        write("priv/mqtt.json", new JSONObject().put("v", 1)
                .put("hash", String.format("%02x%02x%02x%02x", d[0], d[1], d[2], d[3])).put("ids", ids).toString());
    }

    /** The old app's channels and "continue watching" cards; the provider only touches this package's own. */
    private void removeRows() {
        if (Build.VERSION.SDK_INT < 26 || !ctx.getPackageManager().hasSystemFeature("android.software.leanback")) return;
        ctx.getContentResolver().delete(TvContract.Channels.CONTENT_URI, null, null);
        ctx.getContentResolver().delete(TvContract.WatchNextPrograms.CONTENT_URI, null, null);
    }

    /** Same keys and values in both apps. The MQTT password goes in as if just typed; the core hides it again. */
    private void settings() throws Exception {
        JSONObject o = new JSONObject();
        for (Map.Entry<String, ?> e : prefs(ctx.getPackageName() + "_preferences").getAll().entrySet()) {
            Object v = e.getValue();
            if (v != null) o.put(e.getKey(), v instanceof Set ? new JSONArray((Set<?>) v) : v);
        }
        if (MASK.equals(o.optString("pref_mqtt_password"))) {
            String pw = "";
            try {
                pw = secret("Mqtt", "password");
            } catch (Exception e) {
                Log.w(TAG, "MQTT password not taken over: " + e.getClass().getSimpleName());
            }
            o.put("pref_mqtt_password", pw);
        }
        write("prefs.json", o.toString());
    }
}
