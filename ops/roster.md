# Resonance: Roster

Kept by: Head of People. Last updated: 2026-12-21 (after M1 sign-off).

**Correction (2026-12-21):** through M1 and early M2, no separate agents were hired. The CEO did every role's cards itself and graded its own work (see ops/performance-log.md). On 2026-12-21 Mason approved switching to real, separate agents where that is more efficient and precise:
- independent parts of a milestone go to separate worker agents (2-5 at a time);
- a separate QA agent checks every result, so nobody grades their own work;
- small or strictly sequential steps (for example a VM test run) stay with one agent;
- strike rules unchanged: one written warning, then fire and replace with a handoff note.

Each hire below is a separate Claude agent started with its task cards and `docs/architecture.md` as its brief. "Acting" means the CEO did the work without a hire.

| Role | Reports to | Agent | Status | Strikes | First cards |
|---|---|---|---|---|---|
| CEO / Orchestrator | Mason | Claude (this thread) | Active | — | M0 plan |
| Head of People | CEO | Acting: CEO | Not hired separately | 0 | HR-1, HR-2 |
| Chief Architect | CEO | Acting: CEO | Not hired separately | 0 | ARC-1, ARC-2 |
| DSP Engineer | Architect | DSP agent #1 (hired 2026-12-21) | Active | 0 | FIX-DSP |
| Effects Engineer | Architect | Effects agent #1 (hired 2026-12-21) | Active | 0 | FIX-FX |
| Platform Audio Engineer | Architect | Platform agent #1 (hired 2026-12-21) | Active | 0 | FIX-PLT |
| UI Engineer | Architect | UI agent #1 (hired 2026-12-21) | Active | 0 | FIX-UI |
| QA & Performance Engineer | CEO (independent) | QA agent #1 (hired 2026-12-21) | Active: re-checking the self-graded M1/M2 cards | 0 | QA-RECHECK-1, then reviews every new card |
| Tech Writer | CEO | — | Briefed | 0 | TW-1, TW-2 |

## Proposed future hires (not hired)

| Role | When | Justification |
|---|---|---|
| Installer/Packaging Engineer | M7 (or earlier if S1 shows registration is hard) | Install/uninstall must leave system audio exactly as it was; that is a full workstream with its own test matrix, and the Platform engineer will be loaded with M3. |
| Spatial Audio Researcher | M4, only if HRTF quality or licensing needs dedicated work | Picking and validating a default HRTF set, SOFA edge cases, and listening-test design would otherwise land on the DSP Engineer during the busiest milestone. |
| Kernel Driver Engineer | Phase 2 only, after R1 is resolved | The virtual audio device is a kernel driver with its own signing pipeline. Not needed for v1. |

## Change log

| Date | Change | Reason |
|---|---|---|
| 2026-12-21 | Roster created, all roles briefed | M0 |
| 2026-12-21 | Corrected: M1/early M2 done by the CEO acting in every role. Hired QA agent #1 for an independent recheck. Other roles are hired as their next cards start. | Mason approved real separate agents |
| 2026-12-21 | Hired DSP, Effects, Platform and UI agents #1 for fix round 1. Hiring and logs stay with the CEO; grades come from QA. | QA-RECHECK-1 |
