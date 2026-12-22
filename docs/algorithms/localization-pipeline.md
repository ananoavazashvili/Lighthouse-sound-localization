# Localization pipeline in the saved firmware snapshot

This page documents the processing chain and parameter values visible in `firmware/STM32F411_5Mic/Core/Src/main.c`. It is not a substitute for test results. The code's presence does not establish that the complete algorithm has been validated on the assembled microphone array.

## 1. Sample acquisition and reconstruction

The firmware receives three I²S streams through circular DMA. The active source maps the slots as follows:

- I²S2 left/right → Mic 1/Mic 2
- I²S3 left/right → Mic 3/Mic 4
- I²S1 left → Mic 5

Each microphone sample is reconstructed from two 16-bit words by `MakeSample()`. The source uses a signed 24-bit representation after shifting the assembled word by eight bits. Preserve this extraction logic unless a deliberate sample-format investigation establishes that it is wrong; the project notes explicitly say not to alter the I²S configuration during the current audio-validation work.

## 2. Filtering and event capture

The source applies a continuous first-order high-pass filter with a configured cutoff of **100 Hz**. It maintains a **1024-sample** ring buffer and uses a sample-oriented event detector. When an event is accepted, the capture is frozen for analysis rather than printing continuously during acquisition.

The event-validation code includes onset search and an impulsiveness check. The GCC analysis window is configured for **256 samples**, starting **48 samples before** the detected onset, with a Tukey taper.

## 3. Pairwise GCC-PHAT

For five microphones, the firmware evaluates ten microphone pairs. The saved configuration includes:

| Parameter | Source value |
|---|---:|
| FFT size | 512 points |
| Analysis window | 256 samples |
| Frequency band | 300–6500 Hz |
| Correlation curve interpolation | 4× |
| Interpolated lag spacing | 0.25 sample |
| Retained lag range | ±12 samples |

The source normalizes the pairwise GCC-PHAT curves and applies frequency-bin selection/weighting before locating candidate peaks. The exact implementation and thresholds should be read from the active `main.c`; this page is a high-level guide, not a replacement for the source.

## 4. Lag sign convention

The source documents the following convention:

- `lag(a, b) > 0` means microphone `b` receives the sound later than microphone `a`.
- The plane-wave model is written as `t_i = t_0 - p_i · u / c`.
- The corresponding pair lag is `lag(a,b) = -((p_b - p_a) · v) * f_s / c`, where `v` is the horizontal component of the unit direction vector.

This convention must remain consistent in correlation indexing, calibration, geometry and direction estimation. Do not reverse the sign in one stage without updating and rechecking the full chain.

## 5. Joint direction search and refinement

The implementation uses an SRP-PHAT-style search over candidate horizontal direction vectors. It evaluates the mean normalized GCC score across microphone pairs at the lags predicted by each candidate direction. The source then checks candidate ambiguity, snaps individual pair estimates near the candidate-predicted lag, and refines the direction using weighted least squares with outlier handling.

The source also includes residual/uncertainty checks and a triangle-closure diagnostic. These are implementation features; measured accuracy, repeatability and robustness still need to be recorded through tests.

## 6. Geometry

The active source contains one authoritative coordinate array for the five microphone positions. The intended model is a regular pentagon with radius **0.08935 m**, centred at the origin. Azimuth 0° points along +x toward Mic 5; angles increase counter-clockwise toward Mic 3.

The coordinates are listed in [microphone-array.md](../hardware/microphone-array.md). They are the model used by this source snapshot. Confirm that the physical microphone centres match the model before treating estimated azimuth as calibrated.

## 7. Inter-stream timing and calibration

The three I²S streams are independently configured master receivers and use the PLL I²S clock source. A common clock source does not prove phase-aligned startup, a fixed frame offset, or absence of relative drift.

The saved source defines calibration mode and stream-offset parameters, but the current snapshot has:

- `APP_CALIBRATION_MODE = 0`
- `CAL_OFFSET_I2S3_SAMPLES = 0.0f`
- `CAL_OFFSET_I2S1_SAMPLES = 0.0f`

Therefore the zero offsets should be read as uncalibrated defaults, not as measured zero-delay corrections. Keep the existing I²S setup unchanged while carrying out the staged audio checks; record any future synchronization calibration as a separate, evidence-backed change.

## 8. What still needs evidence

Before reporting a reliable DOA result, capture and retain:

- raw numerical sample checks for all channels;
- per-channel DC mean, peak, RMS and clipping counts;
- silence/noise and sound-present comparisons;
- independent waveform evidence for all microphones;
- verified channel/slot identity;
- filtered-waveform checks;
- repeatable GCC/TDOA test captures with known source direction;
- inter-stream offset/drift calibration evidence;
- DOA error and repeatability over several directions.

Use the [validation plan](../verification/validation-plan.md) and [test record template](../verification/test-record-template.md).
