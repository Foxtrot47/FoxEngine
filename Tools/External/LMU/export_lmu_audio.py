"""Export a Le Mans Ultimate car's engine recordings as FoxEngine vehicle audio.

Usage:
    python Tools/External/LMU/export_lmu_audio.py <raw_dir> --snd <file-snd.json>
        --out <vehicle dir> [--shared <dir>...]

<raw_dir> holds files extracted from the car's .mas archives: the rFactor 2
sound-engine document (`<car>-snd.json`) and the WAV samples it names; each
`--shared` directory holds samples of the game's shared sound archives (the
outside shift sound is in the encrypted `Core/Sounds/Default.mas`), searched
after <raw_dir>. Writes <out>/Audio/audio.json (FoxVehicleSound 2) plus each
referenced sample under <out>/Audio/ with the basename and extension it has on
disk, and prints a per-bank summary.

The document's top-level `events` lists one entry per bank (`inside`, `outside`),
each a tree of sound events. Only seven named events per bank are exported:
`engine`, `ignition` (the cockpit's constant ignition hum, written with the
engine loops), `transmission` and `skid` (the tire loops, written as `tires`;
every loop below each), `starting`, `shiftUp` and `shiftDown` (every burst
below each). A leaf inherits the volume and pitch
factors of all its ancestors from the named event down; positions add up;
direction and cone come from the nearest ancestor that sets one. Curves are
sorted by knot and keyed `engineRPM` -> rpm, `filteredThrottle`/`throttle` ->
throttle, `velocity` -> speed (m/s), `transmissionRPM` -> transmissionRpm
(gearbox output shaft), `transmissionTorque` -> transmissionTorque (N·m,
negative on the overrun), `slipSpeed<wheel>` -> slipSpeed (tread slide speed,
m/s), `availForce<wheel>` -> availForce (the tire's peak force at its load, N)
and `ABS` -> abs; any other key is an error. The `skid` event's per-wheel
templates and `crossfade` nodes (`position: wheelFL`, ..., `wheelAvg`) become
a `wheel` index on each loop (0 FL, 1 FR, 2 RL, 3 RR; none = the fastest-sliding wheel's speed, the mean force);
only a crossfade's `road` branch is exported, as the engine has no surface types. Event `template` nodes are
expanded into one copy of their `event` per `replace` value, with `find`
substituted in strings. A `multibank` keyed by `gear` (the GT3 R's straight-cut
gear whine: one loop per gear) gives each child the gear its name spells (`R`
-> -1, `N` -> 0, digits); any other bank key is an error. In one-shot events a
`random` node plays one of its children: it becomes a choice whose options are
its bursts, with one silent outcome per option without a sample (LMU leaves
most pump-sound options empty to play the pump on some shifts only); every
other leaf is a choice of its own, and all choices of an event play together.

Choices:
    - `refDistance` is only written when LMU sets it; the engine picks its own
      default otherwise.
    - Effects and filters (reverb, lowpass, ...), wind, road and every other
      event are not exported.
    - rF2 vehicle space maps to engine space as (-x, y, -z); a loop's
      `loopSample` becomes `loopStart` in frames. `direction` is a
      yaw/pitch/roll triple and only yaw is kept (unit vector, 0 deg = engine
      +Z) because the source samples are mono; the lateral sign of that mapping
      is unverified. `cone` is copied verbatim.
    - Samples are resolved case-insensitively, with or without the `.wav`
      extension (one LMU entry omits it). A missing sample is dropped with a
      warning (inside a `random`, kept as a silent outcome); stale WAVs in
      <out>/Audio are deleted.
"""

import argparse
import json
import math
import re
import shutil
import wave
from pathlib import Path

# Output bank order, and the LMU event name -> output array / expected leaf kind.
BANKS = ("outside", "inside")
EXPORTED_EVENTS = (
    ("engine", "engine", "loop"),
    ("ignition", "engine", "loop"),
    ("transmission", "transmission", "loop"),
    ("skid", "tires", "loop"),
    ("starting", "starter", "burst"),
    ("shiftUp", "shiftUp", "burst"),
    ("shiftDown", "shiftDown", "burst"),
)
CURVE_KEYS = {"engineRPM": "rpm", "filteredThrottle": "throttle", "throttle": "throttle",
              "velocity": "speed", "transmissionRPM": "transmissionRpm",
              "transmissionTorque": "transmissionTorque", "ABS": "abs"}
# Tire loops are driven per wheel (`slipSpeedFL`, `availForceRR`, ... or `...Avg` for the mean of the four).
WHEEL_CURVE_KEYS = {"slipSpeed": "slipSpeed", "availForce": "availForce"}
WHEELS = {"FL": 0, "FR": 1, "RL": 2, "RR": 3, "Avg": None}


# --------------------------------------------------------------------------- document

def is_comment_key(key):
    lower = key.lower()
    return lower.endswith("comment") or lower.endswith("#")


def strip_comments(value):
    """LMU writes authoring comments as keys with a `comment` suffix and legacy
    keys ending in `#`; both would confuse a format reader, so drop them."""
    if isinstance(value, dict):
        return {key: strip_comments(item) for key, item in value.items() if not is_comment_key(key)}
    if isinstance(value, list):
        return [strip_comments(item) for item in value]
    return value


def read_events(path):
    try:
        document = json.loads(path.read_text(encoding="utf-8-sig"))
    except (OSError, json.JSONDecodeError) as error:
        raise SystemExit(f"{path}: {error}")
    if not isinstance(document, list) and isinstance(document.get("events"), list):
        return strip_comments(document["events"])
    raise SystemExit(f"{path}: missing top-level 'events' list")


# --------------------------------------------------------------------------- curves

def number(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool)


def factor(value, path):
    if number(value):
        return value
    if isinstance(value, dict) and "key" in value and "value" in value:
        key = value["key"]
        wheel_key = re.fullmatch(r"(slipSpeed|availForce)(FL|FR|RL|RR|Avg)", key)
        if wheel_key:
            key = wheel_key.group(1)
            out_key = WHEEL_CURVE_KEYS[key]
        elif key in CURVE_KEYS:
            out_key = CURVE_KEYS[key]
        else:
            raise SystemExit(f"{path}: unsupported curve key '{key}'")
        return {"key": out_key, "points": sorted(value["value"], key=lambda point: point[0])}
    raise SystemExit(f"{path}: unsupported volume/pitch value {value!r}")


def vector(value, path, label):
    if (not isinstance(value, list) or len(value) != 3
            or any(not number(component) for component in value)):
        raise SystemExit(f"{path}: unsupported {label} {value!r}")
    return [float(component) for component in value]


# --------------------------------------------------------------------------- geometry

def engine_position(position):
    x, y, z = position
    return [-x if x else 0.0, y, -z if z else 0.0]


def engine_direction(direction):
    yaw = math.radians(direction[0])
    x = round(math.sin(yaw), 6)
    z = round(math.cos(yaw), 6)
    return [0.0 if x == 0 else x, 0.0, 0.0 if z == 0 else z]


# --------------------------------------------------------------------------- flattening

class Bank:
    def __init__(self, name, body):
        self.name = name
        self.body = body
        self.records = {output: [] for _, output, _kind in EXPORTED_EVENTS}
        self.warnings = []

    def warn(self, message):
        self.warnings.append(message)
        print(f"{self.name}: warning: {message}")


def substitute(value, find, replacement):
    """Recursively replace `find` in string values; keys are left untouched."""
    if isinstance(value, str):
        return value.replace(find, replacement)
    if isinstance(value, dict):
        return {key: substitute(item, find, replacement) for key, item in value.items()}
    if isinstance(value, list):
        return [substitute(item, find, replacement) for item in value]
    return value


def expand_template(node, path):
    find = node.get("find")
    replacements = node.get("replace")
    event = node.get("event")
    if not isinstance(find, str) or not isinstance(replacements, list) or not isinstance(event, dict):
        raise SystemExit(f"{path}: template needs find/replace/event")
    copies = []
    for replacement in replacements:
        copies.append((str(replacement), substitute(event, find, str(replacement))))
    return copies


def gear_of(name, path):
    if name == "R":
        return -1
    if name == "N":
        return 0
    if isinstance(name, str) and name.isdigit():
        return int(name)
    raise SystemExit(f"{path}: gear multibank entry needs a gear name (R, N or a number), got {name!r}")


def flatten(node, node_type, path, state, bank, output, expected):
    volume, pitch, position, direction, cone, gear, group, wheel = state
    if node_type == "crossfade":
        # A terrain crossfade (`terrainXX` bank key) picks the loops of the surface under a wheel; the
        # engine has one surface, so only the `road` branch is exported, bound to the crossfade's wheel.
        wheel_name = str(node.get("position", ""))
        if not wheel_name.startswith("wheel") or wheel_name[5:] not in WHEELS:
            raise SystemExit(f"{path}: unsupported crossfade position {node.get('position')!r}")
        road = [child for child in node.get("events", [])
                if len(child) == 1 and next(iter(child.values())).get("name") == "road"]
        for child in node.get("events", []):
            name = next(iter(child.values())).get("name")
            if name != "road":
                bank.warn(f"{path}/{name}: terrain loops are not exported (one surface)")
        if len(road) != 1:
            raise SystemExit(f"{path}: crossfade needs exactly one 'road' branch")
        (child_type, child_body) = next(iter(road[0].items()))
        flatten(child_body, child_type, f"{path}/road",
                (volume, pitch, position, direction, cone, gear, group, WHEELS[wheel_name[5:]]),
                bank, output, expected)
        return
    if "volume" in node:
        volume = volume + [factor(node["volume"], path)]
    if "pitch" in node:
        pitch = pitch + [factor(node["pitch"], path)]
    if "position" in node:
        offset = vector(node["position"], path, "position")
        position = [a + b for a, b in zip(position, offset)]
    if "direction" in node:
        direction = vector(node["direction"], path, "direction")
    if "cone" in node:
        cone = node["cone"]

    if node_type == "random":
        if group is not None:
            raise SystemExit(f"{path}: nested random events are not supported")
        if expected == "loop":
            raise SystemExit(f"{path}: random events are not supported among loops")
        group = path
        for child in node.get("events", []):
            if next(iter(child), None) not in ("burst", "template"):
                raise SystemExit(f"{path}: random event options must be bursts, got {sorted(child)}")

    if node_type == "template":
        for replacement, copy in expand_template(node, path):
            if len(copy) != 1:
                raise SystemExit(f"{path}: template event must hold one event type, "
                                 f"got {sorted(copy)}")
            (copy_type, copy_body) = next(iter(copy.items()))
            flatten(copy_body, copy_type, f"{path}[{replacement}]",
                    (volume, pitch, position, direction, cone, gear, group, wheel),
                    bank, output, expected)
        return

    children = node.get("events")
    if isinstance(children, list) and children:
        if node_type == "multibank" and node.get("bankKey") != "gear":
            raise SystemExit(f"{path}: unsupported multibank key {node.get('bankKey')!r}")
        for child in children:
            if len(child) != 1:
                raise SystemExit(f"{path}: expected a single event type, got {sorted(child)}")
            (child_type, child_body) = next(iter(child.items()))
            child_path = f"{path}/{child_body.get('name') or child_type}"
            child_gear = gear_of(child_body.get("name"), child_path) if node_type == "multibank" else gear
            flatten(child_body, child_type, child_path,
                    (volume, pitch, position, direction, cone, child_gear, group, wheel),
                    bank, output, expected)
        return

    if node_type not in ("loop", "burst"):
        if "sample" in node:
            raise SystemExit(f"{path}: unsupported event type '{node_type}'")
        return
    if node_type != expected:
        raise SystemExit(f"{path}: expected a {expected} event, got {node_type}")
    sample = node.get("sample")
    if sample is not None and not isinstance(sample, str):
        raise SystemExit(f"{path}: unsupported sample {sample!r}")
    if not sample or sample.endswith(("\\", "/")):
        if group is not None:  # a deliberately silent option of a random event
            bank.records[output].append({"path": path, "sample": None, "group": group})
        return

    loop_start = node.get("loopSample", 0)
    if not number(loop_start):
        raise SystemExit(f"{path}: unsupported loopSample {loop_start!r}")
    bank.records[output].append({
        "path": path,
        "sample": sample,
        "loopStart": int(loop_start) if node_type == "loop" else None,
        "position": engine_position(position),
        "direction": engine_direction(direction) if direction is not None else None,
        "cone": cone,
        "volume": volume,
        "pitch": pitch,
        "gear": gear,
        "wheel": wheel,
        "group": group,
    })


def collect(bank):
    for item in bank.body.get("events", []):
        if len(item) != 1:
            raise SystemExit(f"{bank.name}: expected a single event type, got {sorted(item)}")
        (node_type, body) = next(iter(item.items()))
        name = body.get("name")
        for event_name, output, expected in EXPORTED_EVENTS:
            if name != event_name:
                continue
            flatten(body, node_type, f"{bank.name}/{event_name}",
                    ([], [], [0.0, 0.0, 0.0], None, None, None, None, None),
                    bank, output, expected)


# --------------------------------------------------------------------------- samples

def wav_frames(path, cache):
    if path in cache:
        return cache[path]
    try:
        with wave.open(str(path), "rb") as stream:
            channels = stream.getnchannels()
            width = stream.getsampwidth()
            frames = stream.getnframes()
    except (wave.Error, EOFError) as error:
        raise SystemExit(f"{path.name}: not a readable PCM WAV ({error})")
    if width != 2 or channels not in (1, 2):
        raise SystemExit(f"{path.name}: expected PCM 16-bit mono or stereo, "
                         f"got {width * 8}-bit {channels}-channel")
    cache[path] = frames
    return frames


def resolve_sample(sample, files):
    basename = sample.replace("\\", "/").rsplit("/", 1)[-1]
    if not basename:
        return None
    return files.get(basename.lower()) or files.get((basename + ".wav").lower())


def clip_entry(record, source, frames, output_name, loop_gains):
    if record["loopStart"] is not None and not 0 <= record["loopStart"] < frames:
        raise SystemExit(f"{record['path']}: loopStart {record['loopStart']} is outside "
                         f"{source.name} ({frames} frames)")
    entry = {"sample": source.name}
    if record["loopStart"] is not None:
        entry["loopStart"] = record["loopStart"]
    entry["position"] = record["position"]
    if record["direction"] is not None:
        entry["direction"] = record["direction"]
    if record["cone"] is not None:
        entry["cone"] = record["cone"]
    entry["volume"] = record["volume"]
    if output_name in ("engine", "tires") and source.name.lower() in loop_gains:
        entry["volume"] = entry["volume"] + [loop_gains[source.name.lower()]]
    entry["pitch"] = record["pitch"]
    if record["gear"] is not None:
        entry["gear"] = record["gear"]
    if record["wheel"] is not None:
        entry["wheel"] = record["wheel"]
    return entry


def bank_json(bank, files, wav_cache, loop_gains):
    """Loops become a flat list; each one-shot event a list of choices, one per
    `random` (or per leaf outside one): its options, plus a silent outcome for
    every option without a sample."""
    payload = {"volume": bank.body.get("volume", 1)}
    if "refDistance" in bank.body:
        payload["refDistance"] = bank.body["refDistance"]
    for output_name, kind in dict.fromkeys((output, kind) for _lmu, output, kind in EXPORTED_EVENTS):
        entries = []
        choices = {}
        for record in bank.records[output_name]:
            choice = choices.setdefault(record["group"] or record["path"], {"options": [], "silent": 0})
            source = resolve_sample(record["sample"], files) if record["sample"] is not None else None
            if source is None:
                if record["sample"] is not None:
                    bank.warn(f"{record['path']}: sample '{record['sample']}' not found"
                              + (" (kept as a silent option)" if record["group"] else ""))
                choice["silent"] += 1
                continue
            entry = clip_entry(record, source, wav_frames(source, wav_cache), output_name, loop_gains)
            choice["options"].append(entry)
            entries.append((source, entry))
        if kind == "loop":
            payload[output_name] = [entry for _source, entry in entries]
        else:
            payload[output_name] = []
            for key, choice in choices.items():
                if not choice["options"]:
                    bank.warn(f"{key}: no sample found, event part dropped")
                    continue
                payload[output_name].append(choice if choice["silent"] else {"options": choice["options"]})
        bank.records[output_name] = entries
    return payload


# --------------------------------------------------------------------------- output

def copy_samples(banks, audio_dir):
    copied = {}
    referenced = set()
    present = {path.name.lower(): path for path in audio_dir.iterdir() if path.is_file()}
    for bank in banks:
        bank.sources = set()
        for entries in bank.records.values():
            for source, _entry in entries:
                referenced.add(source.name.lower())
                bank.sources.add(source)
                if source in copied:
                    continue
                existing = present.get(source.name.lower())
                if existing is not None and existing.name != source.name:
                    existing.unlink()
                destination = audio_dir / source.name
                shutil.copyfile(source, destination)
                present[source.name.lower()] = destination
                copied[source] = source.stat().st_size
    for keyword, path in present.items():
        if keyword not in referenced and path.suffix.lower() == ".wav" and path.exists():
            path.unlink()
    return copied


def print_summary(bank, copied):
    bytes_copied = sum(copied[source] for source in bank.sources)
    print(f"{bank.name}: {len(bank.records['engine'])} loops, "
          f"transmission {len(bank.records['transmission'])}, "
          f"tires {len(bank.records['tires'])}, "
          f"starter {len(bank.records['starter'])}, "
          f"shiftUp {len(bank.records['shiftUp'])}, "
          f"shiftDown {len(bank.records['shiftDown'])}, "
          f"{bytes_copied / (1024 * 1024):.1f} MB copied, "
          f"{len(bank.warnings)} warnings")


def parse_loop_gains(specs):
    """{bank: {sample (lowercase): linear gain}} from BANK:SAMPLE:DB arguments."""
    gains = {name: {} for name in BANKS}
    for spec in specs:
        parts = spec.rsplit(":", 1)
        bank, _, sample = parts[0].partition(":")
        if len(parts) != 2 or bank not in BANKS or not sample:
            raise SystemExit(f"--loop-gain {spec!r}: expected BANK:SAMPLE:DB with BANK one of {', '.join(BANKS)}")
        gains[bank][sample.lower()] = round(10.0 ** (float(parts[1]) / 20.0), 4)
    return gains


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("raw_dir", type=Path, help="directory of files extracted from the car's .mas")
    parser.add_argument("--snd", required=True, help="the car's <car>-snd.json file name inside raw_dir")
    parser.add_argument("--out", type=Path, required=True, help="vehicle directory to write Audio/ into")
    parser.add_argument("--loop-gain", action="append", default=[], metavar="BANK:SAMPLE:DB",
                        help="extra constant volume factor (dB) on every engine loop of BANK playing SAMPLE, "
                             "a correction measured against a game recording (repeatable)")
    parser.add_argument("--shared", action="append", type=Path, default=[], metavar="DIR",
                        help="directory of decrypted samples from a shared sound archive (repeatable)")
    args = parser.parse_args()
    loop_gains = parse_loop_gains(args.loop_gain)

    raw_dir = args.raw_dir
    snd_path = raw_dir / args.snd
    if not snd_path.is_file():
        raise SystemExit(f"{snd_path}: not found")
    if not raw_dir.is_dir():
        raise SystemExit(f"{raw_dir}: not a directory")

    files = {}
    for directory in reversed([raw_dir] + args.shared):
        if not directory.is_dir():
            raise SystemExit(f"{directory}: not a directory")
        files.update({path.name.lower(): path for path in directory.iterdir() if path.is_file()})
    audio_dir = args.out / "Audio"
    audio_dir.mkdir(parents=True, exist_ok=True)

    events = read_events(snd_path)
    banks = []
    for entry in events:
        if not isinstance(entry, dict) or "bank" not in entry:
            continue
        body = entry["bank"]
        banks.append(Bank(body.get("name", ""), body))

    available = {bank.name for bank in banks}
    for name in BANKS:
        if name not in available:
            raise SystemExit(f"{snd_path}: missing '{name}' bank")
    ordered = {name: next(bank for bank in banks if bank.name == name) for name in BANKS}

    wav_cache = {}
    for name in BANKS:
        collect(ordered[name])
    payloads = {name: bank_json(ordered[name], files, wav_cache, loop_gains[name]) for name in BANKS}
    for name in BANKS:
        used = {entry["sample"].lower() for output in ("engine", "tires")
                for _source, entry in ordered[name].records[output]}
        for sample in loop_gains[name]:
            if sample not in used:
                raise SystemExit(f"--loop-gain: bank '{name}' has no engine or tire loop playing '{sample}'")
    copied = copy_samples([ordered[name] for name in BANKS], audio_dir)

    document = {
        "format": "FoxVehicleSound",
        "version": 2,
        "source": snd_path.name,
        "banks": payloads,
    }
    output = audio_dir / "audio.json"
    with output.open("w", encoding="utf-8", newline="\n") as stream:
        stream.write(json.dumps(document, indent=2) + "\n")
    print(f"wrote {output}")

    print()
    for name in BANKS:
        print_summary(ordered[name], copied)
    total = sum(copied.values())
    print(f"total: {len(copied)} samples, {total / (1024 * 1024):.1f} MB")


if __name__ == "__main__":
    main()
