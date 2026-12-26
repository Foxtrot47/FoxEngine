"""Copy a Le Mans Ultimate car's sound tree and its samples into a vehicle directory.

Usage:
    python Tools/External/LMU/export_lmu_audio.py <raw_dir> --snd <file-snd.json>
        --out <vehicle dir> [--shared <dir>...]

<raw_dir> holds files extracted from the car's .mas archives: the rFactor 2
sound-engine document (`<car>-snd.json`) and the WAV samples it names; each
`--shared` directory holds samples of the game's shared sound archives (the
outside shift sound is in the encrypted `Core/Sounds/Default.mas`), searched
after <raw_dir>. Writes <out>/Audio/<file-snd.json> and the samples beside it.
The engine (LmuVehicleSound) plays the tree itself, so nothing is converted:
comments go, events it has no input for are dropped, and each `sample` becomes
the copied file's name, or "" (silence) when LMU leaves it empty or the file is
not found.

Name the tree in vehicle.json: "audio": { "format": "lmu", "tree": "Audio/<file-snd.json>" }.
"""

import argparse
import json
import shutil
from pathlib import Path

# Matches k_unsupportedEvents in Engine/src/Audio/LmuSoundTree.cpp.
UNSUPPORTED_EVENTS = {"rain", "wiper", "collision", "scraping", "seat", "mirror", "limiterToggle", "shiftPrevented"}


def is_comment_key(key):
    lower = key.lower()
    return lower.endswith("comment") or lower.endswith("#")


def strip_comments(value):
    if isinstance(value, dict):
        return {key: strip_comments(item) for key, item in value.items() if not is_comment_key(key)}
    if isinstance(value, list):
        return [strip_comments(item) for item in value]
    return value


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

    def rewrite(self, events):
        for event in events:
            (_kind, body), = event.items()
            if "sample" in body:
                body["sample"] = self.resolve(body["sample"])
            self.rewrite(body.get("events", []))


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

    snd_path = args.raw_dir / args.snd
    document = strip_comments(json.loads(snd_path.read_text(encoding="utf-8-sig")))
    samples = Samples(files)
    for entry in document["events"]:
        bank = entry["bank"]
        bank["events"] = expand_templates(
            [event for event in bank["events"] if next(iter(event.values())).get("name") not in UNSUPPORTED_EVENTS])
        samples.rewrite(bank["events"])

    audio_dir = args.out / "Audio"
    if audio_dir.is_dir():
        for stale in audio_dir.iterdir():
            if stale.suffix.lower() in (".wav", ".json"):
                stale.unlink()
    audio_dir.mkdir(parents=True, exist_ok=True)
    for source in samples.used.values():
        shutil.copyfile(source, audio_dir / source.name)
    output = audio_dir / snd_path.name
    output.write_text(json.dumps(document, indent=1) + "\n", encoding="utf-8", newline="\n")

    size = sum(source.stat().st_size for source in samples.used.values()) / (1024 * 1024)
    print(f"wrote {output}: {len(samples.used)} samples, {size:.1f} MB")
    for name in sorted(samples.missing):
        print(f"warning: sample '{name}' not found (plays nothing)")


if __name__ == "__main__":
    main()
