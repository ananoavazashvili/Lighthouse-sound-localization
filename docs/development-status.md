# Development status and verification record

## Last explicit validation checkpoint supplied

The supplied checklist screenshot is dated **21 September 2026** and is preserved at [`development-status/i2s-validation-checkpoint-2026-09-21.webp`](development-status/i2s-validation-checkpoint-2026-09-21.webp).

At that checkpoint, the project notes record:

| Stage | Item | State in the 21 Sep checklist |
|---:|---|---|
| 1 | I²S communication works | Checked |
| 2 | Slot A = Mic 1; Slot B = Mic 2 | Checked |
| 3 | Verify numerical audio samples | **Current stage** |
| 4 | Verify DC offset | Pending |
| 5 | Verify amplitude / clipping | Pending |
| 6 | Verify silence versus sound | Pending |
| 7 | Verify independent microphone waveforms | Pending |
| 8 | Add filtering | Pending |
| 9 | Verify filtered signals | Pending |
| 10 | GCC-PHAT | Pending |
| 11 | TDOA | Pending |
| 12 | Five-microphone localization | Pending |

The screenshot explicitly says not to change the I²S configuration at that stage. This is preserved as a project constraint for repository setup and staged validation.

## Later firmware implementation is not the same as test completion

The supplied STM32CubeIDE project contains a `main.c` snapshot dated **3 October 2026**. Its source includes code for three-stream circular-DMA acquisition, sample decoding, event detection, GCC-PHAT, SRP-PHAT-style direction search, TDOA/DOA refinement and stepper/pump control.

This establishes that the functionality is present in the saved source snapshot. It does **not** establish that the later code completed or passed every corresponding hardware test. No later measurement log or test report was supplied that updates the 21 September checklist. Therefore this repository does not mark those later stages as verified.

## Stream synchronization and calibration status in the saved source

The 3 October source defines three I²S master-receiver streams that use the PLL I²S source. Its configuration has `APP_CALIBRATION_MODE = 0`; the inter-stream offset constants for I²S3 and I²S1 are both `0.0` samples. These are uncalibrated defaults in the saved snapshot, not measured proof of zero offset or drift.

A shared PLL provides a common frequency reference, but the supplied materials do not establish sample-aligned starts or the absence of relative drift between the three streams. Keep this as a separate measurement task.

## Recommended evidence standard

For each completed stage, save a dated test record containing the firmware revision, exact configuration, test setup, expected result, measured result, pass/fail decision and supporting files (serial log, CSV/WAV, plots or photographs). Use the [validation plan](verification/validation-plan.md) and [test record template](verification/test-record-template.md).


## Separate GO keyword-recognition extension

The supplied GO extension includes training, offline inference, fine-tuning and live host-PC detection scripts, as well as three model checkpoints and training plots. Checkpoint metadata records 95.56% validation accuracy for `best_go_cnn.pth` (epoch 14) and 92.50% personal / 93.66% public accuracy for `adapted_go_cnn.pth` (epoch 3). These are stored metadata values only: the datasets, split manifests and training logs were not supplied, so the numbers cannot be independently audited here.

The live detector expects a matching ESP32 framed-audio protocol and sends a `G` command back through the ESP32 toward STM32 UART1. The supplied archive does not contain the ESP32 firmware or the local datasets. Consequently, this extension is documented as an implemented software experiment with an incomplete reproducibility package; end-to-end hardware operation is not marked as verified. See [the GO recognition extension README](../extensions/go-word-recognition/README.md).
