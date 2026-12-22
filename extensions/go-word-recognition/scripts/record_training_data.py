from pathlib import Path
import os
import serial
import time
import wave
import numpy as np


# ============================================================
# ESP32 SETTINGS
# ============================================================

PORT = os.environ.get("LIGHTHOUSE_GO_SERIAL_PORT", "COM3")
BAUD = 400000
SAMPLE_RATE = 16000

# Stream 2 seconds from ESP32
RECORD_SECONDS = 2
NUM_SAMPLES = SAMPLE_RATE * RECORD_SECONDS
BYTES_PER_SAMPLE = 2
TOTAL_BYTES = NUM_SAMPLES * BYTES_PER_SAMPLE


# ============================================================
# TRAINING DATA SETTINGS
# ============================================================

# Keep first 1 second for CNN training
MODEL_SECONDS = 1
MODEL_SAMPLES = SAMPLE_RATE * MODEL_SECONDS

TARGET_GO =150
TARGET_NOT_GO = 150


# ============================================================
# PATHS
# ============================================================

BASE_DIR = Path(__file__).resolve().parent.parent
PROJECT_DIR = BASE_DIR
OUTPUT_DIR = PROJECT_DIR / "dataset" / "my_inmp441_data"

GO_DIR = OUTPUT_DIR / "go"
NOT_GO_DIR = OUTPUT_DIR / "not_go"

GO_DIR.mkdir(parents=True, exist_ok=True)
NOT_GO_DIR.mkdir(parents=True, exist_ok=True)


# ============================================================
# RECORD FROM ESP32 (STREAMING MODE)
# ============================================================

def record_from_esp32():
    try:
        ser = serial.Serial()
        ser.port = PORT
        ser.baudrate = BAUD
        ser.timeout = 2.0
        ser.dtr = False
        ser.rts = False
        ser.open()

    except serial.SerialException as e:
        print("\nCould not open serial port.")
        print(f"Port: {PORT}\n{e}\n")
        return None

    # Allow full boot time (ESP32 setup has a 1s delay)
    time.sleep(2.5)

    # Flush boot text (e.g. "ESP32 READY")
    ser.reset_input_buffer()

    # Stop any old stream first
    ser.write(b"X")
    ser.flush()
    time.sleep(0.1)
    ser.reset_input_buffer()

    # Start stream
    ser.write(b"S")
    ser.flush()

    header = ser.read_until(b"\n")
    if b"STREAMING" not in header:
        print(f"\nERROR: ESP32 did not send STREAMING (Received: {header})")
        ser.close()
        return None

    print("Recording audio...")

    audio_bytes = bytearray()
    while len(audio_bytes) < TOTAL_BYTES:
        remaining = TOTAL_BYTES - len(audio_bytes)
        chunk = ser.read(remaining)
        if chunk:
            audio_bytes.extend(chunk)

    # Stop stream
    try:
        ser.write(b"X")
        ser.flush()
    except Exception:
        pass

    ser.close()

    if len(audio_bytes) != TOTAL_BYTES:
        print("\nERROR: Incorrect audio size received.")
        return None

    # Convert bytes to int16 array
    audio = np.frombuffer(audio_bytes, dtype="<i2").copy()
    return audio


# ============================================================
# SAVE WAV
# ============================================================

def save_wav(audio, output_path):
    # Truncate to exactly 1 second
    audio = audio[:MODEL_SAMPLES]
    audio_bytes = audio.astype(np.int16).tobytes()

    with wave.open(str(output_path), "wb") as wav:
        wav.setnchannels(1)
        wav.setsampwidth(2)
        wav.setframerate(SAMPLE_RATE)
        wav.writeframes(audio_bytes)


# ============================================================
# FILE MANAGEMENT UTILS
# ============================================================

def next_file_number(directory, prefix):
    existing = list(directory.glob(f"{prefix}_*.wav"))
    if not existing:
        return 1

    numbers = []
    for file in existing:
        try:
            number = int(file.stem.split("_")[-1])
            numbers.append(number)
        except ValueError:
            pass

    return max(numbers) + 1 if numbers else 1


def count_files(directory):
    return len(list(directory.glob("*.wav")))


# ============================================================
# RECORD ONE SAMPLE
# ============================================================

def record_sample(label):
    directory = GO_DIR if label == "go" else NOT_GO_DIR
    prefix = "go" if label == "go" else "not_go"

    file_number = next_file_number(directory, prefix)
    output_path = directory / f"{prefix}_{file_number:04d}.wav"

    print("\n--------------------------------------")
    if label == "go":
        print('Say "GO" naturally as soon as recording starts.')
    else:
        print("Say something that is NOT 'GO' (or make background noise).")

    input("Press ENTER to start recording...")

    audio = record_from_esp32()
    if audio is None:
        return False

    save_wav(audio, output_path)

    print(f"\nSaved sample: {output_path.name}")
    return True


# ============================================================
# SHOW COUNTS
# ============================================================

def show_counts():
    go_count = count_files(GO_DIR)
    not_go_count = count_files(NOT_GO_DIR)

    print("\n======================================")
    print("YOUR INMP441 DATASET")
    print("======================================")
    print(f"GO      : {go_count}/{TARGET_GO}")
    print(f"NOT_GO  : {not_go_count}/{TARGET_NOT_GO}")
    print("======================================")

    return go_count, not_go_count


# ============================================================
# MAIN
# ============================================================

if __name__ == "__main__":
    print("\n======================================")
    print("INMP441 TRAINING DATA RECORDER")
    print("======================================")
    print(f"Output directory: {OUTPUT_DIR}\n")

    try:
        while True:
            go_count, not_go_count = show_counts()

            if go_count >= TARGET_GO and not_go_count >= TARGET_NOT_GO:
                print("\nDataset collection complete!")
                break

            print("\n[1] Record GO")
            print("[2] Record NOT_GO")
            print("[3] Show counts")
            print("[4] Exit\n")

            choice = input("Choose: ").strip()

            if choice == "1":
                if go_count >= TARGET_GO:
                    print("GO dataset is full.")
                    continue
                record_sample("go")

            elif choice == "2":
                if not_go_count >= TARGET_NOT_GO:
                    print("NOT_GO dataset is full.")
                    continue
                record_sample("not_go")

            elif choice == "3":
                show_counts()

            elif choice == "4":
                print("\nExiting.")
                break

            else:
                print("Invalid choice.")

    except KeyboardInterrupt:
        print("\nStopped by user.")

    show_counts()
    print("\nDone.")