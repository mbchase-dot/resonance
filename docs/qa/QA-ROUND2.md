# QA round 2: recheck of fix round 1

By: three separate QA agents (dsp, fx, ui), none of whom wrote the code. Date: 2026-12-21. Code: e623d99 (branch fix/round1). Condensed by the CEO from their reports; numbers are theirs. CI at that commit: GCC, Clang and MSVC green, which again missed the defects below.

| Card | Verdict | In short |
|---|---|---|
| FIX-DSP: EQ (DSP-1, DSP-2) | **PASS** | Zipper worst -154 dBFS (limit -90); D1, D5, NaN fixed |
| FIX-DSP: limiter (DSP-3) | **FAIL** | True peak up to +1.6 dB over the ceiling on full-bandwidth material (L1) |
| FIX-DSP: pre-amp auto-protection | PASS WITH ISSUES | Accurate to 0.0004 dB on realistic sets; not connected to anything yet |
| FIX-FX: graph swap (DSP-4) | PASS WITH ISSUES | Worst -99.1 dBFS (limit -80); changes are heard 1.1 to 1.5 s late (F1) |
| FIX-FX: resampler (DSP-S4) | PASS WITH ISSUES | 48 → 44.1 about -144 dB or better; large down-ratios alias badly (F6) |
| FIX-FX: rack (FX-1), tools (QA-1) | PASS WITH ISSUES | Guards clean under ASan, UBSan, TSan; F4, F7 |
| FIX-UI: importers (UI-2) | **FAIL** | A 151-byte TOML file ends the program (U1). All else in the card passes; 44 real AutoEQ files import within 5e-9 dB |
| FIX-PLT: S1 run 3 tool | PASS WITH ISSUES | Safe for a real PC and other devices; V1 to V4 must be fixed before the VM run |

## Limiter: worst true peak against the ceiling (Kaiser-128 meter, 44.1 and 48 kHz)
| Signal (synthetic) | dB over |
|---|---|
| Anything limited to 18 kHz (260 random runs) | -0.03 |
| Pink noise | +0.32 |
| Hard-clipped mix, 20 kHz low-pass | +0.19 |
| Drum and synth mix with noise hi-hats | +1.03 |
| The same mix hard-clipped at the session rate | +1.30 |
| That mix through a +12 dB high shelf | +1.56 |
| Naive 7 kHz square wave, 44.1 kHz | +0.96 |
| White noise, bursts / clipped | +0.69 / +1.08 |

No sample exceeds the ceiling, and at the default -1 dB ceiling a DAC should stay below 0 dBFS. The code before round 1 was also +1.9 dB over on the clipped mix; the first recheck missed that. Tried on a scratch copy: 96 taps per phase with beta 5 gives +0.05 dB for 51 us instead of 28 us per 10 ms block and 0.67 ms more latency.

## Defects
**Block the merge**
- **L1** limiter.hpp `kTapsPerPhase`, limiter.cpp `beta`: ceiling exceeded, as above. Needs a full-band test.
- **U1** profile.cpp:29: `TOML_ASSERT` throws, but toml++ asserts inside `noexcept` functions, so `a = 2020-01-0` + 115 underscores + `1 23:00:00` calls `std::terminate`. Brought in by the fix.

**Fix before the VM run**
- **V1** run-s1.cmd has no `pause` at the end or on refusal, so the result closes with the window.
- **V2** `s1tool cleanup` during `run3` deletes the backup; run3 then reports a false "PASS, everything is back" (s1_run3.cpp:164). Needs a named mutex, and FAIL when the backup is missing after a change.
- **V3** a failed baseline reports "NOT EVERYTHING WAS PUT BACK" (exit 3) though nothing changed; should be exit 2 (s1_run3.cpp:406, 424).
- **V4** `if errorlevel 1` misses negative exit codes, so a crashed cleanup goes unseen (run-s1.cmd:22, 67).

**Fix later**
- **L2** steep shelves ring forever: biquad.cpp:45 clamps a root to 0, which puts the poles on the unit circle (shelf S above 5.0 at 12 dB, 2.8 at 18 dB; `kQ` accepts 40). `auto_preamp_db` then returns -inf, which `GainEffect` ignores.
- **L3** sample_guard.hpp:15 mutes finite samples above +120 dBFS; the limiter should clamp them.
- **L4** auto-protection is not called by anything outside res_dsp, and the pre-amp stops at -60 dB silently.
- **L5** (not new) one jump from about 7-19 kHz to 20-50 Hz can overshoot by up to 29 dB on a tone; under 1 dB when dragged.
- **F1** swaps are heard after 1.1 to 1.5 s (10 s with a 5 s reverb), and each new swap restarts the wait: one every 100 ms is first heard after 11 s. Recommended: keep the last seconds of input in a ring, let the control thread run the new graph over them faster than real time, catch up the last blocks, then crossfade. Prototype: residual -121 dBFS or better, heard after 30 to 110 ms, 0.43 us per block, 0.77 MB for 2 s of 48 kHz stereo.
- **F2** above -80 dBFS at extreme EQ settings (20 Hz, Q 40, +30 dB with limiter: -43 dBFS).
- **F3** a parameter sent while a new graph is being built or measured is lost unless the caller also sets it on that graph.
- **F4** a swap cuts the tail of a bypassed effect (rack.cpp:48).
- **F5** `submit()` can hold the control thread for 4.2 s with a 9 s reverb; the heartbeat limit is 2 s.
- **F6** resampler taps must grow with the ratio: worst alias below 20 kHz is -57.5 dB at 192 → 48 and -28.8 dB at 192 → 44.1. 256 taps give -147 dB at 192 → 48.
- **F7** rt_guard does not see locks, sleeps, file writes or mmap; on Windows it sees only new and delete.
- **U2** `é = 1` reaches `TOML_UNREACHABLE` (undefined behaviour). **U3** a 4 MB token of repeated Q takes 27.5 s (eq_profile.cpp:216). **U4** the "Fc 105.000 Hz" warning does not explain that Equalizer APO reads 105000. **U5** lowercase keywords are applied though Equalizer APO ignores them. **U6** corner shelves whose centre falls below 1 Hz are clamped silently.
- **V5** `kApoErrAlreadyLocked` should be 0x887D000A. **V6** cleanup overwrites the interrupted run's log; a damaged backup makes cleanup return 3 forever. **V7** run-s2-test.cmd has no VM guard.

**Tests that did not notice a deliberate break:** pre-amp ramp removed; ring-out checked on the left channel only; fade not cancelled on undo; limiter release change ignored; auto_preamp refining only the highest point; graph not reset after measuring; warm-up cap ignored; `Rack::reset()` skipping effects or keeping the dry delay; no FTZ in the resampler; `TOML_ASSERT` made a no-op.

## Not checked
Real music, listening tests, ARM, MSVC run-time behaviour beyond the repo tests, the real Windows audio engine.
