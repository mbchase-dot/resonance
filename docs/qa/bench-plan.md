# QA benchmark plan (S6)

Owner: QA & Performance. Status: **draft for CEO/Architect approval.**

## Reference machines
| Role | Machine | Why |
|---|---|---|
| Primary (owner) | Mason's PC: Ryzen 7 9850X3D, 31 GB, Win11 Pro N 26300, MOONRIVER 3 USB DAC | Real hardware, real DAC. Read-only measurements only unless Mason approves. |
| Mid-range reference for the CPU budget | Resonance-Test VM capped at **2 vCPUs** with VirtualBox execution cap 50% | The brief says "mid-range CPU". The 9850X3D is high-end, so passing there proves little. A throttled VM is a pessimistic stand-in until a real mid-range machine is available. |
| Install/uninstall and APO tests | Resonance-Test VM with a snapshot taken right after Windows setup | Every destructive test starts from the snapshot and ends with a diff against it. |

## What we measure and how
| Gate (budget) | Method |
|---|---|
| Idle RAM (< 40 MB) | Private working set of the tray process + the APO's share of `audiodg.exe` (audiodg private bytes with APO minus without), sampled every second for 60 s after startup, window closed. Report max and median. |
| CPU, core (< 2% of one core) | In-process: `QueryPerformanceCounter` around the APO's process call, divided by block duration, over 60 s of pink noise at 48 kHz stereo, full EQ + spatializer. Offline: `res_bench` runs the same graph on a WAV file on CI for regressions. |
| CPU, full rack (< 5%) | Same, every effect on. |
| Added latency (< 10 ms / < 5 ms) | Offline: the graph's reported latency (look-ahead, FIR, resampler). System: loopback cable from DAC out to an input (or VB loopback in the VM), impulse played with and without Resonance; difference of arrival times. Windows' own engine period is measured separately and reported, because it is not ours to remove (risk R9). |
| Cold start (< 1 s) | Time from process creation to `Shell_NotifyIcon` success, logged by the tray in a debug build, 10 runs after a reboot-free warm-up and 3 true cold runs. |
| Installer (< 15 MB) | File size in CI. |
| Bypass bit-identity | Offline null test in `res_tests` (exists: gain at 0 dB). System: capture with Resonance in global bypass vs not installed, sample-exact compare. |
| Clean uninstall | Export `HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\MMDevices\Audio` and file list before install and after uninstall; diff must be empty. |

## Already in place
- `res_tests`: unit tests for every DSP card, the rack, the Equalizer APO importer, and the device layer (mock backend).
- Rt-safety detector: counts heap allocations on the audio thread; every processor and the rack are checked (0 allowed).
- Offline harness (`tests/harness.hpp`): sweep via impulse response + DFT, and null test between two processors. Proven to catch a 3% filter-frequency error and a 0.01 dB gain error.
- `res_bench`: time per 10 ms block and share of one core, per processor and for the chain. Runs as a smoke test in CI (numbers not gated there, CI machines vary).
- `tools/check_no_os_headers.py` in CI.
- CI on every push: Linux gcc and clang, Windows MSVC.

### First res_bench numbers (2026-12-21, Release, container Xeon 2.3 GHz, 48 kHz stereo, 480-frame blocks)
| Processor | us/block | % of one core |
|---|---|---|
| Parametric EQ, 10 bands | 22.3 | 0.22% |
| Parametric EQ, 32 bands | 70.8 | 0.71% |
| Graphic EQ, 31 bands all active | 72.2 | 0.72% |
| True-peak limiter | 24.4 | 0.24% |
| Rack: PEQ 10 + GEQ 31 + limiter | 115.6 | 1.16% |
| Rack: everything bypassed | 0.03 | 0.00% |

Core path (EQ + limiter) is well under the 2% budget on a slow server core. Spatializer and effects come in M4.

## Next
- Run res_bench on Mason's PC and in the 2-core capped VM (mid-range stand-in).
- In-APO CPU metering and loopback latency once the APO exists (M3).
