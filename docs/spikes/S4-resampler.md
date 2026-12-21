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
