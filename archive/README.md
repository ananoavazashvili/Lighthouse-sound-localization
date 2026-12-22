# Archived development snapshots

This folder preserves earlier code and project snapshots for traceability. Files here are historical references, not the active STM32CubeIDE build.

- `early-single-microphone-test/` contains an August 2026 single-I²S audio acquisition/serial-transfer experiment. It is not the five-microphone localization firmware and should not be imported as the current project.
- `experimental_code_snapshots/` contains selected dated source files from the September–October 2026 development sequence. They are plain-text snapshots, not complete independently buildable CubeIDE projects.

The active project is `firmware/STM32F411_5Mic/`. Before reusing code from this archive, compare its I²S mapping, buffer assumptions, sample-rate configuration and algorithm parameters with the active source.
