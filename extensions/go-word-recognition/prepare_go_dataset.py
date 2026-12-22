from pathlib import Path
import shutil
import urllib.request
import tarfile


# ============================================================
# SETTINGS
# ============================================================

DATASET_URL = (
    "https://download.tensorflow.org/data/"
    "speech_commands_v0.02.tar.gz"
)

BASE_DIR = Path(__file__).resolve().parent

DOWNLOAD_DIR = BASE_DIR / "dataset"
ARCHIVE_PATH = DOWNLOAD_DIR / "speech_commands_v0.02.tar.gz"

OUTPUT_DIR = DOWNLOAD_DIR / "speech_commands" / "go"


# ============================================================
# CREATE DIRECTORIES
# ============================================================

DOWNLOAD_DIR.mkdir(parents=True, exist_ok=True)
OUTPUT_DIR.mkdir(parents=True, exist_ok=True)


# ============================================================
# DOWNLOAD DATASET
# ============================================================

if not ARCHIVE_PATH.exists():

    print("Downloading Speech Commands dataset...")
    print("This is a large file, so it may take some time.")

    urllib.request.urlretrieve(
        DATASET_URL,
        ARCHIVE_PATH
    )

    print("Download complete.")

else:

    print("Dataset archive already exists.")


# ============================================================
# EXTRACT "GO" FILES
# ============================================================

print("Looking for 'go' recordings...")


go_files_found = 0


with tarfile.open(ARCHIVE_PATH, "r:gz") as tar:

    for member in tar.getmembers():

        # Convert the archive path to Path parts.
        #
        # This lets us recognize:
        #
        # go/file.wav
        # ./go/file.wav
        # speech_commands_v0.02/go/file.wav
        #
        parts = Path(member.name).parts

        # We only want WAV files whose directory is "go"
        if (
            "go" in parts
            and member.name.lower().endswith(".wav")
            and member.isfile()
        ):

            source = tar.extractfile(member)

            if source is None:
                continue

            filename = Path(member.name).name

            destination = OUTPUT_DIR / filename

            with open(destination, "wb") as f:
                shutil.copyfileobj(source, f)

            go_files_found += 1


# ============================================================
# COUNT FILES
# ============================================================

wav_files = sorted(OUTPUT_DIR.glob("*.wav"))


print()
print("======================================")
print("GO DATASET READY")
print("======================================")
print(f"Location : {OUTPUT_DIR}")
print(f"WAV files: {len(wav_files)}")
print("======================================")


# ============================================================
# SHOW FIRST FEW FILES
# ============================================================

if wav_files:

    print()
    print("First 10 recordings:")

    for wav_file in wav_files[:10]:
        print("  ", wav_file.name)

else:

    print()
    print("WARNING: No WAV files were extracted.")