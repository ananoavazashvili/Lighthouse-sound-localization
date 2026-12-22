# Microphone array and hardware reference

## Main controller and microphones

- **Controller:** STM32F411CEU6 Black Pill.
- **Microphones:** five INMP441 digital MEMS microphones.
- **Interface:** three I²S receive peripherals, with two channel slots used on I²S2 and I²S3 and one channel slot used on I²S1.

Reference images are stored in [`reference/`](reference/). They identify the board, microphone pinout and saved CubeMX clock configuration; they are not photographs proving the final assembled microphone array.

## I²S channel assignment

| I²S peripheral | Slot | Microphone |
|---|---|---|
| I²S2 | Left | Mic 1 |
| I²S2 | Right | Mic 2 |
| I²S3 | Left | Mic 3 |
| I²S3 | Right | Mic 4 |
| I²S1 | Left | Mic 5 |

## MCU signal pins in the saved project

| Peripheral | Function | MCU pin |
|---|---|---|
| I²S1 / SPI1 | CK | PA5 |
| I²S1 / SPI1 | SD | PA7 |
| I²S1 / SPI1 | WS | PA15 |
| I²S2 / SPI2 | CK | PB10 |
| I²S2 / SPI2 | SD | PB15 |
| I²S2 / SPI2 | WS | PB12 |
| I²S3 / SPI3 | CK | PB3 |
| I²S3 / SPI3 | SD | PB5 |
| I²S3 / SPI3 | WS | PA4 |

These assignments are taken from the active firmware comments and the saved `Lighthouse.ioc` file. Preserve them during repository setup.

## Array geometry in the 3 October firmware snapshot

The active source defines the microphone positions in metres relative to the array centre:

| Microphone | x (m) | y (m) | Nominal azimuth |
|---|---:|---:|---:|
| Mic 1 | −0.07228 | +0.05248 | 144° |
| Mic 2 | −0.07228 | −0.05248 | 216° |
| Mic 3 | +0.02763 | +0.08499 | 72° |
| Mic 4 | +0.02763 | −0.08499 | 288° |
| Mic 5 | +0.08935 | 0.00000 | 0° |

The source describes a regular pentagon with radius **0.08935 m**, centred at the origin. Azimuth 0° points along +x toward Mic 5, increasing counter-clockwise toward Mic 3.

These are the coordinates used by the saved firmware snapshot. Confirm the actual microphone-centre positions and orientation of the assembled array before using the model to interpret measured source directions.

## Saved audio configuration

The `.ioc` file records:

| Setting | Saved configuration |
|---|---|
| I²S standard | Philips |
| Data format | 24-bit |
| Nominal rate setting | 16 kHz |
| CubeMX actual-rate report | 15.957 kHz |
| Rate error reported by CubeMX | −0.26% |
| I²S mode | Master receive for I²S1, I²S2 and I²S3 |
| Clock source | PLL I²S |
| PLL I²S clock shown by CubeMX | 96 MHz |

The `.ioc` file is the saved configuration reference. Do not regenerate or modify it just to organize the repository. The original project checklist explicitly says not to change I²S configuration during the numerical-sample verification stage.

## Inter-stream timing caveat

I²S1, I²S2 and I²S3 are separately configured master receivers. Using the same PLL I²S source gives the streams a common frequency reference, but the supplied materials do not prove phase-aligned start-up, zero fixed frame offset or absence of relative clock drift.

The active firmware snapshot defines a calibration mode and per-stream offsets, but calibration mode is disabled and offsets are `0.0` samples. Treat these values as uncalibrated defaults, not as measured corrections. See [development status](../development-status.md) and [localization pipeline](../algorithms/localization-pipeline.md).
