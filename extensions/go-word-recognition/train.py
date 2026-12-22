from pathlib import Path
import random
import wave

import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F
import torchaudio
from torch.utils.data import Dataset, DataLoader
import matplotlib.pyplot as plt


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

NUM_EPOCHS = 15

LEARNING_RATE = 0.001

RANDOM_SEED = 42

NUM_CLASSES = 2

# Label definition:
#
# 0 = NOT_GO
# 1 = GO


# ============================================================
# REPRODUCIBILITY
# ============================================================

random.seed(RANDOM_SEED)
np.random.seed(RANDOM_SEED)
torch.manual_seed(RANDOM_SEED)


# ============================================================
# DEVICE
# ============================================================

if torch.cuda.is_available():

    DEVICE = torch.device("cuda")

else:

    DEVICE = torch.device("cpu")


print()
print("======================================")
print("DEVICE")
print("======================================")
print(DEVICE)


# ============================================================
# PATHS
# ============================================================

BASE_DIR = Path(__file__).resolve().parent

DATASET_DIR = (
    BASE_DIR
    / "dataset"
    / "binary_speech_commands"
)

MODEL_DIR = BASE_DIR / "models"

MODEL_DIR.mkdir(
    parents=True,
    exist_ok=True
)

BEST_MODEL_PATH = (
    MODEL_DIR / "best_go_cnn.pth"
)

FINAL_MODEL_PATH = (
    MODEL_DIR / "final_go_cnn.pth"
)

CURVES_PATH = (
    MODEL_DIR / "training_curves.png"
)


# ============================================================
# CHECK DATASET
# ============================================================

if not DATASET_DIR.exists():

    raise FileNotFoundError(
        f"Dataset not found:\n{DATASET_DIR}\n\n"
        "Run prepare_binary_dataset.py first."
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
    # Validate format
    # --------------------------------------------------------

    if sample_rate != SAMPLE_RATE:

        raise ValueError(
            f"{file_path.name}: expected "
            f"{SAMPLE_RATE} Hz, got "
            f"{sample_rate} Hz"
        )


    if channels != 1:

        raise ValueError(
            f"{file_path.name}: expected mono, "
            f"got {channels} channels"
        )


    if sample_width != 2:

        raise ValueError(
            f"{file_path.name}: expected "
            "16-bit PCM"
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
    # NumPy -> PyTorch
    # --------------------------------------------------------

    audio = torch.from_numpy(audio)


    # Add channel dimension
    #
    # [samples]
    #     ↓
    # [1, samples]

    audio = audio.unsqueeze(0)


    return audio


# ============================================================
# PYTORCH DATASET
# ============================================================

class GoDataset(Dataset):

    def __init__(
        self,
        root_dir,
        split
    ):

        self.root_dir = (
            Path(root_dir) / split
        )

        self.files = []
        self.labels = []


        # ----------------------------------------------------
        # Collect NOT_GO
        # ----------------------------------------------------

        not_go_dir = (
            self.root_dir / "not_go"
        )

        for file_path in sorted(
            not_go_dir.glob("*.wav")
        ):

            self.files.append(
                file_path
            )

            self.labels.append(0)


        # ----------------------------------------------------
        # Collect GO
        # ----------------------------------------------------

        go_dir = (
            self.root_dir / "go"
        )

        for file_path in sorted(
            go_dir.glob("*.wav")
        ):

            self.files.append(
                file_path
            )

            self.labels.append(1)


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
    # LENGTH
    # ========================================================

    def __len__(self):

        return len(self.files)


    # ========================================================
    # GET ITEM
    # ========================================================

    def __getitem__(
        self,
        index
    ):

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


        # ----------------------------------------------------
        # Convert to dB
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
        # Label
        # ----------------------------------------------------

        label = torch.tensor(
            label,
            dtype=torch.long
        )


        return mel, label


# ============================================================
# CREATE DATASETS
# ============================================================

print()
print("======================================")
print("LOADING DATASETS")
print("======================================")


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
# CREATE DATALOADERS
# ============================================================

train_loader = DataLoader(
    train_dataset,
    batch_size=BATCH_SIZE,
    shuffle=True,
    num_workers=0
)

validation_loader = DataLoader(
    validation_dataset,
    batch_size=BATCH_SIZE,
    shuffle=False,
    num_workers=0
)

test_loader = DataLoader(
    test_dataset,
    batch_size=BATCH_SIZE,
    shuffle=False,
    num_workers=0
)


# ============================================================
# CNN MODEL
# ============================================================

class GoCNN(nn.Module):

    def __init__(self):

        super().__init__()


        # ----------------------------------------------------
        # Convolution block 1
        # ----------------------------------------------------

        self.conv1 = nn.Conv2d(
            in_channels=1,
            out_channels=8,
            kernel_size=3,
            padding=1
        )

        self.bn1 = nn.BatchNorm2d(8)


        # ----------------------------------------------------
        # Convolution block 2
        # ----------------------------------------------------

        self.conv2 = nn.Conv2d(
            in_channels=8,
            out_channels=16,
            kernel_size=3,
            padding=1
        )

        self.bn2 = nn.BatchNorm2d(16)


        # ----------------------------------------------------
        # Convolution block 3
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

        # This reduces the feature map to:
        #
        # 32 × 4 × 4
        #
        # regardless of small changes in input size.

        self.adaptive_pool = (
            nn.AdaptiveAvgPool2d(
                (4, 4)
            )
        )


        # ----------------------------------------------------
        # Fully connected layers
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


    # ========================================================
    # FORWARD PASS
    # ========================================================

    def forward(self, x):

        # Input:
        #
        # [batch, 1, 40, 101]


        # ----------------------------------------------------
        # Block 1
        # ----------------------------------------------------

        x = self.conv1(x)

        x = self.bn1(x)

        x = F.relu(x)

        x = self.pool(x)


        # ----------------------------------------------------
        # Block 2
        # ----------------------------------------------------

        x = self.conv2(x)

        x = self.bn2(x)

        x = F.relu(x)

        x = self.pool(x)


        # ----------------------------------------------------
        # Block 3
        # ----------------------------------------------------

        x = self.conv3(x)

        x = self.bn3(x)

        x = F.relu(x)


        # ----------------------------------------------------
        # Adaptive pooling
        # ----------------------------------------------------

        x = self.adaptive_pool(x)


        # ----------------------------------------------------
        # Flatten
        # ----------------------------------------------------

        x = torch.flatten(
            x,
            start_dim=1
        )


        # ----------------------------------------------------
        # Fully connected
        # ----------------------------------------------------

        x = self.fc1(x)

        x = F.relu(x)

        x = self.dropout(x)

        x = self.fc2(x)


        return x


# ============================================================
# CREATE MODEL
# ============================================================

model = GoCNN().to(DEVICE)


print()
print("======================================")
print("MODEL")
print("======================================")

print(model)


# ============================================================
# CHECK MODEL INPUT
# ============================================================

sample_mel, sample_label = (
    train_dataset[0]
)


sample_input = sample_mel.unsqueeze(0).to(
    DEVICE
)


with torch.no_grad():

    sample_output = model(
        sample_input
    )


print()
print(
    f"Input shape  : "
    f"{tuple(sample_input.shape)}"
)

print(
    f"Output shape : "
    f"{tuple(sample_output.shape)}"
)


# ============================================================
# LOSS
# ============================================================

criterion = nn.CrossEntropyLoss()


# ============================================================
# OPTIMIZER
# ============================================================

optimizer = torch.optim.Adam(
    model.parameters(),
    lr=LEARNING_RATE
)


# ============================================================
# TRAINING FUNCTION
# ============================================================

def train_one_epoch():

    model.train()

    total_loss = 0.0

    correct = 0

    total = 0


    for audio, labels in train_loader:

        audio = audio.to(
            DEVICE
        )

        labels = labels.to(
            DEVICE
        )


        # ----------------------------------------------------
        # Clear old gradients
        # ----------------------------------------------------

        optimizer.zero_grad()


        # ----------------------------------------------------
        # Forward
        # ----------------------------------------------------

        outputs = model(
            audio
        )


        # ----------------------------------------------------
        # Loss
        # ----------------------------------------------------

        loss = criterion(
            outputs,
            labels
        )


        # ----------------------------------------------------
        # Backpropagation
        # ----------------------------------------------------

        loss.backward()


        # ----------------------------------------------------
        # Update weights
        # ----------------------------------------------------

        optimizer.step()


        # ----------------------------------------------------
        # Statistics
        # ----------------------------------------------------

        total_loss += (
            loss.item()
            * audio.size(0)
        )


        predictions = (
            outputs.argmax(
                dim=1
            )
        )


        correct += (
            predictions == labels
        ).sum().item()


        total += labels.size(0)


    average_loss = (
        total_loss / total
    )

    accuracy = (
        100.0 * correct / total
    )


    return average_loss, accuracy


# ============================================================
# VALIDATION FUNCTION
# ============================================================

def evaluate(loader):

    model.eval()

    total_loss = 0.0

    correct = 0

    total = 0


    with torch.no_grad():

        for audio, labels in loader:

            audio = audio.to(
                DEVICE
            )

            labels = labels.to(
                DEVICE
            )


            outputs = model(
                audio
            )


            loss = criterion(
                outputs,
                labels
            )


            total_loss += (
                loss.item()
                * audio.size(0)
            )


            predictions = (
                outputs.argmax(
                    dim=1
                )
            )


            correct += (
                predictions == labels
            ).sum().item()


            total += labels.size(0)


    average_loss = (
        total_loss / total
    )

    accuracy = (
        100.0 * correct / total
    )


    return average_loss, accuracy


# ============================================================
# TRAINING HISTORY
# ============================================================

train_losses = []
train_accuracies = []

validation_losses = []
validation_accuracies = []


# ============================================================
# TRAIN
# ============================================================

best_validation_accuracy = 0.0


print()
print("======================================")
print("TRAINING")
print("======================================")


for epoch in range(
    1,
    NUM_EPOCHS + 1
):

    train_loss, train_accuracy = (
        train_one_epoch()
    )


    validation_loss, validation_accuracy = (
        evaluate(
            validation_loader
        )
    )


    train_losses.append(
        train_loss
    )

    train_accuracies.append(
        train_accuracy
    )

    validation_losses.append(
        validation_loss
    )

    validation_accuracies.append(
        validation_accuracy
    )


    print(
        f"Epoch "
        f"{epoch:02d}/{NUM_EPOCHS} | "
        f"Train Loss: "
        f"{train_loss:.4f} | "
        f"Train Acc: "
        f"{train_accuracy:.2f}% | "
        f"Val Loss: "
        f"{validation_loss:.4f} | "
        f"Val Acc: "
        f"{validation_accuracy:.2f}%"
    )


    # --------------------------------------------------------
    # SAVE BEST MODEL
    # --------------------------------------------------------

    if validation_accuracy > (
        best_validation_accuracy
    ):

        best_validation_accuracy = (
            validation_accuracy
        )


        torch.save(
            {
                "model_state_dict": (
                    model.state_dict()
                ),
                "validation_accuracy": (
                    validation_accuracy
                ),
                "epoch": epoch
            },
            BEST_MODEL_PATH
        )


        print(
            f"  → Saved best model "
            f"({validation_accuracy:.2f}%)"
        )


# ============================================================
# SAVE FINAL MODEL
# ============================================================

torch.save(
    {
        "model_state_dict": (
            model.state_dict()
        ),
        "epoch": NUM_EPOCHS
    },
    FINAL_MODEL_PATH
)


# ============================================================
# LOAD BEST MODEL
# ============================================================

checkpoint = torch.load(
    BEST_MODEL_PATH,
    map_location=DEVICE
)

model.load_state_dict(
    checkpoint[
        "model_state_dict"
    ]
)


# ============================================================
# FINAL TEST
# ============================================================

test_loss, test_accuracy = (
    evaluate(
        test_loader
    )
)


print()
print("======================================")
print("FINAL TEST RESULT")
print("======================================")

print(
    f"Test loss     : {test_loss:.4f}"
)

print(
    f"Test accuracy : {test_accuracy:.2f}%"
)

print(
    f"Best val acc  : "
    f"{best_validation_accuracy:.2f}%"
)


# ============================================================
# TRAINING CURVES
# ============================================================

epochs = range(
    1,
    NUM_EPOCHS + 1
)


plt.figure(
    figsize=(10, 5)
)

plt.plot(
    epochs,
    train_losses,
    label="Train loss"
)

plt.plot(
    epochs,
    validation_losses,
    label="Validation loss"
)

plt.xlabel("Epoch")

plt.ylabel("Loss")

plt.title(
    "Training and Validation Loss"
)

plt.legend()

plt.grid(True)

plt.tight_layout()

plt.savefig(
    MODEL_DIR
    / "loss_curve.png"
)

plt.close()


# ============================================================
# ACCURACY CURVE
# ============================================================

plt.figure(
    figsize=(10, 5)
)

plt.plot(
    epochs,
    train_accuracies,
    label="Train accuracy"
)

plt.plot(
    epochs,
    validation_accuracies,
    label="Validation accuracy"
)

plt.xlabel("Epoch")

plt.ylabel("Accuracy (%)")

plt.title(
    "Training and Validation Accuracy"
)

plt.legend()

plt.grid(True)

plt.tight_layout()

plt.savefig(
    MODEL_DIR
    / "accuracy_curve.png"
)

plt.close()


# ============================================================
# FINISHED
# ============================================================

print()
print("======================================")
print("TRAINING COMPLETE")
print("======================================")

print()
print("Best model:")
print(BEST_MODEL_PATH)

print()
print("Final model:")
print(FINAL_MODEL_PATH)

print()
print("Training curves:")
print(
    MODEL_DIR / "loss_curve.png"
)

print(
    MODEL_DIR / "accuracy_curve.png"
)

print()
print("Done.")