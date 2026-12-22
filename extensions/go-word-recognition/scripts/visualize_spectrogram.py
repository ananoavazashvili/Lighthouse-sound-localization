from pathlib import Path
import wave

import numpy as np
import torch
import torchaudio
import matplotlib.pyplot as plt


# ============================================================
# SETTINGS
# ============================================================

SAMPLE_RATE = 16000

# CNN input will always be exactly 1 second
TARGET_LENGTH = SAMPLE_RATE

# Mel spectrogram settings
N_FFT = 400          # 25 ms window at 16 kHz
HOP_LENGTH = 160     # 10 ms between frames
WIN_LENGTH = 400     # 25 ms window

N_MELS = 40

F_MIN = 20
F_MAX = 8000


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
# FIND WAV FILES
# ============================================================

wav_files = sorted(DATASET_DIR.glob("*.wav"))

if not wav_files:
    raise RuntimeError(
        "No WAV files found.\n"
        "Run prepare_dataset.py first."
    )


# Use the first file for visualization
wav_path = wav_files[0]

print("Using:")
print(wav_path.name)


# ============================================================
# READ WAV
# ============================================================

with wave.open(str(wav_path), "rb") as wav:

    sample_rate = wav.getframerate()
    channels = wav.getnchannels()
    sample_width = wav.getsampwidth()
    num_frames = wav.getnframes()

    raw_audio = wav.readframes(num_frames)


# ============================================================
# CHECK FORMAT
# ============================================================

if sample_rate != SAMPLE_RATE:

    raise ValueError(
        f"Expected {SAMPLE_RATE} Hz, "
        f"but found {sample_rate} Hz."
    )


if channels != 1:

    raise ValueError(
        f"Expected mono audio, "
        f"but found {channels} channels."
    )


if sample_width != 2:

    raise ValueError(
        "Expected 16-bit PCM audio."
    )


# ============================================================
# CONVERT INT16 → FLOAT32
# ============================================================

audio = np.frombuffer(
    raw_audio,
    dtype=np.int16
).astype(np.float32)


# Convert approximately from:
#
#     [-32768, 32767]
#
# to:
#
#     [-1, 1]

audio /= 32768.0


# ============================================================
# MAKE EXACTLY 1 SECOND
# ============================================================

original_length = len(audio)


if original_length < TARGET_LENGTH:

    # Create one second of silence
    padded_audio = np.zeros(
        TARGET_LENGTH,
        dtype=np.float32
    )

    # Put the original recording at the beginning
    padded_audio[:original_length] = audio

    audio = padded_audio


elif original_length > TARGET_LENGTH:

    # Keep only the first second
    audio = audio[:TARGET_LENGTH]


# ============================================================
# CONVERT TO PYTORCH TENSOR
# ============================================================

audio_tensor = torch.from_numpy(audio)

# Shape:
#
# [16000]
#
# torchaudio expects:
#
# [channel, time]

audio_tensor = audio_tensor.unsqueeze(0)


# ============================================================
# CREATE MEL SPECTROGRAM
# ============================================================

mel_transform = torchaudio.transforms.MelSpectrogram(

    sample_rate=SAMPLE_RATE,

    n_fft=N_FFT,

    win_length=WIN_LENGTH,

    hop_length=HOP_LENGTH,

    n_mels=N_MELS,

    f_min=F_MIN,

    f_max=F_MAX,

    power=2.0
)


# ============================================================
# CALCULATE MEL SPECTROGRAM
# ============================================================

mel_spectrogram = mel_transform(
    audio_tensor
)


# Shape:
#
# [1, 40, time_frames]

print()
print("Mel spectrogram shape:")
print(mel_spectrogram.shape)


# ============================================================
# CONVERT POWER → DECIBELS
# ============================================================

db_transform = torchaudio.transforms.AmplitudeToDB(
    stype="power",
    top_db=80
)

mel_db = db_transform(
    mel_spectrogram
)


# Remove channel dimension
#
# [1, 40, time]
#
# becomes
#
# [40, time]

mel_db = mel_db.squeeze(0)


# ============================================================
# CREATE AXES
# ============================================================

num_frames = mel_db.shape[1]

time_axis = (
    torch.arange(num_frames)
    * HOP_LENGTH
    / SAMPLE_RATE
).numpy()


mel_frequency_axis = np.linspace(
    F_MIN,
    F_MAX,
    N_MELS
)


# ============================================================
# PRINT INFORMATION
# ============================================================

print()
print("======================================")
print("LOG-MEL SPECTROGRAM")
print("======================================")

print(
    f"Original samples : {original_length}"
)

print(
    f"Processed samples: {len(audio)}"
)

print(
    f"Processed duration: "
    f"{len(audio) / SAMPLE_RATE:.3f} s"
)

print(
    f"Sample rate      : {SAMPLE_RATE} Hz"
)

print(
    f"Mel bands        : {N_MELS}"
)

print(
    f"Time frames      : {num_frames}"
)

print(
    f"Final tensor     : "
    f"{tuple(mel_db.shape)}"
)

print("======================================")


# ============================================================
# PLOT LOG-MEL SPECTROGRAM
# ============================================================

plt.figure(figsize=(12, 5))

plt.imshow(
    mel_db.numpy(),

    origin="lower",

    aspect="auto",

    extent=[
        time_axis[0],
        time_axis[-1],
        F_MIN,
        F_MAX
    ]
)

plt.xlabel("Time (seconds)")

plt.ylabel("Frequency (Hz)")

plt.title(
    f"Log-Mel Spectrogram - {wav_path.name}"
)

plt.colorbar(
    label="Power (dB)"
)

plt.tight_layout()

plt.show()


# ============================================================
# OPTIONAL: SHOW MATRIX RANGE
# ============================================================

print()
print(
    f"Minimum dB: {mel_db.min().item():.2f}"
)

print(
    f"Maximum dB: {mel_db.max().item():.2f}"
)

print()
print("Log-Mel preprocessing complete.")