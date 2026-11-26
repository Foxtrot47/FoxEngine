#!/usr/bin/env python
"""Render a FoxVehicleSound definition offline, for comparison with a recording.

Mixes one bank of an `Audio/audio.json` (written by export_lmu_audio.py) the way
Engine/src/Audio/VehicleSound.cpp does, for a scripted rpm/throttle sweep, and
writes a mono WAV: every engine loop runs all the time (so loops stay in phase),
each at the volume and pitch its curves give for the current rpm, throttle and
speed, with the 80 ms throttle filter. Loops start at frame 0 and wrap to their
`loopStart`.

Spatial model (same as VehicleSound/AudioDevice): the inside bank is head-locked
(gain 1, `--listener` ignored); the outside bank has gain 1 up to the bank's
`refDistance`, 1/d beyond, and the emitter cone blending from full volume inside
the inner angle to the outer gain outside the outer angle. The listener is a
fixed point in vehicle space (`--listener x,y,z`, +Z forward, default 5 m ahead
of the origin at 0.5 m); `--no-spatial` ignores distance and cone. Not modelled:
panning, Doppler, the one-shots (starter and shifts), effects or filters.

Examples:
    render_vehicle_audio.py Projects/Showcase/Assets/Vehicles/Porsche911GT3R/Audio/audio.json \\
        --bank outside --segment 1000:9400:20 --out build/audio/porsche_out_sweep.wav
    render_vehicle_audio.py <audio.json> --bank inside --segment 1000:1000:5 \\
        --segment 1000:9400:20 --mix-table 1000:9000:1000
"""

import argparse
import json
import math
import sys
from pathlib import Path

import numpy as np
import soundfile as sf

BLOCK_SECONDS = 0.01
THROTTLE_FILTER_SECONDS = 0.08  # VehicleSound.cpp k_throttleFilterSeconds
DEFAULT_REF_DISTANCE = 5.0  # VehicleSoundBank::k_defaultRefDistance


# --------------------------------------------------------------------------- curves

def eval_curve(points, x):
    """VehicleSound.cpp EvaluateSoundCurve."""
    if not points:
        return 1.0
    if x <= points[0][0]:
        return points[0][1]
    if x >= points[-1][0]:
        return points[-1][1]
    i = 1
    while x >= points[i][0]:
        i += 1
    ax, ay, _ = points[i - 1]
    bx, by, shape = points[i]
    t = (x - ax) / (bx - ax)
    exponent = 4.0 ** -max(-1.0, min(1.0, shape))
    h = t ** exponent if by >= ay else 1.0 - (1.0 - t) ** exponent
    return ay + (by - ay) * h


def eval_factors(factors, inputs):
    value = 1.0
    for factor in factors:
        if isinstance(factor, dict):
            value *= eval_curve(factor["points"], inputs[factor["key"]])
        else:
            value *= factor
    return value


# --------------------------------------------------------------------------- spatial

def spatial_gain(clip, listener, ref_distance):
    position = np.array(clip.get("position", [0.0, 0.0, 0.0]), dtype=float)
    offset = np.array(listener, dtype=float) - position
    distance = float(np.linalg.norm(offset))
    gain = 1.0 if distance <= ref_distance else ref_distance / distance
    cone = clip.get("cone")
    if cone and distance > 1e-6:
        inner, outer, outer_gain = cone
        forward = np.array(clip.get("direction", [0.0, 0.0, 1.0]), dtype=float)
        forward /= max(np.linalg.norm(forward), 1e-9)
        angle = math.degrees(math.acos(max(-1.0, min(1.0, float(forward @ offset) / distance))))
        half_inner, half_outer = inner / 2.0, max(outer, inner) / 2.0
        if angle >= half_outer:
            gain *= outer_gain
        elif angle > half_inner:
            gain *= 1.0 + (outer_gain - 1.0) * (angle - half_inner) / (half_outer - half_inner)
    return gain


# --------------------------------------------------------------------------- voices

class Voice:
    def __init__(self, clip, base_dir):
        self.clip = clip
        samples, self.rate = sf.read(str(base_dir / clip["sample"]), dtype="float32", always_2d=True)
        self.samples = samples.mean(axis=1)
        self.loop_start = clip.get("loopStart", 0)
        if self.loop_start >= len(self.samples):
            raise SystemExit(f"{clip['sample']}: loopStart {self.loop_start} is past the last frame")
        self.position = 0.0
        self.volume = 0.0

    def render(self, count, step, volume):
        """`count` output samples at `step` source frames each, volume ramped from the last block."""
        n = len(self.samples)
        loop = n - self.loop_start
        ramp = np.linspace(self.volume, volume, count, endpoint=False, dtype=np.float32) \
            if (self.volume != volume) else None
        silent = self.volume == 0.0 and volume == 0.0
        out = None
        if not silent and step > 0.0:
            index = self.position + step * np.arange(count)
            index = np.where(index >= n, self.loop_start + (index - self.loop_start) % loop, index)
            lo = np.minimum(index.astype(np.int64), n - 1)
            hi = np.where(lo + 1 >= n, self.loop_start, lo + 1)
            frac = (index - np.floor(index)).astype(np.float32)
            out = self.samples[lo] * (1.0 - frac) + self.samples[hi] * frac
            out *= ramp if ramp is not None else volume
        position = self.position + step * count
        if position >= n:
            position = self.loop_start + (position - self.loop_start) % loop
        self.position = position
        self.volume = volume
        return out


# --------------------------------------------------------------------------- scenario

def parse_segment(text):
    parts = text.split(":")
    if not 3 <= len(parts) <= 4:
        raise SystemExit(f"--segment {text!r}: expected START_RPM:END_RPM:SECONDS[:THROTTLE]")
    start, end, seconds = (float(p) for p in parts[:3])
    throttle = float(parts[3]) if len(parts) == 4 else 1.0
    if seconds <= 0:
        raise SystemExit(f"--segment {text!r}: SECONDS must be positive")
    return start, end, seconds, throttle


def frame_inputs(segments, speed):
    """Yield (rpm, throttle, speed) per block for the whole scenario."""
    for start, end, seconds, throttle in segments:
        blocks = max(1, round(seconds / BLOCK_SECONDS))
        for b in range(blocks):
            yield start + (end - start) * (b + 0.5) / blocks, throttle, speed


def trace_inputs(path, speed):
    """Yield (rpm, throttle, speed) per block from a `time,rpm,throttle` CSV (header row), linearly interpolated."""
    data = np.loadtxt(path, delimiter=",", skiprows=1, ndmin=2)
    if data.shape[1] < 3 or len(data) < 2:
        raise SystemExit(f"--trace {path}: expected a header and time,rpm,throttle rows")
    times, rpms, throttles = data[:, 0], data[:, 1], data[:, 2]
    for b in range(int(times[-1] / BLOCK_SECONDS)):
        t = (b + 0.5) * BLOCK_SECONDS
        yield float(np.interp(t, times, rpms)), float(np.interp(t, times, throttles)), speed


def print_mix_table(clips, bank, spec, throttle, speed):
    lo, hi, step = (float(p) for p in spec.split(":"))
    print(f"mix table: {bank['name']} bank volume {bank['volume']}, throttle {throttle}, speed {speed}")
    rpm = lo
    while rpm <= hi + 1e-6:
        inputs = {"rpm": rpm, "throttle": throttle, "speed": speed}
        audible = [(bank["volume"] * eval_factors(c.get("volume", []), inputs), c["sample"]) for c in clips]
        audible = sorted((a for a in audible if a[0] > 0.005), reverse=True)
        print(f"  {rpm:6.0f} rpm: " + (", ".join(f"{v:.2f} {name}" for v, name in audible) or "(silent)"))
        rpm += step


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("sound", help="a vehicle's Audio/audio.json")
    parser.add_argument("--bank", choices=("outside", "inside"), default="outside")
    parser.add_argument("--segment", action="append", default=[], metavar="START:END:SECONDS[:THROTTLE]",
                        help="rpm ramp (repeatable, played in order); default 1000:9400:20")
    parser.add_argument("--trace", metavar="CSV",
                        help="time,rpm,throttle CSV to follow instead of --segment "
                             "(compare_vehicle_audio.py --track-rpm writes one from a recording)")
    parser.add_argument("--speed", type=float, default=0.0, help="m/s for `speed` curves (default 0)")
    parser.add_argument("--listener", default="0,0.5,5", help="x,y,z in vehicle space (default 0,0.5,5)")
    parser.add_argument("--no-spatial", action="store_true", help="skip distance and cone gain")
    parser.add_argument("--gain-db", type=float, default=0.0)
    parser.add_argument("--rate", type=int, default=48000)
    parser.add_argument("--out", help="output WAV (mono, 16-bit)")
    parser.add_argument("--mix-table", metavar="LO:HI:STEP",
                        help="print the audible clips and their volumes at these rpm (full throttle unless --table-throttle)")
    parser.add_argument("--table-throttle", type=float, default=1.0)
    args = parser.parse_args()

    path = Path(args.sound)
    document = json.loads(path.read_text())
    bank = dict(document["banks"][args.bank], name=args.bank)
    bank.setdefault("volume", 1.0)
    clips = bank.get("engine", [])
    if not clips:
        raise SystemExit(f"{path}: bank {args.bank!r} has no engine loops")
    if args.mix_table:
        print_mix_table(clips, bank, args.mix_table, args.table_throttle, args.speed)
    if not args.out:
        return

    segments = [parse_segment(s) for s in args.segment] or [(1000.0, 9400.0, 20.0, 1.0)]
    inputs_per_block = trace_inputs(args.trace, args.speed) if args.trace else frame_inputs(segments, args.speed)
    listener = [float(v) for v in args.listener.split(",")]
    if len(listener) != 3:
        raise SystemExit("--listener expects x,y,z")
    ref_distance = bank.get("refDistance", DEFAULT_REF_DISTANCE)
    voices = [Voice(c, path.parent) for c in clips]
    head_locked = args.bank == "inside"  # VehicleSound plays the onboard bank from the listener's head
    gains = [1.0 if args.no_spatial or head_locked else spatial_gain(c, listener, ref_distance) for c in clips]
    master = bank["volume"] * 10.0 ** (args.gain_db / 20.0)

    block = round(BLOCK_SECONDS * args.rate)
    filtered = None
    chunks = []
    k = 1.0 - math.exp(-BLOCK_SECONDS / THROTTLE_FILTER_SECONDS)
    for rpm, throttle, speed in inputs_per_block:
        filtered = throttle if filtered is None else filtered + (throttle - filtered) * k
        inputs = {"rpm": rpm, "throttle": filtered, "speed": speed}
        mixed = np.zeros(block, dtype=np.float32)
        for voice, gain in zip(voices, gains):
            clip = voice.clip
            volume = eval_factors(clip.get("volume", []), inputs) * gain
            pitch = eval_factors(clip.get("pitch", []), inputs)
            out = voice.render(block, pitch * voice.rate / args.rate, volume)
            if out is not None:
                mixed += out
        chunks.append(mixed * master)

    audio = np.concatenate(chunks)
    peak = float(np.abs(audio).max())
    rms = float(np.sqrt((audio.astype(np.float64) ** 2).mean()))
    db = lambda v: 20.0 * math.log10(max(v, 1e-9))
    print(f"{args.bank}: {len(audio) / args.rate:.1f} s, peak {db(peak):.1f} dBFS, rms {db(rms):.1f} dBFS"
          + ("  (CLIPS: lower --gain-db)" if peak > 1.0 else ""))
    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    sf.write(str(out_path), np.clip(audio, -1.0, 1.0), args.rate, subtype="PCM_16")
    print(f"wrote {out_path}")


if __name__ == "__main__":
    sys.exit(main())
