# OBS Live Suite: handoff

Written 2026-12-19 at the end of a cloud Claude Code session. A new session
should read this first. Everything here lives on this laptop (wilson,
CachyOS, COSMIC on Wayland, OBS 33.0.3).

## What this is

A native OBS plugin (C++/Qt, built with g++ + pkg-config, no CMake) that
combines:

1. **TikTok LIVE dock** ("TikTok LIVE"): logs in to TikTok, creates the LIVE
   room, puts its RTMP server/key on the **Aitum Vertical Canvas** plugin's
   first stream output, starts/stops that canvas stream, pings TikTok every
   5 s, ends the room. Ported from github.com/averagenative/tiktok-live-studio-linux
   (MIT). The main OBS output (Twitch + YouTube through Aitum Multistream) is
   never touched.
2. **Chat/alerts HUD server** on `http://127.0.0.1:4457/`: serves the overlays
   and an SSE feed at `/stream_events`, fed by Twitch IRC (anonymous), YouTube
   live chat (public InnerTube polling) and the TikTok LIVE's own chat
   (`/webcast/im/fetch/` protobuf, with the user's session, only while LIVE).
   Replaces the chat bridge in the Python stream-deck daemon (which still runs
   on port 4456; see "Open items").
3. **Goal tracking**: Twitch subs/resubs/gift subs, YouTube memberships and
   TikTok follows count toward one goal; the user only sets the number. Count
   and latest names persist in settings.
4. **Live Chat dock** ("Live Chat"): one feed for all three platforms, viewer
   counts, viewer list (Twitch chatters, TikTok joins), sending, and
   moderation by clicking a name. Twitch and YouTube are wired up; TikTok is
   read-only so far.

## Layout

| Path | What |
|---|---|
| `src/plugin.cpp` | Module load/unload, TikTok dock (compact, settings under the "settings" button), settings, goal persistence, overlay URL migration 4456→4457, "Add TikTok overlay" |
| `src/tiktok.{hpp,cpp}` | TikTok webcast client (LIVE Studio identity aid 8311, regional host detection from cookies) |
| `src/session.{hpp,cpp}` | LIVE lifecycle + Vertical Canvas vendor requests (`aitum-vertical-canvas`: status, update_stream_server/key with index 0, start/stop_streaming) |
| `src/hud.{hpp,cpp}` | HUD HTTP/SSE server, Twitch IRC, YouTube chat, TikTok chat poller, goal counting, listeners for the chat dock |
| `src/http.{hpp,cpp}` | Blocking libcurl helper |
| `src/twitch.{hpp,cpp}` | Twitch device-code login + Helix (send, delete, ban/timeout/unban, add mod, chatters, viewer count) |
| `src/youtube.{hpp,cpp}` | Google device-code login + YouTube Data API (send, delete via lookup, ban/timeout/unban, add mod, concurrent viewers) |
| `src/chatdock.{hpp,cpp}` | Live Chat dock UI |
| `login-helper/` | Electron TikTok login window (prints cookies as JSON on stdout) |
| `data/overlays/` | `tiktok_stats.html` (new), `stream_hud.html` (copy with goal label + zeroed defaults) |
| `third_party/simde` | SIMDe v0.8.2 headers (OBS headers need them; git-ignored) |

Build and install (installs to `~/.config/obs-studio/plugins/obs-live-suite/`):

```sh
make -j8 && make install   # then restart OBS
```

`make install` copies the Electron runtime for the login helper from
`~/Projects/Apps/tiktok-live-studio-linux/dist/linux-unpacked` only if the
helper isn't installed yet (it is now). `stream_chat.html` and
`streamer_dock.html` are copied once from
`~/.gemini/antigravity/scratch/obs-webcam-controller/studio_assets/overlays/`.

Runtime files (in `~/.config/obs-studio/plugin_config/obs-live-suite/`, all
owner-only where secret): `settings.json` (title, topic, channels, goal),
`tiktok-session.json`, `twitch-auth.json`, `youtube-auth.json`,
`login-profile/` (login helper's browser profile). OBS log lines are
prefixed `[obs-live-suite]` in `~/.config/obs-studio/logs/`.

Git: local repo only, no remote. Commits so far end at "Add YouTube sending
and moderation to the Live Chat dock".

## Status

Tested:
- Plugin loads cleanly; HUD server up; Twitch chat joins #recorded01; both
  HUD overlays repointed to 4457; TikTok login done in the plugin and the
  account checks pass (host webcast16-normal-useast8.tiktokv.us); goal events
  reach the overlays; compact TikTok dock renders.

Not yet tested (needs a real stream or the user's logins):
- Going LIVE on TikTok from the dock (the Vertical Canvas path worked in the
  old Electron app; the plugin port hasn't streamed yet).
- TikTok chat reading (`/webcast/im/fetch/` request shape is a best guess).
- "Add TikTok overlay" (depends on `obs_get_source_by_name` finding the
  Vertical Canvas scenes "TikTok: Studio Cam" and "TikTok: Gameplay + Cam").
- Twitch sending/moderation: user still has to register a Twitch app
  (dev.twitch.tv/console/apps/create: Chat Bot, Public client, redirect
  https://localhost) and paste the Client ID in Live Chat > Accounts.
- YouTube sending/moderation: user still has to create a Google Cloud
  project, enable YouTube Data API v3, publish the OAuth consent screen
  ("In production", or tokens die after 7 days), create an OAuth client of
  type "TVs and Limited Input devices", and paste ID + secret in Live Chat >
  Accounts. Quota: 10,000 units/day (send 50, delete 55, ban 200).

## Open items (in order)

1. **TikTok sending and moderation.** The user approved researching the
   official app. TikTok LIVE Studio 1.41.2 (Windows) was downloaded from
   TikTok's update service (MD5 verified) to `~/.cache/tls-research/dl/` and
   its app code extracted with 7-Zip to
   `~/.cache/tls-research/x1/$_45_/resources/app/` (~1,250 JS files, no
   asar). Next: rename `$_45_` to `app-files` (the `$` confused the remote
   command guard), search the JS for `/webcast/...` endpoints for posting a
   comment, deleting a comment, muting/silencing, kicking/blocking, adding a
   moderator, then read the code around each to get the exact form fields.
   Implement in `tiktok.cpp` (reuse `Api::request`) and wire into
   `chatdock.cpp` (target combo index 2 and the openMenu actions are stubbed
   with "coming next"). TikTok chat events already carry `id` (message id),
   `user_id` and `login`. Afterwards delete `~/.cache/tls-research` entirely
   (~2.2 GB). Warn the user: unofficial moderation is further against
   TikTok's terms than going LIVE.
2. **Settings button label.** In `src/plugin.cpp` the TikTok dock's settings
   button uses `QString::fromUtf8("\u2699")`, which renders blank in this
   OBS font. Change it to `"..."`. The user hasn't approved this yet; ask.
3. **Cleanup ("get rid of fluff").** Listed for the user, not yet approved
   (auto mode blocked it as ambiguous). Ask before deleting anything:
   - Old Electron app: `~/Applications/live-studio-linux-x86_64.AppImage`,
     its .desktop entry (`make uninstall` in the old repo does both), and
     `~/.config/LIVE Studio for Linux` (holds an old TikTok session). The
     app was still running.
   - `~/Projects/Apps/tiktok-live-studio-linux` (502 MB, includes a local
     `vertical-canvas` branch). Note: its `src/obs.js` was handy for checking
     OBS idle state over obs-websocket before restarts.
   - `tiktok_live_studio_repo/` and `configure_tiktok_scene.py` in
     `~/.gemini/antigravity/scratch/obs-webcam-controller/` (unreferenced).
   - `studio_deck.py` there still starts `LiveAccountsBridge` (duplicate chat
     reading on port 4456): pass `bridge=None` and don't start it, after a
     backup copy; restart `systemctl --user restart obs-studio-streamdeck`.
     That folder is not a git repo. Leave the camera controller and the
     stream deck/FX features alone.
   - `~/.config/obs-studio/plugin_config/vertical-canvas/config.json.before-tiktok`.
4. **"Multi-Chat & Alerts Control" browser dock** in
   `~/.config/obs-studio/user.ini` (`ExtraBrowserDocks`) still points at
   `http://127.0.0.1:4456/streamer_dock.html`; change to 4457 while OBS is
   closed (OBS rewrites user.ini on exit).

## Working notes

- Before restarting OBS, check nothing is streaming or recording (main
  output, recording, and Vertical Canvas `status`), then `kill -TERM` the
  OBS pid, wait, and relaunch `setsid nohup /usr/bin/obs`.
- Screenshots: `cosmic-screenshot --interactive=false --modal=false
  --notify=false --save-dir <dir>`; delete them afterwards.
- OBS WebSocket: 127.0.0.1:4455, password in
  `~/.config/obs-studio/plugin_config/obs-websocket/config.json` (don't print it).
- The user's handles: Twitch Recorded01, YouTube @RealMadeByWilson, TikTok
  calebwilson6766.
