# Resonance: Third-party licenses inventory (TW-1)

Owner: Tech Writer. Rule: nothing ships without a row here. Each new dependency is added to this file in the same PR that adds it, and the Architect checks this at review.

Status key: **In use** (built into a shipped binary), **Dev only** (tests, benches, CI; never shipped), **Candidate** (planned; verify the license before the PR that adds it), **Test tool** (installed in the test VM only).

## Code

| Component | Version | Used by | Status | License | Obligations | Notes |
|---|---|---|---|---|---|---|
| Dear ImGui | v1.91.5 | res_tray settings window | In use | MIT | Keep copyright + license text in the About box / NOTICE file | Fetched by CMake FetchContent. |
| doctest | v2.4.12 | tests | Dev only | MIT | None for shipped builds | |
| MinGW-w64 runtime (CRT, winpthreads) | distro package | container cross-builds (static) | In use for MinGW builds | MinGW-w64 runtime: mostly public domain / ZPL; winpthreads: MIT + BSD | Ship notice text with MinGW-built binaries | Release builds will be MSVC, which avoids this; MinGW builds are for testing. |
| libstdc++ / libgcc | GCC 13+ | MinGW builds (static) | In use for MinGW builds | GPLv3 with the GCC Runtime Library Exception | The exception allows closed or open distribution of compiled programs; no source obligation for our code | Same note as above. |
| MSVC runtime | VS 2022 | release builds | In use | Microsoft redistributable terms | Use static CRT or the official redist; do not ship debug CRT | |
| Windows SDK headers/libs | current | all Windows code | In use | Microsoft SDK license | None beyond normal use | |
| libsamplerate | 0.2.x | tools/bench (S4 shootout) | Dev only | BSD-2-Clause | None (not shipped) | Our own resampler won S4, so not needed in the product. |
| speexdsp | 1.2.x | tools/bench (S4 shootout) | Dev only | BSD-3-Clause | None (not shipped) | |
| toml++ | v3.4.0 | res_config profile files (UI-2) | In use | MIT (checked: LICENSE in the repo) | Keep copyright + license text in NOTICE | Header-only; fetched by CMake. The Equalizer APO parser is our own and needs no dependency. |
| FFT (pffft or KissFFT) | n/a | convolver, analysis (M4) | Candidate | pffft: FFTPACK-style BSD-like; KissFFT: BSD-3-Clause (verify both) | Notice text | Pick in an M4 spike on speed. |
| SOFA loader (libmysofa) | n/a | HRTF loading (M4) | Candidate | BSD-3-Clause (verify) | Notice text | |

## Data

| Data set | Used for | Status | License | Obligations | Notes |
|---|---|---|---|---|---|
| HRTF set(s) | binaural renderer (M4) | Candidate | **Unclear until chosen.** Sets differ (some CC BY, some research-only) | Attribution if CC BY | Only ship a set with clear permissive terms. Escalate under risk R7 if the best set is research-only. |
| AutoEQ code | headphone EQ presets (M5) | Candidate | MIT (code) | Notice text | |
| AutoEQ / headphone measurement data | headphone EQ presets (M5) | Candidate | **Unclear.** Measurements come from several reviewers with their own terms | Unknown | Default plan: do not bundle; download on demand from the public repo at the user's request, with credit shown. Decision before M5. |
| Impulse responses for reverb / rooms | effects rack (M4) | Candidate | n/a | n/a | Plan: generate our own algorithmically, so no third-party terms apply. |

## Test-only tools (never shipped, never installed on user machines)

| Tool | Where | License | Notes |
|---|---|---|---|
| VB-Audio Virtual Cable 2.1.5.8 | Test VM only (S2 format tests) | Donationware, free for personal use | Not redistributed; each tester installs it themselves. |
| VirtualBox 7.2 | Mason's PC, for the test VM | GPLv3 (base package) | Extension Pack (if ever installed) has a separate PUEL license; we don't need it. |

## Open items
- Verify the "(verify)" rows when each candidate is added.
- Choose the HRTF set (M4) and the AutoEQ data approach (M5); both depend on risk R7.
- Create a `NOTICE.txt` generated from this table and ship it with the installer (M7).
