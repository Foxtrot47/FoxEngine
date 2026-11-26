#!/usr/bin/env python
"""Compare a recording of the game's engine sound with our render of it.

Both files are summed to mono, resampled to a common rate and optionally trimmed
(`--ref-trim 2.5:22.5`, seconds). The comparison assumes both cover the same
scenario at the same pace (e.g. an idle-to-limiter sweep of the same length), so
equal time slices line up: it prints octave-band levels per slice for the
reference and ours, and the delta (ours - reference). Deltas after the level
match show where our spectrum is too weak (negative) or too strong (positive):
that is the EQ/gain the engine misses. A spectrogram PNG puts both side by side.

Usage:
    compare_vehicle_audio.py reference.wav ours.wav [--segments 8]
        [--ref-trim A:B] [--ours-trim A:B] [--png build/audio/compare.png]

Levels are dBFS RMS. The level match offsets ours so the overall RMS equals the
reference's (the game applies its own mastering, so absolute level differs).
"""

import argparse
import math
import sys
from fractions import Fraction
from pathlib import Path

import numpy as np
import soundfile as sf
from PIL import Image, ImageDraw
from scipy import signal

BANDS = [63, 125, 250, 500, 1000, 2000, 4000, 8000, 16000]  # octave centres, Hz
SPECTROGRAM_MAX_HZ = 12000.0


def load_mono(path, rate, trim):
    data, source_rate = sf.read(path, dtype="float64", always_2d=True)
    mono = data.mean(axis=1)
    if source_rate != rate:
        ratio = Fraction(rate, source_rate).limit_denominator(1000)
        mono = signal.resample_poly(mono, ratio.numerator, ratio.denominator)
    if trim:
        start, end = (float(p) for p in trim.split(":"))
        mono = mono[int(start * rate):int(end * rate)]
    if len(mono) < rate:
        raise SystemExit(f"{path}: less than a second of audio after trimming")
    return mono


def band_levels(samples, rate):
    """Octave-band RMS in dBFS from one power spectrum."""
    spectrum = np.abs(np.fft.rfft(samples * np.hanning(len(samples)))) ** 2
    frequencies = np.fft.rfftfreq(len(samples), 1.0 / rate)
    # Window power gain 0.375, one-sided spectrum: mean square = sum / (N^2 * 0.375) * 2.
    scale = 2.0 / (len(samples) ** 2 * 0.375)
    levels = []
    for centre in BANDS:
        lo, hi = centre / math.sqrt(2.0), centre * math.sqrt(2.0)
        power = spectrum[(frequencies >= lo) & (frequencies < hi)].sum() * scale
        levels.append(10.0 * math.log10(max(power, 1e-14)))
    return levels


def rms_db(samples):
    return 10.0 * math.log10(max(float((samples ** 2).mean()), 1e-14))


def spectrogram_image(samples, rate, width, height, label):
    frequencies, times, power = signal.spectrogram(samples, rate, nperseg=4096, noverlap=3072)
    keep = frequencies <= SPECTROGRAM_MAX_HZ
    db = 10.0 * np.log10(power[keep] + 1e-14)
    db = np.clip((db - (db.max() - 80.0)) / 80.0, 0.0, 1.0)[::-1]  # low frequencies at the bottom
    ramp = np.array([[0, 0, 20], [60, 20, 120], [200, 50, 90], [255, 170, 40], [255, 255, 200]], dtype=float)
    position = db * (len(ramp) - 1)
    low = np.floor(position).astype(int).clip(0, len(ramp) - 2)
    frac = (position - low)[..., None]
    rgb = (ramp[low] * (1.0 - frac) + ramp[low + 1] * frac).astype(np.uint8)
    image = Image.fromarray(rgb).resize((width, height), Image.BILINEAR)
    draw = ImageDraw.Draw(image)
    draw.text((6, 4), label, fill=(255, 255, 255))
    for hz in (500, 1000, 2000, 4000, 8000):
        y = int(height * (1.0 - hz / SPECTROGRAM_MAX_HZ))
        draw.line([(0, y), (12, y)], fill=(255, 255, 255))
        draw.text((14, y - 5), f"{hz}", fill=(255, 255, 255))
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("reference", help="recording of the game")
    parser.add_argument("ours", help="render of our sound (render_vehicle_audio.py)")
    parser.add_argument("--segments", type=int, default=8, help="equal time slices to compare (default 8)")
    parser.add_argument("--ref-trim", metavar="START:END", help="seconds of the reference to keep")
    parser.add_argument("--ours-trim", metavar="START:END", help="seconds of ours to keep")
    parser.add_argument("--rate", type=int, default=48000)
    parser.add_argument("--png", help="write a side-by-side spectrogram image")
    args = parser.parse_args()

    reference = load_mono(args.reference, args.rate, args.ref_trim)
    ours = load_mono(args.ours, args.rate, args.ours_trim)
    print(f"reference {len(reference) / args.rate:.1f} s, ours {len(ours) / args.rate:.1f} s"
          + ("  (durations differ: slices will not line up, trim or re-render)"
             if abs(len(reference) - len(ours)) > 0.05 * len(reference) else ""))

    offset = rms_db(reference) - rms_db(ours)
    print(f"overall rms: reference {rms_db(reference):.1f} dBFS, ours {rms_db(ours):.1f} dBFS; "
          f"level match offset {offset:+.1f} dB (ours + offset = reference)\n")

    header = "slice  " + "".join(f"{hz:>7}" for hz in BANDS) + "   (Hz octave bands)"
    deltas = []
    print("delta = ours (level matched) - reference, dB; negative = we are too weak in that band")
    print(header)
    for s in range(args.segments):
        ref_slice = reference[s * len(reference) // args.segments:(s + 1) * len(reference) // args.segments]
        our_slice = ours[s * len(ours) // args.segments:(s + 1) * len(ours) // args.segments]
        ref_levels = band_levels(ref_slice, args.rate)
        our_levels = [v + offset for v in band_levels(our_slice, args.rate)]
        row = [o - r for o, r in zip(our_levels, ref_levels)]
        deltas.append(row)
        print(f"{s + 1:>4}   " + "".join(f"{d:+7.1f}" for d in row))
        print(f"  ref  " + "".join(f"{v:7.1f}" for v in ref_levels))
    mean = np.mean(deltas, axis=0)
    print("\nmean   " + "".join(f"{d:+7.1f}" for d in mean))
    print("\nsuggested correction (dB to add to ours per octave band, level matched):")
    print("  " + ", ".join(f"{hz} Hz: {-d:+.1f}" for hz, d in zip(BANDS, mean)))

    if args.png:
        width, height = 900, 360
        sheet = Image.new("RGB", (width, height * 2 + 4), (0, 0, 0))
        sheet.paste(spectrogram_image(reference, args.rate, width, height, "reference (game)"), (0, 0))
        sheet.paste(spectrogram_image(ours, args.rate, width, height, "ours"), (0, height + 4))
        Path(args.png).parent.mkdir(parents=True, exist_ok=True)
        sheet.save(args.png)
        print(f"\nwrote {args.png}")


if __name__ == "__main__":
    sys.exit(main())
