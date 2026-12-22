from pathlib import Path

import random

import shutil

import wave



import numpy as np

import torch

import torch.nn as nn

import torch.nn.functional as F

import torchaudio
import matplotlib.pyplot as plt



from torch.utils.data import (

    Dataset,

    DataLoader,

    ConcatDataset,

)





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



# ------------------------------------------------------------

# Fine-tuning settings

# ------------------------------------------------------------



BATCH_SIZE = 32



EPOCHS = 8



LEARNING_RATE = 0.0001



RANDOM_SEED = 42



# Repeat the small INMP441 dataset so that it has a meaningful

# influence during fine-tuning.

PERSONAL_REPEAT = 15



# 80% personal data -> adaptation

# 20% personal data -> hardware test

PERSONAL_TRAIN_RATIO = 0.80





# ============================================================

# REPRODUCIBILITY

# ============================================================



random.seed(RANDOM_SEED)

np.random.seed(RANDOM_SEED)

torch.manual_seed(RANDOM_SEED)





# ============================================================

# DEVICE

# ============================================================



DEVICE = torch.device(

    "cuda" if torch.cuda.is_available()

    else "cpu"

)



print()

print("======================================")

print("DEVICE")

print("======================================")



print(DEVICE)





# ============================================================

# PATHS

# ============================================================



BASE_DIR = Path(__file__).resolve().parent



PROJECT_DIR = BASE_DIR



PUBLIC_DATASET = (

    PROJECT_DIR

    / "dataset"

    / "binary_speech_commands"

)



PERSONAL_DATASET = (

    PROJECT_DIR

    / "dataset"

    / "my_inmp441_data"

)



PERSONAL_SPLIT = (

    PROJECT_DIR

    / "dataset"

    / "my_inmp441_split"

)



MODEL_DIR = (

    BASE_DIR

    / "models"

)



OLD_MODEL = (

    MODEL_DIR

    / "best_go_cnn.pth"

)



ADAPTED_MODEL = (

    MODEL_DIR

    / "adapted_go_cnn.pth"

)





# ============================================================

# CHECK FILES

# ============================================================



if not PUBLIC_DATASET.exists():



    raise FileNotFoundError(

        f"Public dataset not found:\n"

        f"{PUBLIC_DATASET}"

    )





if not PERSONAL_DATASET.exists():



    raise FileNotFoundError(

        f"Personal dataset not found:\n"

        f"{PERSONAL_DATASET}"

    )





if not OLD_MODEL.exists():



    raise FileNotFoundError(

        f"Original model not found:\n"

        f"{OLD_MODEL}"

    )





# ============================================================

# LOAD WAV

# ============================================================



def load_wav(file_path):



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



    if sample_rate != SAMPLE_RATE:



        raise ValueError(

            f"{file_path.name}: expected "

            f"{SAMPLE_RATE} Hz, got "

            f"{sample_rate} Hz"

        )



    if channels != 1:



        raise ValueError(

            f"{file_path.name}: expected mono"

        )



    if sample_width != 2:



        raise ValueError(

            f"{file_path.name}: expected 16-bit PCM"

        )



    audio = np.frombuffer(

        raw_audio,

        dtype=np.int16

    ).astype(

        np.float32

    )



    audio /= 32768.0



    audio = torch.from_numpy(

        audio

    )



    audio = audio.unsqueeze(0)



    return audio





# ============================================================

# DATASET

# ============================================================



class GoDataset(Dataset):



    def __init__(

        self,

        root_dir,

        split

    ):



        root_dir = Path(root_dir)



        self.root_dir = (

            root_dir / split

        )



        self.files = []

        self.labels = []



        # ----------------------------------------------------

        # NOT_GO = 0

        # GO     = 1

        # ----------------------------------------------------



        for label_name, label_value in [

            ("not_go", 0),

            ("go", 1)

        ]:



            label_dir = (

                self.root_dir

                / label_name

            )



            for file_path in sorted(

                label_dir.glob("*.wav")

            ):



                self.files.append(

                    file_path

                )



                self.labels.append(

                    label_value

                )





        if not self.files:



            raise RuntimeError(

                f"No WAV files found in "

                f"{self.root_dir}"

            )





        # ----------------------------------------------------

        # Mel transform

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

        # dB transform

        # ----------------------------------------------------



        self.db_transform = (

            torchaudio.transforms.AmplitudeToDB(



                stype="power",



                top_db=80

            )

        )





    def __len__(self):



        return len(self.files)





    def __getitem__(

        self,

        index

    ):



        waveform = load_wav(

            self.files[index]

        )



        label = self.labels[index]





        # ----------------------------------------------------

        # Exactly 1 second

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





        label = torch.tensor(

            label,

            dtype=torch.long

        )





        return mel, label





# ============================================================

# SPLIT PERSONAL DATA

# ============================================================



def create_personal_split():



    # --------------------------------------------------------

    # Remove previous split

    # --------------------------------------------------------



    if PERSONAL_SPLIT.exists():



        print()

        print(

            "Removing previous personal split..."

        )



        shutil.rmtree(

            PERSONAL_SPLIT

        )





    # --------------------------------------------------------

    # Create directories

    # --------------------------------------------------------



    for split in [

        "train",

        "test"

    ]:



        for label in [

            "go",

            "not_go"

        ]:



            (

                PERSONAL_SPLIT

                / split

                / label

            ).mkdir(

                parents=True,

                exist_ok=True

            )





    rng = random.Random(

        RANDOM_SEED

    )





    # --------------------------------------------------------

    # Split each class

    # --------------------------------------------------------



    for label in [

        "go",

        "not_go"

    ]:



        source_dir = (

            PERSONAL_DATASET

            / label

        )



        files = sorted(

            source_dir.glob("*.wav")

        )



        rng.shuffle(

            files

        )





        train_count = int(

            len(files)

            * PERSONAL_TRAIN_RATIO

        )





        train_files = (

            files[:train_count]

        )



        test_files = (

            files[train_count:]

        )





        # ----------------------------------------------------

        # Copy train

        # ----------------------------------------------------



        for file_path in train_files:



            destination = (

                PERSONAL_SPLIT

                / "train"

                / label

                / file_path.name

            )



            shutil.copy2(

                file_path,

                destination

            )





        # ----------------------------------------------------

        # Copy test

        # ----------------------------------------------------



        for file_path in test_files:



            destination = (

                PERSONAL_SPLIT

                / "test"

                / label

                / file_path.name

            )



            shutil.copy2(

                file_path,

                destination

            )





    # --------------------------------------------------------

    # Print counts

    # --------------------------------------------------------



    print()

    print(

        "======================================"

    )



    print(

        "PERSONAL DATA SPLIT"

    )



    print(

        "======================================"

    )





    for split in [

        "train",

        "test"

    ]:



        go_count = len(

            list(

                (

                    PERSONAL_SPLIT

                    / split

                    / "go"

                ).glob("*.wav")

            )

        )



        not_go_count = len(

            list(

                (

                    PERSONAL_SPLIT

                    / split

                    / "not_go"

                ).glob("*.wav")

            )

        )





        print(

            f"{split:5s} "

            f"GO = {go_count:3d}   "

            f"NOT_GO = {not_go_count:3d}"

        )





# ============================================================

# REPEATED PERSONAL DATASET

# ============================================================



class RepeatedDataset(Dataset):



    def __init__(

        self,

        dataset,

        repeats

    ):



        self.dataset = dataset

        self.repeats = repeats





    def __len__(self):



        return (

            len(self.dataset)

            * self.repeats

        )





    def __getitem__(self, index):



        real_index = (

            index

            % len(self.dataset)

        )



        return self.dataset[

            real_index

        ]





# ============================================================

# CNN

# ============================================================



class GoCNN(nn.Module):



    def __init__(self):



        super().__init__()





        self.conv1 = nn.Conv2d(

            1,

            8,

            kernel_size=3,

            padding=1

        )



        self.bn1 = nn.BatchNorm2d(

            8

        )





        self.conv2 = nn.Conv2d(

            8,

            16,

            kernel_size=3,

            padding=1

        )



        self.bn2 = nn.BatchNorm2d(

            16

        )





        self.conv3 = nn.Conv2d(

            16,

            32,

            kernel_size=3,

            padding=1

        )



        self.bn3 = nn.BatchNorm2d(

            32

        )





        self.pool = nn.MaxPool2d(

            kernel_size=2,

            stride=2

        )





        self.adaptive_pool = (

            nn.AdaptiveAvgPool2d(

                (4, 4)

            )

        )





        self.fc1 = nn.Linear(

            32 * 4 * 4,

            64

        )





        self.dropout = nn.Dropout(

            0.3

        )





        self.fc2 = nn.Linear(

            64,

            2

        )





    def forward(self, x):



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

# MAIN

# ============================================================



print()

print(

    "======================================"

)



print(

    "CREATING PERSONAL TRAIN/TEST SPLIT"

)



print(

    "======================================"

)





create_personal_split()





# ============================================================

# PUBLIC DATASET

# ============================================================



public_train = GoDataset(

    PUBLIC_DATASET,

    "train"

)



public_test = GoDataset(

    PUBLIC_DATASET,

    "test"

)





# ============================================================

# PERSONAL DATASET

# ============================================================



personal_train = GoDataset(

    PERSONAL_SPLIT,

    "train"

)



personal_test = GoDataset(

    PERSONAL_SPLIT,

    "test"

)





# ============================================================

# REPEAT PERSONAL DATA

# ============================================================



personal_train_repeated = (

    RepeatedDataset(

        personal_train,

        PERSONAL_REPEAT

    )

)





# ============================================================

# COMBINE TRAINING DATA

# ============================================================



combined_train = ConcatDataset(

    [

        public_train,

        personal_train_repeated

    ]

)





# ============================================================

# DATALOADERS

# ============================================================



train_loader = DataLoader(

    combined_train,

    batch_size=BATCH_SIZE,

    shuffle=True,

    num_workers=0

)





public_test_loader = DataLoader(

    public_test,

    batch_size=BATCH_SIZE,

    shuffle=False,

    num_workers=0

)





personal_test_loader = DataLoader(

    personal_test,

    batch_size=BATCH_SIZE,

    shuffle=False,

    num_workers=0

)





print()

print(

    "======================================"

)



print(

    "DATASET SIZES"

)



print(

    "======================================"

)



print(

    f"Public train        : "

    f"{len(public_train)}"

)



print(

    f"Personal train      : "

    f"{len(personal_train)}"

)



print(

    f"Personal test       : "

    f"{len(personal_test)}"

)



print(

    f"Effective personal "

    f"training samples   : "

    f"{len(personal_train_repeated)}"

)



print(

    f"Combined train      : "

    f"{len(combined_train)}"

)





# ============================================================

# LOAD ORIGINAL MODEL

# ============================================================



model = GoCNN().to(

    DEVICE

)





checkpoint = torch.load(

    OLD_MODEL,

    map_location=DEVICE

)





model.load_state_dict(

    checkpoint[

        "model_state_dict"

    ]

)





print()

print(

    "Original model loaded."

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

# TRAIN ONE EPOCH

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





        optimizer.zero_grad()





        outputs = model(

            audio

        )





        loss = criterion(

            outputs,

            labels

        )





        loss.backward()





        optimizer.step()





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





        total += (

            labels.size(0)

        )





    return (

        total_loss / total,

        100.0 * correct / total

    )





# ============================================================

# EVALUATION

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





            total += (

                labels.size(0)

            )





    return (

        total_loss / total,

        100.0 * correct / total

    )





# ============================================================

# INITIAL EVALUATION

# ============================================================



print()

print(

    "======================================"

)



print(

    "BEFORE ADAPTATION"

)



print(

    "======================================"

)





public_loss_before, public_acc_before = (

    evaluate(

        public_test_loader

    )

)





personal_loss_before, personal_acc_before = (

    evaluate(

        personal_test_loader

    )

)





print(

    f"Public test accuracy  : "

    f"{public_acc_before:.2f}%"

)



print(

    f"INMP441 test accuracy : "

    f"{personal_acc_before:.2f}%"

)





# ============================================================

# FINE-TUNING

# ============================================================



print()

print(

    "======================================"

)



print(

    "FINE-TUNING"

)



print(

    "======================================"

)





best_personal_accuracy = (

    personal_acc_before

)





best_public_accuracy = (

    public_acc_before

)





for epoch in range(

    1,

    EPOCHS + 1

):



    train_loss, train_acc = (

        train_one_epoch()

    )





    personal_loss, personal_acc = (

        evaluate(

            personal_test_loader

        )

    )





    public_loss, public_acc = (

        evaluate(

            public_test_loader

        )

    )





    print(

        f"Epoch {epoch:02d}/{EPOCHS} | "

        f"Train Loss: {train_loss:.4f} | "

        f"Train Acc: {train_acc:.2f}% | "

        f"INMP441: {personal_acc:.2f}% | "

        f"Public: {public_acc:.2f}%"

    )





    # --------------------------------------------------------

    # Save model if personal hardware accuracy improves

    # --------------------------------------------------------



    if personal_acc > best_personal_accuracy:



        best_personal_accuracy = (

            personal_acc

        )



        best_public_accuracy = (

            public_acc

        )





        torch.save(

            {

                "model_state_dict":

                    model.state_dict(),



                "epoch":

                    epoch,



                "personal_accuracy":

                    personal_acc,



                "public_accuracy":

                    public_acc

            },

            ADAPTED_MODEL

        )





        print(

            f"  -> Saved adapted model "

            f"({personal_acc:.2f}% INMP441)"

        )





# ============================================================

# IF NO EPOCH IMPROVED, SAVE CURRENT MODEL

# ============================================================



if not ADAPTED_MODEL.exists():



    torch.save(

        {

            "model_state_dict":

                model.state_dict(),



            "epoch":

                EPOCHS,



            "personal_accuracy":

                best_personal_accuracy,



            "public_accuracy":

                best_public_accuracy

        },

        ADAPTED_MODEL

    )





# ============================================================

# LOAD BEST ADAPTED MODEL

# ============================================================



checkpoint = torch.load(

    ADAPTED_MODEL,

    map_location=DEVICE

)





model.load_state_dict(

    checkpoint[

        "model_state_dict"

    ]

)





# ============================================================

# FINAL EVALUATION

# ============================================================



final_public_loss, final_public_acc = (

    evaluate(

        public_test_loader

    )

)





final_personal_loss, final_personal_acc = (

    evaluate(

        personal_test_loader

    )

)





# ============================================================

# RESULTS

# ============================================================



print()

print(

    "======================================"

)



print(

    "FINAL RESULTS"

)



print(

    "======================================"

)



print()

print(

    "PUBLIC TEST"

)



print(

    f"Before adaptation : "

    f"{public_acc_before:.2f}%"

)



print(

    f"After adaptation  : "

    f"{final_public_acc:.2f}%"

)





print()

print(

    "YOUR INMP441 TEST"

)



print(

    f"Before adaptation : "

    f"{personal_acc_before:.2f}%"

)



print(

    f"After adaptation  : "

    f"{final_personal_acc:.2f}%"

)





print()

print(

    "Adapted model:"

)



print(

    ADAPTED_MODEL

)





print()

print(

    "======================================"

)



print(

    "ADAPTATION COMPLETE"

)



print(

    "======================================"

)