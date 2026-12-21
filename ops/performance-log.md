# Resonance: Performance log

Kept by: Head of People. Every closed task card gets one row.

**Scoring:** ✅ On track: passes acceptance within budget. ⚠️ Underperforming: fails acceptance twice, more than 50% over budget, breaks the build, ignores the architecture, invents APIs, or loops without progress.
**Process:** 1st strike = written warning (what went wrong with evidence, corrected expectation, one more attempt with a fixed budget). 2nd strike = fired, handoff note written, replacement hired with that note in its brief. QA is never struck for blocking a merge.

## Card scores

| Date | Agent | Card | Budget | Used | Acceptance | Score | Notes |
|---|---|---|---|---|---|---|---|
| 2026-12-21 | CEO (acting Architect) | ARC-1 repo skeleton + CI | 15 | ~12 | CI green on Windows MSVC, Linux gcc/clang; OS-header check catches a planted include | ✅ | Took 5 CI rounds to fix toolchain differences (VS generator, doctest, MSVC warning). |
| 2026-12-21 | CEO (acting Architect) | ARC-2 interface headers | 10 | ~4 | Headers compile in all targets | ✅ | Builders confirm at their first cards. |
| 2026-12-21 | CEO (acting Platform) | PLT-1 enumeration | 12 | ~5 | Ran on Mason's PC: 52 endpoints, states correct, no crash | ✅ | |
| 2026-12-21 | CEO (acting Platform) | PLT-2 format probe | 10 | ~3 | MOONRIVER 3: 21 int formats 44.1-384 kHz accepted | ✅ | 352.8 kHz was missing from candidates; added. |
| 2026-12-21 | CEO (acting Platform) | PLT-3 hot-plug | 8 | ~4 | Mason unplugged/replugged MOONRIVER 3: state + default events within 33 ms; same endpoint id after replug | ✅ | Output was buffered when redirected; fixed. |

| 2026-12-21 | CEO (acting UI) | UI-S5 toolkit spike + UI-1 test window | 10 + 10 | ~8 | Idle 2.5 MB private / 14 MB WS; warm start 34 ms; window frees memory on close | ✅ | Graceful quit bug and cut-off columns found on hardware; fixed. |

## Warnings

| Date | Agent | Card | What went wrong (evidence) | Corrected expectation | Retry budget | Outcome |
|---|---|---|---|---|---|---|

## Firings and handoffs

| Date | Agent | Reason | Handoff note | Replacement |
|---|---|---|---|---|
