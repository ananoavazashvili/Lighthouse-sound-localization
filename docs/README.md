# Technical documentation

This directory separates the system description, hardware reference, algorithm notes and validation records. The main [README](../README.md) is the short project entry point; use this page to find the deeper technical material.

## Architecture and implementation

- [System architecture](architecture/system-architecture.md) — end-to-end data path and separation between the five-microphone localization subsystem and the optional ESP32 voice-trigger experiment.
- [Microphone array and wiring](hardware/microphone-array.md) — MCU, I²S channel mapping, GPIO assignments, geometry and clock caveats.
- [Hardware inventory / bill of materials](hardware/bill-of-materials.md) — parts identified in the supplied records and items whose exact part numbers still need confirmation.
- [Localization pipeline](algorithms/localization-pipeline.md) — processing stages and parameters visible in the saved firmware source.

## Development evidence

- [Development history](development-history.md) — chronology reconstructed from the supplied files and timestamps.
- [Development status](development-status.md) — what the dated verification checklist actually records.
- [Validation plan](verification/validation-plan.md) — staged test sequence and evidence to capture at each stage.
- [Test record template](verification/test-record-template.md) — reusable form for dated measurements and pass/fail decisions.

## Project communication

- [Presentation notes](presentation/README.md) — scope of the main project and the optional “GO” voice-trigger extension.
- [Presentation slides](presentation/lighthouse_project_presentation.pptx) — supplied project presentation.
- [Optional GO keyword-recognition extension](../extensions/go-word-recognition/README.md) — separate sixth-microphone / ESP32 / host-PC experiment.

## Reference images

The `hardware/reference/` folder contains a Black Pill board reference, an INMP441 pinout reference and a CubeMX clock-configuration screenshot. They are included to explain the parts/configuration, not to claim that they are photographs of the final assembled hardware.
