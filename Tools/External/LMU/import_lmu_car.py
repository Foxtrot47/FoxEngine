"""Import a complete Le Mans Ultimate car: visuals, physics, sound and vehicle.json.

Usage:
    python Tools/External/LMU/import_lmu_car.py <raw_dir> --out <vehicle dir>
        [--veh <livery.veh>] [--name NAME] [--shared <dir>...] [--textures <dir>...]
        [--physics-only | --visuals-only | --audio-only] [--max-texture-size N]

<raw_dir> holds every file extracted from the car's .mas archives (base archive
first, upgrade archive over it). The livery (.veh) names the car's .hdv, .gen and
-snd.json; without --veh the newest WEC livery is used. Runs the visual, tire,
aero and sound importers beside this script and writes vehicle.json from the
car's .hdv, engine and chassis files at LMU's own Road Atlanta setup (--setup picks another):

    mass, inertia       [GENERAL] plus the setup's fuel at the tank and driver and equipment
                        amidships; centre of mass = CGHeight + mean ride height, CGRear
    springs, dampers    setting value x SpringMult/DamperMult x motion ratio^2. The motion
                        ratio is the pushrod's speed per wheel travel, solved from the
                        links of the UltraChassis file.
    anti-roll bars      setting value x motion ratio^2 (two cars write N/mm instead of N/m)
    third springs       the engine has none: heave stiffness h per wheel is the same linear
                        system as h/2 on each corner spring and -h/4 on the anti-roll bar.
                        Their bump stops, set by the packers, are heaveStopGap.
    unsprung mass, wheel inertia   the chassis file's spindle and wheel bodies
    engine              full-throttle torque as tabled (GeneralTorqueMult/GeneralPowerMult do not
                        scale it: the Porsche's recorded acceleration needs the table's torque); friction fitted to the closed-throttle torque
    gearbox, diff       tooth counts, upshift point, preload, power and coast locks
    brakes              bias from BrakeTorque x RearBrake; magnitude capped at what the tires
                        can use at 250 km/h (LMU's full-pedal torque is well above it)

Assumed for every car: bump and droop travel, bump stops, roll centre heights,
relaxation length, Ackermann. Not modelled: hybrid motors (named in the notes),
third dampers, corner packers, toe, fuel burn.
"""

import argparse
import json
import math
import re
import subprocess
import sys
from pathlib import Path

import numpy as np

from export_lmu_physics import aero_totals, read_setup
from import_lmu_vehicle import basename, import_visuals, read_veh
from lmu_cockpit import NUMBER, numbers

HERE = Path(__file__).resolve().parent
GRAVITY = 9.81
N_PER_MM_BELOW = 5000.0      # anti-roll rates below this are in N/mm (Alpine, Isotta)
DAMPER_KNEE = 0.06           # m/s at the damper
BRAKE_SPEED = 250.0 / 3.6    # m/s
MIN_BRAKING = 2.6            # g, full pedal
RAD_PER_RPM = math.pi / 30.0
FUEL_DENSITY = 0.742         # kg/l
ONBOARD_MASS = 68.0          # kg of driver and equipment on top of [GENERAL] Mass: LMU's telemetry
                             # gave 85 for the 963 and 51 for the GMR-001
# Ride height at which the third springs' bump stop travels are measured: where the 963's and the
# GMR-001's front stops met in LMU's telemetry (both within 0.5 mm of it).
DESIGN_RIDE_HEIGHT = 0.068   # m
AXLES = (("front", "FL", "frontleft"), ("rear", "RL", "rearleft"))


class IniSection:
    def __init__(self, name):
        self.name = name
        self.entries = []  # (lower-case key, value), in file order

    def get(self, key, default=None):
        """The last value of `key`, as LMU reads repeated keys."""
        for k, v in reversed(self.entries):
            if k == key.lower():
                return v
        return default

    def all(self, key):
        return [v for k, v in self.entries if k == key.lower()]

    def number(self, key, default=0.0):
        found = numbers(self.get(key, ""))
        return found[0] if found else default

    def index(self, name):
        """The default index of a setting; some files name one past the end of the range."""
        count = numbers(self.get(name + "range", ""))[-1:] or [1]
        return max(min(int(self.number(name + "setting")), int(count[0]) - 1), 0)

    def setting(self, name, special=True):
        """The value of a garage setting: its range at the default index, unless a
        <name>Special for that index carries its own value."""
        limits = numbers(self.get(name + "range", ""))
        if len(limits) < 2:
            return 0.0
        index = self.index(name)
        for entry in self.all(name + "special") if special else []:
            fields = split_fields(entry)
            if fields and fields[0].isdigit() and int(fields[0]) == index and len(fields) > 3:
                value = NUMBER.match(fields[3])
                if value:
                    return float(value.group())
        return limits[0] + limits[1] * index


def split_fields(entry):
    """Comma-separated fields of `(a,"b, c",,d)` without quotes."""
    inner = entry.strip()
    inner = inner[1:-1] if inner.startswith("(") and inner.endswith(")") else inner
    return [f.strip().strip('"') for f in re.split(r',(?=(?:[^"]*"[^"]*")*[^"]*$)', inner)]


def read_ini(path):
    sections = [IniSection("")]
    for raw in path.read_text(encoding="latin-1").splitlines():
        line = raw.split("//")[0].strip()
        if line.startswith("["):
            sections.append(IniSection(line.strip("[]").lower()))
        elif "=" in line:
            key, value = line.split("=", 1)
            sections[-1].entries.append((key.strip().lower(), value.strip()))
    return sections


class Car:
    """The car's raw files, by the names its livery gives."""

    def __init__(self, raw_dir, veh_name=None):
        self.dir = raw_dir
        self.files = {p.name.lower(): p for p in raw_dir.iterdir() if p.is_file()}
        self.veh_path = self.find(veh_name) if veh_name else self.newest_livery()
        self.veh = read_veh(self.veh_path)
        hdv = basename(self.veh["hdvehicle"])
        self.pace_car = "pacecar" in self.veh["hdvehicle"].lower()
        self.hdv_path = self.find(hdv if hdv.lower().endswith(".hdv") else hdv + ".hdv")
        self.hdv = {s.name: s for s in read_ini(self.hdv_path)}

    def stock_setup(self):
        """LMU's own setup for the car: the Road Atlanta one (high downforce), not a Coach Dave
        (CDA_) or AI (AI_) one. None when the car has no setup files."""
        stock = sorted(p for n, p in self.files.items() if n.endswith(".svm") and not n.startswith(("cda_", "ai_")))
        return next((p for p in stock if "roadatlanta" in p.name.lower()), stock[0] if stock else None)

    def apply_setup(self, path):
        for (name, key), index in read_setup(path).items():
            section = self.hdv.get(name)
            if section and section.get(key) is not None and "compound" not in key:
                section.entries.append((key, str(index)))

    def find(self, name):
        path = self.files.get(name.strip().strip('"').lower())
        if path is None:
            raise SystemExit(f"{name} not found in {self.dir}")
        return path

    def newest_livery(self):
        def rank(path):
            veh = read_veh(path)
            year = max((int(y) for y in re.findall(r"20\d\d", veh.get("classes", ""))), default=0)
            studio = path.name.startswith("397_")  # Studio 397's plain livery
            return (not studio, "wec" in veh.get("classes", "").lower(), year, path.name)
        vehs = [p for n, p in self.files.items() if n.endswith(".veh")]
        if not vehs:
            raise SystemExit(f"{self.dir}: no .veh")
        return max(vehs, key=rank)


# --------------------------------------------------------------------------- suspension

def motion_ratio(chassis, corner, pushrod):
    """Pushrod speed per vertical wheel speed at the design position. The spindle hangs on
    five links of fixed length, which leave it one degree of freedom."""
    bodies = {s.get("name").strip('"').upper(): s for s in chassis if s.name == "rigidbody"}
    position = {name: np.array(numbers(s.get("position"))) for name, s in bodies.items()}
    spindle = f"{corner}_SPINDLE"
    links, wheel = [], None
    for joint in (s for s in chassis if s.name == "constraint"):
        body_a, body_b = (joint.get(k).strip('"').upper() for k in ("bodya", "bodyb"))
        if joint.get("name").strip('"').upper() == f"{corner}_BJ":
            wheel = np.array(numbers(joint.get("localoffsetb")))
        elif joint.get("type").upper() == "BAR_2" and spindle in (body_a, body_b):
            ends = [(body_a, np.array(numbers(joint.get("localoffseta")))),
                    (body_b, np.array(numbers(joint.get("localoffsetb"))))]
            (inner, inner_at), (_, outer_at) = ends if body_b == spindle else ends[::-1]
            along = position[spindle] + outer_at - position[inner] - inner_at
            along /= np.linalg.norm(along)
            links.append(np.r_[along, np.cross(outer_at, along)])
    if len(links) != 5 or wheel is None:
        raise SystemExit(f"{corner}: expected 5 suspension links, found {len(links)}")
    motion = np.linalg.svd(np.array(links))[2][-1]
    velocity = lambda at: motion[:3] + np.cross(motion[3:], at)
    motion = motion / velocity(wheel)[1]

    def ends(key):
        return [(float(weight), body.upper(), np.array(numbers(at)))
                for weight, body, at in re.findall(r"([\d.eE+-]+):(\w+):\(([^)]*)\)", pushrod.get(key))]
    outboard, inboard = ends("pushrodoutboard"), ends("pushrodinboard")
    at = lambda points: sum(w * (position[b] + p) for w, b, p in points)
    along = at(outboard) - at(inboard)
    along /= np.linalg.norm(along)
    return abs(float(along @ sum(w * velocity(p) for w, b, p in outboard if b == spindle)))


def heave_stop_gap(car, axle, ratio, ride_height, squat):
    """Wheel travel from rest until the axle's third spring meets its bump stop, which the
    packers bring closer. None without a third spring."""
    suspension = car.hdv["suspension"]
    travels = numbers(suspension.get(f"{axle}3rdbumpstoptravels", ""))
    if not travels or suspension.get(f"{axle}3rdspringrange") is None:
        return None
    travel = abs(travels[0]) - suspension.setting(f"{axle}3rdpacker", special=False)
    return round(max(travel / ratio - (DESIGN_RIDE_HEIGHT - ride_height) - squat, 0.001), 4)


def build_axle(car, chassis, axle, corner, section_name, brake_torque, extra_load):
    corner_section = car.hdv[section_name]
    suspension = car.hdv["suspension"]
    ratio = motion_ratio(chassis, corner, corner_section)
    to_wheel = ratio * ratio
    spring = corner_section.setting("spring") * corner_section.number("springmult", 1.0) * to_wheel
    bar = suspension.setting(axle + "antisway")
    if bar < N_PER_MM_BELOW:
        bar *= 1000.0
    bar *= to_wheel
    heave = suspension.setting(axle + "3rdspring") * to_wheel
    damping = corner_section.number("dampermult", 1.0) * to_wheel
    damper = lambda key: round(corner_section.setting(key, special=False) * damping, -2)
    bodies = {s.get("name").strip('"').upper(): s for s in chassis if s.name == "rigidbody"}
    wheel, spindle = bodies[f"{corner}_WHEEL"], bodies[f"{corner}_SPINDLE"]
    knee = round(DAMPER_KNEE / ratio, 3)
    out = {
        "suspension": {
            "springRate": round(spring + 0.5 * heave, -2),
            "bumpDamping": damper("slowbump"), "reboundDamping": damper("slowrebound"),
            "fastBumpDamping": damper("fastbump"), "fastReboundDamping": damper("fastrebound"),
            "bumpKnee": knee, "reboundKnee": knee,
            "bumpTravel": 0.045, "droopTravel": 0.03, "bumpStopRate": 800000,
            "antiRollRate": round(bar - 0.25 * heave, -2),
            "rollCenterHeight": 0.04 if axle == "front" else 0.08,
        },
        "relaxationLengthLat": 0.35,
        "camberDeg": round(corner_section.setting("camber", special=False), 3),
        "wheelInertia": round(numbers(wheel.get("inertia"))[0], 3),
        "unsprungMass": round(wheel.number("mass") + spindle.number("mass"), 1),
        "maxBrakeTorque": round(brake_torque, -1),
    }
    gap = heave_stop_gap(car, axle, ratio, corner_section.setting("rideheight", special=False),
                         extra_load / out["suspension"]["springRate"])
    if gap is not None:
        out["suspension"]["heaveStopGap"] = gap
    if axle == "front":
        controls = car.hdv["controls"]
        out["maxSteerAngleDeg"] = round(controls.setting("steerlock", special=False), 2)
        out["ackermann"] = 0.4
    else:
        out["handbrakeTorque"] = 1500
    out["driven"] = axle == "rear"
    return out, ratio, heave


def brake_torques(car, layout, tires, aero, mass):
    """(front, rear) wheel torque at full pedal: the car's bias, sized to the grip at BRAKE_SPEED."""
    rear_bias = car.hdv["controls"].setting("rearbrake", special=False)
    shares = []
    for section, bias in (("frontleft", 1.0 - rear_bias), ("rearleft", rear_bias)):
        friction = numbers(car.hdv[section].get("brakefrictiontemperaturelut", "")) or [0.5]
        shares.append(2.0 * bias * car.hdv[section].number("braketorque") * max(friction))
    downforce = 0.5 * aero["airDensity"] * BRAKE_SPEED ** 2 * max(aero_totals(aero)[0], 0.0)
    grip = 0.5 * (tires["front"]["longitudinal"]["mu"] + tires["rear"]["longitudinal"]["mu"])
    force = max(MIN_BRAKING * mass * GRAVITY, 0.9 * grip * (mass * GRAVITY + downforce))
    radii = [layout["wheels"][w]["radius"] for w in ("fl", "rl")]
    scale = min(force / (2.0 * sum(t / r for t, r in zip(shares, radii))), 1.0)
    return [t * scale for t in shares]


# --------------------------------------------------------------------------- drivetrain

def build_engine(car):
    section = car.hdv["engine"]
    engine = read_ini(car.find(section.get("normal")))[0]
    limiter = engine.setting("revlimit", special=False)
    table = np.array([numbers(v)[:3] for v in engine.all("rpmbase")])
    top = min(limiter + 500.0, table[-1, 0])
    step = 250.0 if limiter > 9000 else 500.0
    rpms = np.arange(1000.0, top + 1.0, step)
    curve = [[int(r), round(float(np.interp(r, table[:, 0], table[:, 2])), 1)] for r in rpms]
    used = table[(table[:, 0] >= 1000.0) & (table[:, 0] <= limiter)]
    slope, base = np.polyfit(used[:, 0] * RAD_PER_RPM, -used[:, 1], 1)
    clutch_inertia = car.hdv["driveline"].number("clutchinertia")
    return {
        "torqueCurve": curve,
        "idleRpm": int(engine.number("idlerpmlogic", 1000.0)),
        "limiterRpm": int(limiter),
        "inertia": round(engine.number("engineinertia") + clutch_inertia, 4),
        "frictionTorque": round(max(float(base), 0.0), 1),
        "frictionPerRad": round(max(float(slope), 0.0), 4),
    }


def teeth_ratio(driveline, gear):
    """Ratio of the gear's default tooth counts: driving,driven[,driving,driven]."""
    index = driveline.index(gear)
    for entry in driveline.all(gear + "special"):
        fields = split_fields(entry)
        if fields[0].isdigit() and int(fields[0]) == index and len(fields) > 3:
            teeth = numbers(fields[3])
            ratio = 1.0
            for driving, driven in zip(teeth[::2], teeth[1::2]):
                ratio *= driven / driving
            return round(ratio, 4)
    raise SystemExit(f"[DRIVELINE] {gear}: no tooth counts for setting {index}")


def build_gearbox(car, engine):
    driveline = car.hdv["driveline"]
    ratios = [teeth_ratio(driveline, f"gear{i + 1}") for i in range(int(driveline.number("forwardgears")))]
    upshift = car.hdv["controls"].number("upshiftalgorithm", 0.95) * engine["limiterRpm"]
    widest = min(b / a for a, b in zip(ratios, ratios[1:]))
    peak = max(t for _, t in engine["torqueCurve"])
    return {
        "ratios": ratios,
        "reverseRatio": teeth_ratio(driveline, "reverse"),
        "finalDrive": teeth_ratio(driveline, "finaldrive"),
        "efficiency": 0.92,
        "shiftTime": 0.05,
        "clutchMaxTorque": round(max(driveline.number("clutchtorque"), 1.3 * peak), -1),
        "autoUpshiftRpm": int(round(upshift, -1)),
        # Below the rpm the widest upshift lands on, so the box does not hunt.
        "autoDownshiftRpm": int(round(0.85 * upshift * widest, -1)),
    }


# --------------------------------------------------------------------------- lights, cameras

def lamp_centers(points):
    """Mean position of the lamp's left and right half, or None when it has only one side."""
    sides = [points[points[:, 0] < -0.1], points[points[:, 0] > 0.1]]
    if any(len(s) == 0 for s in sides):
        return None
    left, right = (s.mean(axis=0) for s in sides)
    half, y, z = 0.5 * (right[0] - left[0]), 0.5 * (left[1] + right[1]), 0.5 * (left[2] + right[2])
    return [[round(float(sign * half), 3), round(float(y), 3), round(float(z), 3)] for sign in (-1.0, 1.0)]


def build_lights(layout, lamps):
    low, high = layout["bodyBounds"]["min"], layout["bodyBounds"]["max"]
    # Lamp meshes can also hold side markers: only the ends of the car light the road.
    head = lamp_centers(lamps["head"][lamps["head"][:, 2] > 0.6 * high[2]]) if "head" in lamps else None
    head = head or [[s * 0.7, 0.58, round(high[2] - 0.35, 3)] for s in (-1.0, 1.0)]
    tail_points = lamps.get("tail", lamps.get("brake"))
    tail = lamp_centers(tail_points[tail_points[:, 2] < 0.6 * low[2]]) if tail_points is not None else None
    tail = tail or [[s * 0.65, 0.72, round(low[2], 3)] for s in (-1.0, 1.0)]
    out = {
        "headlights": [{"position": p, "direction": [math.copysign(0.04, p[0]), -0.07, 0.996], "intensity": 0.0008,
                        "range": 110, "innerAngle": 4, "outerAngle": 38, "volumetricIntensity": 10} for p in head],
        "taillights": [{"position": p, "direction": [0.0, -0.35, -0.94], "intensity": 0.0004} for p in tail],
    }
    styles = {"head": {"color": [1.0, 0.95, 0.85], "offLevel": 0.2}, "tail": {"color": [1.0, 0.0, 0.0]},
              "brake": {"color": [1.0, 0.0, 0.0], "intensity": 3.5}}
    present = [{"role": role, "mesh": f"lamps_{role}.gltf", **style} for role, style in styles.items() if role in lamps]
    if present:
        out["lamps"] = present
    return out


def apply_cockpit(vehicle, cockpit):
    """Puts the cockpit entries import_visuals returns into a vehicle definition."""
    if not cockpit:
        return
    vehicle["cameras"]["driver"] = cockpit["camera"]
    for part in ("steeringWheel", "driver", "cockpit", "dash"):
        vehicle["visual"].pop(part, None)
    vehicle["visual"].update(cockpit["visual"])
    vehicle["mirrors"] = cockpit["mirrors"]


# --------------------------------------------------------------------------- vehicle.json

def build_vehicle(car, out, layout, lamps, name, setup):
    tires = json.loads((out / "tires.json").read_text(encoding="utf-8"))
    aero = json.loads((out / "aero.json").read_text(encoding="utf-8"))
    general, suspension, driveline = (car.hdv[k] for k in ("general", "suspension", "driveline"))
    chassis_path = car.find(suspension.get("ultrachassis"))
    chassis = read_ini(chassis_path)
    wheels = layout["wheels"]
    wheelbase = wheels["fl"]["center"][2] - wheels["rl"]["center"][2]
    rear_share = general.setting("cgrear", special=False)
    ride = [car.hdv[s].setting("rideheight", special=False) for s in ("frontleft", "rearleft")]
    clearance = ride[0] + (ride[1] - ride[0]) * rear_share
    dry = general.number("mass")
    fuel = general.setting("fuel", special=False) * FUEL_DENSITY
    mass = dry + fuel + ONBOARD_MASS
    tank = numbers(general.get("fueltankposfull"))  # from the rear axle, +Z rearward
    com = [0.0,
           round((dry * general.setting("cgheight", special=False) + (fuel + ONBOARD_MASS) * tank[1]) / mass + clearance, 4),
           round((dry * wheelbase * (0.5 - rear_share) + fuel * (-0.5 * wheelbase - tank[2])) / mass, 4)]

    # The setup's ride heights are the dry car's: fuel and driver squat it on its springs and tires.
    front_share = 0.5 + com[2] / wheelbase
    extra = [0.5 * GRAVITY * (mass * share - dry * dry_share)
             for share, dry_share in ((front_share, 1.0 - rear_share), (1.0 - front_share, rear_share))]

    brakes = brake_torques(car, layout, tires, aero, mass)
    axles, ratios, heaves = {}, [], []
    for i, ((axle, corner, section), brake) in enumerate(zip(AXLES, brakes)):
        axles[axle], ratio, heave = build_axle(car, chassis, axle, corner, section, brake, extra[i])
        squat = extra[i] * (1.0 / axles[axle]["suspension"]["springRate"] + 1.0 / tires[axle]["verticalStiffness"])
        aero["staticRideHeight"][i] = round(ride[i] - squat, 4)
        ratios.append(ratio)
        heaves.append(heave)
    (out / "aero.json").write_text(json.dumps(aero, indent=2) + "\n", encoding="ascii", newline="\n")
    engine = build_engine(car)
    power = max(t * r * RAD_PER_RPM for r, t in engine["torqueCurve"] if r <= engine["limiterRpm"]) / 1000.0

    notes = [
        f"Generated by Tools/External/LMU/import_lmu_car.py from Le Mans Ultimate's {car.veh_path.name}, "
        f"{car.hdv_path.name}, {chassis_path.name} and {car.hdv['engine'].get('normal').strip('"')} at "
        f"{f'the setup {setup.name}' if setup else 'the .hdv default setup'}; see the script for how each value maps.",
        f"Mass is the .hdv's {dry:g} kg plus {fuel:.0f} kg of fuel and {ONBOARD_MASS:g} kg of driver and equipment.",
        f"Motion ratios front {ratios[0]:.3f}, rear {ratios[1]:.3f}; peak engine power {power:.0f} kW."
        + (f" The car's third springs ({heaves[0]:.0f}/{heaves[1]:.0f} N/m per wheel) are part of springRate and "
           "antiRollRate, which is why the latter can be negative." if any(heaves) else ""),
    ]
    motors = [s for s in car.hdv if s.startswith("electric_")]
    if motors:
        notes.append(f"Not modelled: the hybrid motor ({', '.join(motors)}). Only the combustion engine drives, on the rear axle.")

    vehicle = {
        "name": name or car.veh.get("description", car.hdv_path.stem),
        "_notes": notes,
        "layout": "layout.json",
        "tires": "tires.json",
        "visual": {
            "body": "body.gltf",
            "wheels": {w: f"wheel_{w}.gltf" for w in wheels},
        },
        "chassis": {"mass": mass, "centerOfMass": com, "inertia": [round(v, 1) for v in numbers(general.get("inertia"))]},
        "aero": "aero.json",
        "audio": {"format": "lmu", "tree": f"Audio/{car.find(car.veh['sounds']).name}"},
        "cameras": {"bumper": [0.0, 0.5, round(layout["bodyBounds"]["max"][2] - 0.05, 3)]},
        **build_lights(layout, lamps),
        **axles,
        "engine": engine,
        "gearbox": build_gearbox(car, engine),
        "differential": {
            "preload": driveline.setting("diffpreload", special=False),
            "powerLock": round(driveline.setting("diffpower", special=False), 3),
            "coastLock": round(driveline.setting("diffcoast", special=False), 3),
        },
    }
    if car.pace_car:
        vehicle["audio"]["roadCar"] = True
    if all((out / f"spindle_{w}.gltf").is_file() for w in wheels):
        vehicle["visual"]["spindles"] = {w: f"spindle_{w}.gltf" for w in wheels}
    return vehicle


def write_vehicle(path, vehicle):
    text = json.dumps(vehicle, indent=2)
    # Number lists on one line, as in the hand-written definitions; a mirror's outline too.
    text = re.sub(r"\[\s*(-?[\d.e-]+(?:,\s*-?[\d.e-]+)*)\s*\]", lambda m: "[" + re.sub(r"\s+", " ", m.group(1)) + "]", text)
    text = re.sub(r"\[\s*((?:\[[^][]*\],\s*)+\[[^][]*\])\s*\](?=\s*[,}])",
                  lambda m: "[" + re.sub(r"\],\s+", "], ", m.group(1)) + "]" if len(m.group(1)) > 400 else m.group(0), text)
    path.write_text(text + "\n", encoding="ascii", newline="\n")


def run(script, *args):
    subprocess.run([sys.executable, str(HERE / script), *map(str, args)], check=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("raw", type=Path, help="directory of files extracted from the car's .mas archives")
    ap.add_argument("--out", type=Path, required=True, help="vehicle directory to write")
    ap.add_argument("--veh", help="livery .veh file name (default: the newest WEC one)")
    ap.add_argument("--name", help="display name (default: the livery's description)")
    ap.add_argument("--setup", type=Path, help="garage setup .svm (default: LMU's own Road Atlanta setup of the car)")
    ap.add_argument("--shared", type=Path, action="append", default=[],
                    help="decrypted samples of the game's shared sound archives (repeatable)")
    ap.add_argument("--textures", type=Path, action="append", default=[],
                    help="decrypted shared textures and fonts of the game (Core/Vehicles/Cmaps.mas; repeatable)")
    ap.add_argument("--max-texture-size", type=int, default=2048)
    only = ap.add_mutually_exclusive_group()
    only.add_argument("--physics-only", action="store_true", help="rewrite only tires, aero and vehicle.json")
    only.add_argument("--audio-only", action="store_true", help="rewrite only Audio/")
    only.add_argument("--visuals-only", action="store_true",
                      help="rewrite only the meshes, textures and dash.json, and in vehicle.json the driver camera, "
                           "steering wheel, driver, cockpit and mirrors; layout.json stays")
    args = ap.parse_args()

    car = Car(args.raw, args.veh)
    setup = args.setup or car.stock_setup()
    if setup:
        car.apply_setup(setup)
    definition = args.out / "vehicle.json"
    visuals = lambda **options: import_visuals(args.raw, car.veh_path.name, args.out, car.hdv_path.name,
                                               max_texture_size=args.max_texture_size, shared=args.textures, **options)
    if args.visuals_only:
        vehicle = json.loads(definition.read_text(encoding="utf-8"))
        _, cockpit = visuals(keep_layout=True)
        apply_cockpit(vehicle, cockpit)
        write_vehicle(definition, vehicle)
        print(f"{car.veh_path.name}: {args.out}")
        return
    if not args.audio_only:
        if args.physics_only:
            previous = json.loads(definition.read_text(encoding="utf-8"))
        else:
            lamps, cockpit = visuals()
        layout = json.loads((args.out / "layout.json").read_text(encoding="utf-8"))
        run("export_lmu_physics.py", args.raw, "--hdv", car.hdv_path.name, "--out", args.out,
            *(("--setup", setup) if setup else ()))
        if args.physics_only:
            vehicle = build_vehicle(car, args.out, layout, {}, args.name or previous["name"], setup)
            for key in ("visual", "cameras", "headlights", "taillights", "lamps", "mirrors", "audio"):
                vehicle.pop(key, None)
                if key in previous:
                    vehicle[key] = previous[key]
        else:
            vehicle = build_vehicle(car, args.out, layout, lamps, args.name, setup)
            apply_cockpit(vehicle, cockpit)
        write_vehicle(definition, vehicle)
    shared = [a for d in args.shared for a in ("--shared", d)]
    if not args.physics_only:
        tree = car.find(car.veh["sounds"]).name
        run("export_lmu_audio.py", args.raw, "--snd", tree, "--out", args.out, *shared)
    print(f"{car.veh_path.name}: {args.out}")


if __name__ == "__main__":
    main()
