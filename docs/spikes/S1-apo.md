# Spike S1: does our own audio effect load into Windows' audio engine?

Owner: Platform Audio. Status: **main question answered (yes, on this Windows 11 build). Two items open.**
Where: Resonance-Test VM only (Win11 build 26300.10251), VB-Cable "CABLE Input", unsigned DLL built with MinGW. Test: `tools/vm/run-s1.cmd`, 1 kHz tone recorded from "CABLE Output".

## Results
| Slot | Run 1 | Run 2 (fixed DLL) |
|---|---|---|
| no effect | 0.00 dB | 0.00 dB |
| EFX | not loaded | not loaded |
| MFX | loaded, stream failed 0x80040110 | **-6.00 dB** |
| SFX | loaded, no change | **-6.00 dB** |
| after uninstall | 0.00 dB | 0.00 dB |

- The endpoint's FxProperties export is identical before and after, and the CLSID and APO entries are gone.
- No audiodg crash logged in either run. In run 1 the Code Integrity log showed no block of the DLL.
- Run 1 cause: the audio engine creates APOs **aggregated** (it passes an outer IUnknown) and our class factory refused. Any APO we write must support COM aggregation.

## Open
1. **EFX slot never loads our DLL.** Cause unknown. Not needed for v1 if MFX/SFX are enough.
2. **Shared memory from a normal user process: not proven.** The APO created `Global\ResonanceS1`, but every read came after the stream ended, when the section was already gone. It has to be read while audio plays.

## Not tested
Windows 10 22H2, Win11 24H2/25H2 release builds, Memory Integrity on, a signed DLL, real hardware drivers, driver updates, Sound settings' "Audio enhancements" switch. Risk R2 stays open until the supported versions are covered.
