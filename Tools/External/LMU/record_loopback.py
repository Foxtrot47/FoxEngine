#!/usr/bin/env python
"""Record what the default Windows output device plays (WASAPI loopback) to a WAV.

Used to capture Le Mans Ultimate's engine sound for compare_vehicle_audio.py.
Needs PyAudioWPatch (pip install PyAudioWPatch) and soundfile.

    record_loopback.py out.wav --seconds 25 --countdown 5

Records the device mix as-is (no processing), so mute everything else first.
Prints a peak meter once a second so a silent capture is obvious.
"""

import argparse
import sys
import time
from pathlib import Path

import numpy as np
import pyaudiowpatch as pyaudio
import soundfile as sf


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", help="output WAV (float32, device rate)")
    ap.add_argument("--seconds", type=float, default=25.0)
    ap.add_argument("--countdown", type=float, default=5.0, help="seconds to wait before recording")
    args = ap.parse_args()

    pa = pyaudio.PyAudio()
    try:
        dev = pa.get_default_wasapi_loopback()
    except OSError as e:
        sys.exit(f"no WASAPI loopback device: {e}")
    rate = int(dev["defaultSampleRate"])
    channels = int(dev["maxInputChannels"])
    print(f"device: {dev['name']} ({rate} Hz, {channels} ch)", flush=True)

    chunks = []
    stream = pa.open(format=pyaudio.paFloat32, channels=channels, rate=rate, input=True,
                     input_device_index=dev["index"], frames_per_buffer=1024)
    try:
        t0 = time.time()
        recording = False
        last = t0
        peak = 0.0
        while True:
            now = time.time()
            elapsed = now - t0
            if not recording and elapsed >= args.countdown:
                recording = True
                chunks.clear()
                t0 = now
                last = now
                print("RECORDING", flush=True)
            if recording and elapsed >= args.seconds:
                break
            data = np.frombuffer(stream.read(1024, exception_on_overflow=False), dtype=np.float32)
            if recording:
                chunks.append(data.reshape(-1, channels))
            peak = max(peak, float(np.abs(data).max()))
            if now - last >= 1.0:
                label = "rec" if recording else f"start in {args.countdown - elapsed:.0f}s"
                print(f"  {label}: peak {20 * np.log10(max(peak, 1e-6)):.1f} dBFS", flush=True)
                peak = 0.0
                last = now
    finally:
        stream.stop_stream()
        stream.close()
        pa.terminate()

    audio = np.concatenate(chunks)
    Path(args.out).parent.mkdir(parents=True, exist_ok=True)
    sf.write(args.out, audio, rate, subtype="FLOAT")
    print(f"wrote {args.out}: {len(audio) / rate:.1f} s")


if __name__ == "__main__":
    main()
