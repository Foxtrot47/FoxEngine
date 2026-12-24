#!/usr/bin/env python
"""Record what the default output device plays to a WAV.

Used to capture Le Mans Ultimate's engine sound for compare_vehicle_audio.py.
Needs soundfile, and PyAudioWPatch on Windows (WASAPI loopback) or `parec`
(pulseaudio-utils) on Linux, where it reads the PipeWire or PulseAudio monitor.

    record_loopback.py out.wav --seconds 25 --countdown 5

Records the device mix as-is (no processing), so mute everything else first.
Prints a peak meter once a second so a silent capture is obvious.
"""

import argparse
import subprocess
import sys
import time
from contextlib import contextmanager
from pathlib import Path

import numpy as np
import soundfile as sf

FRAMES = 1024


@contextmanager
def open_wasapi():
    """Yields (rate, channels, read), read() returning FRAMES interleaved float32 frames."""
    import pyaudiowpatch as pyaudio

    pa = pyaudio.PyAudio()
    try:
        try:
            dev = pa.get_default_wasapi_loopback()
        except OSError as e:
            sys.exit(f"no WASAPI loopback device: {e}")
        rate = int(dev["defaultSampleRate"])
        channels = int(dev["maxInputChannels"])
        print(f"device: {dev['name']} ({rate} Hz, {channels} ch)", flush=True)
        stream = pa.open(format=pyaudio.paFloat32, channels=channels, rate=rate, input=True,
                         input_device_index=dev["index"], frames_per_buffer=FRAMES)
        try:
            yield rate, channels, lambda: stream.read(FRAMES, exception_on_overflow=False)
        finally:
            stream.stop_stream()
            stream.close()
    finally:
        pa.terminate()


@contextmanager
def open_monitor():
    """As open_wasapi, from the default sink's monitor."""
    rate, channels = 48000, 2
    command = ["parec", "--device=@DEFAULT_MONITOR@", "--format=float32le", f"--rate={rate}",
               f"--channels={channels}", "--latency-msec=50"]
    try:
        process = subprocess.Popen(command, stdout=subprocess.PIPE)
    except FileNotFoundError:
        sys.exit("parec not found (install pulseaudio-utils)")

    def read():
        data = process.stdout.read(FRAMES * channels * 4)
        if len(data) < FRAMES * channels * 4:
            sys.exit("parec stopped: no monitor of the default output")
        return data

    print(f"device: default output monitor ({rate} Hz, {channels} ch)", flush=True)
    try:
        yield rate, channels, read
    finally:
        process.terminate()
        process.wait()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", help="output WAV (float32)")
    ap.add_argument("--seconds", type=float, default=25.0)
    ap.add_argument("--countdown", type=float, default=5.0, help="seconds to wait before recording")
    args = ap.parse_args()

    chunks = []
    with (open_wasapi if sys.platform == "win32" else open_monitor)() as (rate, channels, read):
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
            data = np.frombuffer(read(), dtype=np.float32)
            if recording:
                chunks.append(data.reshape(-1, channels))
            peak = max(peak, float(np.abs(data).max()))
            if now - last >= 1.0:
                label = "rec" if recording else f"start in {args.countdown - elapsed:.0f}s"
                print(f"  {label}: peak {20 * np.log10(max(peak, 1e-6)):.1f} dBFS", flush=True)
                peak = 0.0
                last = now

    audio = np.concatenate(chunks)
    Path(args.out).parent.mkdir(parents=True, exist_ok=True)
    sf.write(args.out, audio, rate, subtype="FLOAT")
    print(f"wrote {args.out}: {len(audio) / rate:.1f} s")


if __name__ == "__main__":
    main()
