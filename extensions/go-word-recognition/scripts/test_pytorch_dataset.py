from pathlib import Path
import wave

import numpy as np
import torch
import torch.nn.functional as F
import torchaudio
from torch.utils.data import Dataset, DataLoader


# ============================================================
# SETTINGS
# ============================================================

SAMPLE_RATE = 16000
TARGET_LENGTH = 16000

N_FFT = 400
WIN_LENGTH = 400
HOP_LENGTH = 160

N_MELS = 40

F_MIN = 20
F_MAX = 8000

BATCH_SIZE = 32


# ============================================================
# DATASET PATH
# ============================================================

BASE_DIR = Path(__file__).resolve().parent.parent

DATASET_DIR = (
    BASE_DIR
    / "dataset"
    / "binary_speech_commands"
)


# ============================================================
# READ WAV FILE
# ============================================================

def load_wav(file_path):
    """
    Read a 16-bit mono WAV file and return a float32
    PyTorch tensor in the range approximately [-1, 1].

    Output shape:
        [1, num_samples]
    """

    with wave.open(str(file_path), "rb") as wav:

        sample_rate = wav.getframerate()
        channels = wav.getnchannels()
        sample_width = wav.getsampwidth()
        num_frames = wav.getnframes()

        raw_audio = wav.readframes(num_frames)

    # --------------------------------------------------------
    # Check format
    # --------------------------------------------------------

    if sample_rate != SAMPLE_RATE:

        raise ValueError(
            f"{file_path.name}: "
            f"expected {SAMPLE_RATE} Hz, "
            f"got {sample_rate} Hz"
        )

    if channels != 1:

        raise ValueError(
            f"{file_path.name}: "
            f"expected mono, "
            f"got {channels} channels"
        )

    if sample_width != 2:

        raise ValueError(
            f"{file_path.name}: "
            "expected 16-bit PCM"
        )

    # --------------------------------------------------------
    # Convert int16 -> float32
    # --------------------------------------------------------

    audio = np.frombuffer(
        raw_audio,
        dtype=np.int16
    ).astype(np.float32)

    audio /= 32768.0

    # --------------------------------------------------------
    # Convert NumPy -> PyTorch
    # --------------------------------------------------------

    audio = torch.from_numpy(audio)

    # Add channel dimension:
    #
    # [samples]
    #
    # ->
    #
    # [1, samples]

    audio = audio.unsqueeze(0)

    return audio


# ============================================================
# DATASET CLASS
# ============================================================

class GoDataset(Dataset):

    def __init__(self, root_dir, split):

        self.root_dir = Path(root_dir) / split

        self.files = []
        self.labels = []

        # ----------------------------------------------------
        # LABELS
        #
        # NOT_GO = 0
        # GO     = 1
        # ----------------------------------------------------

        for label_name, label_value in [
            ("not_go", 0),
            ("go", 1)
        ]:

            label_dir = (
                self.root_dir / label_name
            )

            files = sorted(
                label_dir.glob("*.wav")
            )

            for file_path in files:

                self.files.append(
                    file_path
                )

                self.labels.append(
                    label_value
                )

        if len(self.files) == 0:

            raise RuntimeError(
                f"No WAV files found in:\n"
                f"{self.root_dir}"
            )

        # ----------------------------------------------------
        # Mel spectrogram
        # ----------------------------------------------------

        self.mel_transform = (
            torchaudio.transforms.MelSpectrogram(

                sample_rate=SAMPLE_RATE,

                n_fft=N_FFT,

                win_length=WIN_LENGTH,

                hop_length=HOP_LENGTH,

                n_mels=N_MELS,

                f_min=F_MIN,

                f_max=F_MAX,

                power=2.0
            )
        )

        # ----------------------------------------------------
        # Power -> dB
        # ----------------------------------------------------

        self.db_transform = (
            torchaudio.transforms.AmplitudeToDB(

                stype="power",

                top_db=80
            )
        )

    # ========================================================
    # NUMBER OF FILES
    # ========================================================

    def __len__(self):

        return len(self.files)

    # ========================================================
    # GET ONE SAMPLE
    # ========================================================

    def __getitem__(self, index):

        file_path = self.files[index]

        label = self.labels[index]

        # ----------------------------------------------------
        # Load audio
        # ----------------------------------------------------

        waveform = load_wav(
            file_path
        )

        # ----------------------------------------------------
        # Force exactly 1 second
        # ----------------------------------------------------

        num_samples = waveform.shape[1]

        if num_samples < TARGET_LENGTH:

            padding = (
                TARGET_LENGTH
                - num_samples
            )

            waveform = F.pad(
                waveform,
                (0, padding)
            )

        elif num_samples > TARGET_LENGTH:

            waveform = waveform[
                :,
                :TARGET_LENGTH
            ]

        # ----------------------------------------------------
        # Mel spectrogram
        # ----------------------------------------------------

        mel = self.mel_transform(
            waveform
        )

        # Shape:
        #
        # [1, 40, 101]

        # ----------------------------------------------------
        # Convert power -> dB
        # ----------------------------------------------------

        mel = self.db_transform(
            mel
        )

        # ----------------------------------------------------
        # Normalize
        # ----------------------------------------------------

        mean = mel.mean()
        std = mel.std()

        mel = (
            mel - mean
        ) / (
            std + 1e-8
        )

        # ----------------------------------------------------
        # Label tensor
        # ----------------------------------------------------

        label = torch.tensor(
            label,
            dtype=torch.long
        )

        return mel, label


# ============================================================
# CREATE DATASETS
# ============================================================

train_dataset = GoDataset(
    DATASET_DIR,
    "train"
)

validation_dataset = GoDataset(
    DATASET_DIR,
    "validation"
)

test_dataset = GoDataset(
    DATASET_DIR,
    "test"
)


# ============================================================
# DATASET SIZES
# ============================================================

print()
print("======================================")
print("PYTORCH DATASETS")
print("======================================")

print(
    f"Train      : {len(train_dataset)}"
)

print(
    f"Validation : {len(validation_dataset)}"
)

print(
    f"Test       : {len(test_dataset)}"
)


# ============================================================
# CHECK ONE SAMPLE
# ============================================================

mel, label = train_dataset[0]

print()
print("======================================")
print("ONE SAMPLE")
print("======================================")

print(
    f"Tensor shape : {tuple(mel.shape)}"
)

print(
    f"Label        : {label.item()}"
)

print(
    f"Minimum      : {mel.min().item():.3f}"
)

print(
    f"Maximum      : {mel.max().item():.3f}"
)

print(
    f"Mean         : {mel.mean().item():.3f}"
)

print(
    f"Std          : {mel.std().item():.3f}"
)


# ============================================================
# CREATE DATALOADER
# ============================================================

train_loader = DataLoader(
    train_dataset,
    batch_size=BATCH_SIZE,
    shuffle=True
)


# ============================================================
# CHECK ONE BATCH
# ============================================================

mel_batch, label_batch = next(
    iter(train_loader)
)

print()
print("======================================")
print("ONE BATCH")
print("======================================")

print(
    f"Batch tensor shape : "
    f"{tuple(mel_batch.shape)}"
)

print(
    f"Label shape        : "
    f"{tuple(label_batch.shape)}"
)

print(
    f"First 10 labels    : "
    f"{label_batch[:10].tolist()}"
)


# ============================================================
# CHECK LABEL COUNTS IN THE BATCH
# ============================================================

go_count = (
    label_batch == 1
).sum().item()

not_go_count = (
    label_batch == 0
).sum().item()

print()
print(
    f"GO in batch        : {go_count}"
)

print(
    f"NOT_GO in batch    : {not_go_count}"
)

print()
print("PyTorch dataset test complete.")