# Spike S5: UI toolkit memory and start-up budget

Owner: UI Engineer. Status: **done. Win32 tray + Dear ImGui (D3D11) window created on demand is accepted.**

## Setup
`ResonanceTray.exe` (MinGW-w64 release build, static runtime, 2.0 MB), measured on Mason's PC (Ryzen 7 9850X3D, Win11 Pro N 26300) on 2026-12-21. The tray lists devices live; the window is created on open and its D3D11 device and ImGui context are destroyed on close.

## Results
| State | Working set (median / max) | Private bytes (median / max) | CPU |
|---|---|---|---|
| Tray only, window never opened (30 s) | 13.7 / 13.7 MB | 2.5 / 2.5 MB | 0% |
| Window open (20 s) | 40.9 / 40.9 MB | 34.3 / 34.3 MB | 5.5% of one core (vsync-paced) |
| Window closed again (20 s) | 1.8 / 1.8 MB | 4.1 / 20.9 MB (settles in ~1 s) | 0% |

Start to tray icon (`--measure`): 32.6–48.0 ms over 9 warm launches (median 33.8 ms). **The first launch of the new exe took 27.2 s** (see below).

## Against the budget (brief section 1.1)
- **Idle RAM < 40 MB:** tray uses 2.5–4 MB private, 14 MB working set. Plenty of room for the engine's share in audiodg. ✅
- **Cold start < 1 s:** ✅ for warm launches. True cold start after reboot not yet measured.
- **Window open:** 41 MB is over 40 MB, but the budget applies to idle. Rendering CPU while open (5.5% of a core) should drop by rendering only on input/meter changes; tracked for M6 polish.

## Issues found and fixed
- A plain `taskkill` couldn't close the app: the hidden window was message-only, so it never got `WM_CLOSE`. Now a hidden top-level tool window that quits on `WM_CLOSE`/`WM_ENDSESSION`. Also re-adds the tray icon when Explorer restarts.
- Long names were cut off: table columns now stretch.

## Open
- **27 s first launch.** Most likely a one-time reputation/cloud scan of a new unsigned exe (Smart App Control / Defender); nothing in the event logs confirmed it. Reinforces architecture §7: sign every exe (Authenticode). Re-test after a reboot to separate "first run of this file" from "first run after boot".
- Hot-plug and format probe buttons in the window not yet clicked on real hardware (the same code paths passed in `resdev`).
