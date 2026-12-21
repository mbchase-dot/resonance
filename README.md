# Resonance

A lightweight, system-wide audio enhancement app for Windows 10/11: 3D sound, advanced EQ, tuning, and per-device sample rate and bit depth control.

**Status:** M1 (device layer) in progress. Nothing here changes system audio yet.

- Plan: [docs/architecture.md](docs/architecture.md), [ops/task-cards.md](ops/task-cards.md), [ops/risks.md](ops/risks.md)
- Team: [ops/roster.md](ops/roster.md), [ops/performance-log.md](ops/performance-log.md)

## Build

Portable modules and tests (Linux or Windows):

```
cmake --preset linux && cmake --build --preset linux && ctest --preset linux
```

Windows, MSVC (from a Visual Studio Developer prompt, with Ninja):

```
cmake --preset msvc && cmake --build --preset msvc
```

Windows binaries cross-compiled from Linux (MinGW-w64):

```
cmake --preset mingw && cmake --build --preset mingw
```

## resdev (M1 device tool, read-only)

```
resdev list              every output/input device, state, device and mix format
resdev formats <n|id>    sample rates and bit depths the hardware accepts
resdev watch             hot-plug and default-device events
```

## Rules

Read `docs/architecture.md` before touching code. The real-time audio thread never allocates, locks, logs or does I/O. `res_dsp`, `res_fx`, `res_spatial` and `res_config` must not include OS headers (CI checks this). Anything that installs drivers, changes system audio settings or needs admin rights is flagged and approved first.
