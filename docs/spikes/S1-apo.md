# Spike S1: does our own audio effect load into Windows' audio engine?

Owner: Platform Audio. Status: **main question answered (yes, on this Windows 11 build). Two items open; run 3 is prepared, not run.**
Where: Resonance-Test VM only (Win11 build 26300.10251), VB-Cable "CABLE Input", unsigned DLL built with MinGW. Runs 1 and 2 used the first version of `tools/vm/run-s1.cmd` (commit 695027c), 1 kHz tone recorded from "CABLE Output".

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
1. **EFX slot never loads our DLL.** Cause not confirmed; candidates below. Recommendation: v1 does not use EFX.
2. **Shared memory from a normal user process: not proven.** The APO created `Global\ResonanceS1`, but every read came after the stream ended, when the section was already gone. It has to be read while audio plays.

Run 3 (planned below, not run yet) should answer both in one go.

## Not tested
Windows 10 22H2, Win11 24H2/25H2 release builds, Memory Integrity on, a signed DLL, real hardware drivers, driver updates, Sound settings' "Audio enhancements" switch. Risk R2 stays open until the supported versions are covered.

## Why EFX does not load: what the sources say
Checked 2026-12-21. "Documented" = Microsoft documentation, samples or SDK headers. "Code" = Equalizer APO's source, which does what we do and works on many PCs. "Report" = one third-party bug report. "Inferred" = our reasoning.

| Question | Answer | Basis |
|---|---|---|
| Right property and type? | Yes. CLSID in `{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},7` as REG_SZ, mode list in `{d3993a3f-99c2-4402-b5ec-a92a0367664b},7` as REG_MULTI_SZ. | Documented [1][2], Code [8] |
| Right mode? | Yes. DEFAULT is the only mode EFX accepts. | Documented [2] |
| Is EFX skipped for some devices? | Yes, when the modes are mixed below the audio engine, in the driver or hardware: "it is not possible to insert an endpoint APO" there. The EFX CLSID is then used for discovery only, and giving it a mode list is an error. The SYSVAD sample uses EFX only that way (Microsoft's proxy APO, no mode list). | Documented [3][4] |
| Is EFX skipped for virtual cables, or for devices without hardware or offload support? | No source says so. The documented case is the opposite one: drivers that mix *more* themselves. Offloaded streams skip every software APO, EFX included. | Documented [5]; the first sentence is an absence, not a proof |
| Is that VB-Cable's situation? | Unknown. It depends on the modes and stream count its pins report. `s1tool probe` reads them in run 3. | - |
| APO_REG_PROPERTIES flags? | Not the cause. Ours are INPLACE plus the three "must match" flags. Equalizer APO's EFX class uses INPLACE, frames per second and bits per sample. The same DLL and flags work as MFX and SFX. | Code [8], Inferred |
| Format negotiation? | Not the cause. The DLL was not even loaded for EFX, and formats are only asked of a created object. | Inferred from runs 1 and 2 |
| `,7` or the newer composite `,15`? | `,13` to `,15` (REG_MULTI_SZ, Windows 10 1803 and later) are "identical" to `,5` to `,7` except that they hold several effects. Nothing says `,7` stopped working on Windows 11. Not documented: which one wins if both exist. | Documented [6] |
| `PKEY_FX_Association` (`{d04e05a6-...},0`)? | Microsoft's INF samples set it to "any" (all zeros). Equalizer APO does not write it. One report says Windows 11 needs it on virtual endpoints. | Documented [3][4], Code [8], Report [9] |
| Must an SFX or MFX be attached too? | Not documented. One report says EFX alone is not enough. Equalizer APO normally installs SFX and EFX together. Runs 1 and 2 only tried EFX alone. | Report [9], Code [8] |
| Any known device type without EFX? | Combined Bluetooth devices on Windows 11: Equalizer APO switches to MFX there ("EFX will not work then"). | Code [8] |

So there is no confirmed cause. The candidates, all tried in run 3: the driver mixes modes itself (cannot be fixed from our side), the association value is missing, EFX needs an SFX next to it, the composite value is needed, or AudioEndpointBuilder keeps old values.

## Does Resonance need EFX?
**Recommendation: no. v1 attaches as MFX and does not depend on EFX.**

- Microsoft advises it: "when in doubt an effect should be place[d] in the Mode area"; EFX is meant for speaker protection and compensation. [7] (documented)
- EFX is missing on some devices for reasons we cannot change (above), so an MFX path is needed anyway. (documented, code)
- MFX sees the mix of all streams of one mode. [7] (documented)

What MFX misses, and what we do about it:

| Streams | Through our MFX? | v1 |
|---|---|---|
| Normal apps (DEFAULT mode) | Yes, measured in run 2 | - |
| Communications, media, movie | Each mode the device offers has its own MFX. If a mode is not offered, Windows uses "the next best matching mode" [10], so on a device that only has DEFAULT these streams should land there (inferred; step M1 measures communications). | Setup must register us for **every mode the endpoint lists**, not just DEFAULT, or calls would skip the EQ on some hardware. |
| Raw | Not with DEFAULT only. Raw "bypasses all signal processing except for endpoint specific, always-on processing" [11]; Windows 10 loads MFX for raw if it is registered for RAW, never SFX [7]. This is the one real gap that EFX would close. | Leave raw streams alone and say so in the UI: the app asked for untouched sound. Listing RAW for our MFX is a possible later option; step M2 measures if it works. |
| Offloaded, exclusive | No, and not through a software EFX either [5] | Already in the architecture (bypass and guidance). |

Side effect to plan for in M3 (inferred): with several modes in use there are several APO instances, each with its own limiter. Two outputs at -1 dBFS can add up to +5 dBFS after us.

Would change the recommendation: raw streams matter to users **and** EFX turns out to work on real hardware, not only on the VM.

## Who may open the section
Checked in the code of run 2 and corrected for run 3 (`kS1Dacl` and `kS1Label` in `src/res_apo/win/apo_abi.hpp`).

| Who | Run 2 | Run 3 | Why |
|---|---|---|---|
| LocalService (`LS`, S-1-5-19) | full | 0xF0007: query, map read, map write, standard rights | audiodg.exe runs as LocalService. A second APO instance opens the existing section by name and asks for exactly this. |
| Users logged on at this PC (`IU`, S-1-5-4) | generic read and write | 0x20006: map read, map write, read the permissions | The tray app. It cannot change permissions, take ownership, delete, resize or execute. |
| SYSTEM, Administrators | full | nothing | Not needed. An administrator's tool started from the desktop also has `IU`. |
| Everyone, network logons, services, app containers | nothing | nothing | Not needed. |
| Integrity label | **low**, no write-up | **medium**, no write-up | Run 2 let low-integrity processes (such as a browser sandbox) of the same user write. Medium is enough for the tray, and is what Windows assumes for objects without a label. [12] |

- An ordinary process cannot create the section first and trick the APO: creating a `Global\` section needs SeCreateGlobalPrivilege, which administrators and services have. [13][14] (documented)
- **Not settled:** whether audiodg.exe's token is restricted or in an app container. Report [9] says it is a less-privileged app container. The section's creator does not notice, but a second APO instance could be refused, and then needs one more entry (the restricting SID, or the Audiosrv service SID). Run 3 logs audiodg's own token and the result of reopening the section by name.
- **For the product:** `IU` means every user logged on at the PC, including fast user switching and Remote Desktop. Setup should store the SID of the user it was installed for and the APO should grant only that SID.

## Run 3 plan
Not run yet. Nothing in this section is a result. The tool, its cleanup and the scripts were tried under wine on Linux, including crashes, kills, hanging audio and two copies at once. That says nothing about the Windows audio engine, integrity levels, folder permissions or VB-Cable; the last part of this section lists what only this run can show.

One run, about 3 minutes (estimate; 90 seconds under wine), in the **Resonance-Test VM only**. `s1tool` refuses to run unless the CPU reports a hypervisor, the machine is not a Hyper-V host, and the BIOS names a known VM program.

### Steps
1. Take a snapshot of the VM. Check that VB-Cable is installed and that "CABLE Input" and "CABLE Output" are enabled and not muted.
2. Copy four files into one folder in the VM: `s1tool.exe` and `ResonanceS1Apo.dll` (from `build/mingw/src/res_apo`), `run-s1.cmd` and `run-s1-user.cmd` (from `tools/vm`).
3. Log on as a normal desktop user with administrator rights and UAC **on**. With UAC off there is no ordinary user process; the tool then uses a stripped copy of its own token and says so.
4. Right-click `run-s1.cmd` > "Run as administrator".
5. When it waits, open `C:\ResonanceS1-run3` in Explorer and double-click `run-s1-user.cmd` (**not** as administrator). It prints "Waiting for the test to start". This is a second, independent proof; the run also works without it.
6. Press a key in the first window. Play no other sound and do not close the window.
7. At the end the window shows a box with the result and waits for a key. Read the box before you press one.
8. Copy `s1-log.txt` and `s1-result.txt` (next to `run-s1.cmd`) out of the VM. Near the top the log has the SHA-256 of both binaries.

To stop early, press Ctrl+C **once** and wait: the tool cleans up and shows its box first. If Windows then asks "Terminate batch job (Y/N)?", answer N.

If the window was closed or the VM restarted during the run: run `run-s1.cmd cleanup` as administrator. It adds to the log of the interrupted run. If it reports code 3, roll back the snapshot.

From a script: `run-s1.cmd nopause` (or `cleanup nopause`), started with administrator rights. It never waits for a key. `run-s1-user.cmd` and `run-s2-test.cmd` take `nopause` too.

### Safety
- **One at a time.** run3, cleanup and the work folder steps hold one named lock (`Global\ResonanceS1Tool`, administrators only). A second one refuses with code 1 and changes nothing.
- **Work folder.** `C:\ResonanceS1-run3` is created together with its permissions: SYSTEM and administrators full, users read and run. An existing folder is never taken over. One file in it, `s1-user-log.txt`, may be written by the signed-in user: the text output of `run-s1-user.cmd`.
- **Backup.** If the file is missing or changed when run3 cleans up, run3 restores from memory and still reports FAIL and code 3. If a separate cleanup finds the test effect but no backup, or a damaged one, it reports code 3 every time and says to roll back.
- **Hanging audio.** Listing devices may take 15 s, the driver questions 20 s, starting a stream 30 s, stopping it 10 s. After that the step counts as NOT TESTED and the next one restarts the audio service. Two such calls end the test, and the cleanup follows.

### What it does
| Step | FxProperties of "CABLE Input" | Question |
|---|---|---|
| baseline | unchanged | Does the tone get through? If not, it stops with code 2; nothing was attached. |
| driver | - | Modes and stream count of VB-Cable's pins, offload support (read-only) |
| M1 | MFX, mode DEFAULT | Shared memory test while the tone plays. Then: does MFX see normal, communications and raw streams? |
| M2 | MFX, modes DEFAULT, COMMUNICATIONS, MEDIA, RAW | The same three streams |
| E1 | EFX alone, as in runs 1 and 2 | Repeat of the known failure |
| E2 | E1 + association "any" | Was the association missing? |
| E3 | SFX + EFX | Does EFX need a neighbour? |
| E4 | SFX + EFX + association, normal and raw stream | Both together |
| E5 | Composite `,13` + `,15` + association | Are the newer values needed? |
| E6 | E4, AudioEndpointBuilder restarted as well | Were old values cached? |
| cleanup | restored from the backup, then compared | Always runs, also after an error or Ctrl+C. The tone is measured once more if anything was attached. |

Before each step the effect slots of this one device are emptied, so steps do not influence each other. The backup covers the whole key (values, types, bytes, subkeys, permissions) and is on disk before the first change. FxProperties of all other devices is compared before and after.

### Expected output and how to read it
**On the screen** (and in `s1-result.txt`, and once more at the end of the log), if every answer is "yes":
```
##############################################################################
##  RESULT of run3
##  No check failed, none was left out.
##  Exit code 0: everything ran and everything is back. This is about the machine, not about the answers.
##############################################################################

Code 0: all steps ran and everything is back. That does NOT mean every check passed.
Result: "<folder>\s1-result.txt"
Log:    "<folder>\s1-log.txt"
Press any key to continue . . .
```
If something failed, the box counts and lists it, and the last line above "Press any key" says so, **also with code 0**:
```
##  >>>>>  1 FAILED  <<<<<
##  FAIL: shared memory: the counters do NOT advance
...
!!!!!!!!!!  AT LEAST ONE CHECK FAILED: read the FAIL lines above  !!!!!!!!!!
```
The box covers the shared memory checks, steps that could not run, and the cleanup. The levels of the MFX and EFX steps are answers, not checks: they are in the log under SUMMARY.

| Exit code | Meaning |
|---|---|
| 0 | All steps ran, everything is back. Checks may still have failed: read the box. |
| 1 | Refused, no audio setting was changed. The reason is on the screen. |
| 2 | A step could not run, the tone did not get through, it was stopped, or `s1tool` crashed and the cleanup after it succeeded. Everything is back. |
| 3 | Not everything was put back, or that is not certain. Copy the log out, roll back the snapshot. |

**In the log**, with the values that would mean "yes":
```
===== step M1: MFX for DEFAULT mode; shared memory test =====
  the section was written by process <n>: C:\Windows\System32\audiodg.exe
  control, this elevated process 1234 opens the section: OK
  normal user process 2345 started with the desktop shell's token (the signed-in user)
    seen from here: user: <PC>\<user> (S-1-5-21-...)
    seen from here: integrity level: Medium (S-1-16-8192)
    seen from here: elevated: no, Administrators group: not enabled, INTERACTIVE (S-1-5-4): yes
    user| RESULT open: read+write OK after 0 ms
    user| object: \BaseNamedObjects\ResonanceS1
    user| RESULT writer: the Windows audio engine (audiodg.exe)
    user| read 1: process calls <n>, frames <n>, ...
    user| read 2 (500 ms later): process calls <larger>, frames <larger>, ...
    user| RESULT counters: advancing (+<n> calls, +<n> frames)
    user| writing 0x5253.... into mailbox 0 at process call <n>
    user| RESULT write: the APO read it back (echo ..., expected ..., seen by the APO at process call <n>)
    user| RESULT permissions: changing them is refused, Win32 error 5 (Access is denied.)
    user| exit code 0
  the tone was playing before: yes, after: yes (...)
  low-integrity process 3456 started with ...
    low | open for writing: refused, Win32 error 5 (Access is denied.)
  apo.log| ... audiodg.exe): own token: ...
  apo.log| ... audiodg.exe): section reopened by name from this process: OK
  apo.log| ... audiodg.exe): user process wrote 0x5253.... in mailbox 0; read back here at process call <n>
```
**Shared memory** is proven only if the six "shared memory" lines of the summary say PASS **and** the user process is shown at medium integrity, not elevated, and the tone was playing before and after. The APO answers with the value XOR 0x5A5AA5A5, so the answer cannot be the user's own write. The section must come from audiodg.exe; the elevated process checks the full path, the user process may only see the name.

| If the user process gets | and the elevated control gets | it means |
|---|---|---|
| error 5 | OK | permissions or label are wrong: compare the "section security" line with the table above |
| error 2 | error 2 | the APO made no section: see its "CreateFileMapping" or "shared memory" line in the apo.log lines |
| error 2 | OK | a different name directory: compare the "object" lines and "named-object isolation" |
| "NOT audiodg.exe" | any | another program made the section; nothing else in the test counts |
| "NOT TESTED" | any | the check was not valid (wrong token, or the tone stopped); it proves nothing |

**Levels.** "processed once" is -6 dB, "processed twice" is -12 dB, "not processed" is 0 dB, each within 0.5 dB.

| Result | Conclusion |
|---|---|
| M1 communications once, raw not processed | As the documentation suggests; the v1 recommendation stands |
| M1 communications not processed, M2 once | Setup must list COMMUNICATIONS (and the other modes) even if the driver does not |
| M2 raw once | RAW can be offered later as an option through MFX, without EFX |
| A raw stream fails with an HRESULT | Also an answer: this device offers no raw mode |
| E1 or E2 once, or E3 to E6 twice | EFX loads; the first step that does names the missing piece |
| E1 and E2 not processed, E3 to E6 only once | EFX is not used on this device. If the driver section shows several modes or more than one stream on the streaming pin, the documented reason fits (the driver mixes). If it does not, the cause stays unknown; v1 does not need it. |

**Cleanup** must show only PASS lines, ending in `cleanup : PASS, everything is back`.

### What only this run can confirm
Wine cannot show these, so check them in the log:
- The `work folder` lines near the top: `O:BA` and only `SY`, `BA` and `BU` (0x1200a9) for the folder; for `s1-user-log.txt` also `IU`.
- `run-s1-user.cmd` really runs and writes its log as an ordinary user from that folder.
- The ordinary user process finds the name audiodg.exe for a process it may not open.
- The window stays open after a start by right-click, and what Windows' own Ctrl+C question does.
- Under real Windows a hung audio call ends when the audio service is restarted.

## Sources
1. [PKEY_FX_EndpointEffectClsid](https://learn.microsoft.com/windows-hardware/drivers/audio/pkey-fx-endpointeffectclsid)
2. [PKEY_EFX_ProcessingModes_Supported_For_Streaming](https://learn.microsoft.com/windows-hardware/drivers/audio/pkey-efx-processingmodes-supported-for-streaming)
3. [Implementing Audio Processing Objects](https://learn.microsoft.com/windows-hardware/drivers/audio/implementing-audio-processing-objects) (the note below the SYSVAD tablet INF sample)
4. [SYSVAD ComponentizedAudioSample.inx](https://github.com/microsoft/Windows-driver-samples/blob/main/audio/sysvad/TabletAudioSample/ComponentizedAudioSample.inx) (section MsApoFxProxy.I.Association0.AddReg)
5. [Hardware-Offloaded Audio Processing](https://learn.microsoft.com/windows-hardware/drivers/audio/hardware-offloaded-audio-processing)
6. [PKEY_CompositeFX_EndpointEffectClsid](https://learn.microsoft.com/windows-hardware/drivers/audio/pkey-compositefx-endpointeffectclsid)
7. [Audio Processing Object Architecture](https://learn.microsoft.com/windows-hardware/drivers/audio/audio-processing-object-architecture)
8. Equalizer APO 1.4, [DeviceAPOInfo.cpp](https://github.com/mirror/equalizerapo/blob/master/DeviceAPOInfo.cpp) and [EqualizerAPO.cpp](https://github.com/mirror/equalizerapo/blob/master/EqualizerAPO/EqualizerAPO.cpp) (GPL: read for facts, no code used)
9. [AuraDSP issue 5](https://github.com/li589/AuraDSP/issues/5), one project's findings on Windows 11 24H2, read in translation, not verified
10. [Audio Signal Processing Modes](https://learn.microsoft.com/windows-hardware/drivers/audio/audio-signal-processing-modes)
11. [AUDCLNT_STREAMOPTIONS](https://learn.microsoft.com/windows/win32/api/audioclient/ne-audioclient-audclnt_streamoptions)
12. [Mandatory Integrity Control](https://learn.microsoft.com/windows/win32/secauthz/mandatory-integrity-control)
13. [Kernel object namespaces](https://learn.microsoft.com/windows/win32/termserv/kernel-object-namespaces)
14. [Privilege constants](https://learn.microsoft.com/windows/win32/secauthz/privilege-constants)
