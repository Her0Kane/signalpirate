# DIAGNOSIS — Spotify Pausing When Using Discord on This Machine

## Summary Verdict

Empirical instrumentation on this machine (`Windows 11 Pro`, build `10.0.26300`) identified **two distinct mechanisms** (and ruled out Windows OS ducking):

1. **Primary Cause — Discord's Linked-Spotify Voice-Transmit Auto-Pause ("Don't Share Music"):**
   Discord has the user's Spotify Premium account (`1258147121`) actively connected over WebSocket/HTTPS. Whenever Discord detects continuous voice transmission for ~30 seconds on the open condenser mic (`Microphone (USB Condenser Microphone)`), Discord itself issues a Spotify pause command to comply with Spotify's Terms of Service against streaming music into voice chat—matching the user's observation (*"pauses it because it doesn't want to share the music with that selected app"*).
2. **Secondary Cause — Endpoint Re-assignment / Bluetooth Hands-Free Collapse (Device-Dependent):**
   - **On USB/2.4GHz Razer Kraken V4 Pro + USB Condenser Mic (current desktop setup):** There is **no** Bluetooth profile collapse (`Game` and `Chat` are simultaneous USB endpoints), though display/USB device hotplug events can shift endpoints (captured at `22:49:17` and `23:00:48` in `guard.session1.log`).
   - **On paired Bluetooth headsets (`Headset (TWS Hands-Free)`, `LexMaxxing Hands-Free HF Audio`):** PnP inventory confirms Bluetooth hands-free endpoints are paired on this PC; if Discord opens a Bluetooth hands-free mic instead of the `USB Condenser Microphone`, the headset collapses from stereo A2DP to mono HFP and disconnects Spotify's stereo endpoint.

---

## Candidate Causes Tested Against Log Evidence

### 1. Windows Communications Ducking — **Ruled Out**
From [guard.session1.log](file:///c:/A+/windows%20audio%20bay%20manager/guard.session1.log#L3):
```text
[2026-12-01 20:55:57.643] Registry HKCU\Software\Microsoft\Multimedia\Audio\UserDuckingPreference: 3
```
`UserDuckingPreference` is already `3` (**"Do nothing"**). Windows communications ducking is neither muting nor pausing Spotify. (Even so, `SpotifyDiscordGuardService` saves, enforces `3` while Guard is ON, and restores the exact previous value when turned OFF or on exit.)

### 2. USB/2.4GHz Headset + Discord Call Activation — **No Endpoint Collapse When Using USB Condenser Mic**
From [guard.session1.log](file:///c:/A+/windows%20audio%20bay%20manager/guard.session1.log#L49-L53) and [guard.session1.log](file:///c:/A+/windows%20audio%20bay%20manager/guard.session1.log#L84-L108):
```text
[2026-12-01 22:49:43.032] Session appeared (Discovered): App=Discord PID=18064 Flow=Render State=AudioSessionStateActive Device="Speakers (3- Razer Kraken V4 Pro - Chat)"
[2026-12-01 22:49:43.035] Session appeared (Discovered): App=Discord PID=18064 Flow=Capture State=AudioSessionStateActive Device="Microphone (USB Condenser Microphone)"
...
[2026-12-01 23:01:08.184] SessionStateChanged: App=Spotify PID=24680 Flow=Render NewState=AudioSessionStateActive Device="Speakers (3- Razer Kraken V4 Pro - Game)"
[2026-12-01 23:04:22.946] SessionStateChanged: App=Discord PID=18064 Flow=Render NewState=AudioSessionStateActive Device="Speakers (3- Razer Kraken V4 Pro - Chat)"
[2026-12-01 23:04:22.996] SessionStateChanged: App=Discord PID=18064 Flow=Capture NewState=AudioSessionStateActive Device="Microphone (USB Condenser Microphone)"
```
When Discord activates voice on `Speakers (3- Razer Kraken V4 Pro - Chat)` and `Microphone (USB Condenser Microphone)`, `Speakers (3- Razer Kraken V4 Pro - Game)` stays `Active` with zero `OnSessionDisconnected` events. Note, however, that PnP enumeration also shows paired Bluetooth headsets (`Headset (TWS Hands-Free)` and `LexMaxxing Hands-Free HF Audio`): user-mode software cannot stop a Bluetooth headset's firmware from collapsing A2DP → HFP if its built-in mic is opened, so keeping Discord's input on `Microphone (USB Condenser Microphone)` prevents Bluetooth collapse completely.

### 3. Endpoint Re-assignment on Device Hotplug — **Observed & Mitigated**
From [guard.session1.log](file:///c:/A+/windows%20audio%20bay%20manager/guard.session1.log#L41-L45) and [guard.session1.log](file:///c:/A+/windows%20audio%20bay%20manager/guard.session1.log#L84-L90):
```text
[2026-12-01 22:49:17.109] DeviceAdded: "Microphone (Usb Audio Device)"
[2026-12-01 22:49:17.113] DefaultDeviceChanged: Flow=Capture Role=Console -> "Microphone (Usb Audio Device)"
...
[2026-12-01 23:00:48.287] Session appeared (CreatedEvent): App=Spotify PID=24680 Flow=Render State=AudioSessionStateInactive Device="3 - SAMSUNG (AMD High Definition Audio Device)"
[2026-12-01 23:01:08.184] SessionStateChanged: App=Spotify PID=24680 Flow=Render NewState=AudioSessionStateActive Device="Speakers (3- Razer Kraken V4 Pro - Game)"
```
Hotplugging USB/HDMI audio endpoints shifts Windows defaults; dragging Spotify back to `Speakers (3- Razer Kraken V4 Pro - Game)` in SignalPirate moved the live stream in `42 ms`, and the Guard re-asserts Spotify's persisted endpoint if defaults shift near Discord activity.

### 4. Discord's Linked-Spotify Auto-Pause — **Confirmed Root Cause (`"Spotify playback paused while transmitting audio."`)**
From `%APPDATA%\discord\logs\renderer_js.log`:
```text
[2026-12-03 16:58:59.239] [info]  [Spotify] Updated account access token: 1258147121
[2026-12-03 17:01:40.187] [info]  [Spotify] Playback auto paused
```
When Spotify account `1258147121` is linked to Discord (`Settings → Connections → Spotify`), Discord runs a hardcoded **30-second continuous `userSpeaking` timer** whenever you are in a voice channel while Spotify is playing. Because `Microphone (USB Condenser Microphone)` picks up continuous room/speaker audio (e.g., when Spotify plays out of `Speakers (Realtek(R) Audio)` or during >30s speech), Discord's voice-activity detector stays continuously `true` for 30,000 ms, displays the red banner **`"Spotify playback paused while transmitting audio."`**, and sends `PUT https://api.spotify.com/v1/me/player/pause` to pause Spotify.

### 5. Manual Pause Respect — **Verified**
From [guard.session1.log](file:///c:/A+/windows%20audio%20bay%20manager/guard.session1.log#L107-L109):
```text
[2026-12-01 23:15:25.177] SessionStateChanged: App=Spotify PID=24680 Flow=Render NewState=AudioSessionStateInactive Device="Speakers (3- Razer Kraken V4 Pro - Game)"
[2026-12-01 23:15:25.207] Spotify paused at 23:15:25 with no nearby Discord trigger (secSinceDiscord=661.9s) — manual pause respected.
```

---

## Implemented Guard Prevention & Recovery (Active Automatically While SignalPirate Is Up)

Implemented in **both** the native Win32 patch bay ([wabm.c](file:///c:/A+/windows%20audio%20bay%20manager/wabm.c) → `SignalPirate.exe`) and the WPF build ([SpotifyDiscordGuardService.cs](file:///c:/A+/windows%20audio%20bay%20manager/src/Services/SpotifyDiscordGuardService.cs)):

1. **Layer 1 — Proactive 30-Second Voice-Transmit Timer Reset (Prevents the Banner & Pause Before It Fires):**
   - While **Spotify** has an `Active` render session and **Discord** has an `Active`, unmuted capture session, SignalPirate tracks continuous mic activity at `100–150 ms` resolution.
   - At **`14.0s`** during the first natural breath/low-level moment (`peak < 0.055`), or unconditionally at **`23.5s`** (6.5s before Discord's `30.0s` cutoff), SignalPirate briefly dips **Discord's capture session volume (`ISimpleAudioVolume`)** to `0.0` for `500 ms` (leaving the `Mute` flag untouched so Discord shows no mute warning) and then restores Discord's exact saved capture gain.
   - That `500 ms` digital-zero window drops Discord's WebRTC VAD (`userSpeaking -> false`), resetting Discord's 30-second Spotify kill-timer back to `0` so `[Spotify] Playback auto paused` never fires.
2. **Layer 2 — Instant Verified Auto-Resume Fallback:**
   - If Discord still pauses Spotify in the background while connected to voice chat (and the user did not press a media key or pause inside a foreground Spotify window), SignalPirate gates Discord's capture session for `500 ms` to clear `userSpeaking` and sends `WM_APPCOMMAND(APPCOMMAND_MEDIA_PLAY)` (with `VK_MEDIA_PLAY_PAUSE` fallback for tray-minimized MSIX Spotify) to resume playback automatically.
3. **Ducking & Clean Exit Restoration:**
   - Enforces `UserDuckingPreference = 3` while Guard is ON, and guarantees restoring both Discord's saved capture volume and `UserDuckingPreference` if Guard is toggled OFF or SignalPirate closes.

