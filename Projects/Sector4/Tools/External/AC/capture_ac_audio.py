#!/usr/bin/env python
"""Capture synchronized Assetto Corsa WASAPI loopback audio and live shared-memory telemetry.

Usage:
    python Tools/External/AC/capture_ac_audio.py <out_dir> [--seconds 30] [--countdown 5]

While Assetto Corsa is running (drive/rev/shift in cockpit or chase camera),
records the default Windows output device via WASAPI loopback to
<out_dir>/ac_recording.wav and samples AC's live shared memory
(`Local\\acpmf_physics`) to <out_dir>/ac_telemetry.csv:
    time,rpm,throttle,brake,gear,speed_kmh

The first three columns (`time,rpm,throttle`) are directly compatible with
`FoxProject audio-render --trace` and Tools/External/AC/compare_ac_audio.py.
Press Ctrl+C to stop early and save what was recorded.
"""

import argparse
import csv
import mmap
import struct
import sys
import time
import winsound
from pathlib import Path

import numpy as np
import pyaudiowpatch as pyaudio
import soundfile as sf


class AcTelemetryReader:
    """Reads Assetto Corsa's Local\\acpmf_physics shared memory (non-blocking)."""

    # SPageFilePhysics header (stable across all AC & CSP versions):
    #   0: int32 packetId
    #   4: float gas (0..1)
    #   8: float brake (0..1)
    #  12: float fuel
    #  16: int32 gear (0=R, 1=N, 2=1st, ...)
    #  20: int32 rpms
    #  24: float steerAngle
    #  28: float speedKmh
    HEADER_FMT = "<ifffiiff"
    HEADER_SIZE = struct.calcsize(HEADER_FMT)

    def __init__(self):
        self._shm = None
        self.connected = False
        self._try_connect()

    def _try_connect(self):
        try:
            self._shm = mmap.mmap(-1, self.HEADER_SIZE, tagname="Local\\acpmf_physics",
                                  access=mmap.ACCESS_READ)
            self.connected = True
        except OSError:
            self._shm = None
            self.connected = False

    def read(self):
        """Return (rpm, throttle, brake, gear, speed_kmh) or None if AC is not active."""
        if self._shm is None:
            self._try_connect()
            if self._shm is None:
                return None
        try:
            self._shm.seek(0)
            pkt, gas, brake, _fuel, raw_gear, rpms, _steer, speed_kmh = struct.unpack(
                self.HEADER_FMT, self._shm.read(self.HEADER_SIZE)
            )
            if pkt == 0 and rpms == 0 and speed_kmh == 0.0:
                return None
            # AC gear: 0=R -> -1, 1=N -> 0, 2=1st -> 1, ...
            return float(rpms), float(gas), float(brake), int(raw_gear - 1), float(speed_kmh)
        except OSError:
            return None

    def close(self):
        if self._shm is not None:
            self._shm.close()
            self._shm = None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out_dir", type=Path, help="output directory for ac_recording.wav and ac_telemetry.csv")
    ap.add_argument("--seconds", type=float, default=30.0, help="capture duration in seconds")
    ap.add_argument("--countdown", type=float, default=5.0, help="seconds to wait before recording")
    args = ap.parse_args()

    pa = pyaudio.PyAudio()
    try:
        dev = pa.get_default_wasapi_loopback()
    except OSError as e:
        sys.exit(f"no WASAPI loopback device: {e}")
    rate = int(dev["defaultSampleRate"])
    channels = int(dev["maxInputChannels"])
    print(f"audio device: {dev['name']} ({rate} Hz, {channels} ch)", flush=True)

    telem = AcTelemetryReader()
    print(f"AC shared memory: {'connected' if telem.connected else 'waiting for Assetto Corsa...'}", flush=True)

    chunks = []
    rows = []
    stream = pa.open(format=pyaudio.paFloat32, channels=channels, rate=rate, input=True,
                     input_device_index=dev["index"], frames_per_buffer=1024)
    try:
        t0 = time.perf_counter()
        recording = False
        last = t0
        peak = 0.0
        frames_recorded = 0
        last_sample = (0.0, 0.0, 0.0, 0, 0.0)
        while True:
            now = time.perf_counter()
            elapsed = now - t0
            if not recording and elapsed >= args.countdown:
                winsound.Beep(1000, 180)
                time.sleep(0.22)
                # Drain any loopback frames that captured the cue beep
                while stream.get_read_available() >= 1024:
                    stream.read(1024, exception_on_overflow=False)
                recording = True
                chunks.clear()
                rows.clear()
                frames_recorded = 0
                t0 = time.perf_counter()
                last = t0
                print("RECORDING (Ctrl+C to stop early)", flush=True)
            if recording and elapsed >= args.seconds:
                break

            buf = stream.read(1024, exception_on_overflow=False)
            data = np.frombuffer(buf, dtype=np.float32)
            sample = telem.read()
            if sample is not None:
                last_sample = sample

            if recording:
                # Timestamp aligned to exact audio frame clock (avoids drift)
                t_audio = frames_recorded / float(rate)
                rpm, thr, brk, gear, spd = last_sample
                rows.append((t_audio, rpm, thr, brk, gear, spd))
                chunks.append(data.reshape(-1, channels))
                frames_recorded += len(data) // channels

            peak = max(peak, float(np.abs(data).max()))
            if now - last >= 1.0:
                rpm, thr, _brk, gear, spd = last_sample
                db = 20.0 * np.log10(max(peak, 1e-6))
                if recording:
                    print(f"  rec {elapsed:4.1f}s: peak {db:5.1f} dBFS | rpm={rpm:6.0f} thr={thr:4.2f} gear={gear:+d} {spd:5.1f} km/h", flush=True)
                else:
                    print(f"  start in {args.countdown - elapsed:3.0f}s: peak {db:5.1f} dBFS | rpm={rpm:6.0f} gear={gear:+d}", flush=True)
                peak = 0.0
                last = now
    except KeyboardInterrupt:
        print("\nStopped early by user.", flush=True)
    finally:
        stream.stop_stream()
        stream.close()
        pa.terminate()
        telem.close()
        winsound.Beep(600, 120)
        winsound.Beep(440, 180)

    if not chunks:
        sys.exit("No audio recorded.")

    args.out_dir.mkdir(parents=True, exist_ok=True)
    wav_path = args.out_dir / "ac_recording.wav"
    csv_path = args.out_dir / "ac_telemetry.csv"

    audio = np.concatenate(chunks)
    sf.write(wav_path, audio, rate, subtype="FLOAT")
    with csv_path.open("w", newline="", encoding="ascii") as f:
        w = csv.writer(f)
        w.writerow(["time", "rpm", "throttle", "brake", "gear", "speed_kmh"])
        for t, rpm, thr, brk, gear, spd in rows:
            w.writerow([f"{t:.4f}", f"{rpm:.1f}", f"{thr:.4f}", f"{brk:.4f}", gear, f"{spd:.2f}"])

    print(f"wrote {wav_path} ({len(audio) / rate:.1f} s) and {csv_path} ({len(rows)} samples)")


if __name__ == "__main__":
    main()
