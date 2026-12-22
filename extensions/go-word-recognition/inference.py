from pathlib import Path
import wave

import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F
import torchaudio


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

NUM_CLASSES = 2

# Label definition:
#
# 0 = NOT_GO
# 1 = GO


# ============================================================
# PATHS
# ============================================================

BASE_DIR = Path(__file__).resolve().parent

MODEL_PATH = (
    BASE_DIR
    / "models"
    / "best_go_cnn.pth"
)


# ============================================================
# DEVICE
# ============================================================

DEVICE = torch.device(
    "cuda" if torch.cuda.is_available() else "cpu"
)


# ============================================================
# WAV LOADER
# ============================================================

def load_wav(file_path):
    """
    Load a 16-bit mono WAV file.

    Returns:
        Tensor with shape [1, samples]
        Values approximately in [-1, 1]
    """

    file_path = Path(file_path)

    if not file_path.exists():
        raise FileNotFoundError(
            f"WAV file not found:\n{file_path}"
        )

    with wave.open(
        str(file_path),
        "rb"
    ) as wav:

        sample_rate = wav.getframerate()
        channels = wav.getnchannels()
        sample_width = wav.getsampwidth()
        num_frames = wav.getnframes()

        raw_audio = wav.readframes(
            num_frames
        )

    # --------------------------------------------------------
    # Check format
    # --------------------------------------------------------

    if sample_rate != SAMPLE_RATE:
        raise ValueError(
            f"Expected {SAMPLE_RATE} Hz, "
            f"got {sample_rate} Hz."
        )

    if channels != 1:
        raise ValueError(
            f"Expected mono audio, "
            f"got {channels} channels."
        )

    if sample_width != 2:
        raise ValueError(
            "Expected 16-bit PCM WAV."
        )

    # --------------------------------------------------------
    # int16 -> float32
    # --------------------------------------------------------

    audio = np.frombuffer(
        raw_audio,
        dtype=np.int16
    ).astype(np.float32)

    audio /= 32768.0

    # --------------------------------------------------------
    # NumPy -> PyTorch
    # --------------------------------------------------------

    audio = torch.from_numpy(audio)

    # [samples] -> [1, samples]

    audio = audio.unsqueeze(0)

    return audio


# ============================================================
# PREPROCESSING
# ============================================================

mel_transform = (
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


db_transform = (
    torchaudio.transforms.AmplitudeToDB(
        stype="power",
        top_db=80
    )
)


def preprocess_audio(file_path):
    """
    Convert WAV -> normalized log-Mel spectrogram.

    Output:
        [1, 40, 101]
    """

    waveform = load_wav(
        file_path
    )

    # --------------------------------------------------------
    # Exactly 1 second
    # --------------------------------------------------------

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

    # --------------------------------------------------------
    # Mel spectrogram
    # --------------------------------------------------------

    mel = mel_transform(
        waveform
    )

    # --------------------------------------------------------
    # Power -> dB
    # --------------------------------------------------------

    mel = db_transform(
        mel
    )

    # --------------------------------------------------------
    # Same normalization as training
    # --------------------------------------------------------

    mean = mel.mean()
    std = mel.std()

    mel = (
        mel - mean
    ) / (
        std + 1e-8
    )

    return mel


# ============================================================
# CNN
# ============================================================

class GoCNN(nn.Module):

    def __init__(self):

        super().__init__()

        # ----------------------------------------------------
        # Block 1
        # ----------------------------------------------------

        self.conv1 = nn.Conv2d(
            in_channels=1,
            out_channels=8,
            kernel_size=3,
            padding=1
        )

        self.bn1 = nn.BatchNorm2d(8)

        # ----------------------------------------------------
        # Block 2
        # ----------------------------------------------------

        self.conv2 = nn.Conv2d(
            in_channels=8,
            out_channels=16,
            kernel_size=3,
            padding=1
        )

        self.bn2 = nn.BatchNorm2d(16)

        # ----------------------------------------------------
        # Block 3
        # ----------------------------------------------------

        self.conv3 = nn.Conv2d(
            in_channels=16,
            out_channels=32,
            kernel_size=3,
            padding=1
        )

        self.bn3 = nn.BatchNorm2d(32)

        # ----------------------------------------------------
        # Pooling
        # ----------------------------------------------------

        self.pool = nn.MaxPool2d(
            kernel_size=2,
            stride=2
        )

        # ----------------------------------------------------
        # Adaptive pooling
        # ----------------------------------------------------

        self.adaptive_pool = (
            nn.AdaptiveAvgPool2d(
                (4, 4)
            )
        )

        # ----------------------------------------------------
        # Fully connected
        # ----------------------------------------------------

        self.fc1 = nn.Linear(
            32 * 4 * 4,
            64
        )

        self.dropout = nn.Dropout(
            0.3
        )

        self.fc2 = nn.Linear(
            64,
            NUM_CLASSES
        )


    def forward(self, x):

        # Input:
        #
        # [batch, 1, 40, 101]

        x = self.conv1(x)
        x = self.bn1(x)
        x = F.relu(x)
        x = self.pool(x)

        x = self.conv2(x)
        x = self.bn2(x)
        x = F.relu(x)
        x = self.pool(x)

        x = self.conv3(x)
        x = self.bn3(x)
        x = F.relu(x)

        x = self.adaptive_pool(x)

        x = torch.flatten(
            x,
            start_dim=1
        )

        x = self.fc1(x)
        x = F.relu(x)

        x = self.dropout(x)

        x = self.fc2(x)

        return x


# ============================================================
# LOAD MODEL
# ============================================================

if not MODEL_PATH.exists():

    raise FileNotFoundError(
        f"Model not found:\n{MODEL_PATH}\n\n"
        "Train the model first."
    )


model = GoCNN().to(DEVICE)


checkpoint = torch.load(
    MODEL_PATH,
    map_location=DEVICE
)


# Our training script saved a dictionary containing
# "model_state_dict".

model.load_state_dict(
    checkpoint["model_state_dict"]
)


# IMPORTANT:
#
# Dropout and BatchNorm must be switched to inference mode.

model.eval()


print()
print("======================================")
print("GO WORD INFERENCE")
print("======================================")

print(
    f"Device : {DEVICE}"
)

print(
    f"Model  : {MODEL_PATH}"
)


# ============================================================
# FUNCTION TO PREDICT ONE FILE
# ============================================================

def predict(file_path):

    print()
    print(
        f"Audio: {file_path}"
    )

    # --------------------------------------------------------
    # Preprocess
    # --------------------------------------------------------

    mel = preprocess_audio(
        file_path
    )

    print(
        f"Input tensor: "
        f"{tuple(mel.shape)}"
    )

    # --------------------------------------------------------
    # Add batch dimension
    # --------------------------------------------------------

    x = mel.unsqueeze(0).to(
        DEVICE
    )

    # --------------------------------------------------------
    # Neural network
    # --------------------------------------------------------

    with torch.no_grad():

        logits = model(x)

        probabilities = torch.softmax(
            logits,
            dim=1
        )[0]

    # --------------------------------------------------------
    # Get probabilities
    # --------------------------------------------------------

    not_go_probability = (
        probabilities[0].item()
    )

    go_probability = (
        probabilities[1].item()
    )

    # --------------------------------------------------------
    # Prediction
    # --------------------------------------------------------

    predicted_class = (
        torch.argmax(
            probabilities
        ).item()
    )

    if predicted_class == 1:

        prediction = "GO"

    else:

        prediction = "NOT_GO"

    # --------------------------------------------------------
    # Print
    # --------------------------------------------------------

    print()
    print("--------------------------------------")
    print("PREDICTION")
    print("--------------------------------------")

    print(
        f"GO      : "
        f"{go_probability * 100:.2f}%"
    )

    print(
        f"NOT_GO  : "
        f"{not_go_probability * 100:.2f}%"
    )

    print()
    print(
        f"RESULT  : {prediction}"
    )

    print("--------------------------------------")

    return prediction, go_probability


# ============================================================
# COMMAND LINE
# ============================================================

if __name__ == "__main__":

    import sys

    # --------------------------------------------------------
    # User gives WAV path:
    #
    # python inference.py something.wav
    #
    # --------------------------------------------------------

    if len(sys.argv) != 2:

        print()
        print(
            "Usage:"
        )

        print(
            "python inference.py path_to_audio.wav"
        )

        print()
        print(
            "Example:"
        )

        print(
            "python inference.py go.wav"
        )

        raise SystemExit(1)


    audio_path = Path(
        sys.argv[1]
    )


    predict(
        audio_path
    )