<p align="center"><img src="docs/marke/playstore/feature_graphic_1024x500.png" alt="ShrugTV" width="70%"></p>

<p align="center">
  <b>Twitch on your TV, made for the remote: for LG webOS, for Android TV, Google TV and Fire TV, and as a Windows app.</b><br>
  Live streams, VODs, clips, chat and your followed channels, with settings you can see changing while you tune them.
</p>

<p align="center">
  <img alt="LG webOS" src="https://img.shields.io/badge/LG-webOS-A50034">
  <img alt="Android TV, Google TV, Fire TV" src="https://img.shields.io/badge/Android%20TV%20%C2%B7%20Google%20TV%20%C2%B7%20Fire%20TV-Android%208%2B-3DDC84">
  <img alt="Windows 10 and 11" src="https://img.shields.io/badge/Windows-10%20%C2%B7%2011-0078D4">
  <img alt="Licence GPL-3.0" src="https://img.shields.io/badge/licence-GPL--3.0-blue">
  <img alt="12 languages" src="https://img.shields.io/badge/languages-12-8A5CF6">
  <img alt="No telemetry" src="https://img.shields.io/badge/telemetry-none-brightgreen">
</p>

<p align="center"><b><a href="#lg-webos">Install on LG webOS</a> · <a href="#android-tv-google-tv-fire-tv">Install on Android TV, Google TV, Fire TV</a> · <a href="#windows">Install on Windows</a></b></p>

<p align="center"><img src="docs/screenshots/home-screen.jpg" alt="Home screen with hero preview, followed channels and sidebar" width="85%"></p>

> ShrugTV is an unofficial client. It is not affiliated with, endorsed by or sponsored by Twitch. Twitch is a trademark of its owner.

> **Made with AI.** A large part of ShrugTV was developed with the help of AI coding assistants: much of the code, the tests,
> the documentation and the translations. The author directs the work, tests the app on real TVs and reviews the results, but
> AI-written code can contain mistakes. Please report anything that looks wrong.

**Contents:** [Platforms](#platforms) · [Why ShrugTV](#why-shrugtv) · [Highlights](#highlights) · [All features](#all-features) · [Remote control](#remote-control) · [Install](#install) · [Settings](#settings-with-a-live-preview) · [Languages](#languages) · [Phone companion](#phone-companion) · [Home Assistant](#home-assistant) · [Build](#build) · [FAQ](#faq) · [Privacy](#privacy) · [Contributing](#contributing) · [Licence](#licence)

---

> **Version 3 is a rewrite in C** (SDL2): one code base for LG webOS, Android TV, Fire TV and Windows. Versions up to 2.5.1 are the
> Kotlin app. The screenshots are from version 2; since 3.6 buttons rest as dark glass and turn into a white pill when focused.

## Platforms

All packages are built from the same source and have the same pages, settings and features.

| | LG webOS | Android TV, Google TV, Fire TV | Windows |
|---|---|---|---|
| **Package** | `com.shrug.shrugtv.webos_<version>_arm.ipk` | `shrugtv-<version>.apk` | `shrugtv-setup-<version>.exe` or `shrugtv-portable-<version>.zip` |
| **System** | webOS 5 or newer | Android 8 or newer | Windows 10 or 11, 64-bit |
| **Remote** | arrows and colour keys, or the Magic Remote's pointer and wheel | arrows, Play/Pause, colour keys where the remote has them | mouse and keyboard |
| **Video** | the TV's own player | ExoPlayer | mpv |
| **New versions** | the app tells you; update in the Homebrew Channel | the app tells you; download from the release page | the app tells you and opens the release page |
| **In use on** | OLED C3 (webOS 23), every day | Fire TV Stick | Windows 11 |

Other models should work but have not been tried: reports are welcome.

## Why ShrugTV

- **Built for the couch.** Every screen is reachable with arrows, OK and Back. No pointer, no keyboard needed; on LG the Magic Remote's pointer works as well.
- **Fast to switch.** Left and Right in the player step through your channels; Up opens your followed channels, the same category, recent and top streams without going back to a list.
- **Keep watching while you look around.** The mini player keeps a live stream running in a corner while you browse, search or change settings.
- **More than a stream list.** Clips from everyone you follow that play one after the other, your own viewing statistics, a phone as a second remote, Home Assistant.
- **Yours to style.** Ten skins, and every colour, corner, font and animation can be changed on its own, with a live preview next to the list.
- **Private by default.** No telemetry, no analytics, no crash reporter, no server of its own. The TV talks to Twitch directly; the few other services it contacts are listed in [PRIVACY.md](PRIVACY.md).
- **Open.** GPL-3.0, readable code, unit tests, and a build you can reproduce with your own Twitch application.

## Highlights

### Keep watching in the mini player

Press **Back** on a live stream and ShrugTV asks whether it should go on in the mini player. **OK** shrinks the picture
into a window at the top right, and the rest of the app is yours: browse categories, open a channel page, search, change
settings. **Play/Pause** or the stream's card bring it back to full screen without a new start; **Back** on the home
screen closes it. The *Channel* button in the player does the same: the stream keeps playing above the channel page.
On LG the colour keys work too: **green** goes into the mini player and back, **red** closes it.

### Browse all of Twitch

**Browse** in the side bar lists every category with its viewers and all live channels. The live channels and each
category can be sorted by viewers (high to low or low to high), by start time or as Twitch recommends; a category can
also be narrowed to your language.

### Clips from everyone you follow

You do not have to open every channel to find a good clip. The **Clips** page (side bar, or a row on the home screen) lists the best clips of all channels you follow, or only your favorites, in one grid.

<p align="center"><img src="docs/screenshots/clips.jpg" alt="The Clips page: choose a period and an order, then the best clips of your channels in one grid; clips you already watched are dimmed" width="85%"></p>
<p align="center"><em>Sample data. Clips you already opened are dimmed (or hidden, as you like).</em></p>

- **Pick a period and an order.** Last 24 hours, 7 days, 30 days, a year or all time; most viewed, newest, shortest, or **relative to channel size**: a clip is compared with the usual clips of its own channel, so a great moment of a small channel can rank next to one from a huge channel.
- **It keeps going.** The list grows while you scroll, and with *Play the next clip* the clips run one after the other through the whole list. The next clip is loaded in the background, so the change is almost instant.
- **Everything around the clip.** The title stays in the corner, the chat of the stream the clip came from replays along with it, *Previous clip* and *Next clip* sit in the control bar, and a *Recording* button jumps to that moment in the full video, as long as the video still exists.
- **Your way.** Show, dim or hide clips you already opened, restrict the list to your language, choose how many load at once, show the list as a home row or not: every choice is under *Settings → Home → Clips* and on the page itself.

### Your viewing, in numbers

The statistics page shows what you watched: time with a comparison to the period before, days and sessions, the longest session, activity per day and per time of day, your most watched channels and categories, live against recordings, and a line for clips. Last week, 30 days, a year or any month. It is all stored on the TV only and is not part of backups.

<p align="center"><img src="docs/screenshots/statistics.jpg" alt="The statistics page: time watched, activity per day, time of day, most watched channels and categories, clips" width="85%"></p>
<p align="center"><em>Invented sample data.</em></p>

### Switch channels without leaving the player

Up opens a list of your followed channels, the same category, recent and top streams; Up and Down again cycle through the lists, Left and Right step through the channels. Behind a stream the rewind and *Replay* keys jump back and return to live with one key. **Multiview** shows two streams side by side with the sound of the one you choose, **Audio only** turns the TV into a radio (with burn-in protection for OLED panels), and **Quiet hours** silence the "is live" notices at night.

### Chat that fits the screen

Animated new messages, identical spam merged into one line with a counter, 7TV, BTTV and FFZ emotes, highlights and filters. The chat sits next to the video or over it; width, height, font and position are adjustable and show their result live.

### Make it yours

Ten skins, and below them every single value: colours, corners, focus style, glass, font, animations. Own skins can be saved from the phone browser and exchanged as files. Rows on the home screen can be shown, hidden and reordered, even from the phone.

### Your phone as a second remote

Open `http://<tv-ip>:8765` on a phone or PC in the same network: a remote with touchpad and keys, the chat with badges, replies and emotes, search, every setting with a keyboard, the log and a version tab. It is only reachable inside your home network, with or without a PIN.

### Part of the smart home

The TV shows up in **Home Assistant** (over MQTT discovery) with what is playing, controls and events for your automations. Everything stays in your network.

## All features

| | |
|---|---|
| **Live, VOD, chat** | Followed channels, categories, search, channel pages, highlights, uploads and chapters. |
| **Browse** | All categories and all live channels, sorted by viewers, start time or Twitch's recommendation. |
| **Mini player** | A live stream keeps playing in a window at the top right while you use the rest of the app. |
| **Low latency** | On LG the picture is about 6 s behind live. |
| **Hero home screen** | A muted live preview of the selected stream; rows can be shown, hidden and reordered. Multiview shows two streams side by side. |
| **Channel switcher** | Up in the player opens a list of followed, same category, recent and top streams; Up/Down again cycles the list. |
| **Recordings** | Time left and the clock time it ends, picture previews while you seek, and a choice to resume or start over. |
| **Clear errors** | When a stream cannot play, the app says why (no network, not in your region, offline, too slow) and offers the step that helps. |
| **One focus look** | Buttons, rows, lists and menus rest as dark glass and turn into a white pill when focused; raid, notices and toasts share one stack in the player. |
| **Zapping everywhere** | Left and Right in the player step through the list you came from: followed channels, Browse or a category. |
| **Remote keys** | Colour keys, P+/P− and Play/Pause work on LG and on Android TV remotes that have them. |
| **First start** | A short tour of the remote and the main pages; after an update, a card with what is new. |
| **Replay and live rewind** | Jump back in a live stream and return to live with one key. |
| **Chat** | Animated new messages, merged spam, 7TV, BTTV and FFZ emotes, highlights, filters, layout next to or over the video, adjustable width, height, font and position. |
| **Clips** | The best clips of the channels you follow in one list, by period and order (also relative to channel size); page and home row, growing while you scroll, played one after the other with the next one preloaded, title, the chat of the original stream, previous and next clip, a jump to the recording. |
| **Viewing statistics** | What you watch, with comparison, activity, time of day, top channels and categories, live against recordings and clips; kept on the device only. |
| **Audio only** | Listen without the picture; burn-in protection keeps OLED TVs safe. |
| **Quiet hours** | Silences "is live" notices at night. |
| **Skins and settings** | Ten skins, every value on its own, a live preview, a dot on every changed page and *Reset this page*. |
| **Phone companion** | Remote, chat, search, all settings, own skins and the log in a browser on your phone. |
| **Home Assistant** | Publishes what is playing over MQTT and takes a few commands. |
| **12 languages** | Chosen in the app, independent of the system language. |

## Remote control

| Key | Does |
|---|---|
| **OK** | Opens the control bar |
| **Back** | In a live stream: asks whether to go on in the mini player; Back again leaves. On the home page it moves up to the top row and the side menu first; Back twice there exits |
| **Play/Pause** | In the mini player: back to full screen |
| **OK, held** | On a card: its menu. In the channel switcher: multiview with that channel |
| **Menu (≡)** | Opens "More" (LG remotes have no such key: it is a button in the control bar) |
| **◀ ▶** | Live: previous/next channel. VOD: jump 10 s |
| **▲** | Channel switcher; ▲ ▼ again switch the list |
| **Channel ± / ⏮ ⏭** | Switch channel as well |
| **⏩** | Jumps back to live |
| **Colour keys** | Yellow: search, blue: settings, red: favourite on or off. In the player blue shows or hides the chat, yellow plays sound only, green goes into the mini player. In the mini player red closes it, green and P± bring it back |
| **Magic Remote** (LG) | The pointer moves the focus, pressing the wheel is OK, turning it is ▲ ▼ |

Keys can differ slightly between remotes; every setting page has a short guide with the keys that matter there.
Android TV remotes with colour keys can use them the same way; without them the mini player uses Play/Pause and Back.
On Windows the arrow keys, Enter and Esc do what ▲ ▼ ◀ ▶, OK and Back do on a remote, and everything can be clicked.

## Install

All packages are on the [release page](https://github.com/ShrugTV/ShrugTV/releases/latest), with their checksums in
`SHA256SUMS`. To build your own see [Build](#build).

### LG webOS

**With the [Homebrew Channel](https://www.webosbrew.org)** (recommended, it also shows new versions):

1. In the Homebrew Channel open the settings, choose *Add repository* and enter
   `https://github.com/ShrugTV/ShrugTV/releases/latest/download/apps.json`
2. Go back to the list, open *ShrugTV* and choose *Install*. When a new version is out, the same page offers *Update*.

With a shell on the TV you do not have to type the address:

```
luna-send-pub -n 1 'luna://com.webos.applicationManager/launch' '{"id":"org.webosbrew.hbchannel","params":{"launchMode":"addRepository","url":"https://github.com/ShrugTV/ShrugTV/releases/latest/download/apps.json"}}'
```

**With LG's Developer Mode** (no root; LG ends the session after a while unless you extend it, and removes the apps with it):
set the TV up as [LG describes](https://webostv.developer.lge.com/develop/getting-started/developer-mode-app), then

```
ares-install com.shrug.shrugtv.webos_<version>_arm.ipk
```

This way has not been tried yet.

### Android TV, Google TV, Fire TV

1. On the TV allow ADB debugging in the developer options.
2. On a computer in the same network:

```
adb connect <tv-ip>:5555
adb install -r shrugtv-<version>.apk
```

Or open `https://github.com/ShrugTV/ShrugTV/releases/latest/download/shrugtv.apk` with an app like *Downloader* on the TV.

Version 3 is an **update** of 2.x: sign-in, settings, favourites, watched recordings, statistics and paired phones stay.
There is no way back to 2.x without uninstalling. The APK holds 32-bit code (`armeabi-v7a`, `x86`).

### Windows

Windows 10 or 11, 64-bit. Two ways, both from the [release page](https://github.com/ShrugTV/ShrugTV/releases/latest):

- **Installer** `shrugtv-setup-<version>.exe`: installs for your user account without admin rights, with a start menu entry
  and an entry in *Installed apps* to remove it. **To update, run the newer installer**; sign-in and settings stay.
- **Portable** `shrugtv-portable-<version>.zip`: unpack it into a folder you may write to and start `shrugtv.exe`. Sign-in
  and settings are in the folder `data` next to it. To update, unpack the newer ZIP over the folder.

The files are **not signed** with a paid certificate, so Windows may show *"Windows protected your PC"* at the first
start: *More info*, then *Run anyway*. To check a download first, compare its SHA-256 with `SHA256SUMS` on the release page:

```
Get-FileHash .\shrugtv-setup-<version>.exe
```

Windows asks about the firewall when the app first starts; allow private networks if you want to use the
[phone companion](#phone-companion).

### Sign in

**Sign in** with *Login (Code)*: the TV shows a code and a QR code, you approve on your phone at `twitch.tv/activate`.
Your password is never typed on the TV. On Windows a button opens the page in your browser.

## Settings with a live preview

Eight groups, a dot on every page that differs from the defaults, and *Reset this page*. The preview beside the list shows the home screen and the player with sample content, so a change is visible the moment you make it.

<p align="center">
  <img src="docs/screenshots/settings-appearance.png" alt="Appearance settings with a live preview" width="49%">
  <img src="docs/screenshots/settings-chat.png" alt="Chat settings with a live preview of the chat next to the video" width="49%">
</p>
<p align="center">
  <img src="docs/screenshots/settings-player.png" alt="Player settings" width="49%">
  <img src="docs/screenshots/settings-home.png" alt="Home settings: rows, order, languages, card size" width="49%">
</p>

An *Advanced* level hides the rarely needed options until you ask for them.

### Skins

Ten skins ship with the app; pick one and adjust any single value on top. Own skins can be sent from the phone browser.

<p align="center"><img src="docs/screenshots/skins.jpg" alt="The same settings page in six skins" width="95%"></p>

## Languages

English, German, Spanish, French, Portuguese, Italian, Polish, Turkish, Russian, Japanese, Korean and Chinese,
under *Settings → Appearance → App language*. The translations for the last ten were produced with tooling and still
want a native speaker's eye: corrections are very welcome.

<p align="center"><img src="docs/screenshots/languages.jpg" alt="The settings in Japanese, Russian, Spanish and German" width="95%"></p>

## Phone companion

Open `http://<tv-ip>:8765` on a phone or PC in the same network (*Settings → Connections → Phone & browser* shows the address and a QR code). You get:

- a **remote** with touchpad and keys, and the volume of the stream,
- the **chat** with badges, replies and emotes, and a search for channels and categories,
- **every setting** with a keyboard, own skins, saving and restoring your settings as a file, and the order of the home rows,
- the **log** of the app and a **version tab**.

It is only reachable inside your home network; a PIN is optional and a list of remembered devices can be cleared at any time.

## Home Assistant

Switch on *Settings → Connections → Home Assistant (MQTT)* and enter your broker. The TV then appears in Home Assistant by itself (MQTT discovery) with what is playing, its controls and events you can use in automations. Commands from Home Assistant can be switched off. Nothing leaves your network.

## Build

The tools are Python 3 without extra packages and run on **Windows**; they call compilers you put into `%LOCALAPPDATA%\webos-sdk`
(or the folder in `WEBOS_SDK`), each archive unpacked as it is:

| Folder | What | For |
|---|---|---|
| `.` | [Zig](https://ziglang.org) 0.17.1 for Windows | everything |
| `.` | `arm-webos-linux-gnueabi_sdk-buildroot` of [openlgtv/buildroot-nc4](https://github.com/openlgtv/buildroot-nc4) | LG webOS, curl headers |
| `ffmpeg` | FFmpeg 6.1.2 source (only the headers are used) | LG webOS |
| `desktop` | SDL2 2.32.10, SDL2_ttf 2.24.0, SDL2_image 2.8.12, MinGW development packages | tests and the Windows program |
| `desktop\mpv`, `desktop\curl` | `libmpv-2.dll`; `libcurl-4.dll` with the DLLs it needs ([windows/THIRD-PARTY.txt](windows/THIRD-PARTY.txt) names every file and its source) | the Windows app |
| `innosetup` | [Inno Setup](https://jrsoftware.org) 7 | the Windows installer |
| `android` | the sources of the same three, curl 8.17.0, Mbed TLS 3.6.5 | Android |

Android also needs the Android SDK with build tools, a platform (API 34 to 36), NDK r30, and a JDK (Android Studio's is found by itself).
ExoPlayer's libraries are fetched on the first build and checked against their SHA-256.

```
python tools/build.py test             # unit tests
python tools/build.py pc               # the app as a Windows program, without a picture
python tools/build.py win              # the Windows app with picture, started from build/win
python tools/build.py win --zip --setup    # portable ZIP and installer: dist/windows
python tools/build.py                  # LG webOS: dist/*.ipk
python tools/build_android.py --no-probe   # Android TV and Fire TV: dist/android/*.apk
```

Signing in needs **your own Twitch application**: register one at [dev.twitch.tv](https://dev.twitch.tv/console)
(type "Public", OAuth redirect URL `http://localhost`) and set its client ID as the environment variable `TWITCH_CLIENT_ID`
when you build. `python tools/build.py tv --no-client-id` builds without it; sign-in and the Twitch API do not work then.

The APK is signed with the keystore in `SHRUG_KEYSTORE` (password in `SHRUG_KEYSTORE_PW`), else with
`%LOCALAPPDATA%\Android\shrugtv-c.jks` (password `android`), else with a throwaway key. Android only installs an update that is
signed with the same key: your own build does not install over a release, uninstall that first.

### How it is made

| Folder | What |
|---|---|
| `src/app`, `src/ui`, `src/gfx`, `src/screens` | the loop, the widgets, the drawing on SDL2 and the pages |
| `src/twitch`, `src/chat`, `src/play` | the Twitch requests, chat with emotes, starting and preparing streams |
| `src/sys` | what differs per platform: `media_webos.c` (the TV's own media service), `media_android.c` with `android/java` (ExoPlayer), `media_windows.c` (mpv), `media_desktop.c` (no picture) |
| `windows` | installer script, icon and third-party licences of the Windows app |
| `res_webos`, `tools/android_ref` | texts in twelve languages, the settings tree and the icons; `tools/gen_*.py` turns them into C at build time |
| `tests` | unit tests, one program per `test_*.c` |

## FAQ

**Does it need a Twitch account?** To watch, no: Browse, the categories and the streams work without one. To see your
followed channels, follow and read the live chat, yes. Sign-in uses Twitch's device-code flow.

**Which devices work?** LG TVs with webOS 5 or newer, and Android TV, Google TV and Fire TV with Android 8 or newer, and PCs with Windows 10 or 11; see [Platforms](#platforms).

**Is it in the LG Content Store, on Google Play or in the Amazon Appstore?** No. You install the package yourself, see [Install](#install).

**Where do the clips come from, and why does a clip have no chat?** From Twitch, for the channels you follow. A clip has no chat of its own; the app looks up the video it was cut from and replays that chat. When that video has expired (they last a few weeks), the clip plays without chat and the *Recording* button is dimmed.

**Are my statistics sent anywhere?** No. They stay in a file on the TV, are not part of backups and can be deleted on the page.

**Is my data sent anywhere?** To Twitch; for emotes, to the emote services you see in chat (7TV, BTTV, FFZ); for the chat history, to recent-messages.robotty.de; and once a day, for the update check, to GitHub. Statistics never leave the TV. Details in [PRIVACY.md](PRIVACY.md).

**Why does sign-in fail in my own build?** The build has no Twitch client ID; see [Build](#build).

**Is this code written by AI?** To a large part, yes, see the note at the top. The result is covered by unit tests and used daily on an LG TV; bugs are still possible, issues and pull requests are welcome.

**The text in my language looks off.** Please open an issue or a pull request; see [Languages](#languages).

## Privacy

No telemetry, no analytics, no crash reporter. Viewing statistics stay on the TV and are not part of backups. The phone companion is only reachable inside your home network. Details: [PRIVACY.md](PRIVACY.md), also in the
app under Settings → Privacy.

## Changes

See [CHANGELOG.md](docs/changelog.md); the same text is the "Changes" page in the app.

## Contributing

Issues and pull requests are welcome, see [CONTRIBUTING.md](CONTRIBUTING.md). Code, comments and documentation are in English.

## Licence

[GNU General Public License v3.0](LICENSE): you may use, change and pass on ShrugTV, and whoever passes on a changed
version has to publish its source under the same licence. Versions up to 2.4.0 were released under the Apache License 2.0.
Third-party components and their licences: [NOTICE](NOTICE), `docs/lizenzen/`, `windows/THIRD-PARTY.txt` and the app
(Settings → Licences).
