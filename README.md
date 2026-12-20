# OBS Live Suite

Native OBS Studio plugin for simultaneous **TikTok + Twitch + YouTube** live streaming:

- **TikTok LIVE Dock:** Log in via built-in browser window, create LIVE rooms directly from OBS, and push fresh RTMP keys straight into **Aitum Vertical** (no TikTok LIVE Studio required).
- **Unified Multi-Platform Chat & Moderation Dock:** Read and reply across Twitch, YouTube, and TikTok, view live viewer counts + gifts/follows/subs inline, and right-click any message to **Delete, Timeout/Mute, Ban/Block, or Mod/Unmod**.
- **Clean On-Screen Overlays (`http://127.0.0.1:4457/`):**
  - `stream_chat.html` — Borderless transparent floating chat
  - `stream_hud.html` — Minimalist floating toast alerts & low-profile goal bar
  - `tiktok_stats.html` — Compact vertical viewers / likes / gifts / goal bar

## Install on Windows
1. Download **`obs-live-suite-windows-x64.zip`** from the latest [Releases](../../releases) page.
2. Unzip it and double-click **`INSTALL_OBS_LIVE_SUITE.bat`**.
3. Restart OBS Studio — you'll see the **TikTok LIVE** and **Multi-Platform Chat** docks under **Docks**.

## Build & Install on Linux
```bash
make -j && make install
```
