# Spike S2: Setting a device's sample rate and bit depth

Owner: Platform Audio. Status: **done (run 3, 2026-12-21). Recommendation: method A.** PLT-4 builds on it.

## Question
How can Resonance change the shared-mode ("Default Format") sample rate and bit depth that Windows uses for a device, the same setting as Sound control panel > device > Advanced?

## Candidates

| | A. `IPolicyConfig::SetDeviceFormat` | B. Write `PKEY_AudioEngine_DeviceFormat` |
|---|---|---|
| What it is | Undocumented COM interface the Sound control panel itself uses | Documented property key, written through `IMMDevice::OpenPropertyStore(STGM_READWRITE)` |
| Documented? | No. IID/CLSID and vtable order come from community projects (com-policy-config crate, EarTrumpet, SoundSwitch). Microsoft can change it in any update. | The key is documented; writing it from an app is not a documented scenario. |
| Admin? | Expected: no (the control panel doesn't elevate). **To verify.** | Expected: yes (endpoint property stores are under HKLM). **To verify.** |
| Engine picks it up? | Expected: yes, immediately (it's the control panel path). **To verify.** | Unknown. Reports online say the stored value changes but the audio engine may not reload it until the device restarts. **To verify.** |

## Prototype
`resdev setformat <n> <rate> <depth> --method policy|property --yes` and `resdev restore <n> --method ... --yes` (src/res_device/win/format_writer.cpp).
- Refuses to run without `--yes`.
- Saves the **original** format bytes to `resdev-backup-<hash>.bin` on the first change, and never overwrites that file, so `restore` always returns to the true original.
- Reads the stored format back after the write so the report shows what actually changed.

## Test plan (VM first, never on Mason's PC without asking)
In the Resonance-Test VM (VirtualBox HD Audio device), as a standard user and then as admin:
1. `resdev list` and note the device format.
2. `resdev formats <n>` to pick a supported target (e.g. 44.1 kHz/16 or 48 kHz/24).
3. For each method: `setformat` → check Sound control panel shows the new format → play audio in a browser while switching (does the stream survive or glitch?) → `restore` → confirm it matches the original.
4. Record HRESULTs, admin needed or not, and whether `resdev list`'s "engine mix format" follows.

## Results

### Run 1 (2026-12-21, Resonance-Test VM, Win11 Enterprise eval build 26300.10251, VirtualBox HD Audio)
| | Standard user | Administrator |
|---|---|---|
| A. IPolicyConfig | **Crashed** (0xC0000005 access violation inside SetDeviceFormat). Nothing written. | Same crash |
| B. Property store | Write and restore returned success, **no admin needed** | Same |

Limits of this run: the VM's speakers were already at 44.1 kHz/16-bit, which is what the script set, and the virtual HD Audio device only accepts 44.1 kHz/16-bit in exclusive mode. So "success" for B only proves the write is allowed, not that Windows applies a different format.

Changes after run 1:
- Method A now checks the interface layout first: it reads the mix format through IPolicyConfig and compares it with the documented IAudioClient value, and refuses to write if they differ. That turns a crash into a clear error.
- `resdev setformat/restore` use a single-threaded COM apartment (what the Sound control panel uses).
- The test script takes a target format (default 48 kHz/16-bit) so it differs from the current one.

### Root cause of the IPolicyConfig crash (found 2026-12-21)
Not Windows. The interface was declared inside an anonymous namespace; with nothing in the file deriving from it, GCC (MinGW, -O3) treated every virtual call on it as a pure-virtual call and emitted `__cxa_pure_virtual` instead, falling into garbage (the DEP fault at the exe's own base address seen in the event log). `resdev policy-probe` confirmed the real object from AudioSes.dll answers to the expected IID with a 15-slot vtable. Fix: declare the interface at namespace scope. Lesson for the codebase: COM interfaces we declare ourselves must never be in an anonymous namespace.

### Run 2 (2026-12-21, same VM, old build for method A)
Targets that differ from the current format: VirtualBox HD Audio 44.1 → 48 kHz/16, then VB-Audio Virtual Cable 2.1.5.8 (installed in the VM with Mason's OK; accepts 44.1-192 kHz at 16/24-bit) 48 → 96 kHz/24.

| | Stored format after write | Engine mix format (IAudioClient::GetMixFormat) | Admin needed |
|---|---|---|---|
| B on HD Audio | 48 kHz (changed) | stayed 44.1 kHz | No |
| B on CABLE Input | 96 kHz (changed) | stayed 48 kHz | No |
| A (old build) | crashed (our bug, see above) | n/a | n/a |

Finding: **method B alone is not enough.** The value is stored, the Sound control panel may even show it, but the running audio engine keeps the old format, at least until the endpoint restarts. Restore put the original bytes back in every case.

### Run 3 (2026-12-21, fixed build, CABLE Input 48 kHz/24 -> 96 kHz/24 and back)
Same result as standard user and as administrator; no crashes.

| | Write | Engine mix format after (2 s poll) |
|---|---|---|
| A. IPolicyConfig, set 96 kHz/24 | succeeded | 96 kHz: **followed** |
| A. IPolicyConfig, restore | succeeded | 48 kHz: **followed** |
| B. Property store, set 96 kHz/24 | succeeded | stayed 48 kHz: **did not follow** |
| B. Property store, restore | succeeded | (engine never left 48 kHz) |

Final `resdev list`: CABLE Input back at 48 kHz/24-bit.

## Recommendation
Use **A (IPolicyConfig::SetDeviceFormat)** behind `IFormatWriter`. It needs no admin and the audio engine switches at once. Because it is undocumented (risk R3), PLT-4 must:
- check the interface layout before writing (already built: refuses if IPolicyConfig's mix format disagrees with IAudioClient);
- confirm the engine followed (already built: `engine_followed`), and otherwise restore and fall back to opening the Sound control panel with instructions;
- back up the original format and restore it on uninstall (risk R6).
B is not used: it stores the value but the running engine ignores it.
