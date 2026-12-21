# M1 milestone report: foundation, device layer, first DSP

From: CEO. To: Mason. Date: 2026-12-21. **Status: approved by Mason on 2026-12-21. S1 in the VM approved the same day.** The S1 and S2 run 3 results are added once they're in.

## Summary
M1 is done except the last format-setting test (S2 run 3), which waits on the fixed build reaching the VM. Everything else in M1 passed. Most of M2 is also built and tested (see M2 progress). No agent was warned or fired.

## What shipped
| Area | Result | Proof |
|---|---|---|
| Repo + CI | C++20 CMake project; CI on every push: Linux gcc, Linux clang, Windows MSVC; guard that keeps OS headers out of portable code | All recent CI runs green |
| Device layer | Lists every device, its format, the formats the hardware accepts, and hot-plug events | Run on your PC: 52 endpoints; MOONRIVER 3 accepts 21 formats 44.1-384 kHz; unplug/replug seen in 33 ms |
| `resdev` tool | `list`, `formats`, `watch`, plus the S2 test commands `setformat`/`restore` (refuse to run without `--yes`, always back up the original) | docs/qa/device-test-plan.md |
| Tray app + test window | Tray icon; settings window that shows devices and updates live | Measured on your PC (below) |
| DSP (M2 work done early) | Parametric EQ (32 bands, M/S), graphic EQ 10/31, true-peak limiter, dither, glitch-free graph swap, our own resampler | 11 test suites, 300,000+ checks, including "no memory allocation on the audio thread" |

## Numbers against budget
| Gate | Budget | Measured | Status |
|---|---|---|---|
| Tray idle RAM | < 40 MB total | 2.5 MB private, 13.7 MB working set | Well under |
| Settings window open | (not budgeted) | 41 MB, freed on close | OK |
| Cold start | < 1 s | 34 ms warm; first launch ever 27 s (Windows scanning an unsigned exe) | Warm OK; first launch is risk R14, fixed by code signing |
| Resampler quality / CPU | best-in-class | THD+N −158 dB at 86 ns/sample (libsamplerate best: 592 ns) | Better than the reference at 1/7 the CPU |
| Limiter | no inter-sample peak over ceiling | ≤ ceiling +0.1 dB on an independent 8× meter | Pass |
| Full-rack CPU, added latency | < 5%, < 10 ms | Not measurable until the APO exists (M3) | — |

## Spikes (research questions)
| Spike | Answer |
|---|---|
| S2 Setting the device sample rate/bit depth | Writing the documented setting works without admin, but Windows keeps playing at the old rate, so it isn't enough on its own. The control-panel method (undocumented) crashed because of a compiler issue in our code, now fixed. **Final test pending.** |
| S3 Bluetooth codec | Windows doesn't tell apps which codec (AAC, aptX, LDAC) is in use. The UI will say "not reported by Windows" instead of guessing. |
| S4 Resampler | Our own beats the open-source options, so no dependency. |
| S5 UI toolkit | Win32 tray + Dear ImGui window fits the RAM budget with a large margin. Stack kept. |
| S6 Bench plan | Written (docs/qa/bench-plan.md); reference machines are your PC (read-only) and the VM capped to 2 cores as a "mid-range" stand-in. |

## Test VM
Resonance-Test (Windows 11 in VirtualBox) is set up, with VB-Cable as a virtual sound card and snapshots to roll back to. All format writes happen there, never on your PC.

## Open risks (changes since M0)
- **New R14:** unsigned exes start slowly or can be blocked. Plan: sign every exe and DLL from M3. That will need a signing certificate or Azure Trusted Signing (costs money, your decision later).
- **R3 (undocumented format API):** still open until S2 run 3.
- **R2 (APO loading on current Windows):** spike S1 runs in the VM before M3 and needs admin inside the VM. I'll ask before starting it.
- R1 (kernel driver signing) unchanged: phase 2 only.

## HR summary
Scored 18 task cards; all on track and within budget; no warnings or firings. Honest note: so far I (the CEO) did each role's work myself rather than running separate worker agents, because the work was sequential and small. Every card is logged under the role that owns it (ops/performance-log.md). From M2 on, I can run separate workers for parallel cards if you want, at more token cost.

## M2 progress (done while waiting on S2)
| Card | Result |
|---|---|
| UI-2 Equalizer APO / AutoEQ import + export | Reads and writes Equalizer APO text, including AutoEQ and REW exports. Keeps every supported field exactly; lines we don't support yet (GraphicEQ, Include, Device...) are kept as comments, never dropped. Our filters match Equalizer APO's sound to within 0.000001 dB. |
| UI-2 profile files | One readable `.toml` file per profile (EQ, limiter, optional device for auto-switching). Bad files are refused with a reason; files from a newer version are not misread. |
| FX-1 effects rack | Effects can be switched on/off and mixed wet/dry without clicks; a reverb or delay rings out after you switch it off, then costs no CPU. Latency stays constant. Limiter is always last. |
| QA-1 harness + bench | Test harness proven to catch a 3% filter error and a 0.01 dB gain error. CPU bench: 10-band EQ + 31-band graphic EQ + limiter = **1.2% of one core** on a slow 2.3 GHz server core (budget 2%). |

CI is green on Linux gcc, Linux clang and Windows MSVC. 48 test cases, 322,000 checks.

## Next
1. S2 run 3 in the VM (needs the new resdev.exe in vm-share), then PLT-4 (format setting in the app).
2. **S1, the APO spike, in the VM.** This installs a test audio effect DLL into the VM's audio engine and needs admin inside the VM (never on your PC). It's the gate for M3. I'll ask before starting.
3. Linear-phase EQ option, and the tray's EQ page using the new import.
