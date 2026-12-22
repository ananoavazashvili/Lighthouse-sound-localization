from pathlib import Path
import os
import serial
import struct
import time
import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F
import torchaudio
# ============================================================
# SETTINGS
# ============================================================
# ESP32 audio serial
PORT = os.environ.get("LIGHTHOUSE_GO_SERIAL_PORT", "COM3")
BAUD = 400000
# GO command is sent to the ESP32 over the same USB serial link.
# The ESP32 forwards 'G' to the STM32 over UART1 (GPIO17 TX).
SAMPLE_RATE = 16000
MODEL_LENGTH = 16000
HOP_SAMPLES = 4000
GO_THRESHOLD = 0.95
DETECTION_COOLDOWN = 1.0
# Serial read size. This is only the USB/serial read size;
# audio packet size is fixed by the ESP32 protocol.
SERIAL_READ_BYTES = 4096
SERIAL_TIMEOUT = 0.20
# ============================================================
# PACKET PROTOCOL - MUST MATCH main.cpp
# ============================================================
SYNC = b"\xAA\x55"
PACKET_TYPE_AUDIO = 0x01
CHUNK_SAMPLES = 256
PAYLOAD_BYTES = CHUNK_SAMPLES * 2
HEADER_BYTES = 9
CRC_BYTES = 2
MIN_FRAME_BYTES = HEADER_BYTES + CRC_BYTES
# ============================================================
# MODEL SETTINGS
# ============================================================
N_FFT = 400
WIN_LENGTH = 400
HOP_LENGTH = 160
N_MELS = 40
F_MIN = 20
F_MAX = 8000
NUM_CLASSES = 2
# ============================================================
# MODEL PATH
# ============================================================
BASE_DIR = Path(__file__).resolve().parent
MODEL_PATH = BASE_DIR / "models" / "adapted_go_cnn.pth"
# ============================================================
# DEVICE
# ============================================================
DEVICE = torch.device(
    "cuda" if torch.cuda.is_available() else "cpu"
)
# ============================================================
# CNN
# ============================================================
class GoCNN(nn.Module):
    def __init__(self):
        super().__init__()
        self.conv1 = nn.Conv2d(1, 8, 3, padding=1)
        self.bn1 = nn.BatchNorm2d(8)
        self.conv2 = nn.Conv2d(8, 16, 3, padding=1)
        self.bn2 = nn.BatchNorm2d(16)
        self.conv3 = nn.Conv2d(16, 32, 3, padding=1)
        self.bn3 = nn.BatchNorm2d(32)
        self.pool = nn.MaxPool2d(2, 2)
        self.adaptive_pool = nn.AdaptiveAvgPool2d((4, 4))
        self.fc1 = nn.Linear(32 * 4 * 4, 64)
        self.dropout = nn.Dropout(0.3)
        self.fc2 = nn.Linear(64, NUM_CLASSES)
    def forward(self, x):
        x = self.pool(F.relu(self.bn1(self.conv1(x))))
        x = self.pool(F.relu(self.bn2(self.conv2(x))))
        x = F.relu(self.bn3(self.conv3(x)))
        x = self.adaptive_pool(x)
        x = torch.flatten(x, start_dim=1)
        x = F.relu(self.fc1(x))
        x = self.dropout(x)
        return self.fc2(x)
# ============================================================
# LOAD MODEL
# ============================================================
print()
print("Loading model...")
if not MODEL_PATH.exists():
    raise FileNotFoundError(
        f"Model not found:\n{MODEL_PATH}"
    )
model = GoCNN().to(DEVICE)
checkpoint = torch.load(MODEL_PATH, map_location=DEVICE)
model.load_state_dict(checkpoint["model_state_dict"])
model.eval()
print(f"Model loaded: {MODEL_PATH}")
print(f"Device: {DEVICE}")
# ============================================================
# MEL SPECTROGRAM
# ============================================================
mel_transform = torchaudio.transforms.MelSpectrogram(
    sample_rate=SAMPLE_RATE,
    n_fft=N_FFT,
    win_length=WIN_LENGTH,
    hop_length=HOP_LENGTH,
    n_mels=N_MELS,
    f_min=F_MIN,
    f_max=F_MAX,
    power=2.0,
)
db_transform = torchaudio.transforms.AmplitudeToDB(
    stype="power",
    top_db=80,
)
# ============================================================
# PREPROCESSING
# ============================================================
def preprocess_one_second(audio: np.ndarray) -> torch.Tensor:
    waveform = torch.from_numpy(audio.astype(np.float32)).unsqueeze(0)
    mel = mel_transform(waveform)
    mel = db_transform(mel)
    mean = mel.mean()
    std = mel.std()
    mel = (mel - mean) / (std + 1e-8)
    return mel
# ============================================================
# PREDICT ONE SECOND
# ============================================================
def predict_one_second(audio: np.ndarray):
    if len(audio) < MODEL_LENGTH:
        padded = np.zeros(MODEL_LENGTH, dtype=np.float32)
        padded[:len(audio)] = audio
        audio = padded
    elif len(audio) > MODEL_LENGTH:
        audio = audio[:MODEL_LENGTH]
    mel = preprocess_one_second(audio)
    x = mel.unsqueeze(0).to(DEVICE)
    with torch.no_grad():
        logits = model(x)
        probs = torch.softmax(logits, dim=1)[0]
    not_go_probability = probs[0].item()
    go_probability = probs[1].item()
    return go_probability, not_go_probability
# ============================================================
# CRC16-CCITT
# Must match ESP32 implementation.
# ============================================================
def crc16_ccitt(data: bytes) -> int:
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc
# ============================================================
# FRAME PARSER
# ============================================================
def extract_audio_frames(rx_buffer: bytearray):
    """
    Extract every valid audio packet currently available.
    Returns:
        frames       -> list of (sequence, payload_bytes)
        crc_errors   -> number of CRC errors encountered
        sync_errors  -> number of invalid/non-audio frames discarded
    """
    frames = []
    crc_errors = 0
    sync_errors = 0
    while True:
        # Find frame sync bytes.
        start = rx_buffer.find(SYNC)
        if start < 0:
            # Keep one byte in case it is the first half of SYNC.
            if len(rx_buffer) > 1:
                del rx_buffer[:-1]
            break
        # Remove garbage before sync.
        if start > 0:
            del rx_buffer[:start]
            sync_errors += 1
        if len(rx_buffer) < MIN_FRAME_BYTES:
            break
        packet_type = rx_buffer[2]
        sequence = struct.unpack_from("<I", rx_buffer, 3)[0]
        payload_length = struct.unpack_from("<H", rx_buffer, 7)[0]
        # Reject impossible packet lengths immediately.
        if (
            packet_type != PACKET_TYPE_AUDIO
            or payload_length != PAYLOAD_BYTES
        ):
            del rx_buffer[0]
            sync_errors += 1
            continue
        frame_length = HEADER_BYTES + payload_length + CRC_BYTES
        if len(rx_buffer) < frame_length:
            break
        frame = bytes(rx_buffer[:frame_length])
        # CRC is calculated over bytes after SYNC and before the CRC itself.
        received_crc = struct.unpack_from(
            "<H",
            frame,
            frame_length - CRC_BYTES,
        )[0]
        calculated_crc = crc16_ccitt(frame[2:frame_length - CRC_BYTES])
        if received_crc != calculated_crc:
            # Drop one byte only; this lets the parser search for the
            # next valid SYNC sequence and recover from corruption.
            del rx_buffer[0]
            crc_errors += 1
            continue
        payload = frame[HEADER_BYTES:HEADER_BYTES + payload_length]
        frames.append((sequence, payload))
        del rx_buffer[:frame_length]
    return frames, crc_errors, sync_errors
# ============================================================
# WAIT FOR STREAMING MESSAGE
# ============================================================
def wait_for_streaming(ser, timeout=3.0):
    """Wait for the ASCII STREAMING marker from the ESP32.
    The firmware currently sends STREAMING followed by CRLF. We search only
    for the marker itself so CRLF vs LF cannot break startup.
    """
    deadline = time.time() + timeout
    buffer = bytearray()
    target = b"STREAMING"
    while time.time() < deadline:
        data = ser.read(SERIAL_READ_BYTES)
        if not data:
            continue
        buffer.extend(data)
        position = buffer.find(target)
        if position >= 0:
            # We found the marker. Any bytes after it are intentionally
            # discarded because the first complete framed packet is enough
            # to synchronize the binary parser.
            return True
        if len(buffer) > 1024:
            del buffer[:-64]
    return False
# ============================================================
# LIVE DETECTION
# ============================================================
def run_live_detection():
    print()
    print("Connecting to ESP32...")
    ser = serial.Serial()
    ser.port = PORT
    ser.baudrate = BAUD
    ser.timeout = SERIAL_TIMEOUT
    ser.dtr = False
    ser.rts = False
    ser.open()
    print(f"Connected to {PORT}")
    print(f"Baud rate: {BAUD}")
    # ------------------------------------------------------------
    # Give ESP32 time to finish/reset if needed.
    time.sleep(1.5)
    # Do not decode pending bytes as text. The ESP32 may already be
    # transmitting binary audio from a previous session. Just discard
    # whatever is currently waiting.
    ser.reset_input_buffer()
    # Stop a possible old stream.
    try:
        ser.write(b"X")
        ser.flush()
    except serial.SerialException:
        pass
    time.sleep(0.2)
    ser.reset_input_buffer()
    # Start a clean stream.
    ser.write(b"S")
    ser.flush()
    print("Starting ESP32 audio stream...")
    # ESP32 sends STREAMING\r\n, so search for the text itself rather
    # than assuming a particular line ending. Any binary audio that follows
    # the message is ignored here; the framed parser starts from the next
    # complete AA 55 frame.
    if not wait_for_streaming(ser, timeout=3.0):
        print()
        print("ERROR: ESP32 did not send STREAMING.")
        print("Stopping ESP32 stream before exiting...")
        try:
            ser.write(b"X")
            ser.flush()
            time.sleep(0.1)
        except Exception:
            pass
        ser.close()
        return
    print("Live framed audio stream started.")
    print('Speak "go"...')
    print("Press Ctrl+C to stop.")
    print()
    # Raw verified PCM bytes, after packet validation.
    audio_buffer = bytearray()
    rx_buffer = bytearray()
    last_detection_time = 0.0
    expected_sequence = None
    total_packets = 0
    lost_packets = 0
    crc_errors = 0
    sync_errors = 0
    total_pcm_bytes = 0
    stats_start = time.time()
    last_stats = stats_start
    try:
        while True:
            chunk = ser.read(SERIAL_READ_BYTES)
            if chunk:
                rx_buffer.extend(chunk)
            frames, new_crc_errors, new_sync_errors = extract_audio_frames(rx_buffer)
            crc_errors += new_crc_errors
            sync_errors += new_sync_errors
            for sequence, payload in frames:
                total_packets += 1
                total_pcm_bytes += len(payload)
                if expected_sequence is not None and sequence != expected_sequence:
                    if sequence > expected_sequence:
                        gap = sequence - expected_sequence
                        lost_packets += gap
                        print()
                        print(
                            f"WARNING: lost {gap} audio packet(s) "
                            f"(expected {expected_sequence}, got {sequence})"
                        )
                    else:
                        print()
                        print(
                            f"WARNING: sequence moved backward "
                            f"({expected_sequence} -> {sequence})"
                        )
                expected_sequence = sequence + 1
                # At this point payload has passed CRC validation,
                # so sample alignment is guaranteed by the protocol.
                audio_buffer.extend(payload)
                # Process every 0.25 seconds of new audio.
                while len(audio_buffer) >= MODEL_LENGTH * 2:
                    window_bytes = audio_buffer[:MODEL_LENGTH * 2]
                    window = np.frombuffer(
                        window_bytes,
                        dtype="<i2",
                    ).astype(np.float32)
                    window /= 32768.0
                    # Helpful signal diagnostics.
                    rms = float(np.sqrt(np.mean(window * window)))
                    peak = float(np.max(np.abs(window)))
                    go_probability, not_go_probability = predict_one_second(
                        window
                    )
                    now = time.time()
                    print(
                        f"\rGO: {go_probability * 100:6.2f}%"
                        f" | NOT GO: {not_go_probability * 100:6.2f}%"
                        f" | RMS: {rms:.4f}"
                        f" | PEAK: {peak:.4f}",
                        end="",
                        flush=True,
                    )
                    if (
                        go_probability >= GO_THRESHOLD
                        and (now - last_detection_time) >= DETECTION_COOLDOWN
                    ):
                        print()
                        print()
                        print(">>> GO DETECTED <<<")
                        print(
                            f"Confidence: {go_probability * 100:.2f}%"
                        )
                        # Send GO to the ESP32.
                        # ESP32 forwards 'G' to STM32 UART1 (GPIO17 TX).
                        #
                        # Some ESP32 firmware versions stop the audio stream
                        # when they receive a command. Restart the stream here
                        # so the detector can continue listening after GO.
                        try:
                            ser.write(b"G")
                            ser.flush()
                            print(">>> Sent 'G' to ESP32 -> STM32 <<<")

                            # Give ESP32 time to forward G to the STM32.
                            time.sleep(0.15)

                            # Stop any stream state left by the command handler.
                            ser.write(b"X")
                            ser.flush()
                            time.sleep(0.10)

                            # Clear stale parser/audio data before restarting.
                            ser.reset_input_buffer()
                            rx_buffer.clear()
                            audio_buffer.clear()

                            # Start a fresh framed audio stream.
                            ser.write(b"S")
                            ser.flush()
                            print(">>> Restarting ESP32 audio stream... <<<")

                            # Synchronize to the new STREAMING marker.
                            if wait_for_streaming(ser, timeout=3.0):
                                print(">>> Audio stream restarted <<<")
                            else:
                                print("WARNING: ESP32 did not confirm STREAMING")

                            # The ESP32 may reset its packet sequence after S.
                            expected_sequence = None

                            # Reset transport-rate timing after the restart.
                            stats_start = time.time()
                            last_stats = stats_start

                        except serial.SerialException as exc:
                            print(f"ESP32 serial error: {exc}")

                        print()

                        last_detection_time = now
                    # Advance by 0.25 seconds.
                    del audio_buffer[:HOP_SAMPLES * 2]
            # Print transport statistics every 2 seconds.
            now = time.time()
            if now - last_stats >= 2.0:
                elapsed = now - stats_start
                kbps = (total_pcm_bytes / 1024.0) / elapsed if elapsed > 0 else 0.0
                buffer_ms = (len(audio_buffer) / 2) / SAMPLE_RATE * 1000.0
                print()
                print(
                    f"[SERIAL] packets={total_packets}"
                    f" lost={lost_packets}"
                    f" crc_errors={crc_errors}"
                    f" sync_errors={sync_errors}"
                    f" rx_buffer={len(rx_buffer)}B"
                    f" audio_buffer={buffer_ms:.0f}ms"
                    f" pcm_rate={kbps:.2f}KB/s"
                )
                last_stats = now
    except KeyboardInterrupt:
        print()
        print()
        print("Stopping...")
        try:
            ser.write(b"X")
            ser.flush()
        except Exception:
            pass
        time.sleep(0.1)
        ser.close()
        print("Stopped.")
        print()
        print("Final transport statistics:")
        print(f"  Valid packets : {total_packets}")
        print(f"  Lost packets  : {lost_packets}")
        print(f"  CRC errors    : {crc_errors}")
        print(f"  Sync errors   : {sync_errors}")
        print(f"  Bytes received: {total_pcm_bytes}")
    except serial.SerialException as exc:
        print()
        print()
        print(f"Serial error: {exc}")
        try:
            ser.close()
        except Exception:
            pass
# ============================================================
# MAIN
# ============================================================
if __name__ == "__main__":
    print()
    print("======================================")
    print("LIVE GO WORD DETECTOR")
    print("======================================")
    print()
    print(f"GO threshold : {GO_THRESHOLD * 100:.0f}%")
    print(f"Window       : {MODEL_LENGTH / SAMPLE_RATE:.2f} s")
    print(f"Window hop   : {HOP_SAMPLES / SAMPLE_RATE:.2f} s")
    print(f"Sample rate  : {SAMPLE_RATE} Hz")
    print(f"Serial baud  : {BAUD}")
    print("Protocol     : framed PCM + sequence + CRC16")
    print("GO path      : Python -> ESP32 -> STM32 UART1")
    run_live_detection()
