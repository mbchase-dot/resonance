# Benches (Linux, not part of the product build)

`res_bench` is built with the project; use a Release build for real numbers. It reports, per 10 ms block, the median, the worst block that is slow in all three passes over the same audio (the processor's own worst case) and the slowest single measurement (interruptions by the OS included). The "in a GraphHost" rows cover a full batch of parameter changes, a running graph swap and 60 s of silence. The "Resampler" rows use 10 ms blocks at the rate they convert from. The last line is about the control thread: how long `GraphHost::submit()` measures and warms up a full rack.

Resampler shootout (spike S4), needs `libsamplerate0-dev` and `libspeexdsp-dev`:

```
g++ -O2 -std=c++20 -I src/res_dsp/include tools/bench/resampler_bench.cpp src/res_dsp/src/resampler.cpp \
    -lsamplerate -lspeexdsp -o build/resampler_bench && ./build/resampler_bench
```
