"""Convert an Assetto Corsa car's FMOD sound bank to a FoxSound.

Usage:
    python Tools/External/AC/import_ac_audio.py <car_dir> --out <vehicle_dir>

Banks hold nested events, effects and inputs that only the car's own script
drives, so nothing is translated: bank_player.py plays the events offline and
this records them.
  - engine_int, engine_ext: loops at steps of engine speed, off and on throttle.
    The loops crossfade over rpm and follow it in pitch; the throttle curves are
    fitted to the bank's levels in between. Inside is recorded in stereo at the
    driver's ear, outside in mono with the bank's inverse distance falloff.
  - gear_int, gear_ext, bodywork: every variant they pick from, as bursts.
Inputs a car script would set stay at their defaults. Tyres, surfaces, wind and
brakes come from the "environment" that vehicle.json names. The car's other
events (turbo, limiter, backfire, transmission, ...) are listed, not converted.

Writes <out>/Audio/sound.json and its recordings; vehicle.json (written before,
its limiter bounds the rpm steps) gets "audio": { "sound", "environment" }.
Needs numpy and what bank_player.py needs.
"""

import argparse
import json
import re
import sys
import wave
from pathlib import Path

import numpy as np

from ac_assets import load_car_data
from bank_player import RATE, BankPlayer
from export_ac_physics import parse_ini

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "LMU"))
from export_lmu_audio import write_sound  # noqa: E402

ENVIRONMENT = "Assets/Audio/Environment/formula.json"
CONVERTED = {"engine_int", "engine_ext", "gear_int", "gear_ext", "bodywork"}
ENVIRONMENT_EVENTS = {"skid_int", "skid_ext", "wheel", "wind"}

RPM_STEP = 1.08
FADE_SHARE = 0.4       # of the way between two loops
LOOP_SECONDS = 2.0
SEAM = 4096            # frames blended where a loop closes
SETTLE_SECONDS = 0.3
THROTTLES = [0.0, 0.125, 0.25, 0.375, 0.5, 0.625, 0.75, 0.875, 1.0]
THROTTLE_PROBES = 5    # engine speeds the throttle curves are fitted at
PEAK = 0.8             # of full scale, in the written files
EAR = (0.0, 0.0, -0.5) # the engine from the driver's ear, as the game places a rear engine
OUTSIDE_GAIN = 1.5     # the game's boost of the engine for cameras that follow the car,
TRACKSIDE_GAIN = 2.5 * np.sqrt(2.0)  # and for those that do not, which see its stereo recording side-on
RATTLE_INPUT = 1.0
ONE_SHOT_TAKES = 12


def rms(x):
    return float(np.sqrt(np.mean(x ** 2)))


def close_loop(take):
    """Cuts a take where it best repeats its beginning and blends the seam."""
    mono = take.mean(axis=1)
    head = mono[:SEAM]
    shortest = int(LOOP_SECONDS * RATE)
    span = len(mono) - shortest - SEAM
    # Normalised correlation of the start with every candidate end.
    size = 1 << (span + 2 * SEAM).bit_length()
    window = mono[shortest:shortest + span + SEAM]
    products = np.fft.irfft(np.fft.rfft(window, size) * np.conj(np.fft.rfft(head, size)), size)[:span]
    energy = np.cumsum(np.concatenate([[0.0], window ** 2]))
    norms = np.sqrt((energy[SEAM:SEAM + span] - energy[:span]) * np.sum(head ** 2)) + 1e-12
    best = int(np.argmax(products / norms))
    likeness = float(np.clip(products[best] / norms[best], 0.0, 1.0))
    length = shortest + best
    u = ((np.arange(SEAM) + 0.5) / SEAM)[:, None]
    # Constant power for two signals that are this alike.
    blend = (take[length:length + SEAM] * (1.0 - u) + take[:SEAM] * u) / np.sqrt(1.0 - 2.0 * u * (1.0 - u) * (1.0 - likeness))
    return np.concatenate([blend, take[SEAM:length]])


def rpm_steps(low, high):
    count = max(1, int(np.ceil(np.log(high / low) / np.log(RPM_STEP))))
    return [round(low * (high / low) ** (i / count)) for i in range(count + 1)]


def rpm_curve(steps, i, gain):
    """Constant power crossfades with the neighbours, around the middle between two steps."""
    keys = []
    for other, rising in ((i - 1, True), (i + 1, False)):
        if not 0 <= other < len(steps):
            continue
        a, b = sorted((steps[i], steps[other]))
        middle, half = 0.5 * (a + b), 0.5 * FADE_SHARE * (b - a)
        for u in (0.0, 0.25, 0.5, 0.75, 1.0):
            level = np.sin(0.5 * np.pi * u) if rising else np.cos(0.5 * np.pi * u)
            keys.append([round(float(middle - half + 2.0 * half * u), 1), round(float(level) * gain, 5)])
    return {"input": "engineRpm", "curve": keys or [[0, gain]]}


class Recorder:
    def __init__(self, player, prefix, audio_dir):
        self.player, self.prefix, self.audio_dir = player, prefix, audio_dir
        self.files = []

    def write(self, name, samples):
        """Writes a WAV at PEAK and returns the gain that restores its level."""
        peak = max(float(np.abs(samples).max()), 1e-6)
        data = np.round(samples * (PEAK / peak * 32767.0)).astype(np.int16)
        with wave.open(str(self.audio_dir / name), "wb") as f:
            f.setnchannels(data.shape[1])
            f.setsampwidth(2)
            f.setframerate(RATE)
            f.writeframes(data.tobytes())
        self.files.append(name)
        return peak / PEAK


def to_mono(take):
    """Mono that is as loud as the take once panned: FMOD gives each side of a centred source 1/sqrt(2)."""
    mono = take.mean(axis=1, keepdims=True)
    level = rms(mono)
    return mono * (rms(take) * np.sqrt(2.0) / level if level > 0.0 else 0.0)


def request_engine(recorder, event, steps, near):
    render = lambda rpm, throttle, seconds: recorder.player.render(  # noqa: E731
        recorder.prefix + event, {"rpms": rpm, "throttle": throttle}, seconds, SETTLE_SECONDS, near)
    seconds = LOOP_SECONDS * 1.15 + SEAM / RATE
    loops = {throttle: [render(rpm, throttle, seconds) for rpm in steps] for throttle in (0.0, 1.0)}
    probes = [steps[round(i * (len(steps) - 1) / (THROTTLE_PROBES - 1))] for i in range(THROTTLE_PROBES)]
    levels = [[render(rpm, throttle, 1.0) for rpm in probes] for throttle in THROTTLES]
    return loops, levels


def throttle_curves(levels):
    """Gains of the off and on throttle loops that give the measured level at each throttle."""
    power = np.array(levels) ** 2 + 1e-14
    off, on = [], []
    for row in power:
        a = np.stack([power[0] / row, power[-1] / row], axis=1)
        gains = np.linalg.lstsq(a, np.ones(len(row)), rcond=None)[0]
        if gains.min() < 0.0:  # one of them alone
            single = [max(float(a[:, i] @ np.ones(len(row)) / (a[:, i] @ a[:, i])), 0.0) for i in (0, 1)]
            errors = [np.sum((a[:, i] * single[i] - 1.0) ** 2) for i in (0, 1)]
            gains = np.array([single[0], 0.0]) if errors[0] < errors[1] else np.array([0.0, single[1]])
        off.append(float(np.sqrt(gains[0])))
        on.append(float(np.sqrt(gains[1])))
    off[0], on[0], off[-1], on[-1] = 1.0, 0.0, 0.0, 1.0
    return [{"input": "throttlePedal", "curve": [[t, round(g, 4)] for t, g in zip(THROTTLES, gains)]}
            for gains in (off, on)]


def build_engine(recorder, takes, request, steps, side):
    loops, probes = request
    curves = throttle_curves([[rms(takes[i]) for i in row] for row in probes])
    layers = []
    for (throttle, indices), curve, label in zip(loops.items(), curves, ("off", "on")):
        nodes = []
        for i, index in enumerate(indices):
            take = takes[index] if side == "in" else to_mono(takes[index])
            name = f"engine_{side}_{label}_{steps[i]:05d}.wav"
            loop = close_loop(take)
            node = {"type": "loop", "sample": name, "volume": rpm_curve(steps, i, recorder.write(name, loop)),
                    "pitch": {"input": "engineRpm", "curve": [[0, 0], [steps[i] * 4, 4]]}}
            if side == "in":
                node["stereo"] = True
            node["randomStart"] = len(loop)
            nodes.append(node)
        layers.append({"type": "multi", "name": label, "volume": curve, "events": nodes})
    return {"type": "multi", "name": "engine", "events": layers}


def one_shots(recorder, takes, indices, name, stereo):
    """The distinct sounds among the takes, as bursts to pick from."""
    kept = []
    for index in indices:
        take = takes[index]
        loud = np.flatnonzero(np.abs(take).max(axis=1) > 1e-4)
        if not len(loud):
            continue
        take = take[:loud[-1] + 1]
        if any(len(k) == len(take) and np.abs(k - take).max() < 1e-3 for k in kept):
            continue
        kept.append(take)
    nodes = []
    for i, take in enumerate(kept):
        file = f"{name}_{i + 1}.wav"
        node = {"type": "burst", "sample": file, "doNotRestart": True}
        node["volume"] = round(recorder.write(file, take if stereo else to_mono(take)), 5)
        if stereo:
            node["stereo"] = True
        nodes.append(node)
    return nodes


def outside_placement(layout, position):
    """The game puts a front engine at the front axle and a rear one half a metre ahead of the rear axle."""
    wheels = layout["wheels"]
    axle = lambda a, b: [0.5 * (p + q) for p, q in zip(wheels[a]["center"], wheels[b]["center"])]  # noqa: E731
    if position == "front":
        return axle("fl", "fr")
    x, y, z = axle("rl", "rr") if position == "rear" else (0.0, 0.0, 0.0)
    return [round(v, 4) for v in (x, y, z + 0.5 if position == "rear" else z)]


def measure_falloff(takes, indices, distances):
    """refDistance of an inverse distance model, from levels far behind it."""
    levels = [rms(takes[i]) for i in indices]
    return levels[-1] / levels[0] * distances[-1]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("car_dir", type=Path, help="Assetto Corsa car directory")
    ap.add_argument("--out", type=Path, required=True, help="FoxEngine vehicle directory")
    args = ap.parse_args()

    car_dir, car = args.car_dir.resolve(), args.car_dir.resolve().name
    definition = args.out / "vehicle.json"
    vehicle = json.loads(definition.read_text(encoding="utf-8"))
    layout = json.loads((args.out / "layout.json").read_text(encoding="utf-8"))
    common = car_dir.parents[1] / "sfx"
    # Kunos' own cars list their event ids in AC's shared file only.
    guids = car_dir / "sfx/GUIDs.txt" if (car_dir / "sfx/GUIDs.txt").is_file() else common / "GUIDs.txt"
    # The shared bank holds the mixer the car's events play through.
    player = BankPlayer([common / "common.bank", car_dir / "sfx" / f"{car}.bank"], guids)
    prefix = f"event:/cars/{car}/"
    events = {name[len(prefix):] for name in player.guids if name.startswith(prefix) and player.description(name)}
    if not {"engine_int", "engine_ext"} <= events:
        raise SystemExit(f"{car}: the bank has no engine_int and engine_ext events")

    audio_dir = args.out / "Audio"
    audio_dir.mkdir(parents=True, exist_ok=True)
    for stale in audio_dir.iterdir():
        stale.unlink()
    recorder = Recorder(player, prefix, audio_dir)
    engine = vehicle["engine"]
    steps = rpm_steps(0.6 * engine["idleRpm"], 1.05 * engine["limiterRpm"])
    near = (0.0, 0.0, 1.0)
    inside = request_engine(recorder, "engine_int", steps, EAR)
    outside = request_engine(recorder, "engine_ext", steps, near)
    distances = (1.0, 40.0)
    falloff = [player.render(prefix + "engine_ext", {"rpms": 0.6 * engine["limiterRpm"], "throttle": 1.0}, 1.0,
                             SETTLE_SECONDS, (0.0, 0.0, d)) for d in distances]
    shots = {}
    for event, node_name, parameters in (("gear_int", "shiftUp", {"state": 1.0}), ("gear_int", "shiftDown", {"state": 0.0}),
                                         ("gear_ext", "shiftUp", {"state": 1.0}), ("gear_ext", "shiftDown", {"state": 0.0}),
                                         ("bodywork", "bodyRattle", {"susp_travel_speed": RATTLE_INPUT})):
        if event in events:
            length = 8.0 if event == "bodywork" else 2.0
            shots[event, node_name] = [player.render(prefix + event, parameters, length,
                                                     position=near if event == "gear_ext" else EAR)
                                       for _ in range(ONE_SHOT_TAKES)]
    takes = player.close()

    sound = {"format": "FoxSound", "version": 1,
             "inside": {"events": [build_engine(recorder, takes, inside, steps, "in")]},
             "outside": {"events": []}}
    position = parse_ini(load_car_data(car_dir).get("sounds.ini", b"").decode("latin-1")).get("ENGINE", {}).get("POSITION", "")
    placed = {"position": outside_placement(layout, position.strip().lower()),
              "refDistance": round(measure_falloff(takes, falloff, distances), 3), "gainLimit": 1.0,
              # Far from the car the bank's own falloff times the trackside gain.
              "rolloff": round(OUTSIDE_GAIN / TRACKSIDE_GAIN, 4), "volume": OUTSIDE_GAIN}
    exterior = build_engine(recorder, takes, outside, steps, "out")
    sound["outside"]["events"].append({"type": "multi", "name": "engine", **placed, "events": exterior["events"]})
    for (event, name), indices in shots.items():
        external = event == "gear_ext"
        nodes = one_shots(recorder, takes, indices, re.sub(r"(?<!^)(?=[A-Z])", "_", name).lower() + ("_out" if external else "_in"),
                          not external)
        if nodes:
            side = sound["outside" if external else "inside"]["events"]
            side.append({"type": "random", "name": name, **(placed if external else {}), "events": nodes})
    write_sound(audio_dir / "sound.json", sound)

    vehicle["audio"] = {"sound": "Audio/sound.json",
                        "environment": vehicle.get("audio", {}).get("environment", ENVIRONMENT)}
    definition.write_text(json.dumps(vehicle, indent=2), encoding="ascii")
    size = sum((audio_dir / name).stat().st_size for name in recorder.files) / (1024 * 1024)
    print(f"wrote {audio_dir / 'sound.json'}: {len(recorder.files)} recordings, {size:.1f} MB, "
          f"engine heard in full up to {placed['refDistance']} m")
    skipped = sorted(events - CONVERTED - ENVIRONMENT_EVENTS)
    if skipped:
        print("not converted:", ", ".join(skipped))


if __name__ == "__main__":
    main()
