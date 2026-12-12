package com.shrug.shrugtv.c;

import android.net.Uri;

import androidx.media3.exoplayer.hls.playlist.HlsMediaPlaylist;
import androidx.media3.exoplayer.hls.playlist.HlsMultivariantPlaylist;
import androidx.media3.exoplayer.hls.playlist.HlsPlaylist;
import androidx.media3.exoplayer.hls.playlist.HlsPlaylistParser;
import androidx.media3.exoplayer.hls.playlist.HlsPlaylistParserFactory;
import androidx.media3.exoplayer.upstream.ParsingLoadable;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;

/**
 * Twitch's playlists for ExoPlayer's own parser: the few lines it does not know are rewritten before it reads them
 * (src/play/playlist.c does the same for the TV's bridge).
 *  - live: "#EXT-X-TWITCH-PREFETCH:url" (low latency) becomes a regular 2 s segment, and the target duration is 2 s
 *    instead of the announced 6, since ExoPlayer derives its distance from the live edge and the reloads from it
 *  - recordings: muted parts are listed as "-unmuted.ts", which is not served; the file is called "-muted.ts"
 */
final class TwitchPlaylistParser implements HlsPlaylistParserFactory {
    private static final String PREFETCH = "#EXT-X-TWITCH-PREFETCH:", TARGET = "#EXT-X-TARGETDURATION:";

    @Override public ParsingLoadable.Parser<HlsPlaylist> createPlaylistParser() {
        return wrap(new HlsPlaylistParser());
    }

    @Override public ParsingLoadable.Parser<HlsPlaylist> createPlaylistParser(HlsMultivariantPlaylist master,
                                                                             HlsMediaPlaylist previous) {
        return wrap(new HlsPlaylistParser(master, previous));
    }

    private static ParsingLoadable.Parser<HlsPlaylist> wrap(final HlsPlaylistParser parser) {
        return (Uri uri, InputStream in) -> parser.parse(uri,
                new ByteArrayInputStream(rewrite(read(in)).getBytes(StandardCharsets.UTF_8)));
    }

    private static String read(InputStream in) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream(16384);
        byte[] b = new byte[16384];
        for (int n; (n = in.read(b)) > 0; ) out.write(b, 0, n);
        return new String(out.toByteArray(), StandardCharsets.UTF_8);
    }

    static String rewrite(String text) {
        if (!text.contains("#EXTINF")) return text;     /* the master */
        boolean live = !text.contains("#EXT-X-PLAYLIST-TYPE") && !text.contains("#EXT-X-ENDLIST");
        if (!live) return text.replace("unmuted.ts", "muted.ts");
        StringBuilder sb = new StringBuilder(text.length());
        for (String line : text.split("\n")) {
            if (line.startsWith(PREFETCH)) sb.append("#EXTINF:2.000,\n").append(line, PREFETCH.length(), line.length());
            else if (line.startsWith(TARGET)) sb.append(TARGET).append('2');
            else sb.append(line);
            sb.append('\n');
        }
        return sb.toString();
    }
}
