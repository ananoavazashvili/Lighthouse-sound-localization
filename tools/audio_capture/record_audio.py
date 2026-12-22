import serial
import wave
import struct
import time

PORT = "COM3"
BAUD = 921600

SAMPLE_RATE = 16000
RECORD_SECONDS = 2

NUM_SAMPLES = SAMPLE_RATE * RECORD_SECONDS
BYTES_PER_SAMPLE = 2
TOTAL_BYTES = NUM_SAMPLES * BYTES_PER_SAMPLE

ser = serial.Serial(
    PORT,
    BAUD,
    timeout=5
)

# Give serial connection time to settle
time.sleep(2)

# Clear old data
ser.reset_input_buffer()

print("Connected to", PORT)

# Tell ESP32 to record
ser.write(b"R\n")

# Wait for RECORDING!
while True:

    line = ser.readline().decode(errors="ignore").strip()

    if line == "RECORDING!":
        print("Recording started...")
        break

# Read exactly the amount of audio we expect
print("Receiving audio...")

audio_bytes = bytearray()

while len(audio_bytes) < TOTAL_BYTES:

    chunk = ser.read(TOTAL_BYTES - len(audio_bytes))

    if chunk:
        audio_bytes.extend(chunk)

    print(
        f"\rReceived {len(audio_bytes)}/{TOTAL_BYTES} bytes",
        end=""
    )

print()

ser.close()

print("Audio received successfully.")
print("Bytes:", len(audio_bytes))

# Convert bytes into 16-bit samples
samples = []

for i in range(0, len(audio_bytes), 2):

    sample = struct.unpack(
        "<h",
        audio_bytes[i:i+2]
    )[0]

    samples.append(sample)

print("Samples:", len(samples))

# Save WAV
with wave.open("stop.wav", "wb") as wav:

    wav.setnchannels(1)
    wav.setsampwidth(2)
    wav.setframerate(SAMPLE_RATE)

    wav.writeframes(audio_bytes)

print()
print("Saved: stop.wav")