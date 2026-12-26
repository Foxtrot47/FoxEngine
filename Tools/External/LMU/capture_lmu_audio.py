#!/usr/bin/env python
"""Capture synchronized Le Mans Ultimate loopback audio and shared-memory telemetry.

Usage:
    python Tools/External/LMU/capture_lmu_audio.py <out_dir> [--takes cockpit:90 outside:60] [--gap S] [--status]

Waits until the player presses the throttle in a standing car, then records each
take: the default Windows output device to <out_dir>/<take>.wav and the player's
car to <out_dir>/<take>.csv. A high beep starts a take, two low beeps end it;
--gap seconds between takes leave time to change the camera. Needs LMU's own
shared memory (LMU_Data) and PyAudioWPatch; mute everything else.

The CSV works as a `FoxProject audio-render --trace`. `throttle` is LMU's filtered
throttle; the columns past speed_kmh are the raw inputs of its sounds, per wheel
FL, FR, RL, RR.
"""

import argparse
import csv
import mmap
import struct
import time
import winsound
from pathlib import Path

import numpy as np
import pyaudiowpatch as pyaudio
import soundfile as sf

# Offsets of LMU's Support/SharedMemoryInterface headers (SharedMemoryObjectOut,
# TelemInfoV01, TelemWheelV01).
MAP_SIZE = 324824
TELEMETRY = 128464
CAR_STRIDE = 1888
WHEELS, WHEEL_STRIDE = 848, 260
FRAMES = 512
WHEEL_FIELDS = {"omega": 40, "patch_lat": 48, "patch_long": 56, "load": 104, "grip_fract": 112,
                "susp": 0, "brake_temp": 24}
WHEEL_NAMES = ("fl", "fr", "rl", "rr")
COLUMNS = ["time", "rpm", "throttle", "brake", "gear", "speed_kmh", "game_time", "pedal", "clutch", "clutch_rpm",
           "engine_torque", "abs", "tc", "pit_limiter"]
COLUMNS += [f"{field}_{wheel}" for wheel in WHEEL_NAMES for field in (*WHEEL_FIELDS, "terrain")]


class LmuTelemetry:
    def __init__(self):
        self._map = mmap.mmap(-1, MAP_SIZE, tagname="LMU_Data", access=mmap.ACCESS_READ)

    def read(self) -> dict | None:
        """The player's car, or None outside one."""
        _active, player, has_vehicle = self._map[TELEMETRY:TELEMETRY + 3]
        if not has_vehicle or player >= 104:
            return None
        start = TELEMETRY + 4 + player * CAR_STRIDE
        car = self._map[start:start + CAR_STRIDE]
        number = lambda at: struct.unpack_from("<d", car, at)[0]  # noqa: E731
        text = lambda at, size: car[at:at + size].split(b"\0")[0].decode("latin-1")  # noqa: E731
        velocity = struct.unpack_from("<3d", car, 184)
        row = {"vehicle": text(32, 64), "game_time": number(12), "rpm": number(356), "throttle": number(420),
               "brake": number(428), "gear": struct.unpack_from("<i", car, 352)[0],
               "speed_kmh": 3.6 * sum(v * v for v in velocity) ** 0.5, "pedal": number(388), "clutch": number(444),
               "clutch_rpm": number(380), "engine_torque": number(592),
               "abs": car[746], "tc": car[747], "pit_limiter": car[748]}
        for i, wheel in enumerate(WHEEL_NAMES):
            base = WHEELS + i * WHEEL_STRIDE
            for field, offset in WHEEL_FIELDS.items():
                row[f"{field}_{wheel}"] = number(base + offset)
            row[f"terrain_{wheel}"] = text(base + 160, 16)
        return row


def record_take(pa, telemetry: LmuTelemetry, name: str, seconds: float, out_dir: Path):
    device = pa.get_default_wasapi_loopback()
    rate, channels = int(device["defaultSampleRate"]), int(device["maxInputChannels"])
    winsound.Beep(1000, 200)
    time.sleep(0.4)
    stream = pa.open(format=pyaudio.paFloat32, channels=channels, rate=rate, input=True,
                     input_device_index=device["index"], frames_per_buffer=FRAMES)
    print(f"RECORDING {name} for {seconds:.0f} s ({device['name']}, {rate} Hz)", flush=True)
    chunks, rows, frames, peak, next_print = [], [], 0, 0.0, 5.0
    deadline = time.perf_counter() + seconds
    try:
        while time.perf_counter() < deadline:
            data = np.frombuffer(stream.read(FRAMES, exception_on_overflow=False), dtype=np.float32)
            chunks.append(data.reshape(-1, channels))
            frames += FRAMES
            car = telemetry.read()
            if car:
                rows.append({"time": f"{frames / rate:.4f}", **car})
            peak = max(peak, float(np.abs(data).max()))
            if frames / rate >= next_print and car:
                print(f"  {frames / rate:5.1f} s  peak {20 * np.log10(max(peak, 1e-6)):6.1f} dBFS  rpm {car['rpm']:5.0f}"
                      f"  gear {car['gear']}  {car['speed_kmh']:5.1f} km/h", flush=True)
                next_print, peak = next_print + 5.0, 0.0
    finally:
        stream.stop_stream()
        stream.close()
    winsound.Beep(500, 150)
    winsound.Beep(500, 150)
    out_dir.mkdir(parents=True, exist_ok=True)
    sf.write(out_dir / f"{name}.wav", np.concatenate(chunks), rate, subtype="FLOAT")
    with (out_dir / f"{name}.csv").open("w", newline="", encoding="utf-8") as f:
        writer = csv.DictWriter(f, COLUMNS, extrasaction="ignore")
        writer.writeheader()
        writer.writerows(rows)
    print(f"wrote {out_dir / name}.wav/.csv ({frames / rate:.1f} s, {len(rows)} rows)", flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out_dir", type=Path)
    ap.add_argument("--takes", nargs="+", default=["cockpit:90", "outside:60"], metavar="NAME:SECONDS")
    ap.add_argument("--gap", type=float, default=12.0, help="seconds between takes")
    ap.add_argument("--status", action="store_true", help="print the player's car once and exit")
    args = ap.parse_args()

    telemetry = LmuTelemetry()
    if args.status:
        print(telemetry.read())
        return
    print("waiting for the throttle in a standing car", flush=True)
    last_time = None
    while True:
        car = telemetry.read()
        if (car and last_time is not None and car["game_time"] != last_time and car["pedal"] > 0.1
                and car["speed_kmh"] < 5.0):
            break
        last_time = car["game_time"] if car else None
        time.sleep(0.1)
    print(f"car: {car['vehicle']}", flush=True)
    pa = pyaudio.PyAudio()
    try:
        for i, take in enumerate(args.takes):
            name, seconds = take.split(":")
            if i:
                print(f"next: {name} in {args.gap:.0f} s", flush=True)
                time.sleep(args.gap)
            record_take(pa, telemetry, name, float(seconds), args.out_dir)
    finally:
        pa.terminate()


if __name__ == "__main__":
    main()
