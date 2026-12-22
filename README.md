# STM32F411 five-microphone firmware

This folder is the active STM32CubeIDE project snapshot supplied for Lighthouse. The main application source is `Core/Src/main.c` and the CubeMX configuration is `Lighthouse.ioc`.

## Target and interfaces

- MCU: STM32F411CEU6 (Black Pill board)
- Audio sensors: 5 × INMP441
- I²S: SPI1/I²S1, SPI2/I²S2 and SPI3/I²S3
- Data format: Philips 24-bit I²S
- Nominal sample-rate setting: 16 kHz (CubeMX reports 15.957 kHz)
- Receive: circular DMA
- Middleware/drivers: STM32 HAL and CMSIS, preserved in `Drivers/`

The channel mapping and pins are documented at the repository level in [`docs/hardware/microphone-array.md`](../../docs/hardware/microphone-array.md).

## Import into STM32CubeIDE

1. Select **File → Import → General → Existing Projects into Workspace**.
2. Browse to this directory.
3. Select the detected `Lighthouse` project and finish the import.
4. Build the project using the configuration available in the workspace.

## Files that must remain with the project

Keep the complete project metadata and source tree, including `.project`, `.cproject`, `.mxproject`, `.settings/`, `Lighthouse.ioc`, `Core/`, `Drivers/`, startup source and both linker scripts. Do not copy only `main.c` into a new project.

## Configuration preservation

`Lighthouse.ioc` is included as the saved CubeMX configuration. Do not change clock, I²S, GPIO, DMA or pin assignments as part of documentation or repository cleanup. Avoid generating code from CubeMX unless you intentionally need a hardware-configuration change and have saved a backup.

## Build outputs

Generated `Debug/` and `Release/` directories and compiled artifacts are excluded by the repository `.gitignore`. STM32CubeIDE can recreate them locally.

## Verification note

This is a preserved source/configuration snapshot. It has not been independently built or flashed during packaging. See the root [README](../../README.md) and [development status](../../docs/development-status.md) for the distinction between implemented code and hardware-verified stages.
