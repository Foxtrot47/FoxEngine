#!/usr/bin/env python
"""Compare an Assetto Corsa recording with the engine's render along the same telemetry.

Usage:
    FoxProject audio-render <vehicle.json> --trace <capture_dir>/ac_telemetry.csv
        --view cockpit|chase --out render.wav
    python Tools/External/AC/compare_ac_audio.py <capture_dir> render.wav [--out-dir DIR]

<capture_dir> holds ac_recording.wav and ac_telemetry.csv (capture_ac_audio.py).
Removes the loopback capture's lag, matches the overall level and prints, per
regime (idle, throttle state x 1000 rpm, up- and downshifts), the dominant
pitch of both and the octave-band deltas (Fox - AC). Writes report.txt and
compare.png (spectrograms over the telemetry) to --out-dir (default: beside
the render).
"""

import argparse
import csv
import math
import sys
from pathlib import Path

import numpy as np
import soundfile as sf
from PIL import Image, ImageDraw
from scipy import signal

REPO_ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO_ROOT / "Tools" / "External" / "LMU"))
from compare_vehicle_audio import BANDS, band_levels, load_mono, rms_db, spectrogram_image  # noqa: E402


def load_telemetry(csv_path: Path) -> dict[str, np.ndarray]:
    with csv_path.open("r", encoding="ascii") as f:
        rows = list(csv.DictReader(f))
    column = lambda name: np.array([float(row.get(name) or 0.0) for row in rows])  # noqa: E731
    return {"time": column("time"), "rpm": column("rpm"), "throttle": column("throttle"),
            "gear": column("gear").astype(int), "speed": column("speed_kmh") / 3.6}


def dominant_pitch_hz(samples: np.ndarray, rate: int) -> float:
    n = min(len(samples), 32768)
    power = np.abs(np.fft.rfft(samples[:n] * np.hanning(n))) ** 2
    freqs = np.fft.rfftfreq(n, 1.0 / rate)
    band = (freqs >= 60.0) & (freqs <= 6000.0)
    return float(freqs[band][np.argmax(power[band])])


def slices(audio, telem, rate, mask):
    """The audio of the telemetry rows where mask is set, joined."""
    times = telem["time"]
    parts = []
    for i in np.flatnonzero(mask):
        end = times[i + 1] if i + 1 < len(times) else times[i] + 0.02
        parts.append(audio[int(times[i] * rate):int(end * rate)])
    return np.concatenate(parts) if parts else np.zeros(0)


def shift_windows(audio, telem, rate, direction):
    """Windows around up (+1) or down (-1) shifts; gear 0 is the open clutch between two gears."""
    parts, last = [], 0
    for time, gear in zip(telem["time"], telem["gear"]):
        if gear <= 0:
            continue
        if last > 0 and (gear - last) * direction > 0:
            parts.append(audio[max(0, int((time - 0.05) * rate)):int((time + 0.35) * rate)])
        last = gear
    return np.concatenate(parts) if parts else np.zeros(0)


def lag_samples(reference, ours, rate) -> int:
    """How far the reference lags ours, from the envelopes (at most 0.3 s)."""
    hop = int(round(0.005 * rate))
    count = min(len(reference), len(ours)) // hop
    envelope = lambda x: np.sqrt((x[:count * hop].reshape(count, hop) ** 2).mean(axis=1))  # noqa: E731
    a, b = envelope(reference), envelope(ours)
    correlation = signal.correlate(a - a.mean(), b - b.mean(), mode="full")
    lags = np.arange(-count + 1, count)
    near = np.abs(lags) <= 60
    return int(lags[near][np.argmax(correlation[near])]) * hop


def save_png(reference, ours, telem, rate, path: Path):
    width, height, plot = 1280, 320, 140
    canvas = Image.new("RGB", (width, 2 * height + plot), (18, 18, 22))
    canvas.paste(spectrogram_image(reference, rate, width, height, "Assetto Corsa"), (0, 0))
    canvas.paste(spectrogram_image(ours, rate, width, height, "FoxEngine"), (0, height))
    draw = ImageDraw.Draw(canvas)
    draw.text((8, 2 * height + 4), "rpm (yellow, 0..14000)  throttle (cyan)", fill=(220, 220, 220))
    duration = max(float(telem["time"][-1]), 1e-3)
    for key, scale, colour in (("rpm", 14000.0, (255, 220, 60)), ("throttle", 1.0, (60, 220, 255))):
        points = [(int(t / duration * (width - 1)),
                   2 * height + plot - 8 - int(min(max(v / scale, 0.0), 1.0) * (plot - 28)))
                  for t, v in zip(telem["time"], telem[key])]
        draw.line(points, fill=colour, width=2)
    canvas.save(path)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("capture_dir", type=Path, help="directory containing ac_recording.wav and ac_telemetry.csv")
    ap.add_argument("render", type=Path, help="FoxProject audio-render output along that telemetry")
    ap.add_argument("--out-dir", type=Path, default=None)
    args = ap.parse_args()
    out_dir = args.out_dir or args.render.parent
    out_dir.mkdir(parents=True, exist_ok=True)

    telem = load_telemetry(args.capture_dir / "ac_telemetry.csv")
    rate = sf.info(args.capture_dir / "ac_recording.wav").samplerate
    reference = load_mono(args.capture_dir / "ac_recording.wav", rate, None)
    ours = load_mono(args.render, rate, None)
    lag = lag_samples(reference, ours, rate)
    reference, ours = (reference[lag:], ours) if lag >= 0 else (reference, ours[-lag:])
    count = min(len(reference), len(ours))
    reference, ours = reference[:count], ours[:count]
    offset = rms_db(reference) - rms_db(ours)
    matched = ours * 10.0 ** (offset / 20.0)

    lines = [f"rate {rate} Hz, {count / rate:.1f} s, capture lag {lag / rate * 1000:+.0f} ms",
             f"RMS: AC {rms_db(reference):.1f} dBFS, Fox {rms_db(ours):.1f} dBFS (level match {offset:+.1f} dB)", "",
             f"{'regime':17s}   dur  AC Hz Fox Hz  level  " + " ".join(f"{band:5d}" for band in BANDS)]

    def report(label, select):
        a, b = select(reference), select(matched)
        if min(len(a), len(b)) < 0.15 * rate:
            return
        deltas = " ".join(f"{o - r:+5.1f}" for r, o in zip(band_levels(a, rate), band_levels(b, rate)))
        lines.append(f"{label:17s} {len(a) / rate:5.1f} {dominant_pitch_hz(a, rate):6.0f} "
                     f"{dominant_pitch_hz(b, rate):6.0f}  {rms_db(b) - rms_db(a):+5.1f}  {deltas}")

    rpm, throttle = telem["rpm"], telem["throttle"]
    states = (("on", throttle >= 0.5), ("part", (throttle >= 0.15) & (throttle < 0.5)), ("off", throttle < 0.15))
    for name, state in states:
        for low in range(0, 14000, 1000):
            mask = state & (rpm >= low) & (rpm < low + 1000)
            report(f"{name} {low}-{low + 999}", lambda x, m=mask: slices(x, telem, rate, m))
    report("upshifts", lambda x: shift_windows(x, telem, rate, +1))
    report("downshifts", lambda x: shift_windows(x, telem, rate, -1))

    text = "\n".join(lines) + "\n"
    (out_dir / "report.txt").write_text(text, encoding="utf-8")
    save_png(reference, matched, telem, rate, out_dir / "compare.png")
    print(text)


if __name__ == "__main__":
    main()
