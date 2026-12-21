# Resonance: Architecture (M0 draft)

Status: **Draft for owner approval.** Owner: Chief Architect. Approver: CEO, then Mason.
Last updated: 2026-12-21

Every agent reads this before touching code. Anything marked **SPIKE** is not proven yet; nobody builds on it until its spike report says it works.

---

## 1. Decisions at a glance

| Topic | Decision | Why |
|---|---|---|
| Core language | **C++20** (MSVC + clang-cl), CMake, vcpkg | Windows APOs are in-process COM DLLs, and every Microsoft audio sample is C++. Rust would need a COM shim in the most fragile part of the system. The DSP core stays portable C++ with no OS headers. |
| System-wide path, v1 | **User-mode sAPO** (Equalizer APO model), registered on each chosen endpoint | No kernel driver, so no EV certificate or Partner Center gate for v1. Lowest added latency, because we process inside the Windows audio engine's own buffer. **SPIKE S1** must confirm it still loads on current Win10/11. |
| System-wide path, phase 2 | **Virtual audio device** (kernel driver based on Microsoft's virtual audio sample) + user-mode engine service | Needed for Game/Chat/Media split and a real 7.1 endpoint. Blocked on driver signing (risk R1). Not in v1. |
| UI | **Win32 tray process + Dear ImGui (D3D11) window created on demand** | Tray alone is a few MB. The ImGui window, with its GPU context, is created when opened and destroyed when closed, so idle RAM stays low. Tauri/WinUI 3 rejected for v1: both carry a large runtime against a 40 MB budget. **SPIKE S5** measures the real numbers. |
| Internal format | 64-bit float, planar | Per brief. Converted at the APO boundary (Windows hands APOs 32-bit float). |
| Config | Human-readable **TOML** file per profile, plus `resonance.toml` global; Equalizer APO `.txt` import/export | Power users can edit by hand; the APO reads a compiled binary snapshot, never parses text on the audio thread. |
| UI ⇄ engine IPC | Named shared-memory section with a **lock-free SPSC parameter ring** and a **seqlock state block**; named event to signal "new config" | The APO runs inside `audiodg.exe` under LocalService, so we cannot use in-process calls. The section needs an explicit security descriptor (SPIKE S1 covers this). |
| Third-party code | FFT: PFFFT; SOFA: libmysofa; resampler: evaluate r8brain-free, libsamplerate, speexdsp; TOML: toml++; UI: Dear ImGui | All permissive licenses (BSD/MIT/zlib), to be confirmed by the Tech Writer in `docs/licenses.md` before M2 merges. |

---

## 2. Process and module map

```
┌──────────────────────────── audiodg.exe (Windows audio engine) ────────────────────────────┐
│  Apps' streams ─► mix ─► [ ResonanceAPO.dll  (MFX/EFX on the render endpoint) ] ─► device   │
│                              │  rt thread: res_dsp::Graph::process()                         │
│                              │  ctrl thread (APO's own, non-rt): reads shm, builds graphs    │
└──────────────────────────────┼──────────────────────────────────────────────────────────────┘
                               │ shared memory  "Global\Resonance.<endpoint-id-hash>"
┌──────────────────────────────┼────────── ResonanceTray.exe (user session) ──────────────────┐
│  Tray icon, hotkeys, profile auto-switch, device watcher (IMMNotificationClient)           │
│  Settings window (ImGui, created on demand)                                                │
│  Writes config snapshots ─► shm;  reads meters/CPU cost ◄─ shm                              │
└────────────────────────────────────────────────────────────────────────────────────────────┘
ResonanceSetup.exe (elevated, only on install/uninstall/"add device"): registers the APO on chosen endpoints, backs up and restores the original FX registry values.
```

### 2.1 Modules (each is its own CMake target; arrows are the only allowed dependencies)

| Module | Owner | Depends on | OS calls? |
|---|---|---|---|
| `res_dsp` (core library: biquads, EQ, limiter, resampler, smoothing, graph) | DSP Engineer | nothing | **No** |
| `res_fx` (effects rack: reverbs, delay, modulation, dynamics, etc.) | Effects Engineer | `res_dsp` | **No** |
| `res_spatial` (HRTF convolver, SOFA loader, crossfeed, virtual speakers, head-tracking interface) | DSP Engineer | `res_dsp`, libmysofa | File read only, off the rt thread |
| `res_config` (TOML schema, EQ APO / AutoEQ import, profile model, share codes) | UI Engineer | nothing OS-specific | File I/O |
| `res_ipc` (shared-memory layout, SPSC ring, seqlock) | Platform Audio | `res_config` types | Win32 (behind an interface) |
| `res_device` (enumeration, formats, hot-plug, format set) | Platform Audio | `res_ipc` | Win32/COM |
| `res_apo` (the sAPO DLL) | Platform Audio | `res_dsp`, `res_fx`, `res_spatial`, `res_ipc` | Win32/COM |
| `res_tray` (tray + ImGui UI) | UI Engineer | `res_config`, `res_device`, `res_ipc` | Win32/D3D11 |
| `res_setup` (install, uninstall, register, restore) | Platform Audio (Packaging hire at M7) | `res_device` | Win32, admin |
| `res_bench`, `res_tests` | QA | all | — |

Cross-module PRs need the Architect's sign-off. QA can block any merge.

---

## 3. The real-time audio thread (hard rules)

1. Never allocates, frees, locks, logs, waits, throws, or does I/O. Enforced in debug builds by a hook that aborts on `operator new` from the rt thread, and by a CI check.
2. All buffers are sized at graph build time for the maximum block size Windows reports, plus headroom.
3. Parameter changes: UI writes to the SPSC ring; the rt thread drains it at block start (bounded count per block) and ramps every parameter with a one-pole or linear smoother (default 20 ms). Filter coefficients are interpolated, or the filter is crossfaded, so there is no zipper noise.
4. Structural changes (new effect order, new HRTF, new IR) are built on the non-rt control thread as a whole new `Graph`, swapped in with one atomic pointer exchange, and crossfaded over 10–50 ms. The old graph is handed back through a return queue and freed off the rt thread.
5. Denormals: FTZ/DAZ set at block start.
6. Bypass is a true wire: when global bypass is on, the APO copies input to output untouched (the null test in §8 checks bit identity).

---

## 4. DSP chain

Default order (the brief's §4; user may reorder the effects rack, but the limiter is always last and the resampler always first):

```
input ─► [resampler*] ─► pre-amp ─► EQ (parametric/graphic, per-channel or M/S)
      ─► tuning (headphone/room correction EQ, loudness, balance/delay, personal curve)
      ─► effects rack (user order)
      ─► spatializer (HRTF / crossfeed / virtual speakers / speaker widening)
      ─► true-peak limiter ─► dither (only when output is integer) ─► output
* The resampler only runs in the phase 2 virtual-device path. In the APO path Windows has already resampled to the endpoint's shared-mode format, so the UI shows the mismatch warning (§6.3) instead.
```

- **EQ:** cascaded biquads (TDF-II transposed, double precision), RBJ cookbook designs, Butterworth/Linkwitz-Riley cascades for 6–48 dB/oct pass filters. Graphic EQ is a fixed parametric layout (10 or 31 bands, ISO centers). Linear-phase mode: FFT-based FIR built from the same magnitude response, with its latency reported to the UI.
- **Limiter:** look-ahead (1.5 ms default, 0.5 ms in low-latency mode), 4× oversampled true-peak detection, ceiling −1 dBTP default.
- **Pre-amp auto-protection:** computes the max positive gain of the combined curve and sets pre-amp to its negative, with an override.
- **Spatializer:** partitioned FFT convolution of HRIRs (uniform partitions for short HRIRs; non-uniform for room IRs). Default HRTF from a permissively licensed public set (candidates: MIT KEMAR, SADIE II; license check required). SOFA files loaded through libmysofa on the control thread and resampled to the device rate there.
- **Head tracking:** interface only in v1: `IHeadPoseSource { bool poll(Quat& out); }`, polled by the control thread, pushed to the rt thread as a smoothed parameter. No implementation until a later phase.

### 4.1 Effects rack

Every effect implements one interface so the rack can host, reorder, meter and cost it:

```cpp
struct Effect {
  virtual void prepare(const StreamSpec&, Arena&) = 0;   // control thread
  virtual void process(Block&) noexcept = 0;               // rt thread
  virtual void set_param(ParamId, double) noexcept = 0;    // rt thread, smoothed
  virtual uint32_t tail_samples() const = 0;               // reverb/delay tails on bypass
  virtual EffectInfo info() const = 0;                     // name, params, presets, macro mapping
};
```

The rack keeps processing a bypassed effect until its tail decays below −90 dBFS, then stops it. Per-effect CPU time is measured with `QueryPerformanceCounter` around `process()` in a rolling window and published to shared memory for the UI. Convolution reverb uses partitioned blocks (zero added latency for the head partition) and refuses IRs longer than 10 s. Bundled IRs are generated by our own algorithmic reverb or recorded by us, so licensing is clean.

---

## 5. Process model and IPC detail

- **Shared memory layout (versioned):** header {magic, layout version, endpoint id}, a 64 KB SPSC ring of `{param_id, value, ramp_ms}` records, a seqlock-protected "current config generation" block, a meters block (peak/RMS per channel, gain reduction, per-effect CPU µs), and a status block (APO alive heartbeat, sample rate, block size, xrun count).
- **Security:** the section is created by the APO's control thread with a DACL granting the interactive user read/write. **SPIKE S1** confirms LocalService can create a `Global\` section that a medium-integrity user process can open; fallback is a tiny LocalSystem service that brokers the section.
- **Large payloads** (HRTF tables, IRs, compiled EQ) do not go through the ring. The tray writes a compiled snapshot file to `%ProgramData%\Resonance\snapshots\` and bumps the generation; the APO control thread loads it. ProgramData ACLs are set by the installer.
- **No APO heartbeat** for 2 s while a stream is active → tray shows "engine not running on this device" with a repair action (common after a driver update resets the FX registry; see R4).

---

## 6. Device layer

### 6.1 Enumeration and formats
`IMMDeviceEnumerator` for all render and capture endpoints; `IMMNotificationClient` for hot-plug and default-device changes. For each endpoint, we probe `IAudioClient::IsFormatSupported` in **exclusive** mode across rates {44.1, 48, 88.2, 96, 176.4, 192, 384 kHz} × depths {16, 24-in-32, 24, 32 int, 32 float} to list what the hardware takes. The UI shows the derived PCM bitrate (rate × depth × channels).

### 6.2 Setting the shared-mode format (**SPIKE S2**)
Two candidate paths, neither built until the spike report is approved:
- **Documented-ish:** write `PKEY_AudioEngine_DeviceFormat` through the endpoint's property store opened read/write. Likely requires elevation. Needs testing on how the audio service picks it up.
- **Undocumented:** `IPolicyConfig::SetDeviceFormat` (what the Sound control panel uses). No contract, GUIDs have changed between Windows versions, may break on any update.
The spike documents: which works on Win10 22H2 / Win11 24H2 / 25H2, whether admin is needed, what happens to running streams, and how we restore the original format on uninstall. **Any write here changes system audio settings, so it is flagged to Mason before testing on his machine.**

### 6.3 Other device features
- **Exclusive / bit-perfect passthrough:** In the APO path this means global bypass (bit-identical wire) plus guidance to use the player's own WASAPI exclusive output. We can't force other apps into exclusive mode; the UI says so.
- **Bluetooth codec and bitrate:** Windows has no public API for the active A2DP codec that we know of. **SPIKE S3** checks what exists; if nothing, the UI shows "Codec: not reported by Windows" instead of guessing.
- **Mismatch warning:** compare the stream format apps request (via audio session enumeration, where available) with the endpoint format; show "Windows is resampling" when they differ.
- **No output device:** when the only output is unplugged, Windows reports *no* default render device (seen on Mason's PC, 2026-12-21). The tray and profile switcher must handle "no device" without errors and re-apply the profile when the device returns (its endpoint ID stayed the same after a replug).
- **Per-device profiles:** keyed by endpoint ID plus a friendly-name fallback (IDs can change when a USB DAC moves ports).

---

## 7. Install, signing and uninstall story

| Component | Signing | Admin? | Uninstall must |
|---|---|---|---|
| `ResonanceTray.exe`, `ResonanceSetup.exe`, `ResonanceAPO.dll` | Authenticode (OV or cloud signing such as Azure Trusted Signing) to avoid SmartScreen warnings. Not a driver, so no WHQL. | Setup yes; tray no | Unregister APO from every endpoint, restore the exact backed-up FX registry values, remove shm/snapshots, ProgramData, Run key, scheduled tasks. Verified by QA's before/after registry + audio diff. |
| Phase 2 virtual audio driver | Kernel driver: EV certificate + Windows Hardware Developer Program + attestation or WHQL (HLK) signing. Microsoft's current attestation page says attestation-signed drivers for retail audiences are not published on Windows Update; distribution route must be settled before any phase 2 work (R1). | Yes | Remove driver package (`pnputil /delete-driver`), device node, and restore default endpoint. |

Installer is a small custom bootstrapper or WiX (MSI) build. Budget < 15 MB.

**Nothing here is run on Mason's machine without asking him first.**

---

## 8. Quality gates (QA owns)

| Gate | Method | Budget |
|---|---|---|
| Bypass null test | Render test signals through APO with bypass on, capture, subtract | Bit-identical |
| EQ correctness | Log sweeps, compare magnitude/phase to analytic response | ±0.05 dB |
| Idle RAM | Working set of tray + APO share in audiodg, 60 s idle, window closed | < 40 MB |
| CPU (core) | 48 kHz stereo, full EQ + spatializer, mid-range reference CPU (to be named in S6) | < 2% of one core |
| CPU (full rack) | Every effect on | < 5% of one core |
| Latency | Loopback measurement, normal / low-latency | < 10 ms / < 5 ms added |
| Cold start | Process start to tray icon visible | < 1 s |
| Installer | File size | < 15 MB |
| Clean uninstall | Registry + endpoint FX + file system diff before/after | Identical |
| rt-safety | Allocation/lock detector in debug, `res_dsp` unit tests under sanitizers | Zero hits |

The DSP core is tested offline on any OS (CI on Windows and Linux) because it has no OS calls.

---

## 9. Borrowed ideas: proposed v1 vs later (CEO proposal, Mason decides)

| Idea | Proposal | Note |
|---|---|---|
| Human-readable config + Equalizer APO import (APO/Peace) | **v1** | Core to the power-user story. |
| One-click headphone correction, offline cache (AutoEQ/Wavelet) | **v1** | Measurement data licensing to confirm (R7). |
| Simple / Advanced toggle (FxSound/Boom 3D) | **v1** | Macro sliders map onto the real engine. |
| Per-app volume/EQ in tray flyout (SoundSource) | **v1: volume; later: per-app EQ** | Per-app *volume* uses documented session APIs. Per-app *EQ* needs per-stream processing (SFX APO or virtual device). |
| Shareable presets / share codes (Peace) | **v1** | Small, self-contained. |
| Game/Chat/Media split + mic chain (Sonar) | **Phase 2** | Needs virtual devices, so the kernel driver. |
| Register as a Windows spatial sound format (Atmos/DTS/Sonic) | **Not planned** | Microsoft's spatial sound docs list only Dolby Atmos, DTS:X, DTS Headphone:X and Windows Sonic and describe no route for third parties. We offer HRTF virtualization of 5.1/7.1 content instead, and a virtual 7.1 device in phase 2. |
| Per-app output routing (Voicemeeter-lite) | **Later** | Windows has per-app default device settings; the API for it is undocumented. Spike in phase 2. |

---

## 10. Open spikes (must report before dependent work starts)

| ID | Question | Owner | Milestone |
|---|---|---|---|
| S1 | Does an Authenticode-signed (not WHQL) sAPO registered via endpoint FX properties load on Win10 22H2 and Win11 24H2/25H2? What breaks it (driver updates, "audio enhancements" toggle, Core Isolation)? Can it create the shm section? | Platform Audio | Before M3, start in M1 |
| S2 | Setting the shared-mode default format (§6.2) | Platform Audio | M1 |
| S3 | Can Bluetooth codec/bitrate be read on Windows? | Platform Audio | M1 |
| S4 | Resampler shootout (quality vs CPU) | DSP | M2 |
| S5 | UI toolkit RAM/cold start measurement (Win32+ImGui vs alternatives) | UI | M1 |
| S6 | Reference benchmark hardware and latency measurement rig | QA | M1 |
