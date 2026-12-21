# Resonance: Risk list (M0)

Owner: CEO, with the Chief Architect. Rated Likelihood / Impact as High, Medium, Low. Reviewed at every milestone.

| ID | Risk | L / I | Mitigation | Owner | Trigger to escalate to Mason |
|---|---|---|---|---|---|
| **R1** | **Kernel driver signing.** A virtual audio device needs an EV certificate, a Windows Hardware Developer Program account, and attestation or WHQL/HLK signing. Microsoft's attestation page currently says attestation-signed drivers for retail audiences are not published on Windows Update, so the distribution route for a phase 2 driver is unclear. | H / H for phase 2; none for v1 | v1 uses a user-mode sAPO, no kernel driver. Phase 2 starts only after a decision on certificate, account and distribution route (cost, time, who owns the company identity). | Architect | Before any phase 2 work; it needs Mason's money and identity. |
| **R2** | **sAPO still loads unsigned-by-WHQL on current Windows.** Equalizer APO does this today, but it relies on registering into endpoint FX properties, which Microsoft could tighten (Windows 11 introduced `Class=AudioProcessingObject` packaging for APOs delivered with drivers). | M / H | Spike S1 in a VM on Win10 22H2, Win11 24H2 and 25H2 before M3. Fallback: virtual device path (hits R1). | Platform Audio | If S1 fails on any supported Windows version. |
| **R3** | **Undocumented `IPolicyConfig`** for setting shared-mode format can change or break with any Windows update. | H / M | Spike S2 compares it with writing the documented property key; wrap whichever wins behind one interface; detect failure and fall back to "open Windows Sound settings" with instructions. | Platform Audio | Recommending the undocumented path for v1. |
| **R4** | **Driver updates reset APO registration.** GPU/Realtek/USB driver updates rewrite endpoint FX keys, silently removing our APO (a known Equalizer APO pain point). | H / M | Tray heartbeat check (architecture §5) shows "engine not running" with a one-click repair (elevated). | Platform Audio | — |
| **R5** | **Anti-cheat interaction.** Anti-cheat systems (Vanguard, Easy Anti-Cheat, BattlEye) watch for injected code and suspicious drivers. | M / M | Never inject into game processes. The APO runs in `audiodg.exe`, not the game. Per-app focus detection uses documented window/process APIs only. Hotkeys via `RegisterHotKey`. QA tests a list of popular anti-cheat titles at M3 and M7. A quick search found no confirmed blocks of APO-based tools, but this is not proven. | QA | Any confirmed ban or block report. |
| **R6** | **System audio left broken** after install, crash or uninstall (users lose sound). | M / H | Installer backs up every key it touches; uninstall restores exactly; QA's registry + endpoint diff is a release gate; global bypass path is a pure copy; APO catches all faults and falls back to pass-through. | QA + Platform | Any failed clean-uninstall test. |
| **R7** | **Data licensing.** AutoEQ code is open, but the headphone measurements come from several sources with different terms; HRTF sets and IRs vary too. | M / M | Tech Writer's `docs/licenses.md` before M2 merges; only ship data with clear permissive terms; download AutoEQ data on demand from the public repo rather than bundling if terms are unclear; generate our own IRs. | Tech Writer | Any must-have data set with unclear license. |
| **R8** | **Budgets.** 40 MB idle RAM and < 1 s cold start are tight with a GPU-backed UI; 5% CPU for the full rack is tight with convolution reverb + HRTF. | M / M | Spike S5 early; UI window destroyed when closed; per-effect CPU metering from day one; QA benchmarks every PR touching DSP. | QA | Any gate missed by > 20% at a milestone. |
| **R9** | **Latency in the APO path is set by Windows' engine period** (typically 10 ms), so "< 5 ms low-latency mode" may be out of our control. | M / M | Measure in S6. If Windows' period dominates, low-latency mode means "we add < 1 ms on top" and the UI says so honestly. | QA + Architect | If the < 5 ms target can't be met as written. |
| **R10** | **No Windows spatial sound registration for third parties.** Microsoft's spatial sound docs list only Dolby Atmos, DTS:X, DTS Headphone:X and Windows Sonic. | H / L | Virtualize 5.1/7.1 content ourselves; virtual 7.1 device in phase 2. | Architect | — |
| **R11** | **Bluetooth codec info** probably isn't exposed by Windows. | H / L | Spike S3; UI says "not reported by Windows" instead of guessing. | Platform Audio | — |
| **R12** | **Hearing test misread as medical.** | L / M | Clear "not a medical test" label; gentle capped curve. | Tech Writer | — |
| **R14** | **Unsigned exes are slowed or blocked.** The first launch of the unsigned tray app on Mason's PC took 27 s (warm launches 34 ms), probably a reputation scan; App Control is enforced on his PC. | M / M | Authenticode-sign every exe and DLL from M3 (cloud signing, e.g. Azure Trusted Signing, or an OV cert); measure first-launch time in QA. | Platform + QA | Before any build is shared beyond Mason. |
| **R13** | **Agent quality.** Agents inventing Windows APIs or looping. | M / M | "No undocumented guesses" rule; spikes before builds; HR strike process; QA gate. | HR | Any firing. |

## Things that need Mason's OK before they happen
- Creating the GitHub repo (ARC-1).
- Any test on Mason's own machine that installs the APO, changes device formats, or needs admin rights (S1, S2, later M3). Default plan is a Windows VM. Does Mason have one, or should QA's plan include setting one up?
- Phase 2 kernel driver: certificate purchase and developer account.

## Sources
- [Deploying audio processing objects (Microsoft)](https://learn.microsoft.com/en-us/windows-hardware/drivers/dashboard/deploying-audio-processing-objects)
- [Windows 11 APIs for APOs (Microsoft)](https://learn.microsoft.com/en-gb/windows-hardware/drivers/audio/windows-11-apis-for-audio-processing-objects)
- [Attestation signing (Microsoft)](https://learn.microsoft.com/windows-hardware/drivers/dashboard/code-signing-attestation)
- [Spatial Sound for app developers (Microsoft)](https://learn.microsoft.com/windows/win32/coreaudio/spatial-sound)
