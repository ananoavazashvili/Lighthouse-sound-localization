from pathlib import Path
import wave
import statistics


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

print("======================================")
print("GO DATASET INSPECTION")
print("======================================")

print(f"Dataset location:")
print(DATASET_DIR)

print()
print(f"Number of WAV files: {len(wav_files)}")


if not wav_files:
    print()
    print("ERROR: No WAV files found.")
    print("Run prepare_dataset.py first.")
    raise SystemExit


# ============================================================
# INSPECT FILES
# ============================================================

sample_rates = []
channels = []
sample_widths = []
durations = []

min_amplitudes = []
max_amplitudes = []


for wav_path in wav_files:

    try:

        with wave.open(str(wav_path), "rb") as wav:

            num_channels = wav.getnchannels()
            sample_width = wav.getsampwidth()
            sample_rate = wav.getframerate()
            num_frames = wav.getnframes()

            duration = num_frames / sample_rate

            # Read audio samples
            raw_data = wav.readframes(num_frames)

            # ------------------------------------------------
            # Convert samples to integers
            # ------------------------------------------------

            if sample_width == 2:

                import struct

                num_samples = len(raw_data) // 2

                samples = struct.unpack(
                    f"<{num_samples}h",
                    raw_data
                )

                min_amp = min(samples)
                max_amp = max(samples)

            else:

                min_amp = None
                max_amp = None


            sample_rates.append(sample_rate)
            channels.append(num_channels)
            sample_widths.append(sample_width)
            durations.append(duration)

            if min_amp is not None:
                min_amplitudes.append(min_amp)
                max_amplitudes.append(max_amp)


    except Exception as e:

        print()
        print(f"ERROR reading {wav_path.name}:")
        print(e)


# ============================================================
# PRINT BASIC INFORMATION
# ============================================================

print()
print("======================================")
print("AUDIO FORMAT")
print("======================================")

print("Sample rates:")
print(set(sample_rates))

print()
print("Channels:")
print(set(channels))

print()
print("Sample widths:")
print(set(sample_widths))

print()
print("Durations:")
print(
    f"min = {min(durations):.4f} s"
)
print(
    f"max = {max(durations):.4f} s"
)
print(
    f"mean = {statistics.mean(durations):.4f} s"
)


# ============================================================
# AMPLITUDE INFORMATION
# ============================================================

if min_amplitudes:

    print()
    print("======================================")
    print("AMPLITUDE")
    print("======================================")

    print(
        f"minimum sample = {min(min_amplitudes)}"
    )

    print(
        f"maximum sample = {max(max_amplitudes)}"
    )


# ============================================================
# FIRST 10 FILES
# ============================================================

print()
print("======================================")
print("FIRST 10 FILES")
print("======================================")

for wav_path in wav_files[:10]:

    with wave.open(str(wav_path), "rb") as wav:

        print(
            f"{wav_path.name:35s} "
            f"{wav.getframerate():5d} Hz   "
            f"{wav.getnchannels()} ch   "
            f"{wav.getnframes() / wav.getframerate():.3f} s"
        )


print()
print("======================================")
print("INSPECTION COMPLETE")
print("======================================")