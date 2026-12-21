# Resonance: Performance log

Kept by: Head of People. Every closed task card gets one row.

**Scoring:** ✅ On track: passes acceptance within budget. ⚠️ Underperforming: fails acceptance twice, more than 50% over budget, breaks the build, ignores the architecture, invents APIs, or loops without progress.
**Process:** 1st strike = written warning (what went wrong with evidence, corrected expectation, one more attempt with a fixed budget). 2nd strike = fired, handoff note written, replacement hired with that note in its brief. QA is never struck for blocking a merge.

## Card scores

**Note (2026-12-21):** every row marked "CEO (acting ...)" was done and graded by the same agent. QA agent #1 rechecked the M2 rows (docs/qa/QA-RECHECK-1.md) and its verdict replaces the self-grade. Rows without a QA verdict are still self-graded.

| Date | Agent | Card | Budget | Used | Acceptance | Score | Notes |
|---|---|---|---|---|---|---|---|
| 2026-12-21 | CEO (acting Architect) | ARC-1 repo skeleton + CI | 15 | ~12 | CI green on Windows MSVC, Linux gcc/clang; OS-header check catches a planted include | ✅ | Took 5 CI rounds to fix toolchain differences (VS generator, doctest, MSVC warning). |
| 2026-12-21 | CEO (acting Architect) | ARC-2 interface headers | 10 | ~4 | Headers compile in all targets | ✅ | Builders confirm at their first cards. |
| 2026-12-21 | CEO (acting Platform) | PLT-1 enumeration | 12 | ~5 | Ran on Mason's PC: 52 endpoints, states correct, no crash | ✅ | |
| 2026-12-21 | CEO (acting Platform) | PLT-2 format probe | 10 | ~3 | MOONRIVER 3: 21 int formats 44.1-384 kHz accepted | ✅ | 352.8 kHz was missing from candidates; added. |
| 2026-12-21 | CEO (acting Platform) | PLT-3 hot-plug | 8 | ~4 | Mason unplugged/replugged MOONRIVER 3: state + default events within 33 ms; same endpoint id after replug | ✅ | Output was buffered when redirected; fixed. |

| 2026-12-21 | CEO (acting UI) | UI-S5 toolkit spike + UI-1 test window | 10 + 10 | ~8 | Idle 2.5 MB private / 14 MB WS; warm start 34 ms; window frees memory on close | ✅ | Graceful quit bug and cut-off columns found on hardware; fixed. |
| 2026-12-21 | CEO (acting DSP) | DSP-1 parametric EQ | 20 | ~8 | Analytic vs processed within 0.05 dB at 44.1-192 kHz; no clicks; null test | ~~✅~~ ❌ QA: FAIL | Tests caught a wrong Butterworth pole angle for odd orders before merge. |
| 2026-12-21 | CEO (acting DSP) | DSP-2 graphic EQ | 6 | ~2 | ISO centres, centre gain ±0.002 dB, flat = bit-identical | ~~✅~~ ❌ QA: FAIL | |
| 2026-12-21 | CEO (acting DSP) | DSP-3 true-peak limiter | 12 | ~4 | Independent 8x TP meter ≤ ceiling +0.1 dB; no sample over ceiling | ~~✅~~ ❌ QA: FAIL | Detection delay alignment fixed during development. |
| 2026-12-21 | CEO (acting DSP) | DSP-4 graph + atomic swap | 12 | ~3 | Crossfaded swap, no step above clean slope; old graph freed off rt thread | ~~✅~~ ❌ QA: FAIL | |
| 2026-12-21 | CEO (acting DSP) | DSP-5 dither | 4 | ~1 | On LSB grid, unbiased, noise 1/4 LSB² | ~~✅~~ ✅ QA: pass | |
| 2026-12-21 | CEO (acting DSP) | DSP-S4 resampler shootout | 10 | ~4 | Report written; own resampler beats libsamplerate BEST on THD+N at 1/7 the CPU | ~~✅~~ 🔁 QA: pass with issues | |
| 2026-12-21 | CEO (acting Tech Writer) | TW-1 licenses inventory | 6 | ~1 | Every dependency in the build has a row; unclear data sets flagged (HRTF, AutoEQ data) | ✅ | Architect check: imgui, doctest, MinGW runtime all listed. |
| 2026-12-21 | CEO (acting QA) | QA-2 M1 device test plan | 6 | ~1 | Covers enumeration, formats, hot-plug, no-device case, S2 writes, with results | ✅ | Two S2 rows pending run 3. |
| 2026-12-21 | CEO (acting UI) | UI-2 part 1: Equalizer APO / AutoEQ import + export | 12 | ~3 | Round-trip keeps every supported field exactly; unsupported lines kept as comments; engine response = Equalizer APO's within 1e-6 dB at 44.1-192 kHz; real AutoEQ file round-trips | ~~✅~~ 🔁 QA: pass with issues | Part 2 done same day: TOML profile format (toml++), round-trip exact, clamps and refuses future schemas. Needed two DSP changes (LPQ/HPQ resonance, shelf S > 1). |
| 2026-12-21 | CEO (acting Effects) | FX-1 rack host | 15 | ~3 | Bypass/wet-dry click-free; bypassed echo finishes its tail then costs 0 CPU; latency constant; limiter pinned last; 0 allocations | ~~✅~~ 🔁 QA: pass with issues | CPU meter vs external profiler (10%) to be checked on Windows at M3. Reorder = graph swap (already tested). |
| 2026-12-21 | CEO (acting QA) | QA-1 test harness + res_bench | 15 | ~3 | Harness catches a deliberately broken filter (3% freq) and a 0.01 dB gain error; rt-alloc detector catches a planted allocation; res_bench in CI | ~~✅~~ 🔁 QA: pass with issues | |

## Warnings

| Date | Agent | Card | What went wrong (evidence) | Corrected expectation | Retry budget | Outcome |
|---|---|---|---|---|---|---|

## Firings and handoffs

| Date | Agent | Reason | Handoff note | Replacement |
|---|---|---|---|---|
