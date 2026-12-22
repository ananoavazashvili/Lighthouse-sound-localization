# System architecture

## Purpose

Lighthouse is intended to detect a short acoustic event, estimate its incoming direction with a spatial microphone array, rotate a sprayer toward that direction and activate a water pump.

The five-microphone array is the core sensing and localization subsystem. The actuator path consumes the direction estimate; it does not participate in the audio localization calculation.

## Main signal path

```mermaid
flowchart TD
    S[Acoustic event] --> M[5 × INMP441]
    M --> I[3 I²S receive streams]
    I --> D[Circular DMA buffers]
    D --> X[24-bit sample reconstruction<br/>and slot mapping]
    X --> P[Filtering and event capture]
    P --> C[Ten pairwise GCC-PHAT correlations]
    C --> T[TDOA estimates]
    T --> A[SRP-PHAT search and<br/>DOA refinement]
    A --> Q[Direction estimate]
    Q --> R[Stepper steering]
    R --> W[Pump control]
```

## Acquisition partition

| Receive stream | Input slots used | Microphones |
|---|---|---|
| I²S2 | Left and right | Mic 1 and Mic 2 |
| I²S3 | Left and right | Mic 3 and Mic 4 |
| I²S1 | Left | Mic 5 |

The stream/pin assignments are detailed in [microphone-array.md](../hardware/microphone-array.md).

## Firmware responsibilities

The saved `Core/Src/main.c` combines several application responsibilities:

1. Configure clocks, GPIO, DMA, UART and the three I²S peripherals.
2. Start and service the three circular-DMA receive streams.
3. Reconstruct and map audio samples into microphone channels.
4. Filter the microphone signals, track the capture ring and detect candidate acoustic events.
5. Analyze accepted events using pairwise GCC-PHAT and the DOA solver.
6. Use the direction result to coordinate stepper movement and pump behavior.
7. Handle UART commands and status reporting.

This is a description of the source organization and processing intent. It is not an assertion that each behavior has passed a physical-system test.

## Separate optional voice-trigger experiment

The presentation and supplied Python archive describe a separate experiment using a sixth INMP441 and an ESP32 to recognize a spoken “GO” command. The host-PC Python application receives framed 16 kHz mono PCM over USB serial, validates packet sequence and CRC-16/CCITT, converts one-second windows to 40-band log-Mel features, and applies a two-class PyTorch CNN (`NOT_GO` / `GO`). A detection at or above the configured 0.95 probability threshold sends `G` to the ESP32; the comments in `detect_go.py` say that the ESP32 forwards it to STM32 UART1.

This extension does not use the five-microphone array, GCC-PHAT, TDOA or DOA. Its code and checkpoints are preserved in [extensions/go-word-recognition](../../extensions/go-word-recognition/README.md). The supplied archive does not include the matching ESP32 firmware or the public/personal datasets, so the complete transport and trigger chain is not independently reproducible from the supplied files alone. Keep this path separate from the main localization pipeline unless integration is later implemented and verified as one design.

## Important architecture constraint: stream timing

The three STM32 I²S peripherals are separately configured as master receivers. They select the same PLL I²S clock source, but the supplied evidence does not prove that their receive streams start at the same sample boundary or remain free of relative offset/drift. The active source has calibration-related definitions, but `APP_CALIBRATION_MODE` is disabled and the saved offsets are zero. See the timing notes in [the localization pipeline](../algorithms/localization-pipeline.md).
