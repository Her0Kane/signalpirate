# SPEC — SignalPirate

## Product in one line

A drag-and-drop visual patch bay that shows Windows audio devices and the programs using them, and lets the user route programs to devices by dragging.

## The user

Lex: streamer, DJ-in-training (Serato), gamer, voice-chat regular. Runs multiple audio devices (headphones, speakers, mic, virtual devices). Current pain: Windows scatters routing across Settings pages and a legacy mixer; there is no single visual surface that answers "what is playing where, and how do I move it?"

## UI design

```
┌──────────────────────────── SignalPirate ───────────────────────────┐
│  PLAYBACK DEVICES (the bay)                                         │
│  ┌──────────┐  ┌──────────┐  ┌──────────┐  ┌──────────┐            │
│  │ Headset  │  │ Speakers │  │ Monitor  │  │ VB-Cable │            │
│  │ (default)│  │          │  │          │  │          │            │
│  └──────────┘  └──────────┘  └──────────┘  └──────────┘            │
│                                                                     │
│  PROGRAMS (drag onto a device)                                      │
│  ┌────────┐ ┌────────┐ ┌────────┐ ┌────────┐ ┌────────┐            │
│  │ Chrome │ │Discord │ │ Serato │ │  Game  │ │ Spotify│            │
│  └────────┘ └────────┘ └────────┘ └────────┘ └────────┘            │
│                                                                     │
│  RECORDING DEVICES                       PROGRAM INPUTS             │
│  ┌──────────┐  ┌──────────┐              (Phase 2)                  │
│  │ Mic      │  │ Headset  │                                        │
│  └──────────┘  └──────────┘                                        │
└─────────────────────────────────────────────────────────────────────┘
```

- Devices are fixed slots in the bay (they change rarely). Programs are movable blocks (they come and go).
- A program block shows: app icon, app name, which device it is currently assigned to, and a live level meter if cheap to add (session peak meter is available from Core Audio).
- Drag program → playback device: assign that program's output to that device.
- Drag program → recording device (or a mic → program, direction TBD in testing): assign input.
- A cable line drawn from program to its current device makes the routing *visible* — that visibility is the product.

## Interactions

1. **Drag to route.** The core gesture. Everything else is secondary.
2. **Click a device → "Set as default"** for playback or recording.
3. **Presets (Phase 2):** named layouts, one-click recall.
4. **Refresh:** devices and sessions update live (device add/remove notifications; poll sessions every few seconds at most).

## Engineering notes

### Enumeration (Phase 1, in the skeleton)
- `MMDeviceEnumerator.EnumerateAudioEndPoints(DataFlow.Render | Capture, DeviceState.Active)` for devices.
- Per render device, `device.AudioSessionManager.Sessions` gives the audio sessions; each session exposes a process ID → resolve to the app name/icon via `Process.GetProcessById`.
- NAudio wraps all of this. Do not hand-roll COM for enumeration.

### Routing (the real work)
- Default-device switching: `IPolicyConfig.SetDefaultEndpoint(deviceId, role)` for Console / Multimedia / Communications roles. Interop skeleton included in `RoutingService.cs` (community-standard interface definition, as used by EarTrumpet-class tools).
- Per-app assignment: Windows stores per-app device preferences through the same policy layer. Investigate `IPolicyConfig` extensions and how current Windows builds persist per-app endpoints (registry-backed under the audio policy store). **This is the project's central research task — "solve by insight," verify empirically on the machine, do not assume.**
- Fallback if per-app policy proves brittle: Phase 1 ships with default-device switching + full visibility, which is already more than Windows gives you.

### True patching (Phase 2)
- App-to-app audio requires moving samples: WASAPI loopback capture from a render device → buffer → render to a capture-side endpoint (or a virtual cable endpoint).
- Latency budget matters (DJ/streaming use). Keep buffers small, run the engine on its own thread, never on the UI thread.
- Out of scope for the MVP. Do not let Phase 2 block Phase 1.

## Non-goals

- No driver development. No kernel anything.
- No macOS/Linux support. Windows only, unapologetically.
- No account, no cloud, no telemetry. It is a local utility.

## Acceptance criteria for Phase 1

1. App launches and lists the machine's real playback and recording devices by name.
2. App lists the real programs currently holding audio sessions, by name.
3. User can set the default playback device from the bay.
4. User can drag a program onto a playback device and the assignment is attempted through the policy layer; the UI shows the program's current device afterward (whether the assignment stuck is verified against the session/device state, not assumed).
5. Closing and reopening the app reflects the machine's actual current state.

## Open questions

- **Per-app policy API behavior on the current Windows build (verified empirically on Windows 11 Pro Build 26300):**
  - `RoGetActivationFactory("Windows.Media.Internal.AudioPolicyConfig", ...)` exposes `IAudioPolicyConfigFactory` (`{ab3d4648-e242-459f-b02f-541c70306324}`, `HR=0x00000000`).
  - Vtable slot 25 (`SetPersistedDefaultAudioEndpoint`) and slot 26 (`GetPersistedDefaultAudioEndpoint`) accept the process ID, `DataFlow`, `Role`, and an `HSTRING` formatted as `\\?\SWD#MMDEVAPI#{deviceId}#{devInterfaceGuid}` (`{e6327cad-dcec-4949-ae8a-991e976a79d2}` for Render, `{2eef81be-33fa-4800-9670-1cd474972c3f}` for Capture; empty `HSTRING` resets to system default).
- **Input (recording) assignment:** Mirrors output assignment through the same `IAudioPolicyConfigFactory` interface using `DataFlow.Capture` and `DEVINTERFACE_AUDIO_CAPTURE` (`{2eef81be-33fa-4800-9670-1cd474972c3f}`).
- Icon extraction per process (straightforward via Win32, cache per executable path).
