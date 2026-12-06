# Agent brief — paste this into Antigravity / Claude Code on the Windows machine

You are continuing a project called **SignalPirate**: a visual, drag-and-drop patch bay for Windows audio.

**The problem.** Windows has no visual patch bay. Per-app audio routing is buried in Settings; there is no single surface showing which programs are playing to which devices, and no way to reroute by dragging. This app is that surface.

**What exists already** (in this folder):
- `README.md` — the concept and the honest technical landscape.
- `SPEC.md` — full spec: UI layout, interactions, engineering notes, acceptance criteria. **Read it first.**
- `src/` — a C# / .NET 8 / WPF skeleton using NAudio: device and session enumeration is wired, the bay window is stubbed, and `RoutingService.cs` contains the `IPolicyConfig` COM interop used for default-device switching.

**Your job, in order:**
1. Get `src/` building and running: `dotnet run`. Fix whatever the move to this machine broke.
2. Verify enumeration against reality: the device list and program (audio session) list must match what Windows Sound settings shows on this machine.
3. Wire the drag gesture: dragging a program block onto a playback device block calls the routing service.
4. Attack the central research problem empirically: per-app device assignment through the Core Audio policy layer. Determine what actually persists a per-app endpoint on this Windows build. Prototype small, verify against the real Settings UI, and write down what you learn in `SPEC.md` under Open Questions.
5. Keep the UI honest: after any routing attempt, re-read the real state and display that — never display the *intended* state as if it were fact.

**Constraints:**
- Function first, looks second — but the routing must be *visible* (a line or clear label from each program to its current device). Visibility is the product.
- No drivers, no admin-required tricks, no telemetry, no accounts.
- Do not start Phase 2 (WASAPI loopback app-to-app patching) until Phase 1's acceptance criteria in `SPEC.md` all pass on this machine.
- The human's approach for this project: "solve by insight with zero source data" — reason from how the system must work, test the smallest possible probe, and let the machine tell you the truth.

**Definition of done for this session:** the app runs on this machine, lists real devices and real programs, and the default playback device can be changed from the bay.
