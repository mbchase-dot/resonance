# Benches (Linux, not part of the product build)

Resampler shootout (spike S4), needs `libsamplerate0-dev` and `libspeexdsp-dev`:

```
g++ -O2 -std=c++20 -I src/res_dsp/include tools/bench/resampler_bench.cpp src/res_dsp/src/resampler.cpp \
    -lsamplerate -lspeexdsp -o build/resampler_bench && ./build/resampler_bench
```
