# Development history reconstructed from supplied files

This timeline is reconstructed from the Windows Explorer screenshots, timestamps inside supplied ZIP archives, file metadata and source contents. File modification times are useful clues, but they are not Git commit dates and may change when files are copied or extracted.

| Date | Supplied evidence | What it indicates |
|---|---|---|
| 18–24 Aug 2026 | `Shuqura.zip` and `Shuquris kodi androsi.txt` | Early single-I²S audio acquisition / serial-transfer work. The archived CubeIDE `main.c` is a 48 kHz single-stream test; it is not the active five-microphone firmware. |
| 6 Sep 2026 | `androsi ganaxlebuli.txt` | Early five-microphone firmware snapshot. Its header uses an earlier zero-based microphone naming/mapping convention. |
| 18 Sep 2026 | `pcbzemarasworiaraalbat.txt` | Another five-microphone source snapshot with an earlier channel naming convention and different processing structure. |
| 21 Sep 2026 | `Untitled.txt` and the dated validation screenshot | Raw audio statistics work. The checklist records I²S communication and I²S2 slot mapping as checked, and numerical audio-sample verification as the current task. |
| 23 Sep 2026 | `4cali_kargi_rms.txt` | Multi-stream raw-signal statistics / RMS diagnostic snapshot. |
| 27 Sep 2026 | `clapdetect.txt` and `new 1.txt` | Clap and knock detection experiments. The latter includes a note describing clap/knock detection behavior. |
| 28 Sep 2026 | `gccphatyvelasi okeia ra.txt` | GCC-PHAT experimentation added to the five-microphone processing path. |
| 29 Sep 2026 | `sanamclockebigadavabi.txt` | Five-microphone processing snapshot from before the later clock/configuration work. |
| 30 Sep 2026 | `clodis kodamde.txt`, project metadata and configuration screenshots | Further audio-processing and clap-detection work; the CubeIDE/CubeMX project configuration was being updated. |
| 3 Oct 2026, 13:14 | `Androsi` project archive, `Core/Src/main.c`, and `Debug/Lighthouse.elf` metadata | Latest complete CubeIDE source snapshot supplied. The active repository firmware is taken from this project snapshot. Build artifacts from the supplied archive are excluded from the repository. |
| 3 Oct 2026, 06:56 | `saboloos pontshi.txt` (Explorer timestamp: 6:56 AM) | Earlier same-day standalone copy of the 3,435-line main source. A direct comparison shows one source difference from the active project copy: `STEPPER_MAX_SPEED_SPS` is 100 in this morning copy and 200 in the project copy. The complete project source and its matching build artifacts are timestamped 1:14 PM, so the project copy is the later supplied snapshot and remains active. |

## Version-handling decisions

- The active CubeIDE project uses the `Core/Src/main.c` contained in the complete `Androsi` project ZIP. It belongs to the supplied project snapshot and is accompanied by same-time build artifacts in the source archive.
- The earlier 3 October morning standalone text copy is preserved separately because its stepper-speed constant differs. The later 13:14 project source remains active.
- The August single-I²S project is preserved as a historical experiment, not as the current five-microphone project.
- The September source files are stored as dated snapshots. They are not included in the active firmware build.
- The duplicate separately uploaded project metadata files (`.cproject`, `.mxproject`, `.project`, `.ioc`, launch configuration and linker scripts) were compared with the copies selected for the active project; the selected copies are byte-identical to those separate uploads.

## Files intentionally left out of the public project bundle

- `.DS_Store` — operating-system folder-view metadata.
- `Debug/` and generated outputs (`.o`, `.elf`, `.map`, `.list`, etc.) — generated build artifacts; rebuild them in STM32CubeIDE.
- `debug.log` — contains Qt `locale_file_path.empty()` warnings, not Lighthouse firmware test results.
- `IDF_v6.1_Powershell.lnk` — machine-specific Windows shortcut.
- `prompt.txt` and `prompt2.txt` — AI troubleshooting prompts, not project source or reproducible technical documentation. Keep private working copies if useful.

No project source file was modified as part of this repository cleanup. The archived code snapshots are retained for provenance and comparison.


## Separate “GO” keyword-recognition experiment

The separately supplied `go_word_recognition.zip` contains a host-PC PyTorch experiment. Its file timestamps suggest the following sequence; these are archive/file timestamps, not verified experiment-run dates:

| Date | Supplied evidence | What it indicates |
|---|---|---|
| 10 Sep 2026 | `prepare_go_dataset.py`, `train.py`, `inference.py`, model checkpoints and training plots | Public Speech Commands `GO` / `NOT_GO` classification workflow and an initial CNN training/inference snapshot. |
| 26 Sep 2026 | `adapt_model.py` | Fine-tuning workflow intended to adapt the public-data model using locally recorded INMP441 examples. |
| 27 Sep 2026 | `adapted_go_cnn.pth` | An adapted checkpoint was saved; its embedded metadata records epoch 3, 92.50% personal accuracy and 93.66% public accuracy. These values have not been independently reproduced from the supplied files. |
| 29 Sep 2026 | `scripts/record_training_data.py` | A helper for recording personal `GO` / `NOT_GO` examples through an ESP32 serial audio stream. |
| 2 Oct 2026 | `detect_go.py` | A live host-PC detector using framed audio packets, sequence numbers and CRC-16/CCITT; it sends a `G` command to the ESP32 after a high-confidence detection. |

The GO archive did not include the public dataset, personal recordings, split manifests or matching ESP32 firmware. It is therefore preserved as a separate optional software experiment, not as evidence that the complete sixth-microphone trigger path was validated end to end.
