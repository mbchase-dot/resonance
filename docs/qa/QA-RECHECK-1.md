# QA-RECHECK-1: independent recheck of the self-graded M2 cards

By: QA agent #1 (separate agent, first real hire). Date: 2026-12-21. Code: commit 5dc4772.
Verdicts were formed before reading the performance log or the M1 report. All 48 repo tests passed at the time, so every defect here is also a gap in the tests.

## Verdicts
| Card | Verdict | Why |
|---|---|---|
| DSP-1 parametric EQ | **FAIL** | Filter designs correct (worst 0.0000 dB vs an independent formula). Zipper criterion not met; D1, D3, D5 |
| DSP-2 graphic EQ | **FAIL** | A band disappears while its slider moves (D1). "Curve = sum of bands" is always true for a cascade, so it proves nothing: all bands at +6 dB gives +9.9 dB at 1 kHz |
| DSP-3 limiter | **FAIL** | No true peak over the ceiling, latency right, but over-limits by 2-5.7 dB (D2). Pre-amp auto-protection was never built |
| DSP-4 graph swap | **FAIL** | Swap between identical stateful graphs leaves -16 dBFS residual, limit is -80 (D4). Parameter queue (architecture section 3 rule 3) not drained by GraphHost. Threading is clean (ThreadSanitizer, 226k swaps) |
| DSP-5 dither | PASS | On grid, unbiased, noise about 1/4 LSB² |
| DSP-S4 resampler | PASS WITH ISSUES | Default is 64 taps, spike recommends 128. Main 48→44.1 alias never measured: -125 dB, not -144 dB. `prepare(0, 48000)` succeeds, then `process` loops forever |
| FX-1 rack | PASS WITH ISSUES | Overflows with >16 channels or a block over `max_block_frames`. Click-free reorder and CPU meter accuracy untested |
| UI-2 import/profiles | PASS WITH ISSUES | D6, D7 |
| QA-1 harness/bench | PASS WITH ISSUES | rt detector sees only `operator new`; bench median hides worst-case blocks |

## Defects (all confirmed with a failing probe)
| ID | Where | What |
|---|---|---|
| D1 | parametric_eq.cpp `set_param` | Re-sending type/slope/enabled/target with the value it already has fades the band out and in. GraphicEq re-sends `enabled` on every gain change |
| D2 | limiter.cpp `prepare` | True-peak interpolator cutoff twice too high (needs `0.95 * 0.5 / kOversample`). Sines at a -1 dB ceiling come out at -3.1 dB (100 Hz) to -6.7 dB (12 kHz) |
| D3 | whole chain | No FTZ/DAZ. After ~40 s of silence a 32-band EQ goes from 445 to 5,700 us per block (Debug) and stays there |
| D4 | graph.cpp | A new graph starts cold; its transient is heard through the crossfade |
| D5 | parametric_eq.cpp `set_param` | Channel-mode switch is instant and clicks. NaN parameters poison the filter state for good |
| D6 | eq_profile.cpp | `std::regex` overflows the stack on a ~30,000-character line |
| D7 | profile.cpp, eq_profile.cpp | NaN accepted for freq, preamp, ceiling; unbounded gain on Equalizer APO import; a TOML comment containing a newline is exported as a live Filter line |

## Test gaps
- DSP-1 sweep test compares processing with the same coefficients' own response. Zipper test allows a step 4.5x the signal slope.
- DSP-3 "quiet audio unchanged" test uses -6 dBFS, which hides D2.
- DSP-4 test swaps only stateless gain graphs.
- UI-2 has no real Equalizer APO or AutoEQ files; the corner-shelf reference repeats the implementation's formula.
- Nothing tests block size 1, very high Q near Nyquist, NaN input, or silence.
