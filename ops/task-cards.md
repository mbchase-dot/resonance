# Resonance: Task cards

Status: **M0 draft, nothing started.** Agents are hired (spun up) only after Mason approves M0.
Format: every card has a **goal, deliverable, acceptance test, and budget**. Budgets are in agent turns. HR scores each card when it closes (see `ops/performance-log.md`). Going more than 50% over budget, failing the acceptance test twice, breaking the build, ignoring `docs/architecture.md`, inventing APIs or looping without progress counts as a strike.

Cards are listed for M1 and M2 in detail (the next work after approval) and as a backlog for later milestones. Later cards get full detail at the start of their milestone.

---

## Chief Architect

**ARC-1: Repo skeleton and build**
- Goal: A buildable empty project that enforces the module boundaries in architecture §2.1.
- Deliverable: Git repo with CMake targets for every module, vcpkg manifest, clang-format, CI (Windows MSVC + Linux clang for `res_dsp`/`res_fx`/`res_spatial`), a CI check that `res_dsp` includes no OS headers.
- Acceptance: CI green on both OSes; a deliberate `#include <windows.h>` in `res_dsp` fails CI.
- Budget: 15 turns. Needs: Mason to create or approve a GitHub repo.

**ARC-2: Interface headers**
- Goal: Freeze the contracts the builders code against.
- Deliverable: `Effect`, `Graph`, `StreamSpec`, `Block`, `IHeadPoseSource`, shm layout v1 headers with doc comments.
- Acceptance: Headers compile in all targets; DSP, Effects and Platform engineers each confirm they can build their M1/M2 cards against them.
- Budget: 10 turns.

**ARC-3: Review spike reports S1–S3, S5** and update the architecture doc with the outcome. Budget: 5 turns per report.

---

## Platform Audio Engineer

**PLT-1: Device enumeration (M1)**
- Goal: List every render and capture endpoint with its state, form factor, connector type and current mix format.
- Deliverable: `res_device` enumeration API + a console tool `resdev list`.
- Acceptance: On Mason's machine (read-only, no changes) lists all endpoints shown in Windows Sound settings, including disabled/unplugged ones flagged as such; unit tests with a mocked enumerator.
- Budget: 12 turns.

**PLT-2: Supported format probe (M1)**
- Goal: Show which sample rates and bit depths each device really accepts.
- Deliverable: `resdev formats <id>` using exclusive-mode `IsFormatSupported`, plus derived PCM bitrate.
- Acceptance: Results match the formats listed in the device's Windows "Advanced" tab for at least two devices; never opens a stream that changes device state.
- Budget: 10 turns.

**PLT-3: Hot-plug watcher (M1)**
- Goal: React to devices appearing/disappearing and default changes.
- Deliverable: `IMMNotificationClient` wrapper posting events to a thread-safe queue; `resdev watch`.
- Acceptance: Plug/unplug a USB or Bluetooth device produces add/remove/default events within 1 s; no crash on rapid toggling (20 cycles).
- Budget: 8 turns.

**PLT-S2: Spike: setting shared-mode format (M1)**
- Goal: Find a safe way to set sample rate/bit depth (architecture §6.2).
- Deliverable: `docs/spikes/S2-format-set.md` with tested results per Windows version, admin needs, effect on running streams, restore procedure, and a recommendation.
- Acceptance: Architect approves the report. **Testing on Mason's machine changes system audio settings: CEO must get Mason's OK first.** Prefer a VM.
- Budget: 15 turns.

**PLT-S3: Spike: Bluetooth codec visibility (M1).** Deliverable: `docs/spikes/S3-bt-codec.md`. Acceptance: states plainly what Windows exposes, with sources. Budget: 6 turns.

**PLT-S1: Spike: sAPO loading and shm (start M1, finish before M3)**
- Deliverable: minimal pass-through sAPO that applies a fixed −6 dB gain, registration/unregistration script, `docs/spikes/S1-apo.md`.
- Acceptance: In a Windows VM (not Mason's machine), audio from any app is 6 dB quieter with the APO on and identical after unregister (registry diff clean). **Needs admin and changes system audio: CEO asks Mason before any run outside a VM.**
- Budget: 25 turns.

**PLT-4: Set format (M1, only after S2 approved).** Card written after the spike.

---

## DSP Engineer

**DSP-1: Biquad + parametric EQ (M2)**
- Goal: Correct, rt-safe parametric EQ with all filter types in brief §2.2.
- Deliverable: `res_dsp` EQ with peak, shelves, LP/HP 6–48 dB/oct, notch, band pass, all pass; per-channel and M/S; parameter smoothing.
- Acceptance: Sweep test within ±0.05 dB of analytic response for every type at 44.1/48/96/192 kHz; no allocation on process path (detector); zipper test (automated gain sweep shows no steps above −90 dBFS residual).
- Budget: 20 turns.

**DSP-2: Graphic EQ 10/31 (M2).** Built on DSP-1. Acceptance: ISO centers, combined curve matches sum of bands within ±0.1 dB. Budget: 6 turns.

**DSP-3: True-peak limiter + pre-amp auto protection (M2).** Acceptance: no inter-sample peak above ceiling on a test corpus at 4× oversampling; latency reported correctly. Budget: 12 turns.

**DSP-4: Graph + smoothing + atomic swap (M2).** Implements architecture §3 rules 3–4. Acceptance: swap under load with no clicks (residual below −80 dBFS on crossfade test); old graph freed off rt thread. Budget: 12 turns.

**DSP-S4: Resampler shootout (M2).** Deliverable: `docs/spikes/S4-resampler.md` comparing candidates on THD+N, aliasing, passband ripple, CPU. Budget: 10 turns.

**DSP-5: Dither (M2).** TPDF dither for 16/24-bit output, off for float. Budget: 4 turns.

Backlog: linear-phase EQ (M2/M4), HRTF convolver + SOFA loader, crossfeed, 5.1/7.1 virtualization, speaker widening (M4), loudness ISO 226, room-correction EQ generator (M5).

---

## Effects Engineer

Starts in M2 with shared infrastructure so M4 isn't one big push.

**FX-1: Rack host (M2)**
- Goal: Drag-to-reorder chain with bypass, wet/dry, tails, per-effect CPU metering.
- Deliverable: `res_fx` rack implementing the `Effect` interface, limiter pinned last.
- Acceptance: Reordering under playback is click-free; a bypassed delay finishes its tail; CPU meter within 10% of an external profiler.
- Budget: 15 turns.

**FX-2: Algorithmic reverb (M4)** with all presets in brief §2.5. Acceptance: within the rack's 5% budget share agreed with QA; mono-sum check; tail continues on bypass. Budget: 25 turns.

Backlog (M4): convolution reverb (partitioned, 10 s cap), soundstage, delay, chorus/flanger/phaser, bass enhancer, exciter, compressor + multiband + night mode, voice boost, LUFS leveler, warmth, generated IR set.

---

## UI Engineer

**UI-S5: Spike: UI toolkit budget (M1)**
- Goal: Prove the UI stack fits idle RAM and cold-start budgets.
- Deliverable: Tray-only app and tray + ImGui window prototype, measured; `docs/spikes/S5-ui.md`.
- Acceptance: Report gives working set idle (window closed / open) and cold start, measured 10× each. Architect accepts or changes the stack.
- Budget: 10 turns.

**UI-1: M1 test UI**
- Goal: Tiny window listing devices, their formats and bitrate, live hot-plug updates.
- Deliverable: Uses `res_device` only. No settings writes until PLT-4 lands.
- Acceptance: Matches `resdev list`/`formats` output; updates within 1 s of a plug event.
- Budget: 10 turns.

**UI-2: `res_config` schema + Equalizer APO import/export (M2).** Acceptance: round-trips a set of real Equalizer APO and AutoEQ files with no loss of the supported fields; unsupported lines preserved as comments. Budget: 12 turns.

Backlog: EQ graph editor (M6), profile manager + auto-switch (M5), tray flyout with per-app volume (M6), Simple mode (M6), hotkeys (M6).

---

## QA & Performance Engineer

**QA-S6: Benchmark rig and reference hardware (M1)**
- Deliverable: `docs/qa/bench-plan.md`: named reference CPU, how RAM/CPU/latency/cold start are measured, loopback latency method, VM setup for APO and uninstall tests.
- Acceptance: CEO and Architect approve. Budget: 8 turns.

**QA-1: Test harness (M1/M2)**
- Deliverable: `res_tests` (offline DSP: null, sweep, zipper, rt-alloc detector), `res_bench` (CPU per block), CI wiring as the merge gate.
- Acceptance: Harness catches a deliberately broken filter and a deliberate allocation in `process()`.
- Budget: 15 turns.

**QA-2: M1 device test plan.** Covers enumeration, formats, hot-plug, behaviour with no devices. Budget: 6 turns.

QA reports to the CEO, not the Architect, and can block any merge. Blocking is never a strike.

---

## Tech Writer

**TW-1: Licenses inventory (M1)**
- Deliverable: `docs/licenses.md` listing every third-party library and data set (FFT, SOFA, HRTF set, resampler, TOML, ImGui, AutoEQ data) with license and obligations; flags anything unclear.
- Acceptance: Architect confirms nothing ships without a row. Budget: 6 turns.

**TW-2: README + contributor guide (M1).** Budget: 5 turns.

Backlog: user guide, tooltips, changelog, "not a medical test" wording for the hearing test (M5–M7).

---

## Head of People

**HR-1: Roster and logs**: keep `ops/roster.md` and `ops/performance-log.md` current; score every closed card within one turn of closure.
**HR-2: Milestone HR summary** to the CEO at each milestone.
**HR-3: Hiring requests** for new roles, each justified in the roster.

---

## Fix round 1 (from QA-RECHECK-1)

Each card: the engineer reproduces the defect with a test that fails first, then fixes it. QA rechecks. Done only when QA passes it.

**FIX-DSP (DSP Engineer): parametric EQ, graphic EQ, limiter.** D1, D2, D5, zipper noise, non-circular sweep tests, pre-amp auto-protection.
- Zipper criterion clarified: *residual* = processed output minus the output of a reference that redesigns the filter every sample along the same parameter ramp. Peak residual below -90 dBFS for a 0 to 12 dB gain sweep on a full-scale-safe tone. (DSP-1 never defined "residual"; the limit is unchanged.)

**FIX-FX (Effects Engineer): graph host, rack, resampler.** D3, D4, parameter queue in GraphHost, channel/block-size guards, resampler defaults and bad-rate guard, real alias measurement, click-free reorder test.

**FIX-UI (UI Engineer): import and profiles.** D6, D7, tests in the shape of real files.

**FIX-PLT (Platform Audio Engineer): S1 open items.** Read the shared memory from a normal user while audio plays; find why EFX never loads.

## Fix round 2 (from QA-ROUND2)

Same rules: failing test first, separate QA recheck. Defect ids are in `docs/qa/QA-ROUND2.md`.

**FIX-DSP-2 (DSP Engineer).** L1, L2, L3, DSP test gaps.
- Ceiling criterion made precise, not looser: over a corpus that includes pink and white noise, clipped mixes with full-band hi-hats, square waves and tones at 44.1 and 48 kHz, the true peak read by an independent 16x meter (Kaiser, 128 taps per point) is at most the ceiling. Steady tones still land no more than 0.3 dB below it.

**FIX-FX-2 (Effects Engineer).** F1 to F5 (a structural change is heard within 150 ms for typical racks, and the -80 dBFS limit still holds), F6, F7 where simple, graph and rack test gaps.

**FIX-UI-2 (UI Engineer).** U1 to U6.

**FIX-PLT-2 (Platform Audio Engineer).** V1 to V7. Needed before the VM run.

Backlog: **DSP-2b**: graphic EQ that lands on the slider values (today neighbouring bands add up: all at +6 dB gives +9.9 dB at 1 kHz). Needs Mason's preference on the sound. **CFG-1**: connect pre-amp auto-protection to profiles and the tray (L4).
