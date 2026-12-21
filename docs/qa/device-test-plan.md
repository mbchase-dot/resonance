# QA-2: M1 device test plan

Owner: QA & Performance. Covers the read-only device layer (`res_device`, `resdev`, tray test window) and the S2 format-write prototype. Status column records the result of the last run.

Machines: **PC** = Mason's PC (read-only tests only), **VM** = Resonance-Test (anything that writes), **CI** = mock backend tests on every push.

## Enumeration (PLT-1)
| # | Test | Where | Expected | Status |
|---|---|---|---|---|
| E1 | `resdev list` lists every render and capture endpoint with state | PC | Same devices as Sound control panel, incl. disabled/unplugged | Pass (52 endpoints) |
| E2 | Default render/capture device marked | PC | Matches Windows default | Pass |
| E3 | Device and mix format shown per active device | PC | Matches control panel "Default Format" | Pass (MOONRIVER 3: 48 kHz/16) |
| E4 | Unicode / long friendly names | PC | No truncation or mojibake in console and tray window | Pass after column fix |
| E5 | Mock backend: empty, one device, many devices | CI | No crash, correct counts | Pass |

## Supported formats (PLT-2)
| # | Test | Where | Expected | Status |
|---|---|---|---|---|
| F1 | `resdev formats <n>` on a USB DAC | PC | Every exclusive-mode format the DAC accepts | Pass (21 int formats, 44.1-384 kHz) |
| F2 | Formats on a device that accepts one format only | VM (HD Audio) | Exactly one format listed | Pass (44.1 kHz/16) |
| F3 | Formats on an inactive device | PC | Clear "not active" message, no crash | Pass |
| F4 | Candidate list covers 44.1/48 families up to 384 kHz incl. 352.8 | CI | Unit test on `standard_candidates` | Pass |

## Hot-plug (PLT-3)
| # | Test | Where | Expected | Status |
|---|---|---|---|---|
| H1 | Unplug USB DAC while `resdev watch` runs | PC | State-changed + default-changed events within 1 s | Pass (33 ms) |
| H2 | Replug | PC | Same endpoint id as before | Pass |
| H3 | Tray window open during unplug/replug | PC | List updates within 1 s | Pass |
| H4 | No output device at all (only device unplugged) | PC | "No default output" shown, no crash | Pass |
| H5 | Output redirected to a file (`resdev watch > log`) | PC | Events written as they happen | Pass after unbuffered-output fix |

## Format write prototype (S2, VM only)
| # | Test | Where | Expected | Status |
|---|---|---|---|---|
| W1 | `setformat` without `--yes` | VM | Refuses, changes nothing | Pass |
| W2 | Method B as standard user | VM | Stored format changes, no admin | Pass; engine did **not** follow |
| W3 | Method A as standard user and admin | VM | Writes without admin; engine follows within 2 s | Pending run 3 (fixed build) |
| W4 | `restore` after several writes | VM | Returns to the first original format | Pass (B) |
| W5 | Write while audio plays | VM | Stream survives or recovers within 1 s | Pending run 3 |

## Not covered in M1
Bluetooth devices (S3 shows Windows doesn't report the codec; nothing to test yet), multiple DACs at once, Windows 10. Added at M3 with the APO.
