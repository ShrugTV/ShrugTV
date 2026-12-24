# Security

**Please do not open a public issue for a vulnerability.** Report it privately on GitHub:
[report a vulnerability](https://github.com/ShrugTV/ShrugTV/security/advisories/new) (tab *Security*, then *Report a
vulnerability*). Only the maintainer can read it, and you get the answer there.

What helps: the platform (LG webOS, Android TV, Fire TV, Windows) and the app version, what an attacker needs (the same
network, a manipulated answer, a link to click), and the steps to see it. Never send your own Twitch access token.
Please wait with publishing details until a release with the fix is out.

## Versions

Fixes go into the next release; older versions get none. The app tells you when a new version is out, and the README says
how to [check a download](README.md#check-a-download).

## Worth a look

- the phone page on port 8765, which is meant for your home network only,
- the stored Twitch sign-in, the MQTT connection to Home Assistant,
- *Install now*: the signature and checksum of an update (`src/services/updget.c`, `src/base/minisig.c`),
- what reads data from outside: chat, playlists, pictures, `shrugtv://` links on Windows,
- the libraries in the packages; [third_party/libs.json](third_party/libs.json) names each with its version, its SHA-256
  and the oldest version a release may contain.

That the Windows files carry no paid certificate is known.
