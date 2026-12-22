# Spike S4: Resampler shootout

Owner: DSP Engineer. Status: **done. Recommendation: Resonance's own polyphase resampler at 128 taps as default, 64 taps for low-latency mode.**

Only used in the phase 2 virtual-device path (architecture section 4): in the v1 APO path Windows resamples before we see the audio.

## Method
`tools/bench/resampler_bench.cpp` (Linux container, single thread, 2026-12-21). Signals at -1 dBFS.
- THD+N: 1 kHz, 44.1 → 48 kHz, residual after removing a least-squares fitted sine.
- Ripple: worst level error of tones from 20 Hz to 19 kHz, 44.1 → 48 kHz (includes the start of the roll-off near 19 kHz).
- Alias: 23 kHz tone, 48 → 44.1 kHz; worst component that lands below 20 kHz.
- CPU: nanoseconds per output sample per channel.

## Results
| Candidate | THD+N 1 kHz (dB) | Ripple 20 Hz-19 kHz (dB) | Alias 23 kHz (dB) | CPU (ns/sample) |
|---|---|---|---|---|
| res, 32 taps | -106.2 | 4.17 | -99.8 | 17.0 |
| res, 64 taps | -133.5 | 0.71 | -126.5 | 42.1 |
| **res, 128 taps** | **-158.3** | **0.000** | **-144.2** | **85.6** |
| libsamplerate SINC_FASTEST | -119.0 | 10.92 | -105.4 | 134.0 |
| libsamplerate SINC_MEDIUM | -141.7 | 0.055 | -124.2 | 266.6 |
| libsamplerate SINC_BEST | -149.4 | 0.000 | -158.4 | 592.3 |
| speexdsp q5 | -112.4 | 0.0004 | -104.9 | 55.3 |
| speexdsp q10 | -136.7 | 0.000 | -127.7 | 245.7 |

Caveat: libsamplerate and speexdsp were fed 32-bit float, which caps them near -140 dB; ours runs in double. The ripple figure for the 32/64-tap and FASTEST settings is their roll-off starting below 19 kHz, not passband ripple.

## Decision
- **Default: res 128 taps.** Inaudible artefacts (THD+N -158 dB, alias -144 dB, flat to 19 kHz), about 7x cheaper than libsamplerate BEST. At 48 kHz stereo that's roughly 8 ms of CPU per second of audio on this machine (0.8% of a core). Latency 64 input samples (1.5 ms at 44.1 kHz).
- **Low-latency mode: res 64 taps** (0.7 ms, half the CPU, -133 dB THD+N; roll-off starts around 18 kHz).
- No third-party resampler dependency, so no licence row needed for it.


## Correction (FIX-FX, 2026-12-21)
The alias column above is wrong. The bench looked for the alias of a 23 kHz tone below 20 kHz, but 48 → 44.1 kHz puts it at 44.1 - 23 = 21.1 kHz, so the column shows the window's noise floor. Measured at 21.1 kHz (bench fixed; `tests/test_resampler.cpp` and a separate numpy analysis with another window agree to 0.1 dB):

| Setting | Alias of 23 kHz | Worst alias, 22.75 kHz and up | Alias of 22.5 kHz | Level at 20 kHz | CPU, latency |
|---|---|---|---|---|---|
| 128 taps, beta 14, passband 0.95 (recommended above) | **-138.6 dB**, not -144.2 | -136.6 dB | -95.7 dB | -0.12 dB | 1x, 64 samples |
| **128 taps, beta 15, passband 0.95 (default now)** | **-152.1 dB** | **-144.7 dB** | -84.3 dB | -0.15 dB | 1x, 64 samples |
| 160 taps, beta 15 | -147.6 dB | -147.0 dB | -144.6 dB | -0.03 dB | 1.2x, 80 samples |
| 192 taps, beta 15 | -154.2 dB | -148.1 dB | -146.6 dB | -0.003 dB | 1.5x, 96 samples |
| 256 taps, beta 15 (below -144 dB from 22.1 kHz up) | -152.6 dB | -150.7 dB | -151.5 dB | 0.000 dB | 1.9x, 128 samples |

- The recommendation (128 taps) stands. The window changed from beta 14 to 15: same CPU and latency, 1 kHz THD+N improves from -158 to -166 dB. The price is a slightly wider slope: input between 22.05 and 22.7 kHz is rejected less (its alias lands above 21.4 kHz), and 0.03 dB more loss at 20 kHz.
- Other candidates at 21.1 kHz: libsamplerate FASTEST -124.5, MEDIUM -123.2, BEST -163.7 dB; speexdsp q5 -104.9, q10 -123.4 dB; res 64 taps -118.8, res 32 taps -52.0 dB.
- Not solved here: the taps count input samples, so the filter gets relatively shorter when the input rate is much higher than the output rate. At 192 → 48 kHz a 29 kHz tone aliases to 19 kHz at -93 dB, at 384 → 48 kHz at -28 dB. Before the phase 2 path uses such ratios the length must grow with in/out.
