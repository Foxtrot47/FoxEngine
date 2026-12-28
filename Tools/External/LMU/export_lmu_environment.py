"""Copy the sounds around an imported Le Mans Ultimate car (tyres, kerbs, grass, gravel, wind, brakes) for other cars.

Usage:
    python Tools/External/LMU/export_lmu_environment.py <vehicle dir>
        [--out Projects/Showcase/Assets/Audio/Environment/base]

Use a prototype such as Porsche963: they play the shared recordings only, while
most GT3 cars have brakes of their own. Writes <out>/environment.json (a
FoxSound) and the samples it plays. A FoxSoundSet such as
Assets/Audio/Environment/formula.json names it as its "base".
"""

import argparse
import json
import shutil
from pathlib import Path

from export_lmu_audio import used_names, write_sound

REPO_ROOT = Path(__file__).resolve().parents[3]
EVENTS = {"road", "windNoise", "brakes", "skid", "scrub"}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("vehicle", type=Path, help="an imported car's directory")
    ap.add_argument("--out", type=Path, default=REPO_ROOT / "Projects/Showcase/Assets/Audio/Environment/base")
    args = ap.parse_args()

    source = args.vehicle / "Audio"
    sound = json.loads((source / "sound.json").read_text(encoding="utf-8"))
    for side in ("inside", "outside"):
        sound[side]["events"] = [event for event in sound[side]["events"] if event.get("name") in EVENTS]
    for key, reference in (("filters", "filter"), ("reverbs", "reverb")):
        used = used_names(sound["inside"], reference) | used_names(sound["outside"], reference)
        sound[key] = {name: value for name, value in sound.get(key, {}).items() if name in used}
    names = used_names(sound["inside"], "sample") | used_names(sound["outside"], "sample")
    args.out.mkdir(parents=True, exist_ok=True)
    for name in names:
        shutil.copyfile(source / name, args.out / name)
    write_sound(args.out / "environment.json", sound)
    print(f"wrote {args.out / 'environment.json'} and {len(names)} samples")


if __name__ == "__main__":
    main()
