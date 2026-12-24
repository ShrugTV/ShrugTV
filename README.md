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
> Kotlin app. The screenshots are from version 2; since then buttons turn into a white pill when focused,
> the Clips page has a new header and larger cards, and the settings have a new order.

## Platforms

All packages are built from the same source and have the same pages, settings and features.

| | LG webOS | Android TV, Google TV, Fire TV | Windows |
|---|---|---|---|
| **Package** | `com.shrug.shrugtv.webos_<version>_arm.ipk` | `shrugtv-<version>.apk` | `shrugtv-setup-<version>.exe` or `shrugtv-portable-<version>.zip` |
| **System** | webOS 26, tried on one model; webOS 5 to 25 are untested | Android 8 or newer | Windows 10 or 11, 64-bit |
| **Remote** | arrows and colour keys, or the Magic Remote's pointer and wheel | arrows, Play/Pause, colour keys where the remote has them | mouse and keyboard |
| **Video** | the TV's own player | ExoPlayer | mpv |
| **New versions** | the app tells you; update in the Homebrew Channel | the app tells you and installs it when you press *Install now* | the app tells you and installs it when you press *Install now*; a portable copy opens the release page |
| **In use on** | OLED C3 (webOS 26), every day | Fire TV Stick | Windows 11 |

Other models should work but have not been tried: reports are welcome.

## Why ShrugTV

- **Built for the couch.** Every screen is reachable with arrows, OK and Back. No pointer, no keyboard needed; on LG the Magic Remote's pointer works as well.
- **Fast to switch.** Left and Right in the player step through your channels; Up opens your followed channels, the same category, recent and top streams without going back to a list. One key takes you back to the channel before.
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
- **Your way.** Show, dim or hide clips you already opened, restrict the list to your language, choose how many load at once, show the list as a home row or not: every choice is under *Settings → Clips & statistics* and on the page itself.

### Your viewing, in numbers

The statistics page shows what you watched: time with a comparison to the period before, days and sessions, the longest session, activity per day and per time of day, your most watched channels and categories, live against recordings, and a line for clips. Last week, 30 days, a year or any month. It is all stored on the TV only; just a [data file you save yourself](#phone-companion) contains it.

<p align="center"><img src="docs/screenshots/statistics.jpg" alt="The statistics page: time watched, activity per day, time of day, most watched channels and categories, clips" width="85%"></p>
<p align="center"><em>Invented sample data.</em></p>

### Switch channels without leaving the player

Up opens a list of your followed channels, the same category, recent and top streams; Up and Down again cycle through the lists, Left and Right step through the channels. Behind a stream the rewind and *Replay* keys jump back and return to live with one key. **Multiview** shows two streams, side by side or one large and one small, with the sound of the one you choose; OK swaps the large and the small one. **Audio only** turns the TV into a radio (with burn-in protection for OLED panels), and **Quiet hours** silence the "is live" notices at night.

### Chat that fits the screen

Animated new messages, identical spam merged into one line with a counter, 7TV, BTTV and FFZ emotes, GIFs, highlights and filters. Pause the chat and read back, answer a message, and get emotes and names suggested while you write. The chat sits next to the video or over it; width, height, font and position are adjustable and show their result live.

### Know when it goes on

The home row *Live soon* lists your favorites that plan a stream within the next 24 hours, and the page of an offline channel shows its next planned stream, as far as the channel keeps a schedule on Twitch.

### Make it yours

Ten skins, and below them every single value: colours, corners, focus style, glass, font, animations. Own skins can be saved from the phone browser and exchanged as files. Rows on the home screen can be shown, hidden and reordered, even from the phone.

### Your phone as a second remote

Open `http://<tv-ip>:8765` on a phone or PC in the same network: a remote with touchpad and keys, the chat with badges, replies and emotes, search, every setting with a keyboard, a file with your data to save and restore, the log and a version tab. It is only reachable inside your home network, with or without a PIN.

### Part of the smart home

The TV shows up in **Home Assistant** (over MQTT discovery) with what is playing, controls and events for your automations. Everything stays in your network.

## All features

| | |
|---|---|
| **Live, VOD, chat** | Followed channels, categories, search, channel pages, highlights, uploads and chapters. |
| **Without an account** | Top streams, categories, search, the clips of a category, watching and reading the live chat. Sign in for the channels you follow, for writing in chat and for the Clips page. |
| **Browse** | All categories and all live channels, sorted by viewers, start time or Twitch's recommendation. |
| **Mini player** | A live stream keeps playing in a window at the top right while you use the rest of the app. |
| **Low latency** | On LG the picture is about 6 s behind live. |
| **Hero home screen** | A muted live preview of the selected stream; rows can be shown, hidden and reordered. Two layouts: *Classic*, or *Cinema* with the picture over the whole screen. On LG a resting home screen darkens and shows pictures of live channels you follow. |
| **Multiview** | Two streams at once: two equal pictures, or a large and a small one that OK swaps. |
| **Live soon** | Planned streams of your favorites within the next 24 hours; the next planned stream on the page of an offline channel. |
| **Channel switcher** | Up in the player opens a list of followed, same category, recent and top streams; Up/Down again cycles the list. |
| **Recordings** | Time left and the clock time it ends, picture previews while you seek, a choice to resume or start over, and OK skips the parts Twitch has muted. |
| **Captions** | When a stream carries closed captions, a button in the control bar turns them on. |
| **Clear errors** | When a stream cannot play, the app says why (no network, not in your region, offline, too slow) and offers the step that helps. |
| **One focus look** | Buttons, rows, lists and menus rest as dark glass and turn into a white pill when focused; raid, notices and toasts share one stack in the player. |
| **Zapping everywhere** | Left and Right in the player step through the list you came from: followed channels, Browse or a category; one key goes back to the channel before. |
| **Remote keys** | Colour keys, P+/P− and Play/Pause work on LG and on Android TV remotes that have them. |
| **First start** | A short tour of the remote, the text size and the main pages; after an update, a card with what is new. |
| **Replay and live rewind** | Jump back in a live stream and return to live with one key. |
| **Chat** | Animated new messages, merged spam, 7TV, BTTV and FFZ emotes, GIFs from Giphy (can be switched off), pausing and reading back, replies, suggestions for emotes and names, highlights, filters, Arabic and Hebrew from right to left, layout next to or over the video, adjustable width, height, font and position. |
| **Clips** | The best clips of the channels you follow in one list, by period and order (also relative to channel size); page and home row, growing while you scroll, played one after the other with the next one preloaded, title, the chat of the original stream, previous and next clip, a jump to the recording. |
| **Viewing statistics** | What you watch, with comparison, activity, time of day, top channels and categories, live against recordings and clips; kept on the device only. |
| **Audio only** | Listen without the picture; burn-in protection keeps OLED TVs safe. |
| **Quiet hours** | Silences "is live" notices at night. |
| **Skins and settings** | Ten skins, every value on its own, a search through all settings, a live preview, a dot on every changed page and *Reset this page*. |
| **Phone companion** | Remote, chat, search, all settings, own skins, saving and restoring your data, and the log in a browser on your phone. |
| **Home Assistant** | Publishes what is playing over MQTT, also encrypted, and takes a few commands. |
| **Windows media keys** | They work while another program is in front; the volume display and the lock screen show channel, title and picture, the task bar preview has three buttons. |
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
| **0** | Back to the channel you watched before; again: forth (Windows: Tab; Fire TV: ▲, ◀, OK). Not tried yet with LG's Magic Remote, where ▲, ◀, OK does the same |
| **⏩** | Jumps back to live |
| **Colour keys** | Yellow: search, blue: settings, red: favorite on or off. In the player blue shows or hides the chat, yellow plays sound only, green goes into the mini player. In the mini player red closes it, green and P± bring it back |
| **Magic Remote** (LG) | The pointer moves the focus, pressing the wheel is OK, turning it is ▲ ▼ |

Keys can differ slightly between remotes; every setting page has a short guide with the keys that matter there.
Android TV remotes with colour keys can use them the same way; without them the mini player uses Play/Pause and Back.
On Windows the arrow keys, Enter and Esc do what ▲ ▼ ◀ ▶, OK and Back do on a remote, and everything can be clicked. In
the player F switches full screen, K pauses, M mutes, C shows or hides the chat and T starts a message; in the chat field
Tab takes a suggestion.

## Install

All packages are on the [release page](https://github.com/ShrugTV/ShrugTV/releases/latest), with their checksums in
`SHA256SUMS` and a signature of that list ([check a download](#check-a-download)). To build your own see [Build](#build).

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

**To update**, press *Install now* when the app reports a new version (or *Settings → App → Check now*). Android asks once
whether ShrugTV may install apps, then confirms every update itself.

Version 3 is an **update** of 2.x: sign-in, settings, favorites, watched recordings, statistics and paired phones stay.
There is no way back to 2.x without uninstalling. The APK holds 32-bit code (`armeabi-v7a`, `x86`).

### Windows

Windows 10 or 11, 64-bit. Two ways, both from the [release page](https://github.com/ShrugTV/ShrugTV/releases/latest):

- **Installer** `shrugtv-setup-<version>.exe`: installs for your user account without admin rights, with a start menu entry
  and an entry in *Installed apps* to remove it. **To update, press *Install now*** when the app reports a new version: it
  loads the installer, closes and comes back updated. Running a newer installer yourself does the same; sign-in and settings stay.
- **Portable** `shrugtv-portable-<version>.zip`: unpack it into a folder you may write to and start `shrugtv.exe`. Sign-in
  and settings are in the folder `data` next to it. To update, unpack the newer ZIP over the folder.

The files are **not signed** with a paid certificate, so Windows may show *"Windows protected your PC"* at the first
start: *More info*, then *Run anyway*. You can [check a download](#check-a-download) first.

Windows asks about the firewall when the app first starts; allow private networks if you want to use the
[phone companion](#phone-companion).

### Check a download

`SHA256SUMS` on the release page lists the SHA-256 of every file, and `SHA256SUMS.minisig` is its signature, made with a
key that is not on GitHub. With [minisign](https://jedisct1.github.io/minisign/) you can see that the list is genuine:

```
minisign -Vm SHA256SUMS -P RWQwBWlPQJilYx/T3BmrP5/2bTFy0CiO0RpR2nnCWueAQ3s5M5g3fEq2
```

Then compare the checksum of your file with the line in the list; in PowerShell:

```
Get-FileHash .\shrugtv-setup-<version>.exe
```

*Install now* in the app does both by itself and installs nothing that does not match.

### Sign in

**Sign in** with *Login (Code)*: the TV shows a code and a QR code, you approve on your phone at `twitch.tv/activate`.
Your password is never typed on the TV. On Windows a button opens the page in your browser.

## Settings with a live preview

Nine groups, a search over all of them, a dot on every page that differs from the defaults, and *Reset this page*. The preview beside the list shows the home screen and the player with sample content, so a change is visible the moment you make it.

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
under *Settings → App → App language*. The translations for the last ten were produced with tooling and still
want a native speaker's eye: corrections are very welcome.

<p align="center"><img src="docs/screenshots/languages.jpg" alt="The settings in Japanese, Russian, Spanish and German" width="95%"></p>

## Phone companion

Open `http://<tv-ip>:8765` on a phone or PC in the same network (*Settings → Phone & Home Assistant → Phone & browser* shows the address and a QR code). You get:

- a **remote** with touchpad and keys, and the volume of the stream,
- the **chat** with badges, replies and emotes, where a phone paired by QR code or PIN can also write, and a search for channels and categories,
- **every setting** with a keyboard, own skins and the order of the home rows,
- **your data as a file**: settings, favorites, history, watch progress, statistics and own skins, to restore them or to move
  to another device (without the sign-in),
- the **log** of the app and a **version tab**.

It is only reachable inside your home network; a PIN is optional and a list of remembered devices can be cleared at any time.

## Home Assistant

Switch on *Settings → Phone & Home Assistant → Home Assistant (MQTT)* and enter your broker. The TV then appears in Home Assistant by itself (MQTT discovery) with what is playing, its controls and events you can use in automations. Commands from Home Assistant can be switched off. Nothing leaves your network.

With `ssl://` or `mqtts://` in front of the broker's address the connection is encrypted; its certificate has to come from a
known authority. There is an event when a followed channel switches its category (`followed_category`), and a sensor *Screen
not needed* that is on while only the sound plays and nobody presses a key.

## Build

The tools are Python 3 without extra packages and run on **Windows**; they call compilers you put into `%LOCALAPPDATA%\webos-sdk`
(or the folder in `WEBOS_SDK`), each archive unpacked as it is:

| Folder | What | For |
|---|---|---|
| `.` | [Zig](https://ziglang.org) 0.17.1 for Windows | everything |
| `ffmpeg` | FFmpeg 6.1.2 source (its headers) | LG webOS |
| `innosetup` | [Inno Setup](https://jrsoftware.org) 7 | the Windows installer |

One command brings the rest: `python tools/libs.py fetch` loads the LG SDK
([openlgtv/buildroot-nc4](https://github.com/openlgtv/buildroot-nc4)), SDL2, libmpv, curl with everything it needs, Mbed TLS
and the list of certificate authorities, about 470 MB, each from a fixed address and checked against its SHA-256. `fetch
windows`, `fetch android` or `fetch webos` loads one platform; the tests need `windows` and `webos`. Versions, addresses,
checksums and the oldest version a release may contain are in [third_party/libs.json](third_party/libs.json). A build stops
when a library is another file than listed there.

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

**Does it need a Twitch account?** To watch, no: Browse, the categories, search, the streams and reading
the live chat work without one. To see your followed channels, to follow, to write in chat and for the Clips page, yes. Sign-in uses Twitch's device-code flow.

**Which devices work?** LG TVs with webOS 26: tried on an OLED C3 only. The package also installs from webOS 5 on, but nobody has tried it there yet; if you do, please [tell us](CONTRIBUTING.md). Android TV, Google TV and Fire TV need Android 8 or newer, PCs Windows 10 or 11; see [Platforms](#platforms).

**Is it in the LG Content Store, on Google Play or in the Amazon Appstore?** No. You install the package yourself, see [Install](#install).

**Where do the clips come from, and why does a clip have no chat?** From Twitch, for the channels you follow. A clip has no chat of its own; the app looks up the video it was cut from and replays that chat. When that video has expired (they last a few weeks), the clip plays without chat and the *Recording* button is dimmed.

**Are my statistics sent anywhere?** No. They stay in a file on the device and can be deleted on the page; only a data file you save yourself on the phone page contains them.

**Is my data sent anywhere?** To Twitch; for emotes, to the emote services you see in chat (7TV, BTTV, FFZ) and to Giphy for GIFs; for the chat history, to recent-messages.robotty.de; and to GitHub, once a day for the update check and when you press *Install now*. Statistics never leave the TV. Details in [PRIVACY.md](PRIVACY.md).

**Why does sign-in fail in my own build?** The build has no Twitch client ID; see [Build](#build).

**Is this code written by AI?** To a large part, yes, see the note at the top. The result is covered by unit tests and used daily on an LG TV; bugs are still possible, issues and pull requests are welcome.

**The text in my language looks off.** Please open an issue or a pull request; see [Languages](#languages).

## Privacy

No telemetry, no analytics, no crash reporter. Viewing statistics stay on the TV, unless you save your data to a file yourself. The phone companion is only reachable inside your home network. Details: [PRIVACY.md](PRIVACY.md), also in the
app under Settings → App → Privacy.

## Changes

See [CHANGELOG.md](docs/changelog.md); the same text is the "Changes" page in the app.

## Contributing

Issues and pull requests are welcome, see [CONTRIBUTING.md](CONTRIBUTING.md). Code, comments and documentation are in
English. A vulnerability please report privately, see [SECURITY.md](SECURITY.md).

## Licence

[GNU General Public License v3.0](LICENSE): you may use, change and pass on ShrugTV, and whoever passes on a changed
version has to publish its source under the same licence. Versions up to 2.4.0 were released under the Apache License 2.0.
Third-party components and their licences: [NOTICE](NOTICE), `docs/lizenzen/`, `windows/THIRD-PARTY.txt` and the app
(Settings → App → Licences).
