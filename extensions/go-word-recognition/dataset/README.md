# Local datasets (not committed)

Place generated/downloaded datasets here. Audio recordings can contain personal or identifiable voices, so this folder is excluded from Git by the repository-level `.gitignore`. Do not publish recordings without consent and a clear data-sharing basis.

Expected directories created by the supplied scripts include:

- `speech_commands/go/` — extracted public `GO` WAV examples.
- `binary_speech_commands/` — balanced `GO` / `NOT_GO` training, validation and test data.
- `my_inmp441_data/` — recordings captured with the project's INMP441 / ESP32 path.
- `my_inmp441_split/` — personal-data split generated during adaptation.

The source ZIP did not contain any of these datasets; they must be generated or recorded locally.
