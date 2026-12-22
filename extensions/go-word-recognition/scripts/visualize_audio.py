from pathlib import Path

import numpy as np
import matplotlib.pyplot as plt
import wave


# ============================================================
# DATASET LOCATION
# ============================================================

BASE_DIR = Path(__file__).resolve().parent.parent

DATASET_DIR = (
    BASE_DIR
    / "dataset"
    / "speech_commands"
    / "go"
)


# ============================================================
# SELECT A FEW FILES
# ============================================================

wav_files = sorted(DATASET_DIR.glob("*.wav"))

if not wav_files:
    raise RuntimeError("No WAV files found.")


# We will visualize these recordings
selected_files = wav_files[:5]


# ============================================================
# READ WAV
# ============================================================

for wav_path in selected_files:

    with wave.open(str(wav_path), "rb") as wav:

        sample_rate = wav.getframerate()
        num_frames = wav.getnframes()

        raw_audio = wav.readframes(num_frames)

    # Convert 16-bit PCM → numpy array
    audio = np.frombuffer(
        raw_audio,
        dtype=np.int16
    )

    # Convert samples to seconds
    time_axis = np.arange(len(audio)) / sample_rate


    # ========================================================
    # PLOT
    # ========================================================

    plt.figure(figsize=(12, 4))

    plt.plot(
        time_axis,
        audio
    )

    plt.xlabel("Time (seconds)")
    plt.ylabel("Amplitude")

    plt.title(wav_path.name)

    plt.grid(True)

    plt.tight_layout()

    plt.show()