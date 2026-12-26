"""Import the Le Mans Ultimate cars the project uses with import_lmu_car.py.

Usage:
    python Tools/External/LMU/import_lmu_all.py <extracted_root> [--shared <dir>...]
        [--textures <dir>...] [--vehicles DIR] [--only NAME...]
        [--physics-only | --visuals-only | --audio-only] [--jobs N]

<extracted_root> holds one directory per car, named as in LMU's Installed/Vehicles, with
the files of its .mas archives (lmu-gamerip `tools/extract.py mas <archive> -o <dir>`,
the base version first and the upgrade over it). --audio-only refreshes the sounds, for
example after decrypting more of the game's shared sound archive; --visuals-only the
meshes, textures and cockpits, with --textures for the shared texture archive.
"""

import argparse
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from import_lmu_car import Car

HERE = Path(__file__).resolve().parent
DEFAULT_VEHICLES = HERE.parents[2] / "Projects" / "Showcase" / "Assets" / "Vehicles"

# LMU directory -> (vehicle directory, car name). Left out on purpose: the LMP3s, both Oreca
# 07s, the Vanwall Vandervell 680, the Glickenhaus SCG 007, the safety car, the Garage 56
# Camaro and the McLaren 720S G Challenge.
CARS = {
    "Alpine_A424_2024": ("AlpineA424", "Alpine A424"),
    "Aston_Martin_Valkyrie_2025": ("AstonMartinValkyrie", "Aston Martin Valkyrie LMH"),
    "Aston_Martin_Vantage_AMR_2023": ("AstonMartinVantageGTE", "Aston Martin Vantage GTE"),
    "BMW_M_Hybrid_V8_2023": ("BMWMHybridV8", "BMW M Hybrid V8"),
    "Cadillac_V-lmdh_2023": ("CadillacVSeriesR", "Cadillac V-Series.R"),
    "Chevrolet_C8R_LM_2023": ("CorvetteC8R", "Chevrolet Corvette C8.R GTE"),
    "Ferrari_499P_2023": ("Ferrari499P", "Ferrari 499P"),
    "Genesis_GMR001_2026": ("GenesisGMR001", "Genesis GMR-001"),
    "Isotta_Tipo6_2024": ("IsottaFraschiniTipo6", "Isotta Fraschini Tipo 6"),
    "Lamborghini_SC63_2024": ("LamborghiniSC63", "Lamborghini SC63"),
    "Peugeot_9x8_2023": ("Peugeot9X8", "Peugeot 9X8 (2023)"),
    "Peugeot_9x8_2024": ("Peugeot9X82024", "Peugeot 9X8 (2024)"),
    "Porsche_911RSR-19_2023": ("Porsche911RSR19", "Porsche 911 RSR-19"),
    "Porsche_963_2023": ("Porsche963", "Porsche 963"),
    "Toyota_GR10_2023": ("ToyotaGR010", "Toyota GR010 Hybrid"),
}
# Cars whose physics in vehicle.json are maintained by hand, with their livery: only their
# visuals and sounds are refreshed.
HAND_TUNED = {
    "911GT3R_2024": ("Porsche911GT3R", "92_26_Mant22466058.veh"),
    "BMW_M4_LMGT3_2023": ("BMWM4GT3", "32_26_WRT_65186446.veh"),
    "Corvette_Z06GT3R_2023": ("CorvetteZ06GT3R", "33_26_TFSp28162365.veh"),
    "Ferrari_296GT3_2023": ("Ferrari296GT3", "150_25_AFC7978CC2F.veh"),
    "Ferrari_488GTE_LM_2023": ("Ferrari488GTEEvo", "21_AFCorsefdf53f44.veh"),
    "Ford_Mustang_GT3_2024": ("FordMustangGT3", "77_26_Prot34038378.veh"),
    "Lamborghini_Huracan_GT3_2024": ("LamborghiniHuracanGT3", "85_24_Iron46E687F1.veh"),
    "LexusRCF_GT3_2024": ("LexusRCFGT3", "78_26_Akko79996909.veh"),
    "McLaren_720sGT3Evo_2023": ("McLaren720SGT3Evo", "10_26_Gara16926271.veh"),
    "Mercedes_AMGGT3Evo_2025": ("MercedesAMGGT3Evo", "61_26_Iron57024276.veh"),
    "Vantage_AMR_GT3Evo_2024": ("AstonMartinVantageGT3", "10_25_RSLM1720DFDA.veh"),
}


def import_car(root, vehicles, source, options, mode):
    if source in HAND_TUNED:
        directory, livery = HAND_TUNED[source]
        out, extra = vehicles / directory, ["--veh", livery, mode or "--audio-only"]
        if mode == "--physics-only" or not out.is_dir():
            return source, None, ""
    else:
        directory, model = CARS[source]
        out, extra = vehicles / directory, [mode] if mode else []
        team = " ".join(Car(root / source).veh.get("description", "").split(":")[0].split())
        extra += ["--name", f"{model} - {team}" if team else model]
    result = subprocess.run([sys.executable, str(HERE / "import_lmu_car.py"), str(root / source), "--out", str(out),
                             *extra, *options], capture_output=True, text=True, encoding="utf-8", errors="replace")
    return source, result.returncode == 0, result.stdout + result.stderr


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("root", type=Path)
    ap.add_argument("--vehicles", type=Path, default=DEFAULT_VEHICLES)
    ap.add_argument("--shared", type=Path, action="append", default=[])
    ap.add_argument("--textures", type=Path, action="append", default=[])
    ap.add_argument("--only", nargs="+", help="LMU or vehicle directory names")
    ap.add_argument("--jobs", type=int, default=4)
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--physics-only", dest="mode", action="store_const", const="--physics-only")
    mode.add_argument("--audio-only", dest="mode", action="store_const", const="--audio-only")
    mode.add_argument("--visuals-only", dest="mode", action="store_const", const="--visuals-only")
    args = ap.parse_args()

    names = {k: v[0] for k, v in {**CARS, **HAND_TUNED}.items()}
    sources = [s for s in names if (args.root / s).is_dir() and (not args.only or s in args.only or names[s] in args.only)]
    options = [a for flag, dirs in (("--shared", args.shared), ("--textures", args.textures))
               for d in dirs for a in (flag, str(d))]
    failed = 0
    with ThreadPoolExecutor(args.jobs) as pool:
        for source, ok, log in pool.map(lambda s: import_car(args.root, args.vehicles, s, options, args.mode), sources):
            if ok is None:
                continue
            warnings = [line for line in log.splitlines() if line.startswith("warning:")]
            print(f"{source} -> {names[source]}: {'ok' if ok else 'FAILED'}", *warnings, sep="\n  ", flush=True)
            if not ok:
                failed += 1
                print(log[-1500:], flush=True)
    raise SystemExit(1 if failed else 0)


if __name__ == "__main__":
    main()
