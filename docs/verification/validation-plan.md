# Staged validation plan

This plan preserves the 12-step sequence in the project checklist image dated **21 September 2026**. The checkpoint image is stored at [`../development-status/i2s-validation-checkpoint-2026-09-21.webp`](../development-status/i2s-validation-checkpoint-2026-09-21.webp).

## Recorded checkpoint

The checklist marks steps 1 and 2 as complete and says the team is currently at step 3. The remaining items were listed as future steps at that checkpoint.

| Step | Validation activity | Status recorded on 21 Sep 2026 | Evidence to retain |
|---:|---|---|---|
| 1 | I²S communication works | Marked complete | UART/debug confirmation and stable receive activity |
| 2 | Slot A = Mic 1; Slot B = Mic 2 | Marked complete | Channel identity test and mapping note |
| 3 | Verify numerical audio samples | **Current step** | Raw sample dump, signed range and sample conversion check |
| 4 | Verify DC offset | Pending | Per-channel mean during silence and sound |
| 5 | Verify amplitude / clipping | Pending | Min, max, peak, peak-to-peak and clipping count |
| 6 | Verify silence versus sound | Pending | Comparable captures in quiet and with a controlled sound |
| 7 | Verify independent microphone waveforms | Pending | Separate simultaneous captures for both microphones and then all five |
| 8 | Add filtering | Pending | Filter design and configuration recorded as a new change |
| 9 | Verify filtered signals | Pending | Before/after waveform and spectrum comparison |
| 10 | GCC-PHAT | Pending | Pairwise correlation curves and known-delay test |
| 11 | TDOA | Pending | Pairwise lag measurements against expected geometric limits |
| 12 | Five-microphone localization | Pending | Known-angle tests, estimated angle, error and repeatability |

> **Configuration freeze from the original checklist:** do not change the I²S configuration during the current validation stage. Repository organization must not change firmware configuration, GPIO assignments, clock settings or microphone wiring.

## How to record a test

For each test, create a dated record using the [test record template](test-record-template.md). Include:

1. Firmware revision or commit hash.
2. Exact test configuration and wiring used.
3. Stimulus and physical setup (for example, microphone array position and source distance/direction).
4. Expected result and acceptance criterion.
5. Measured result, including raw values or plots.
6. Pass/fail/inconclusive decision and the reason.
7. Evidence filename(s), such as CSV, WAV, serial log or photograph.

Do not mark a stage complete because a function exists in source code. Mark it complete only after the test has been performed and the evidence has been saved.

## Suggested order for future testing

Follow the numbered sequence above. In particular, validate sample reconstruction and channel identity before changing filtering or localization code. Keep the I²S configuration unchanged until there is a specific measurement-based reason to investigate it. If a later change becomes necessary, save the pre-change configuration and record the reason, exact edit and before/after measurement.

## Inter-stream synchronization is a separate measurement

The three master-receiver streams share the PLL I²S clock source, but that does not prove that their DMA buffers represent the same physical sample instants. Do not hide this uncertainty with arbitrary fixed sample offsets. Once individual streams and channels have been validated, measure fixed offset and drift between streams with a repeatable common acoustic/electrical test and document the calibration method and uncertainty.
