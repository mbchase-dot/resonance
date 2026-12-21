# M1 milestone report: foundation, device layer, first DSP

From: CEO. To: Mason. Date: 2026-12-21. **Asks for: sign-off on M1, and OK to continue M2.**

## Summary
M1 is done except the last format-setting test (S2 run 3), which waits on the fixed build reaching the VM. Everything else in M1 passed, and most of the M2 DSP work is already built and tested. No agent was warned or fired.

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
Scored 15 task cards; all on track and within budget; no warnings or firings. Honest note: so far I (the CEO) did each role's work myself rather than running separate worker agents, because the work was sequential and small. Every card is logged under the role that owns it (ops/performance-log.md). From M2 on, I can run separate workers for parallel cards if you want, at more token cost.

## Next (M2)
Config + Equalizer APO/AutoEQ preset import (UI-2), effects rack host (FX-1), offline sweep/null harness and CPU bench (QA-1), then S1 in the VM. Format setting (PLT-4) is built once S2 is signed off.
