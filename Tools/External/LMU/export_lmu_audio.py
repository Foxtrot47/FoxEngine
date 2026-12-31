"""Convert a Le Mans Ultimate car's sound tree to a FoxSound and copy its samples into a vehicle directory.

Usage:
    python Tools/External/LMU/export_lmu_audio.py <raw_dir> --snd <file-snd.json>
        --out <vehicle dir> [--shared <dir>...]

<raw_dir> holds files extracted from the car's .mas archives: the rFactor 2
sound-engine document (`<car>-snd.json`) and the WAV samples it names; each
`--shared` directory holds samples of the game's shared sound archives (the
outside shift sound is in the encrypted `Core/Sounds/Default.mas`), searched
after <raw_dir>. Writes <out>/Audio/sound.json and the samples beside it;
vehicle.json names it: "audio": { "sound": "Audio/sound.json" }.

The formulas are the ones decompiled from the game's exe. What changes:
  - templates expand, comments go, misspelled keys do what they do in the game;
  - vehicle space turns from +X left, +Z rearward to +X right, +Z forward;
  - OpenAL's distance model gets the values LMU hands it (refDistance x 3,
    rolloff x 45, defaults 1 and 0.01);
  - events and inputs the engine does not simulate go: rain, wipers, ...; the
    hybrid motor, pit limiter, water and dirt count as 0, brake temperature as
    1 (cold). Rerun this once the engine has one of them.
A `sample` LMU leaves empty or that is not found becomes silence.
"""

import argparse
import json
import math
import shutil
from pathlib import Path

UNSUPPORTED_EVENTS = {"rain", "wiper", "collision", "scraping", "seat", "mirror", "limiterToggle", "shiftPrevented"}
INPUTS = {
    "engineRPM": "engineRpm", "filteredThrottle": "throttleSmoothed", "throttle": "throttle",
    "transmissionRPM": "transmissionRpm", "transmissionTorque": "transmissionTorque", "velocity": "speed",
    "brake": "brake", "ABS": "abs", "tractionControlCut": "tractionControlCut", "suspensionMax": "maxSuspensionSpeed",
}
WHEEL_INPUTS = {"wheelRPM_": "wheelRpm", "slipSpeed": "slideSpeed", "availForce": "gripForce",
                "suspVel": "suspensionSpeed"}
NOT_SIMULATED = {"pitLimiterCut": 0.0, "MGU_RPM": 0.0, "MGUTorque": 0.0}
WHEEL_NOT_SIMULATED = {"brakeTemp": 1.0, "waterDepth": 0.0, "dirt": 0.0}
WHEELS = ("FL", "FR", "RL", "RR", "Avg")
TYPES = {"multi": "multi", "random": "random", "multibank": "switch", "crossfade": "crossfade", "loop": "loop",
         "burst": "burst"}
REVERB_KEYS = {
    "Density": "density", "Diffusion": "diffusion", "Gain": "gain", "GainHF": "gainHf", "GainLF": "gainLf",
    "DecayTime": "decayTime", "DecayHFRatio": "decayHfRatio", "ReflectionsGain": "reflectionsGain",
    "ReflectionsDelay": "reflectionsDelay", "LateReverbGain": "lateReverbGain", "LateReverbDelay": "lateReverbDelay",
    "HFReference": "hfReference", "LFReference": "lfReference",
}
REF_DISTANCE_SCALE, ROLLOFF_SCALE = 3.0, 45.0


def substitute(value, find, replacement):
    if isinstance(value, str):
        return value.replace(find, replacement)
    if isinstance(value, dict):
        return {key: substitute(item, find, replacement) for key, item in value.items()}
    if isinstance(value, list):
        return [substitute(item, find, replacement) for item in value]
    return value


def expand_templates(events):
    """Templates name their samples by pattern, so each copy needs its own entry."""
    out = []
    for event in events:
        (kind, body), = event.items()
        if kind == "template":
            for replacement in body["replace"]:
                out += expand_templates([substitute(body["event"], body["find"], str(replacement))])
            continue
        if "events" in body:
            body["events"] = expand_templates(body["events"])
        out.append(event)
    return out


class Samples:
    def __init__(self, files):
        self.files = files
        self.used = {}
        self.missing = set()

    def resolve(self, sample):
        name = sample.replace("\\", "/").rsplit("/", 1)[-1]
        if not name:
            return ""
        # One LMU entry omits the extension.
        source = self.files.get(name.lower()) or self.files.get(name.lower() + ".wav")
        if source is None and name.lower().startswith("lmp_"):
            # Default.mas holds each LMP_* sample byte-identical to its GT3_* one,
            # and only the GT3 set gets decrypted.
            source = self.files.get("gt3_" + name.lower()[4:])
        if source is None:
            self.missing.add(name)
            return ""
        self.used[source.name.lower()] = source
        return source.name


def evaluate_curve(keys, x):
    """The engine's SoundTree::EvaluateCurve."""
    if not keys:
        return 1.0
    i = sum(1 for key in keys if x >= key[0])
    if i in (0, len(keys)):
        return keys[min(i, len(keys) - 1)][1]
    (ax, ay, _), (bx, by, shape) = keys[i - 1], keys[i]
    dy = by - ay
    s = -shape if dy < 0.0 else shape
    t = (x - ax) / (bx - ax)
    if s:
        t = (math.sqrt((s - 1.0) ** 2 * 0.25 + s * t) + (s - 1.0) * 0.5) / s
    return (2.0 * t * (1.0 - t) * (s + 1.0) * 0.5 + t * t) * dy + ay


def wheel_input(name, table):
    for prefix, value in table.items():
        if name.startswith(prefix) and name[len(prefix):] in WHEELS:
            return value, name[len(prefix):]
    return None


class Converter:
    def __init__(self, document, samples):
        self.samples = samples
        self.filters = {name: {"gain": f.get("Gain", 1.0), "gainHf": f.get("GainHF", 1.0)}
                        for name, f in document.get("filters", {}).items()}
        # The "ambient" effect is a reference into the game's own data.
        self.reverbs = {name: {REVERB_KEYS[key]: value for key, value in e.items() if key in REVERB_KEYS}
                        for name, e in document.get("effects", {}).items() if e.get("type") == "reverb"}

    def factor(self, value):
        """A number, or an input with its curve."""
        if isinstance(value, (int, float)):
            return value
        # The prototypes misspell some skid curves' "value"; a curve without keys changes nothing.
        keys = sorted(([*point, 0][:3] for point in value.get("value", [])), key=lambda key: key[0])
        name = value["key"]
        fixed = NOT_SIMULATED.get(name)
        if fixed is None and (found := wheel_input(name, WHEEL_NOT_SIMULATED)):
            fixed = found[0]
        if fixed is not None or not keys:
            return round(evaluate_curve(keys, fixed or 0.0), 6)
        if name in INPUTS:
            return {"input": INPUTS[name], "curve": keys}
        found = wheel_input(name, WHEEL_INPUTS)
        if not found:
            raise SystemExit(f"unknown input '{name}'")
        return {"input": found[0], "wheel": found[1], "curve": keys}

    def common(self, body):
        node = {}
        for key in ("volume", "pitch"):
            if key in body:
                factor = self.factor(body[key])
                if factor != 1:
                    node[key] = factor
        if body.get("filter"):
            node["filter"] = body["filter"]
        if body.get("effect") in self.reverbs:
            node["reverb"] = body["effect"]
        position = body.get("position")
        if isinstance(position, str):
            node["anchor"] = "suspension" if position == "suspensionPos" else position
        elif position:
            node["position"] = [-position[0], position[1], -position[2]]
        if "direction" in body:
            node["yaw"] = body["direction"][0]
        if "cone" in body:
            node["cone"] = body["cone"][:3]
        if "refDistance" in body:
            node["refDistance"] = REF_DISTANCE_SCALE * (body["refDistance"] if body["refDistance"] > 0 else 1.0)
        if "rolloff" in body:
            node["rolloff"] = round(ROLLOFF_SCALE * (body["rolloff"] if body["rolloff"] > 0 else 0.01), 6)
        return node

    def event(self, entry):
        """The node, or None when it can never be heard."""
        (kind, body), = entry.items()
        node = {"type": TYPES[kind]}
        if body.get("name"):
            node["name"] = body["name"]
        node.update(self.common(body))
        if node.get("volume") == 0:
            return None
        if kind in ("loop", "burst"):
            node["sample"] = self.samples.resolve(body.get("sample", ""))
            if not node["sample"]:
                return None
            for source, key in (("loopSample", "loopStart"), ("randomSample", "randomStart")):
                if body.get(source):
                    node[key] = body[source]
            if body.get("doNotRestart"):
                node["doNotRestart"] = True
            return node
        selects = kind in ("multibank", "crossfade")
        if selects:
            key = body["bankKey"]
            if key == "gear":
                node["select"] = "gear"
            elif key.startswith("terrain") and key[len("terrain"):] in WHEELS:
                node.update(select="surface", wheel=key[len("terrain"):])
            else:
                return None  # a literal "terrainXX" outside its template: no branch ever matches
            for source, target in (("time", "fadeTime"), ("exponent", "fadeExponent"), ("allowEmpty", "allowEmpty")):
                if body.get(source):
                    node[target] = body[source]
        # A silent branch still counts where one is chosen among several.
        chosen = selects or kind == "random"
        node["events"] = []
        for child in body.get("events", []):
            converted = self.event(child)
            if converted is None and chosen:
                converted = {"type": "multi"}
                if name := next(iter(child.values())).get("name"):
                    converted["name"] = name
            if converted is not None:
                node["events"].append(converted)
        return node if any(self.audible(child) for child in node["events"]) else None

    def audible(self, node):
        return "sample" in node or any(self.audible(child) for child in node.get("events", []))

    def bank(self, body):
        out = {"refDistance": REF_DISTANCE_SCALE, "rolloff": ROLLOFF_SCALE * 0.01, **self.common(body), "events": []}
        for entry in expand_templates(body["events"]):
            if next(iter(entry.values())).get("name") in UNSUPPORTED_EVENTS:
                continue
            node = self.event(entry)
            if node is not None:
                out["events"].append(node)
        return out


def used_names(node, key):
    names = {node[key]} if key in node else set()
    for child in node.get("events", []):
        names |= used_names(child, key)
    return names


def write_sound(path, sound):
    """One line per leaf value list, so curves stay readable."""
    def dump(value, indent):
        flat = json.dumps(value)
        if len(flat) + indent <= 118 or not isinstance(value, (dict, list)):
            return flat
        pad = " " * (indent + 1)
        items = ([f"{json.dumps(key)}: {dump(item, indent + 1)}" for key, item in value.items()]
                 if isinstance(value, dict) else [dump(item, indent + 1) for item in value])
        brackets = "{}" if isinstance(value, dict) else "[]"
        return brackets[0] + "\n" + ",\n".join(pad + item for item in items) + "\n" + " " * indent + brackets[1]
    path.write_text(dump(sound, 0) + "\n", encoding="utf-8", newline="\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("raw_dir", type=Path, help="directory of files extracted from the car's .mas")
    parser.add_argument("--snd", required=True, help="the car's <car>-snd.json file name inside raw_dir")
    parser.add_argument("--out", type=Path, required=True, help="vehicle directory to write Audio/ into")
    parser.add_argument("--shared", action="append", type=Path, default=[], metavar="DIR",
                        help="directory of decrypted samples from a shared sound archive (repeatable)")
    args = parser.parse_args()

    files = {}
    for directory in reversed([args.raw_dir] + args.shared):
        if not directory.is_dir():
            raise SystemExit(f"{directory}: not a directory")
        files.update({path.name.lower(): path for path in directory.iterdir() if path.suffix.lower() == ".wav"})

    document = json.loads((args.raw_dir / args.snd).read_text(encoding="utf-8-sig"))
    samples = Samples(files)
    converter = Converter(document, samples)
    banks = {entry["bank"]["name"]: entry["bank"] for entry in document["events"]}
    sides = {side: converter.bank(banks[side]) for side in ("inside", "outside")}
    sound = {"format": "FoxSound", "version": 1}
    for key, entries, reference in (("filters", converter.filters, "filter"), ("reverbs", converter.reverbs, "reverb")):
        used = set().union(*(used_names(side, reference) for side in sides.values()))
        if used:
            sound[key] = {name: entries[name] for name in entries if name in used}
    sound.update(sides)

    audio_dir = args.out / "Audio"
    if audio_dir.is_dir():
        for stale in audio_dir.iterdir():
            if stale.suffix.lower() in (".wav", ".json"):
                stale.unlink()
    audio_dir.mkdir(parents=True, exist_ok=True)
    for source in samples.used.values():
        shutil.copyfile(source, audio_dir / source.name)
    write_sound(audio_dir / "sound.json", sound)

    size = sum(source.stat().st_size for source in samples.used.values()) / (1024 * 1024)
    print(f"wrote {audio_dir / 'sound.json'}: {len(samples.used)} samples, {size:.1f} MB")
    for name in sorted(samples.missing):
        print(f"warning: sample '{name}' not found (plays nothing)")


if __name__ == "__main__":
    main()
