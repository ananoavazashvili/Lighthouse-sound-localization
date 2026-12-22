from pathlib import Path
import random
import shutil
import tarfile


# ============================================================
# SETTINGS
# ============================================================

RANDOM_SEED = 42

# 1.0 = same number of GO and NOT_GO examples
NOT_GO_RATIO = 1.0


# ============================================================
# PATHS
# ============================================================

BASE_DIR = Path(__file__).resolve().parent.parent
PROJECT_DIR = BASE_DIR

DATASET_DIR = PROJECT_DIR / "dataset"

ARCHIVE_PATH = (
    DATASET_DIR / "speech_commands_v0.02.tar.gz"
)

EXTRACTED_DIR = (
    DATASET_DIR / "speech_commands_full"
)

OUTPUT_DIR = (
    DATASET_DIR / "binary_speech_commands"
)


# ============================================================
# CHECK ARCHIVE
# ============================================================

if not ARCHIVE_PATH.exists():

    raise FileNotFoundError(
        f"Dataset archive not found:\n{ARCHIVE_PATH}"
    )


# ============================================================
# EXTRACT DATASET
# ============================================================

if EXTRACTED_DIR.exists():

    print("Removing previous extracted dataset...")

    shutil.rmtree(EXTRACTED_DIR)


print()
print("Extracting Speech Commands dataset...")
print("This may take a little while.")


EXTRACTED_DIR.mkdir(
    parents=True,
    exist_ok=True
)


with tarfile.open(
    ARCHIVE_PATH,
    "r:gz"
) as tar:

    tar.extractall(
        path=EXTRACTED_DIR,
        filter="data"
    )


print("Extraction complete.")


# ============================================================
# FIND DATASET ROOT
# ============================================================

print()
print("Searching for dataset root...")


validation_candidates = list(
    EXTRACTED_DIR.rglob(
        "validation_list.txt"
    )
)


if not validation_candidates:

    raise RuntimeError(
        "validation_list.txt was not found "
        "after extraction."
    )


DATA_ROOT = (
    validation_candidates[0].parent
)


# Make sure the "go" folder is also here
if not (
    DATA_ROOT / "go"
).exists():

    raise RuntimeError(
        "Found validation_list.txt but "
        "could not find the go folder in "
        f"{DATA_ROOT}"
    )


print()
print("Dataset root found:")
print(DATA_ROOT)


# ============================================================
# READ SPLIT LISTS
# ============================================================

def read_split_file(path):

    with open(
        path,
        "r",
        encoding="utf-8"
    ) as f:

        return {
            line.strip().replace("\\", "/")
            for line in f
            if line.strip()
        }


validation_files = read_split_file(
    DATA_ROOT / "validation_list.txt"
)

test_files = read_split_file(
    DATA_ROOT / "testing_list.txt"
)


print()
print(
    f"Validation files: {len(validation_files)}"
)

print(
    f"Test files      : {len(test_files)}"
)


# ============================================================
# DETERMINE SPLIT
# ============================================================

def get_split(relative_path):

    relative_path = relative_path.replace(
        "\\",
        "/"
    )

    if relative_path in validation_files:

        return "validation"

    if relative_path in test_files:

        return "test"

    return "train"


# ============================================================
# FIND GO FILES
# ============================================================

print()
print("Finding GO recordings...")


go_files = {
    "train": [],
    "validation": [],
    "test": []
}


go_directory = (
    DATA_ROOT / "go"
)


for wav_path in go_directory.glob(
    "*.wav"
):

    relative_path = (
        wav_path.relative_to(
            DATA_ROOT
        ).as_posix()
    )

    split = get_split(
        relative_path
    )

    go_files[split].append(
        wav_path
    )


# ============================================================
# FIND NOT_GO FILES
# ============================================================

print("Finding NOT_GO recordings...")


not_go_files = {
    "train": [],
    "validation": [],
    "test": []
}


for word_directory in DATA_ROOT.iterdir():

    if not word_directory.is_dir():
        continue

    word = word_directory.name


    # Ignore GO
    if word == "go":
        continue


    # Ignore background noise
    if word == "_background_noise_":
        continue


    for wav_path in word_directory.glob(
        "*.wav"
    ):

        relative_path = (
            wav_path.relative_to(
                DATA_ROOT
            ).as_posix()
        )

        split = get_split(
            relative_path
        )

        not_go_files[split].append(
            wav_path
        )


# ============================================================
# SHOW AVAILABLE DATA
# ============================================================

print()
print("======================================")
print("AVAILABLE DATA")
print("======================================")


for split in [
    "train",
    "validation",
    "test"
]:

    print(
        f"{split:10s}"
        f"GO = {len(go_files[split]):5d}"
        f"   NOT_GO candidates = "
        f"{len(not_go_files[split]):5d}"
    )


# ============================================================
# RANDOM GENERATOR
# ============================================================

rng = random.Random(
    RANDOM_SEED
)


# ============================================================
# REMOVE OLD BINARY DATASET
# ============================================================

if OUTPUT_DIR.exists():

    print()
    print("Removing previous binary dataset...")

    shutil.rmtree(
        OUTPUT_DIR
    )


# ============================================================
# CREATE DIRECTORIES
# ============================================================

for split in [
    "train",
    "validation",
    "test"
]:

    for label in [
        "go",
        "not_go"
    ]:

        (
            OUTPUT_DIR
            / split
            / label
        ).mkdir(
            parents=True,
            exist_ok=True
        )


# ============================================================
# CREATE BALANCED DATASET
# ============================================================

print()
print("Creating binary dataset...")


for split in [
    "train",
    "validation",
    "test"
]:

    # --------------------------------------------------------
    # GO
    # --------------------------------------------------------

    for index, source in enumerate(
        go_files[split]
    ):

        destination = (
            OUTPUT_DIR
            / split
            / "go"
            / f"{index:05d}_{source.name}"
        )

        shutil.copy2(
            source,
            destination
        )


    # --------------------------------------------------------
    # NOT_GO
    # --------------------------------------------------------

    candidates = (
        not_go_files[split].copy()
    )

    rng.shuffle(
        candidates
    )


    desired_count = int(
        len(go_files[split])
        * NOT_GO_RATIO
    )


    selected = candidates[
        :desired_count
    ]


    for index, source in enumerate(
        selected
    ):

        destination = (
            OUTPUT_DIR
            / split
            / "not_go"
            / (
                f"{index:05d}_"
                f"{source.parent.name}_"
                f"{source.name}"
            )
        )

        shutil.copy2(
            source,
            destination
        )


# ============================================================
# FINAL COUNTS
# ============================================================

print()
print("======================================")
print("BINARY DATASET READY")
print("======================================")


total_go = 0
total_not_go = 0


for split in [
    "train",
    "validation",
    "test"
]:

    go_count = len(
        list(
            (
                OUTPUT_DIR
                / split
                / "go"
            ).glob("*.wav")
        )
    )


    not_go_count = len(
        list(
            (
                OUTPUT_DIR
                / split
                / "not_go"
            ).glob("*.wav")
        )
    )


    total_go += go_count
    total_not_go += not_go_count


    print(
        f"{split:10s}"
        f"GO = {go_count:5d}"
        f"   NOT_GO = {not_go_count:5d}"
    )


print("--------------------------------------")


print(
    f"TOTAL      "
    f"GO = {total_go:5d}"
    f"   NOT_GO = {total_not_go:5d}"
)


print()
print("Dataset location:")
print(OUTPUT_DIR)

print()
print("Done.")