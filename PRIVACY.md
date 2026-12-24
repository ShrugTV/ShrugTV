# Privacy

ShrugTV has no server of its own and collects no data for itself. This page lists what is stored on this device and which services the app contacts directly. Each of them receives your IP address and the technical details of the request.

The same text is in the app under Settings → App → Privacy.

## Who is responsible

The operator named in the [imprint](tools/android_ref/app/src/main/res/values/imprint.xml) (also shown in the app under Settings → App → Imprint), for the app as distributed from this repository. The app has no server of its own.

## Stored on this device

Your Twitch sign-in (access token), your settings, favourites, watch progress of videos, the watch statistics (which channels you watched, when and for how long; kept 25 months, deleted on the Statistics page) and a local error log. Nothing of it leaves the device. Signing out removes the sign-in; clearing the app data in the system settings removes everything.

On LG the app also keeps a copy of this data (including the sign-in and the Home Assistant connection) in the folder
`/media/developer/shrugtv-data`, so that uninstalling by mistake loses nothing: a new install takes it back at its first
start. The copy stays on the TV after an uninstall; to remove everything, delete that folder as well.

On Windows the data is in `%APPDATA%\ShrugTV\ShrugTV`, a second copy of it (with the sign-in, used when a file is missing or
damaged) in `%LOCALAPPDATA%\ShrugTV\backup` and downloaded pictures in `%LOCALAPPDATA%\ShrugTV\cache`; the uninstaller asks
whether to delete all three. The portable copy keeps everything in the folder `data` next to `shrugtv.exe`. On Android TV the
second copy lies in the app's own storage, where other apps cannot read it, and goes with the app.

"Save data" on the phone page writes settings, favourites, watch progress, history, statistics and own skins to a file on the
phone or computer you tap it on. The sign-in is not in it, and ShrugTV sends the file nowhere.

## Twitch

Streams, videos, clips, chat, channel data and sign-in come directly from Twitch Interactive, Inc. (id.twitch.tv, api.twitch.tv, gql.twitch.tv, usher.ttvnw.net, irc.chat.twitch.tv; pictures from static-cdn.jtvnw.net and clips-media-assets2.twitch.tv; live video from the video servers Twitch names, on ttvnw.net; recordings, their seek previews and clips from those on cloudfront.net). The app reads the chat without your sign-in and over an encrypted connection; only where the network lets none through, unencrypted. Twitch processes this data under its own privacy policy (twitch.tv/p/legal/privacy-notice). Legal basis: Art. 6(1)(b) GDPR, the use of Twitch you ask for.

## Emote services

To show third-party emotes in the chat, the app loads emote lists and images from BetterTTV (api.betterttv.net, cdn.betterttv.net, sockets.betterttv.net), FrankerFaceZ (api.frankerfacez.com, cdn.frankerfacez.com) and 7TV (7tv.io, cdn.7tv.app, events.7tv.io). They learn which channel you are watching. GIFs that people post in the chat come from Giphy (giphy.com and its subdomains): when one appears, Giphy sees your IP address and which GIF is loaded. On by default; you can switch it off in the chat's emote settings (“Show GIFs”), then only the text appears. Legal basis: Art. 6(1)(f) GDPR, the chat shown as on Twitch.

## Further services

Chat history: when you open a chat, recent-messages.robotty.de supplies the channel's last messages and so learns which channel it is. On by default; you can switch it off in the chat settings. Update check: once a day the app loads the list of the newest release from github.com and release-assets.githubusercontent.com (GitHub, Inc.), and the new version itself only when you press “Install now” (Windows and Android); GitHub sees your IP address. On by default; Settings → App → Check for updates turns it off. Home Assistant: the app connects to the MQTT broker you enter. Phone page: the app opens a small web page in your home network. Both are off until you enable them in the settings. Legal basis for the chat history and the update check: Art. 6(1)(f) GDPR, a chat that is not empty at the start and telling you about new versions.

## Your rights

You have the right to access, rectification, erasure, restriction and objection (Art. 15 to 21 GDPR) and to lodge a complaint with a data protection supervisory authority. Since the app keeps your data only on your device, you exercise most of these rights yourself by signing out or clearing the app data. For data held by Twitch or the emote services, contact them.

## Proxy

The public edition has no proxy option; live stream playlists always come directly from Twitch.
