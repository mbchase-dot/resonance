# M1 milestone report: foundation, device layer, first DSP

From: CEO. To: Mason. Date: 2026-12-21. **Status: approved by Mason on 2026-12-21. S1 in the VM approved the same day.**

## Correction after approval (2026-12-21)
The version you approved said the early M2 work was "built and tested" and all cards were on track. I had graded that work myself. An independent QA agent then rechecked it: **1 card passed, 4 passed with issues, 4 failed** (parametric EQ, graphic EQ, limiter, graph swap). Details: docs/qa/QA-RECHECK-1.md. Rows below are corrected. M1's own cards (device layer, tray app) were not part of that recheck.

## Summary
M1 is done, including both VM tests (S2 format setting and S1 audio effect). Early M2 work is written but **not accepted**: see the correction above. No agent was warned or fired.

## What shipped
| Area | Result | Proof |
|---|---|---|
| Repo + CI | C++20 CMake project; CI on every push: Linux gcc, Linux clang, Windows MSVC; guard that keeps OS headers out of portable code | All recent CI runs green |
| Device layer | Lists every device, its format, the formats the hardware accepts, and hot-plug events | Run on your PC: 52 endpoints; MOONRIVER 3 accepts 21 formats 44.1-384 kHz; unplug/replug seen in 33 ms |
| `resdev` tool | `list`, `formats`, `watch`, plus the S2 test commands `setformat`/`restore` (refuse to run without `--yes`, always back up the original) | docs/qa/device-test-plan.md |
| Tray app + test window | Tray icon; settings window that shows devices and updates live | Measured on your PC (below) |
| DSP (M2 work done early) | Parametric EQ (32 bands, M/S), graphic EQ 10/31, true-peak limiter, dither, graph swap, our own resampler | **Not accepted yet.** The tests passed but missed real defects (QA-RECHECK-1) |

## Numbers against budget
| Gate | Budget | Measured | Status |
|---|---|---|---|
| Tray idle RAM | < 40 MB total | 2.5 MB private, 13.7 MB working set | Well under |
| Settings window open | (not budgeted) | 41 MB, freed on close | OK |
| Cold start | < 1 s | 34 ms warm; first launch ever 27 s (Windows scanning an unsigned exe) | Warm OK; first launch is risk R14, fixed by code signing |
| Resampler quality / CPU | best-in-class | THD+N −158 dB at 86 ns/sample (libsamplerate best: 592 ns) | Better than the reference at 1/7 the CPU |
| Limiter | no inter-sample peak over ceiling | ≤ ceiling +0.1 dB on an independent 8× meter | **Fail:** peaks stay under the ceiling, but loud audio is turned down 2-5.7 dB too much |
| Full-rack CPU, added latency | < 5%, < 10 ms | Not measurable until the APO exists (M3) | — |

## Spikes (research questions)
| Spike | Answer |
|---|---|
| S2 Setting the device sample rate/bit depth | Writing the documented setting works without admin, but Windows keeps playing at the old rate, so it isn't enough on its own. The control-panel method (undocumented) works without admin and Windows switches at once. That's the one we use. |
| S1 Our own effect in Windows' audio engine | Yes, in the VM: an unsigned test effect lowered a tone by exactly 6.00 dB in two of three slots and uninstalled cleanly. Open: the EFX slot, and reading its shared memory while audio plays (docs/spikes/S1-apo.md). |
| S3 Bluetooth codec | Windows doesn't tell apps which codec (AAC, aptX, LDAC) is in use. The UI will say "not reported by Windows" instead of guessing. |
| S4 Resampler | Our own beats the open-source options, so no dependency. |
| S5 UI toolkit | Win32 tray + Dear ImGui window fits the RAM budget with a large margin. Stack kept. |
| S6 Bench plan | Written (docs/qa/bench-plan.md); reference machines are your PC (read-only) and the VM capped to 2 cores as a "mid-range" stand-in. |

## Test VM
Resonance-Test (Windows 11 in VirtualBox) is set up, with VB-Cable as a virtual sound card and snapshots to roll back to. All format writes happen there, never on your PC.

## Open risks (changes since M0)
- **New R14:** unsigned exes start slowly or can be blocked. Plan: sign every exe and DLL from M3. That will need a signing certificate or Azure Trusted Signing (costs money, your decision later).
- **R3 (undocumented format API):** works today (S2 run 3); the risk that an update breaks it stays, so the app checks before and after each write.
- **R2 (APO loading on current Windows):** proven on one Windows 11 build only. Other versions still to test before M3 ends.
- R1 (kernel driver signing) unchanged: phase 2 only.

## HR summary
No warnings or firings, because no separate agents had been hired: I (the CEO) did each role's work and graded it myself. QA has since overturned 4 of those grades. Real agents started on 2026-12-21. Every card is logged under the role that owns it (ops/performance-log.md).

## M2 progress (written, not accepted: QA found issues in all of these)
| Card | Result |
|---|---|
| UI-2 Equalizer APO / AutoEQ import + export | Reads and writes Equalizer APO text, including AutoEQ and REW exports. Keeps every supported field exactly; lines we don't support yet (GraphicEQ, Include, Device...) are kept as comments. A very long line crashes it (being fixed). Our filters match Equalizer APO's sound to within 0.000001 dB. |
| UI-2 profile files | One readable `.toml` file per profile (EQ, limiter, optional device for auto-switching). Broken files are refused with a reason (QA found some bad values still get through); files from a newer version are not misread. |
| FX-1 effects rack | Effects can be switched on/off and mixed wet/dry without clicks; a reverb or delay rings out after you switch it off, then costs no CPU. Latency stays constant. Limiter is always last. |
| QA-1 harness + bench | Test harness proven to catch a 3% filter error and a 0.01 dB gain error. CPU bench: 10-band EQ + 31-band graphic EQ + limiter = **1.2% of one core** on a slow 2.3 GHz server core (budget 2%). |

CI is green on Linux gcc, Linux clang and Windows MSVC. 48 test cases, 322,000 checks.

## Next
1. Fix every defect QA found, with separate engineers; QA rechecks each fix.
2. Finish S1's two open items in the VM.
3. PLT-4: format setting in the app, using the S2 result.
4. Linear-phase EQ option, and the tray's EQ page using the import.
