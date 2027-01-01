#!/usr/bin/env python
"""Compare a recording of the game's engine sound with our render of it.

Both files are summed to mono, resampled to a common rate and optionally trimmed
(`--ref-trim 2.5:22.5`, seconds). By default the comparison assumes both cover the
same scenario at the same pace (e.g. an idle-to-limiter sweep of the same length),
so equal time slices line up: it prints octave-band levels per slice for the
reference and ours, and the delta (ours - reference). Deltas after the level
match show where our spectrum is too weak (negative) or too strong (positive):
that is the EQ/gain the engine misses. A spectrogram PNG puts both side by side.

Free revving instead of a scripted sweep: `--track-rpm trace.csv` recovers the
recording's rpm from its engine orders (half orders 0.5..6 of a four-stroke,
continuity-constrained) and infers throttle (on while rpm rises or sits within
300 rpm of `--limiter-rpm`), then writes `time,rpm,throttle`.
`FoxProject audio-render <vehicle.json> --trace trace.csv` renders ours along it, and
`--trace trace.csv` here compares per 1000 rpm and throttle state instead of per
time slice. The inferred throttle is only a guess at the pedal.

Usage:
    compare_vehicle_audio.py reference.wav --track-rpm trace.csv [--limiter-rpm 9400]
    compare_vehicle_audio.py reference.wav ours.wav [--segments 8 | --trace trace.csv]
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
from scipy.ndimage import median_filter, uniform_filter1d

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


def track_rpm(samples, rate, lo_rpm, limiter_rpm, hop=0.05, max_jump=400.0, step=20.0):
    """(times, rpm, throttle) from the engine orders of a recording."""
    frequencies, times, power = signal.spectrogram(samples, rate, nperseg=8192, noverlap=8192 - int(hop * rate))
    log_power = np.log(power + 1e-14)
    log_power -= np.median(log_power, axis=1, keepdims=True)  # whiten: stationary hum and ambience
    rpms = np.arange(lo_rpm, limiter_rpm + 400.0, step)
    bin_width = frequencies[1] - frequencies[0]
    score = np.zeros((len(rpms), len(times)))
    for order in np.arange(0.5, 6.01, 0.5):
        bins = np.round(rpms / 60.0 * order / bin_width).astype(int)
        valid = bins < len(frequencies)
        score[valid] += log_power[bins[valid]]
    # Viterbi: best path whose rpm moves at most max_jump per hop.
    reach = int(max_jump / step)
    total = score[:, 0].copy()
    back = np.zeros(score.shape, dtype=int)
    for i in range(1, len(times)):
        padded = np.concatenate([np.full(reach, -np.inf), total, np.full(reach, -np.inf)])
        window = np.lib.stride_tricks.sliding_window_view(padded, 2 * reach + 1)
        back[:, i] = np.arange(len(rpms)) + window.argmax(axis=1) - reach
        total = window.max(axis=1) + score[:, i]
    path = np.zeros(len(times), dtype=int)
    path[-1] = int(total.argmax())
    for i in range(len(times) - 1, 0, -1):
        path[i - 1] = back[path[i], i]
    rpm = uniform_filter1d(median_filter(rpms[path], 5), 3)
    rising = np.gradient(rpm, times) > 300.0
    throttle = median_filter((rising | (rpm > limiter_rpm - 300.0)).astype(float), 5)
    return times, rpm, throttle


def compare_by_rpm(reference, ours, rate, offset, trace_path):
    trace = np.loadtxt(trace_path, delimiter=",", skiprows=1, ndmin=2)
    groups = {}
    half = int(0.05 * rate)
    for t, rpm, throttle in trace[:, :3]:
        centre = int(t * rate)
        if centre - half < 0 or centre + half > min(len(reference), len(ours)):
            continue
        key = (int(rpm // 1000) * 1000, "on " if throttle >= 0.5 else "off")
        groups.setdefault(key, []).append(slice(centre - half, centre + half))
    print("per rpm band: level = ours - reference (level matched); bands = ours - reference, dB")
    print("rpm    thr  frames  level " + "".join(f"{hz:>7}" for hz in BANDS))
    for key in sorted(groups):
        frames = groups[key]
        if len(frames) < 6:  # under 0.6 s: too little to trust
            continue
        ref = np.concatenate([reference[f] for f in frames])
        our = np.concatenate([ours[f] for f in frames])
        level = rms_db(our) + offset - rms_db(ref)
        row = [o + offset - r for o, r in zip(band_levels(our, rate), band_levels(ref, rate))]
        print(f"{key[0]:>5}  {key[1]}  {len(frames):>5}  {level:+5.1f} " + "".join(f"{d:+7.1f}" for d in row))

def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("reference", help="recording of the game")
    parser.add_argument("ours", nargs="?", help="render of our sound (FoxProject audio-render)")
    parser.add_argument("--segments", type=int, default=8, help="equal time slices to compare (default 8)")
    parser.add_argument("--trace", metavar="CSV", help="compare per rpm band along this time,rpm,throttle trace")
    parser.add_argument("--track-rpm", metavar="CSV", help="recover the reference's rpm and throttle into this CSV")
    parser.add_argument("--limiter-rpm", type=float, default=9400.0, help="top of the rpm search (default 9400)")
    parser.add_argument("--min-rpm", type=float, default=900.0, help="bottom of the rpm search (default 900)")
    parser.add_argument("--ref-trim", metavar="START:END", help="seconds of the reference to keep")
    parser.add_argument("--ours-trim", metavar="START:END", help="seconds of ours to keep")
    parser.add_argument("--rate", type=int, default=48000)
    parser.add_argument("--png", help="write a side-by-side spectrogram image")
    args = parser.parse_args()

    reference = load_mono(args.reference, args.rate, args.ref_trim)
    if args.track_rpm:
        times, rpm, throttle = track_rpm(reference, args.rate, args.min_rpm, args.limiter_rpm)
        Path(args.track_rpm).parent.mkdir(parents=True, exist_ok=True)
        np.savetxt(args.track_rpm, np.column_stack([times, rpm, throttle]), delimiter=",",
                   header="time,rpm,throttle", comments="", fmt="%.3f")
        print(f"wrote {args.track_rpm}: {len(times)} frames, rpm {rpm.min():.0f}..{rpm.max():.0f}, "
              f"throttle on {100 * throttle.mean():.0f}%")
    if not args.ours:
        return
    ours = load_mono(args.ours, args.rate, args.ours_trim)
    print(f"reference {len(reference) / args.rate:.1f} s, ours {len(ours) / args.rate:.1f} s"
          + ("  (durations differ: slices will not line up, trim or re-render)"
             if abs(len(reference) - len(ours)) > 0.05 * len(reference) else ""))

    offset = rms_db(reference) - rms_db(ours)
    print(f"overall rms: reference {rms_db(reference):.1f} dBFS, ours {rms_db(ours):.1f} dBFS; "
          f"level match offset {offset:+.1f} dB (ours + offset = reference)\n")

    if args.trace:
        compare_by_rpm(reference, ours, args.rate, offset, args.trace)
    else:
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
