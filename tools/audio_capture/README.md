# PC-side serial audio capture helper

`record_audio.py` is a small host-side utility that requests an audio capture over a serial connection, receives a fixed-length byte stream and writes it to `stop.wav`.

## What the script expects

The supplied script is configured for:

- serial port: `COM3`
- baud rate: `921600`
- audio sample rate: `16000 Hz`
- duration: `2 seconds`
- sample representation: signed 16-bit little-endian PCM
- WAV output: mono, 16-bit

It sends the command `R` followed by a newline and waits for the device to send `RECORDING!` before reading the expected number of bytes.

## Run

1. Install Python 3.
2. Install the serial dependency: `python -m pip install pyserial`.
3. Connect the device that implements the expected serial command/protocol.
4. Edit `PORT` in `record_audio.py` if the device is not on `COM3`.
5. Run `python record_audio.py` from this directory.

The script saves `stop.wav` in the current working directory. Do not assume this script is part of the STM32 five-microphone firmware path; it is a separate PC-side capture helper and requires a device that implements the stated serial protocol.
