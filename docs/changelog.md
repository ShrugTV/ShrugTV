# Changelog

All notable changes of ShrugTV, newest first. Versions follow [SemVer](https://semver.org).

## 3.9.0 – 2026-12-24

### New
- **Home screen "Cinema"**: the selected stream fills the whole screen, with a row of large cards below. Settings ->
  Appearance -> Home screen layout; "Classic" stays the default.
- **Chat**: pause it and read back, with the wheel over it (Windows) or "Read chat" under "More" (TV). Emotes and names
  are suggested while you write, and you can reply to a message.
- **Previous channel**: one key goes back to the channel you watched before, and forth again. 0 on the remote, Tab on
  Windows; on Fire TV press Up, Left, OK. The channel switcher marks it.
- **Settings search**: the first entry on the left, the yellow key, or just start typing on a PC. It searches titles,
  descriptions and common words in all twelve languages and jumps to the row.
- **Captions**: when a stream carries closed captions, a button in the player's bar turns them on.
- **Save and restore your data**: on the phone page, as a file with your settings, favorites, history, watch progress,
  statistics and own skins, also for moving to another device. The sign-in is not in it.
- **Multiview**: one large and one small picture instead of two halves, with a button in the player's bar. OK swaps the
  two, and the choice is remembered.
- **Recordings**: the parts Twitch has muted are grey on the timeline, and OK skips them.
- **Next streams**: the home row "Live soon" lists your favorites that plan a stream within the next 24 hours, and the
  page of an offline channel shows when the next one is planned.
- **Without an account**: the home page shows top streams, top categories and top streams in your language. Search, the
  clips of a category and the live chat work without signing in too.
- **Search**: the empty search page offers your last eight searches and the channels you follow. Followed channels that
  match come first.
- **Arabic and Hebrew** are readable: letters are joined and run from right to left, in chat, titles and channel names.
- **LG at rest**: the home screen darkens after five minutes without a key and then shows pictures of the live channels
  you follow. OK starts the one shown.
- **Windows and Android TV updates**: "Install now" in the notice about a new version downloads it, checks its signature
  and installs it. Nothing is installed without your key press; Android asks again itself, and a portable copy on Windows
  opens the release page. This version you install by hand one last time.
- **Windows media keys**: they work while another program is in front, and the volume display and the lock screen show
  channel, title and picture. The task bar preview has buttons for previous, pause and next.
- **Notifications**: a hint when a favorite switches its category, if you like only for the categories you name. Off by
  default.
- **Home Assistant**: encrypted connections (ssl:// or mqtts://, with a certificate from a known authority), a line that
  says what is wrong with the connection, an event when a followed channel switches its category, and a sensor "Screen not
  needed" that is on while only the sound plays and nobody presses a key.

### Changed
- **Settings in a new order**: nine groups instead of fourteen entries. The start page has its own short list, statistics
  and clips share a page, language, clearing data and the info pages are under App. Every value stays.
- **Home screen**: the rows start higher, so more of them is visible, and one list in the settings switches and orders
  them. The menu of a card is shorter, and hiding a channel or category works at once in every row.
- **Recently watched live** fills itself: a stream you watched for a minute comes first in the row, and the channel
  switcher follows the same order. Off: Settings -> Start & home screen -> Rows -> Remember watched channels.
- **Past broadcasts** you watched at least half live count as watched. New for the row: only the last seven days.
- **Clips**: larger titles, names and numbers with more room between the cards; the four layouts share one header, whose
  choices stay in the same place and are no longer cut off.
- **Chat connection**: it is encrypted now. Only when that is impossible in your network does the app fall back to the old
  way, and then a line in the chat says so.
- **Sending in chat**: your message appears at once. When Twitch refuses it, the chat says why in your language and the
  text is back in the field; in slow mode the field counts down until you may write again. On the TV the hint in the empty
  field is in your language. On Windows the Up key fetches your last message.
- **Chat messages**: first messages are marked and GIFs show as pictures (both can be switched off), shared chats show
  which channel a message comes from, and announcements and resubscriptions carry their name, colour and emotes.
- **Phone page and Home Assistant** can write into the chat. It needs a phone paired by QR code or PIN; when a message is
  not sent, the page says why and Home Assistant gets the event chat_not_sent.
- **Phone page**: it works in landscape and follows the phone's light or dark mode.
- **Player**: "Read chat" has its own icon, an open book. The bar opens on the button you used last. Holding OK (or a
  right-click) on the chat button adjusts the chat's width, and the picture of a card grows to full screen when you start
  its stream.
- **Zapping** prepares the next channel in the direction you are going, left like right, and right after the picture
  appears.
- **Menus and dialogs** of the player, the clips and the lists look and work the same, with the check mark on the right,
  and fade in quickly.
- **Animations**: a new step "Off" stops all movement; the former "Off" is now "Reduced". On Windows "From the skin"
  follows the system's animation effects.
- **Clock**: one setting with Automatic, 24 hours, 12 hours and Off, plus the date. Automatic shows 12 hours in English.
- **Tour**: a new card asks for the text size of app and chat, with a preview at the real size.
- **Windows keys**: in the player F switches full screen, K pauses, M mutes and C shows or hides the chat. Text fields
  take the real keyboard, Enter confirms and Ctrl+V pastes. Following a channel offers "Open in browser" next to the QR code.
- **Windows start and video**: a window in the app's colour appears right after the start, and the video is drawn on its
  own, so keys, lists and chat stay fluid while the graphics card is busy.
- **Memory**: behind another app ShrugTV draws nothing and gives back much of its memory; what was on screen is there again
  when you return. Devices with less than 1.5 GB get smaller caches.
- **Loading**: settings, statistics and the tour open without holding the picture, animated emotes are kept on the device
  after the first time, and while a picture is on its way another one of the same channel stands in.
- **LG**: ShrugTV brings its own small video library, so streams no longer depend on the one in the TV's software.
- **Privacy page**: it names the servers the app really talks to, in all twelve languages.
- **Newer libraries** for video, network and pictures (FFmpeg, curl, OpenSSL, Mbed TLS, libpng), and a current list of
  certificate authorities.
- **Emoji** up to Unicode 18 show in chat and titles.
- **Downloads**: every release carries a signature of its checksum list; the README explains how to check a download.

### Fixed
- **Sign-in**: when it has expired, ShrugTV says so and offers to sign in again, never over a running stream. Trouble at
  Twitch's sign-in server no longer looks like a sign-out, and closing the app while the sign-in is renewed no longer
  loses it.
- **Trouble at Twitch or in the network**: requests are tried again, home and the channel page show one clear message
  with a button, home loads once more by itself, and a live channel is no longer called offline.
- **Your data**: a damaged or missing file is brought back from a second copy at the next start, on Windows and Android TV
  too. When the storage is full or locked, ShrugTV says so once and keeps trying.
- **Chat**: earlier messages come back when you open the same channel again or change the text size, and they mark what
  moderators removed. Two minutes after you switch to another app the live chat ends, and starts again when you return.
- **Crashes**: an oversized answer for earlier messages, or a broken picture from the network, could crash the app.
- **LG playback**: a stream the TV cannot play ends with a clear message after a few seconds instead of loading forever,
  a start that got stuck is tried again sooner, a recording keeps its place, and rewinding into the newest part of a live
  stream no longer hangs.
- **Big picture**: it fades into the page colour in every design, gets sharp when no preview plays, and moves on when the
  selected channel goes offline or is hidden.
- **Readable in every design**: LIVE badges, delete entries, locked settings, and in the light design the controls over
  the video.
- **Translations**: hours, minutes and the LIVE badge are in your language everywhere.
- **Auto refresh** loads the list anew when you come back to a category after the set minutes, and each stream there shows
  its title again.
- **Colour keys** keep what you assigned to them after a restart.
- **Emoji** the app does not know yet leave a small gap instead of a box.
- **Pointer and mouse**: a click takes exactly what lies under it, on the keyboard, in the player's menus and in "Adjust
  chat". OK pressed in the very moment a live or raid card appears no longer switches the channel.
- **Windows**: the video player checks the servers' certificates; a forged one is refused and the error card says so.
- **Windows mini player**: the picture sits exactly in its frame and follows when only the window's height changes.

## 3.8.0 – 2026-12-21

### New
- **Windows app to download**: an installer that needs no admin rights and a portable ZIP, on the same release page as the
  TV packages. The notice about a new version opens that page in the browser.
- **Windows chat field**: the side chat has a message field at the bottom, like the website: click it or press T, type,
  Enter sends. While it has the focus, letters and arrows no longer reach the player.

## 3.7.1 – 2026-12-21

### Fixed
- **Windows**: a stream whose picture is held back at the start no longer ends in a playback error after 45 seconds;
  the app keeps waiting until the picture comes.
- **Next channel**: the countdown to the next channel starts when its card appears and is dropped once the stream plays
  again; before, it could switch channels at once and unasked after a retried start.

## 3.7.0 – 2026-12-21

### New
- **Windows sign-in**: an "Open in browser" button opens the activation page with the code filled in.

### Changed
- **Settings on wide windows**: the list uses the free width instead of staying narrow on the left.
- **Focus under overlays**: the page behind the context menu, colour picker, "Connected devices", "Connect a phone",
  the follow QR code, the tour and "What's new" no longer shows a focus or mouse highlight.
- **Player cards**: a live card, a raid card and a notice can show together, the notice is no longer lost; only the
  card that answers OK shows a white button. The end-of-recording card's buttons are chosen with Left/Right and work
  with the mouse; moving the mouse no longer hides them behind the bar.
- **Timeline and clips**: the LIVE chip has no fast-forward symbol; the Clip charts layout uses the same title row as
  the other clip layouts.
- **Portuguese**: all texts in Brazilian Portuguese.

## 3.6.0 – 2026-12-21

### New
- **Windows app, portable**: a ZIP that runs without installing. Unpacked anywhere you may write to, it keeps sign-in,
  settings and caches in a `data` folder next to `shrugtv.exe` and leaves the PC's own folders alone; it runs next to
  an installed ShrugTV with its own sign-in and window. A folder it cannot write to gets a clear message. Its update
  notice names the new ZIP and that `build.py win --zip` builds it (there is no download) instead of Chocolatey.

### Changed
- **New look by default**: cards whose picture is still loading show a dark gradient with the channel or category name
  instead of a flat grey; backgrounds, surfaces and secondary text are tinted very slightly towards the accent colour;
  the player bar shows fewer, larger buttons and the highlighted one grows into a pill with its name. All three can be
  switched back under Settings -> Appearance and Player.
- **Buttons and focus**: one focus look across the app. Buttons rest as dark glass and turn into a white pill with a
  soft shadow when focused, without rings; settings rows, lists, the settings menu and the side rail follow the same
  rule, and the open section shows an accent bar instead of a purple block. The page under a dialog no longer shows its
  own focus; signing out and forgetting all devices are red.
- **Home and cards**: larger card text, compact viewer counts ("27K"), the LIVE badge only where live and other cards
  mix; the header darkens the preview more; cards scrolled past the left edge fade out; a long channel name ends with
  "…"; the colour-key dots on the side rail show only while it has the focus.
- **Search**: Down from the keyboard's bottom row closes it and jumps to the results.
- **Empty and error pages** (Clips, Categories, Statistics) show a symbol, a heading and a clear button.
- **Player bar**: one clean left edge, no background plates behind clock and info, thinner rounded progress bars. The
  live timeline shows a red LIVE pill at the live edge and, when behind, the delay and a "back to live" pill. Seek
  previews sit right above the playhead. The quality button shows the playing quality (e.g. "1080p60").
- **Player notes**: raid, notices, "no further channel" and toasts share one stack at the top right and no longer
  overlap; the raid card has real "Join" and "Stay" buttons. The playback error screen dims the picture and offers its
  actions as buttons; loading shows a spinning ring around the avatar. Cards stay bright while the bar is open.
- **Channel switcher, multiview, mini player**: the same focus look; the chat dims while the switcher is open;
  multiview pictures have rounded corners. The context menu no longer jumps sideways when focused.
- **Connect a phone** shows numbered steps, the address and the PIN in tiles; connected devices say "just now" and put
  last use and pairing on separate lines.
- **Windows**: a fine line under the title bar; the logo is dark in light skins.
- **One style everywhere**: confirmation dialogs, toasts, keyboard, menus, tooltips, switches, the colour dialog, the
  tour and the "What's new" dialog follow the same focus look; rows that delete something are red; channel pages show
  title and age on each card instead of the channel name; the live card keeps its place in the note stack.
- **Translations**: the texts that existed only in English and German are now in all twelve languages.

### Fixed
- **Channel page without signing in**: past broadcasts, highlights and clips now load; before, those rows stayed empty.

## 3.5.0 – 2026-12-21

### New
- **Android TV**: the colour keys, P+/P−, Play and Pause of remotes that have them now work as on LG. The mini player
  and the key legend name the colour keys once one of them has been pressed; Fire TV remotes have none.
- **Zapping from Browse and categories**: a stream opened from *Live channels* or a category page zaps left and right
  through that list, signed in or not.
- **Faster pages**: resting on a category card loads its first page ahead, so it opens at once; the picture of the
  focused card loads first.
- **The side bar stays** on Browse, categories, clips, statistics and channel pages; only Settings and the player hide it.
- **This device** in Settings collects the options of the device the app runs on.
- **Mini player**: a click with the pointer or mouse opens the player; after a few seconds without a key its frame
  fades out and the page dims after 30 s; a failing stream starts again once before the mini player closes.
- **Windows app**: an *Interface size* setting (70–100 %, default 80 %) and a layout that fills any window shape;
  mouse use like a desktop program (hover, wheel, right-click menu, tooltips); the neighbour in zap direction plays
  ahead silently, so zapping shows the next picture at once (*Preload neighbour*, on by default).
- **Design options to try**, all off by default: accent colour from the stream, tinted greys, colourful placeholders
  for missing pictures (Appearance), and a player bar whose highlighted button grows into a pill (Player).

### Fixed
- When the network comes back, the player, pictures and pages reload by themselves; a start without network says so
  after about 2 s instead of 8 s.
- The live stream keeps to the live edge after stalls and long pauses; after repeated stalls it steps one quality down.
- A key whose release got lost no longer stays held.
- After a crash or a hang the next start says so once.

## 3.4.0 – 2026-12-20

### New
- A live stream can be paused when its recording is available; playback then resumes where it was paused. Without a
  recording the player says so instead of pausing.

### Fixed
- In some situations the video picture stood still while the sound played on.

## 3.3.0 – 2026-12-17

### New
- On LG the app keeps a copy of its data (settings, favourites, watch progress, statistics, seen clips, the Home
  Assistant connection and the sign-in) in `/media/developer/shrugtv-data`. Uninstalling by mistake no longer loses
  it: a new install takes it back at its first start. The privacy page says how to remove it.
- A short **tour** at the first start: six cards on the remote, the player, the colour keys, the mini player and the
  phone as a remote (five on Android TV and Fire TV, which pass no colour keys). Settings → About → *Tour* shows it
  again.
- After an update that brings new features, one card lists **what's new**; *All changes* opens the full list. Coming
  from 3.2, the tour shows once instead.
- A small **key legend** at the top right of Home, Browse, categories and channel pages ("OK: watch · Hold OK: menu"
  and the colour keys that do something there). It goes away for good once you have opened the menu by holding OK five
  times.
- **Recordings**: the time bar shows the time left and when it ends ("−42:10 · ends at 23:15", at the chosen speed).
  When a recording resumes, a note says where; **OK** starts it from the beginning. Holding OK on a recording you have
  started offers *Play from the beginning*.
- **Seek previews** in recordings: while you skip, a picture of the target time appears above the time bar, with the
  time and the chapter.
- **Soft page changes**: pages fade over in a sixth of a second instead of cutting; the *Animations* switch turns it
  off.
- **Player errors say why**: no network, region or subscriber-only, channel offline, connection too slow, format not
  supported. **OK** does what fits: try again, play one quality lower, open the latest recording, or leave.
- The **channel page** has the stream's picture behind its header (the latest recording's when offline); with *Watch*
  focused the live preview plays there muted.

### Fixed
- **Back** on the home page no longer quits at once: it first goes to the top row, the hero and the side menu, and only
  a second **Back** there exits.
- In the player, the **Followed** list you open with **Up** now also shows your favourites first (while *Favourites in
  front of followed streams* is on), the same order as when you zap left and right.
- Rows on the channel page now run to the edge of the screen, and on Home the row scrolled above the focused one fades
  away instead of leaving a strip of picture edges and names over the top picture.

## 3.2.0 – 2026-12-16

### New
- The app tells you when a **new version** is out: it asks the release page on GitHub once a day and shows a notice on
  Home, on LG with a button that opens the Homebrew Channel. Settings → App → *Check for updates* turns it off,
  *Check now* asks at once.

### Changed
- The privacy page (in the app and `PRIVACY.md`) now lists the update check and says that it and the chat history are
  on by default; the chat history's own hint said "off by default".

## 3.1.0 – 2026-12-16

### New
- **Browse** in the side bar (grid icon below Home): all Twitch categories with their name and viewers, and all live
  channels. The live channels and every category page have a **Sort** button: viewers high to low (default), low to
  high, recently started, recommended.
- **Mini player**: **Back** on a live stream asks whether it should go on in the mini player. **OK** keeps it playing in
  a window at the top right while you use the rest of the app; **Play/Pause** or the channel's card bring it back to full
  screen without a new start, **Back** on Home closes it. The picture glides into the window and back. On LG also
  **green** (into the mini player at once and back), **P+/P−** (back) and **red** (close).
- The **Channel** button in the player keeps a live stream playing in the mini player over the channel page; **Back**
  brings it back to full screen.
- **Colour keys** of the LG remote: on the pages **yellow** opens the search, **blue** the settings, **red** adds the
  focused channel to the favourites or takes it out; in the player **blue** shows or hides the chat and **yellow** plays
  sound only. P+/P− work as well. Android TV and Fire TV do not pass these keys to the app.

### Changed
- On LG, with **Low latency** the picture is about 6 s behind live instead of 9 s.
- In the background a live stream stops instead of loading on; back in front it starts again at live.
- Holding an arrow key scrolls faster (on LG about 9 steps a second instead of 6.7).
- **Up** in the player opens the channel switcher on the list the stream came from, with the playing channel focused.
- Home's row of followed live channels puts your favourites first, as the setting "Favourites before the followed
  streams" says.
- Video and chat glide together when the chat is shown or hidden.
- Live previews on the cards load in card size: about 20 instead of 136 KB each.
- New chat defaults: text size 11, width 200, background 50 %, compact and alternating rows, separators, no
  animation, repeats merged within 5 s, recent messages on load, replies cut at 98 characters, gifted subs hidden. The
  option lists for text size, width, background and new messages mark them with "(default)".
- The newest chat message sits right at the bottom of the side-by-side chat.
- German: the rows of the home page are called „Reihen“.

### Fixed
- "Surprise hits of your channels" no longer reshuffles under the focus shortly after the start.
- Android TV and Fire TV: the statistics overlay shows the resolution again.
- Signed out, a category page shows its live channels instead of an error.

## 3.0.1 – 2026-12-13

### Fixed
- After a few minutes new pictures stopped appearing: badges and emotes in the chat, channel pictures and every preview
  in the channel row. Once the picture memory was full, the app dropped each new picture instead of the oldest one.

## 3.0.0 – 2026-12-12

### New
- **LG webOS**: ShrugTV now runs natively on LG TVs, with the same look and the same features as on Android TV. The
  Homebrew Channel installs and updates it from this project's own repository.
- On LG the Magic Remote's pointer and wheel work as well.
- Multiview with the sound of either stream, on LG as well as on Android TV and Fire TV.

### Changed
- On Android TV and Fire TV this is an update: sign-in, settings, favourites, watched recordings, statistics and paired
  phones are taken over on the first start.
- ShrugTV is rewritten in C. One code base serves LG webOS, Android TV and Fire TV. On a Fire TV Stick the home page is
  there after 1.4 instead of 2.5 seconds, a stream opened by a link after 2.0 instead of 2.3 seconds.

### Removed
- The update check inside the app and the channel rows on the Android home screen; matching the screen's frame rate to
  the video.

## 2.5.1 – 2026-11-28

### Fixed
- The automated build and tests on GitHub run again: the workflow uses Java 21, which the Robolectric tests need since compileSdk 37.

## 2.5.0 – 2026-11-27

### New
- Home row "Top streams in your language" (Settings → Home → Rows, off by default); the switch for it existed but showed no row.
- Phone companion: search also finds categories; a category lists its live channels, and a channel card opens its recordings and clips to start on the TV.
- Phone companion: the Version tab shows a short view of the watch statistics (today and the last 7 days).
- Clips page: the setting "Play the focused clip" (Settings → Home → Clips, off by default) runs the focused clip muted in the stage, charts and Clip TV views; Clip TV then plays the channel clip after clip by itself.
- "Highlights" in the player bar of a live stream: the five most viewed clips since the stream started; OK plays one, Back returns to live (setting under Player → Controls).
- Phone page: type on the TV (the text field of the Remote tab writes into the field that has the focus on the TV, e.g. the search), open a Twitch link or a channel name on the TV, rewind, fast forward and captions buttons, a position slider for recordings, held arrow buttons repeat, and on a computer the arrow keys, Enter, Backspace and Space steer the TV.
- When a recording ends, the next recording of the same channel starts after a 15-second countdown (the next newer broadcast, after the newest one the one before; recordings watched to 90 % are skipped). It is preloaded during the countdown; OK starts it at once, Back stays. Setting "Next recording at the end" in the player settings, group "Recordings".
- Recordings you watched to 90 % or more are dimmed on the channel page and in the home rows, like opened clips; Settings → Home → "Recordings I watched" shows them normally, dims them (default) or hides them.
- Statistics: five looks for the page — tiles, a week grid of the hours you watch, a magazine, a 24-hour clock and a highscore board. The "View" button next to the periods or the menu key switches between them right on the page; Settings → Statistics → View sets it too.
- Clips: the menu key switches the layout right on the page; a small note in the corner names the current one.

### Changed
- ShrugTV is now licensed under the GNU GPL v3.0 instead of the Apache License 2.0.
- With "Press BACK twice to close the stream", the hint after the first press says what the second does: "Press BACK once more to leave the stream".
- Leaving a page now stops its loading requests, and the followed channels are kept for a minute, so home, clips and Home Assistant no longer load them separately.
- Settings the TV keeps to itself without a PIN are greyed out on the phone page with a hint to pair with the PIN.
- Settings → Home → Rows holds every home screen row in one place: show or hide it and move it up, in the order of the home screen.
- Every settings page has a short guide and long guides were shortened; the two time settings are named "Duration format" and "Clock format".
- The two chat bot filters are one switch "Hide bots"; an enabled "predict bots" switch carries over.
- Build type, build variant and user ID moved from About to the developer page.
- Without the companion PIN, the settings that decide who reaches or steers the TV (companion, installing updates, MQTT broker, account and commands) can only be changed on the TV; a phone paired with the PIN may still change them from the browser.
- The Twitch sign-in (access and refresh token) and the MQTT password are stored encrypted with a key in the Android Keystore (AES-256-GCM) instead of as plain text; an existing sign-in is kept on the update, and a lost key only asks for a new sign-in.
- TV: the clips screen, the statistics and the other texts added since the last translation are now in all twelve languages instead of English (161 texts and 16 lists per language).
- Phone page: brings its own font (Inter, as on the TV) and a large and a maskable icon for the home screen; the TV no longer reads its settings file anew for every request of the settings tab; fast typing in the search sends at most two searches at a time.
- Phone page loads much faster after the first visit: files are compressed and kept by the browser, and only the language of the browser is loaded.
- Phone page: the log tab needs a paired phone even without PIN; remembered devices expire after 90 days without use and are renewed on every visit.
- The menu key works the same on every page: on a card, channel, category or clip it opens its menu, like holding OK; where the focus has no menu it switches the page view (Statistics, Clips). Each press acts once, when the key is released.
- One word for each thing in English and German: "recording" instead of VOD, "home screen" and "splash screen" kept apart, "View" for the switchable look of Statistics and Clips, "Text size" everywhere. Settings texts that were jokes now say what the switch does.
- Buttons: the chosen tab, period or filter has an accent frame, the focused button is the light one, so the two never look alike. Buttons follow the focus style of Settings → Appearance like cards do.
- Search, category, channel, home and statistics tell a failed request apart from an empty list: "Could not load this" with a "Try again" button instead of "No results". Every page shows loading, empty and error the same way.

### Fixed
- Statistics: a channel no longer appears twice in the ranking when some of its sessions were saved before the channel was looked up.
- Phone companion: when Twitch does not answer, lists and search show the error with "Try again" instead of "nothing found".
- A stream started by a link (Home Assistant, a launcher row) returns to the home screen on Back instead of closing the app.
- Opening the app after Android had closed it in the background no longer shows a black stream: shortly after leaving the stream starts again, later the app opens on the home screen.
- Leaving a stream with Back answers at once (sound off, "Leaving the stream …"), and a Back pressed right after it no longer leaves the app.
- The phone page shows loading, empty and error states with "Try again" on the Find and Version tabs, ignores answers of an older list or search, always returns to pairing when the TV no longer knows the phone, no longer adds log lines twice, and checks for updates only while the tab is visible.
- A clip opened by link shows the button "Live" again when its channel is live.
- Recordings: when the length of a video was not known yet, a nonsense length could be saved.
- Chat: animated emotes are decoded at normal thread priority instead of background priority, so they keep their speed while a stream plays.
- Chat: an animated emote is decoded once for all messages that show it, not once per message: the same emote many times in the chat no longer slows every emote down.
- Chat: 7TV and FFZ emotes load in the size the chat shows (2x, 64 px, instead of 4x, 128 px): a quarter of the pixels to decode, keep and draw per frame; scaled emote images are shared by all messages instead of copied per message.
- Phone page: the connection is closed and reopened when the TV has not been heard from for 50 s (the server now sends a sign of life every 20 s); the small pin buttons in the settings are no longer faint; saved/error notes are announced by screen readers.
- The update only downloads the APK over https; the settings endpoint answers a body without length with 411; the phone page is told only about changes of its own settings.
- Phone page: the chat no longer shows messages twice after switching tabs or after a lost connection; typed messages stay in the field while the TV is not reachable, and the page reconnects at once when the network is back.
- Phone page: tab buttons have names for screen readers also on narrow screens, the chat is a log region, the tabs work with the arrow keys.
- A web page on another site can no longer open the phone page's connection to steer the TV.
- Clips: when the list of followed channels cannot be loaded, the page shows the error with "Try again" instead of "No clips found"; signed out it still says "No clips found".
- The greeting on the start screen shows your name with its capitals right away instead of first in lower case; the name is kept from the last start.
- Companion: a web page opened in the home network can no longer reach the companion through DNS rebinding; only requests addressed to the TV's own IP address or localhost are served.
- Companion: a connection that sends nothing is closed after a minute instead of holding a thread for ever; the phone page stays connected.
- Delayed chat messages no longer arrive after the player was closed.
- The channel switcher in the player shows the chosen list with a frame, so it no longer looks like the focused one.
- Clips: in the stage view, the note of an empty list no longer lies over "Top 10".
- Clips: holding the menu key no longer races through the layouts; each press switches once.

### Removed
- The developer switches "Use TOKEN for streams" and "Show errors and exceptions", which had no effect.

## 2.4.0 – 2026-11-19

### New
- Clips page: a category button next to the periods (all categories, then the categories of the clips, most clips first) filters the list; the queue then plays only that category.
- Clips page: the list now really keeps going. When everything of the first request is on screen, the next page of clips of every channel is fetched (up to 2000 clips); with "Play the next clip" the queue goes on through all of it.
- Home screen: an optional second row "Surprise hits from your channels" (Settings → Home → Clips → "Show Surprise hits on the home screen", off by default): the clips of the last 7 days that stand out most from what is usual in their own channel. Its place is set under "Row order" like the others.
- Clips in the player: a button "Live" goes to the live stream of the clip's channel; it is dimmed while the channel is offline.
- Home Assistant: `watch` with `{"clip": "<slug>"}` plays one clip, also when no player is open, for example the clip of the day from an automation.

### Changed
- Clips page: four layouts to choose from under Settings → Home screen → Clips → Layout. **Grid with menus** (default): one row of menus for time frame, channels, category and sort over a grid of four larger cards with rank, views, a readable length (0:18) and a two-line title. **Stage with rows**: the focused clip fills the background with its title and numbers, the time frame as tabs, rows for the top ten with large numbers, new since yesterday, short ones and the biggest categories. **Charts**: a ranked list beside the focused clip, large, with views, length and place. **Clip TV**: the categories as channels on the left, the first clip of the channel across the screen and what comes next at the bottom; OK plays the channel through.

### Fixed
- Settings: entering a page with a preview (Appearance, Player, Chat, Home screen) is one smooth movement now: list and preview slide left together while the group rail narrows, instead of the list re-wrapping its text as it moved and the preview popping up at once.
- Settings: arrow right from the groups and opening a sub-page now start at the first entry instead of the row at the same height, and Back returns to the entry that opened the sub-page instead of the top of the list.
- Settings: a long current value (such as "Only under the focused button (more buttons fit)" under Player) took the whole row, and the title beside it stood letter by letter; the value is now cut with "…" at a third of the row, the full text is in the choice dialog.

## 2.3.0 – 2026-11-14

### New
- Statistics page: a new line "Clips watched" shows how many clips you watched in the period, how long they played, the average length and the channels most of them came from. A clip counts after 5 seconds (streams and recordings after a minute) and is no longer part of "Recordings" in the live-against-recordings ring, but still of the total time. It can be switched off under Settings → Home screen → Statistics page.
- Clips: the list grows while you scroll. The page shows one load of clips (Settings → Home screen → Clips → "Clips per load", 20 by default) and adds the next load two rows before the end. The queue is not limited to what is shown: with "Play the next clip" the clips go on through the whole pool (up to 500 clips, the best 50 of each channel).
- Clips: the title of a playing clip stays in the top left corner, with the channel and the place in the queue ("2 / 12"); it can be switched off under Settings → Home screen → Clips → "Show the clip title". With the bar open, the channel info shows the title.
- Clips in a queue: the buttons "Previous clip" and "Next clip" in the player bar go to the neighbours in the list the clip was opened from; at the ends the button is dimmed.
- Clips: a button "Recording" in the player bar jumps to the place in the recording the clip was cut from, as soon as that recording is available. If there is none (they expire after a few weeks), the button is dimmed and does nothing.
- Clips play one after the other: when a clip ends, the next one of the list it was opened from starts (the Clips page as chosen there, or the home row). Clips you opened before are left out of that queue; both can be changed under Settings → Home screen → Clips ("Play the next clip", "Clips I already opened in the queue"). Every clip that starts counts as opened.
- Link `shrugtv://clip/<slug>?queue=<slug>,<slug>` plays the clips one after the other, for Home Assistant or other apps.
- Clips show the chat that was running when they were recorded. A clip has no chat of its own, so the app looks up the recording it was cut from and plays its chat from the second where the clip starts. When that recording no longer exists (they expire after a few weeks) or chat of recordings is off, the chat panel stays away instead of showing an empty window.
- Clips: the sort option "Relative to channel size" compares each clip with the other clips of its own channel (views divided by what is usual there), so a very good clip of a small channel can rank next to one of a big channel. It is also a button on the Clips page.
- Clips: two more settings and a sort option. "Hide clips I already opened" leaves out clips you opened before (the last 500 are remembered), "Language of the clips" can keep only clips in your stream language, and "Shortest first" sorts by length.
- Link `shrugtv://clip/<slug>` plays one Twitch clip, like `shrugtv://stream/<login>` and `shrugtv://vod/<id>` do for streams and videos.
- Clips: a new page in the side bar (play symbol) and a home row show the best clips of the channels you follow in one list, so you do not have to open every channel. Settings → Home screen → Clips: whose clips (everyone you follow or favorites only), how far back (24 hours, 7 days, 30 days, year, all time), sort by views or newest, how many, and whether the row shows on the home screen; the page itself has the same choices.
- Statistics page: Settings → Home → "Statistics page" shapes it: the period it opens with, the time format (1 h 35 min, 1:35 h or 1.6 h), the comparison with the period before, each card on or off (figures, activity chart, time of day, top channels, top categories, live and recordings), the length of the top lists (3, 5, 8 or 10) and whether they rank by time or by number of sessions, the activity chart as bars or a line, marking the busiest day, the time of day as 24 hours or four parts of the day, live and recordings as a ring or a bar, and how long the data is kept (1, 2 or 5 years). Everything is also in the browser settings.
- Phone page and settings: the new texts (touchpad, chat tools, version tab, channel lists, stars, skin and followed-channels switches) are translated into all twelve languages.
- Phone page: a star on every channel card and next to the channel that is playing marks it as a favorite (the same favorites as the star on the TV). Favorites come first in the list of followed channels that Home Assistant gets, so the dashboard shows them first.
- Browser companion: the home screen rows can be sorted from the browser (settings page "Home screen rows": the list is in the current order, "Move up" per row, reset), and "Clear caches" runs from the browser too.
- Home Assistant (MQTT), followed channels: channels marked with the star in ShrugTV carry `favorite: true` in the list, so a dashboard can show them first.
- Home Assistant (MQTT): new switch "Followed channels" (off by default) publishes who you follow and who is live (game, title, viewers) as the topic `followed` with two sensors, "Live channels" and "Followed channels", whose attribute `channels` holds the list for a dynamic dashboard; updated every minute and when someone goes live.
- Phone page: it wears the colours of the skin picked on the TV (also your own skins and single colours) and follows live when you change them; the installed icon takes the colours too. Settings → Connections → Phone & browser → "TV skin on the phone page" (on by default) turns it off; the version tab explains how to put the page on the home screen of an iPhone or Android phone.
- Phone page: new "Version" tab with the installed version, edition, TV and Android, the result of the last update check, "Check now" and, in the public edition with "Install updates in the app" on, "Install update": the TV downloads the release, checks its SHA-256 and asks for the last OK on the TV; a red dot on the tab shows a newer version.
- Phone page, remote: touchpad (swipe = arrow keys, a long swipe keeps scrolling, tap = OK, two fingers = Back, with a small vibration), switchable to the key pad; new buttons "Replay" (live streams) and "Audio only"; "Recently watched" channels as quick picks.
- Phone page, chat: Twitch badges in front of the names, tap a message to answer it with @name, an emote panel with the emotes seen in the chat, and quick phrases you can add and remove (hold). Home Assistant (MQTT) can send `replay` and `audio_only` as well, and the state carries `audio_only`.
- Update check: with the check on, the home screen shows a small notice "Version X is available" at the start for a few seconds (where to find the card: Settings → App → Check now); it only informs and takes no focus.

### Changed
- Clips in a queue: a few seconds after a clip starts, the next one is loaded in the background (address looked up, the first seconds buffered), so the change to it is almost instant instead of a pause of about two seconds.
- Clips you opened before are now dimmed by default (before: shown normally). The choice is under Settings → Home screen → Clips.
- Clips: "Hide clips I already opened" is now the choice "Clips I already opened": show normally, dim them, or hide them. A switch that was on becomes "hide".
- Statistics page redone: cards on one screen without scrolling (time watched with the comparison, days, sessions, longest session), a new activity chart with one bar per day (per month for the last year) that marks the busiest day, the time of day, the top 5 channels and categories with ranks, and a ring for live against recordings. The periods sit at the top right.
- German texts: where people say the English word, the app does too: Button instead of Knopf, Replay instead of Nochmal, Cache, Backup, Badges, Dropped Frames, Nur Audio, Watchtime; "Zu Live springen" instead of "Zum Live-Rand", "Frühere Streams" instead of "Vergangene Übertragungen", "Zeitleiste", "Bildschirmschoner"; the group "Handy-Begleiter" is now "Handy & Browser" like its menu entry; the phone page says Edition, Schnellnachricht and "Chatten vom Handy".

### Fixed
- Watch time of a clip that was taken over from the preload (the next clip of a queue) was not counted, and a clip opened by link had no channel in the statistics.
- Clips page: after pressing "Favorites" (or any other choice) the old list stayed on screen while the new one loaded, and the focus jumped into the list, so it looked as if nothing worked. Now the list is replaced by "Loading clips …" at once, the focus stays on the button so the next one can be pressed, and the last four lists are kept, so switching back is instant. Loading is lighter too: 30 clips are asked per channel instead of 50.
- Chat of a recording: a page of messages asked for before a jump (seek, clip to its recording) and arriving after it no longer sends the following requests to the old position.
- Clips did not play: the player only knew HLS streams, but a clip is an MP4 file, so opening one gave a black screen. The player now picks the right kind by the address.
- Phone page: the favourite star in the channel lists sits at the right edge of the card instead of on top of the avatar.
- Home Assistant (MQTT), followed channels: the list no longer carries pictures, only names, and for those live game, title and viewers, so all channels fit under the limit of Home Assistant.
- Home Assistant (MQTT), followed channels: with many followed channels the live titles are kept; the pictures of the followed list are left out first.
- Phone page, chat: the Twitch badges now arrive in front of the names (the chat message did not carry which badges it had).
- Player: no crash on opening when the setting "answered message length" in the chat settings was changed with the slider on the TV (the number was read as text).
- Phone page: after an update of ShrugTV the browser no longer shows the old page; the page asks for its script and style with a checksum of the file.
- Repository: the GitHub build check uses current versions of its actions (checkout, setup-java, upload-artifact v5), which removes the Node 20 deprecation warnings.

## 2.2.0 – 2026-11-13

### New
- Public edition: Settings → App → "Install updates in the app" (off by default) adds an "Install now" button to the update card: the app downloads the release, checks its SHA-256 and opens the system installer, where you confirm; it needs the system permission "Install unknown apps" for ShrugTV once. The private edition never has this permission.
- Update check: "Check now" shows a card for a newer version with the changes, a QR code to the release page and the buttons "Later" and "Skip this version"; the update texts are translated into all languages.

## 2.1.2 – 2026-11-13

### Fixed
- Repository: the GitHub build check (Android CI) runs again; `gradlew` was not marked executable, so every run failed at the first step.

## 2.1.1 – 2026-11-13

### New
- Install with the Downloader app on Fire TV, Android TV and Google TV: enter the code 4727814, no PC needed; the README has the steps and the code always loads the newest release.

## 2.1.0 – 2026-11-13

### New
- Public edition: Settings → About → "Check for updates" (off by default) asks the ShrugTV release page once a day whether a newer version exists and shows a notice with the link; "Check now" asks right away. Nothing is downloaded or installed.

## 2.0.0 – 2026-11-13

First public release, the state of the private development release 1.38.0.
