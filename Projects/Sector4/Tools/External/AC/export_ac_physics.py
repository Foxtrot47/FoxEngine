"""Export an Assetto Corsa car's physics (data.acd) as FoxEngine model files.

Usage:
    python Tools/External/AC/export_ac_physics.py <car_dir> --out <vehicle_dir>
        [--compound INDEX] [--max-steer DEG]

Reads AC physics from <car_dir>/data.acd (or <car_dir>/data/), layout geometry
from <out>/layout.json, and steering wheel / mirror geometry from the main KN5.
Writes:
    <out>/tires.json    (FoxTires v1)
    <out>/aero.json     (FoxAero v1)
    <out>/vehicle.json  (VehicleDesc + visual/cameras/mirrors)

Prints a physics sanity summary (downforce, drag, balance, tire peaks, power,
top speed) for verification.
"""

import argparse
import json
import math
import re
from pathlib import Path

import numpy as np

from ac_assets import Kn5, load_car_data, rounded
from import_ac_vehicle import collect_kn5, find_main_kn5, fit_mirrors, symmetrize_wheel_centers

AIR_DENSITY = 1.225


# --------------------------------------------------------------------------- INI / LUT parsers

def parse_ini(text: str) -> dict[str, dict[str, str]]:
    sections: dict[str, dict[str, str]] = {}
    cur = None
    for raw in text.splitlines():
        line = raw.split(";", 1)[0].split("//", 1)[0].strip()
        if not line:
            continue
        if line.startswith("[") and line.endswith("]"):
            cur = line[1:-1].strip().upper()
            sections.setdefault(cur, {})
        elif "=" in line and cur is not None:
            k, v = line.split("=", 1)
            sections[cur][k.strip().upper()] = v.strip()
    return sections


def parse_lut(text: str) -> list[tuple[float, float]]:
    pts = []
    for raw in text.splitlines():
        line = raw.split(";", 1)[0].strip()
        if not line or "|" not in line:
            continue
        x, y = line.split("|", 1)
        try:
            pts.append((float(x.strip()), float(y.strip())))
        except ValueError:
            continue
    return pts


def parse_inline_lut(val: str) -> list[tuple[float, float]]:
    val = val.strip().strip("()")
    pts = []
    for item in val.split("|"):
        if "=" in item:
            k, v = item.split("=", 1)
            pts.append((float(k.strip()), float(v.strip())))
    return pts


def get_float(sec: dict[str, str], key: str, default: float = 0.0) -> float:
    if key not in sec:
        return default
    return float(sec[key].split(",")[0].strip())


def get_vec3(sec: dict[str, str], key: str, default=(0.0, 0.0, 0.0)) -> list[float]:
    if key not in sec:
        return list(default)
    return [float(p.strip()) for p in sec[key].split(",")[:3]]


# --------------------------------------------------------------------------- Tires (FoxTires v1)

def fit_load_sensitivity(curve_pts: list[tuple[float, float]]):
    """Fit FoxTires (mu0, [a, m, fmax]) to AC DY_CURVE / DX_CURVE."""
    # Drop extreme sentinel points like 150000 N
    pts = [(f, mu) for f, mu in curve_pts if f <= 20000.0]
    mu0 = pts[0][1]
    fmax = pts[-1][0]
    m = pts[-1][1] / mu0
    # Minimize sum((1 + a*F + ((m - 1 - a*fmax)/fmax^2)*F^2 - g_i)^2)
    # Linear in a: coeff_i = F - F^2/fmax, rhs_i = g_i - 1 - ((m - 1)/fmax^2)*F^2
    num, den = 0.0, 0.0
    for f, mu in pts[1:-1]:
        g = mu / mu0
        coeff = f - (f * f) / fmax
        rhs = g - 1.0 - ((m - 1.0) / (fmax * fmax)) * (f * f)
        num += coeff * rhs
        den += coeff * coeff
    a = num / den if den > 1e-12 else (m - 1.0) / fmax
    return mu0, [round(a, 8), round(m, 6), round(fmax, 2)]


def make_slip_curve(peak_x: float, falloff_level: float, falloff_speed: float,
                    step: float = 0.005, max_x: float = 1.0) -> dict:
    """Smooth Pacejka-like normalized slip curve peaking at peak_x with tail -> falloff_level."""
    n = int(round(max_x / step)) + 1
    data = []
    # Shape factor C so that sin(C * atan(B * x)) peaks at 1.0 and settles near falloff_level
    c = 1.45 if falloff_level >= 0.80 else 1.65
    # Peak of sin(c * atan(u)) occurs at u_p = tan(pi / (2*c))
    u_peak = math.tan(math.pi / (2.0 * c))
    b = u_peak / max(peak_x, 1e-4)
    for i in range(n):
        x = i * step
        if x <= peak_x:
            y = math.sin(c * math.atan(b * x))
        else:
            # Exponential settle from 1.0 down to falloff_level
            k = falloff_speed / max(peak_x * 3.0, 0.05)
            y = falloff_level + (1.0 - falloff_level) * math.exp(-k * (x - peak_x))
        data.append(round(float(max(0.0, min(1.0, y))), 6))
    return {"step": step, "dropoff": 0.0, "data": data}


def build_tires(data_files: dict[str, bytes], compound_idx: int | None) -> tuple[dict, dict, dict]:
    tyres_ini = parse_ini(data_files["tyres.ini"].decode("latin-1"))
    if compound_idx is None:
        compound_idx = int(get_float(tyres_ini.get("COMPOUND_DEFAULT", {}), "INDEX", 0))
    suffix = "" if compound_idx == 0 else f"_{compound_idx}"
    front_sec = tyres_ini.get(f"FRONT{suffix}", tyres_ini["FRONT"])
    rear_sec = tyres_ini.get(f"REAR{suffix}", tyres_ini["REAR"])

    comp_name = front_sec.get("NAME", f"Compound {compound_idx}")
    short_name = front_sec.get("SHORT_NAME", "")

    def build_axle(sec: dict[str, str], prefix: str):
        dy_pts = parse_inline_lut(sec["DY_CURVE"])
        dx_pts = parse_inline_lut(sec["DX_CURVE"])
        mu_lat, ls_lat = fit_load_sensitivity(dy_pts)
        mu_lon, ls_lon = fit_load_sensitivity(dx_pts)

        # Peak slip angle (sin(deg)) and peak slip ratio
        peak_deg = get_float(sec, "FRICTION_LIMIT_ANGLE", 6.0)
        peak_lat = math.sin(math.radians(peak_deg))
        peak_lon = 0.095  # Typical slick longitudinal peak slip ratio
        fz0 = get_float(sec, "FZ0", 3500.0)

        speed_sens = get_float(sec, "SPEED_SENSITIVITY", 0.0)
        speed_half = (1.0 / speed_sens) if speed_sens > 1e-9 else 0.0

        # Camber: AC DCAMBER_0 * c + DCAMBER_1 * c^2 peaks at c_opt = -DCAMBER_0 / (2*DCAMBER_1) (rad)
        dc0 = get_float(sec, "DCAMBER_0", 1.0)
        dc1 = get_float(sec, "DCAMBER_1", -10.0)
        if dc1 < -1e-4 and dc0 > 0.0:
            opt_rad = -dc0 / (2.0 * dc1)
            camber_peak_deg = round(max(1.0, math.degrees(opt_rad)), 3)
            camber_gain = round(max(0.0, dc0 * opt_rad + dc1 * opt_rad * opt_rad), 4)
        else:
            camber_peak_deg = 3.0
            camber_gain = round(get_float(sec, "CAMBER_GAIN", 0.12), 4)
        camber_long_loss = round(max(0.0, 1.0 - get_float(sec, "DX_CAMBER_MULT", 0.95)), 4)

        # Rolling resistance: AC RR0 is N per 1000 N? Convert to N*m per m of tire deflection:
        # In FoxEngine: T_rr = rollingResistance * (load / verticalStiffness),
        # so rollingResistance = C_rr * R * verticalStiffness (C_rr ~ 0.012 for racing slick).
        rate = get_float(sec, "RATE", 220000.0)
        radius = get_float(sec, "RADIUS", 0.356)
        rr_val = round(0.012 * radius * rate, 2)

        return {
            "lateral": {
                "mu": round(mu_lat, 5),
                "loadSensitivity": ls_lat,
                "peakSlip": [round(peak_lat * 0.85, 5), round(peak_lat * 1.10, 5), round(fz0 * 2.5, 1)],
                "curve": f"{prefix}Lat",
            },
            "longitudinal": {
                "mu": round(mu_lon, 5),
                "loadSensitivity": ls_lon,
                "peakSlip": [round(peak_lon * 0.85, 5), round(peak_lon * 1.10, 5), round(fz0 * 2.5, 1)],
                "tractionCurve": f"{prefix}Long",
                "brakingCurve": f"{prefix}Long",
            },
            "speedEffects": [round(speed_half, 1), 0.0],
            "camber": [camber_peak_deg, camber_gain, camber_long_loss],
            "rollingResistance": rr_val,
            "verticalStiffness": round(rate, 1),
        }

    falloff_f = get_float(front_sec, "FALLOFF_LEVEL", 0.85)
    falloff_r = get_float(rear_sec, "FALLOFF_LEVEL", 0.85)
    fspeed_f = get_float(front_sec, "FALLOFF_SPEED", 2.0)
    fspeed_r = get_float(rear_sec, "FALLOFF_SPEED", 2.0)

    tires_doc = {
        "format": "FoxTires",
        "version": 1,
        "source": f"tyres.ini compound {compound_idx} \"{comp_name}\" ({short_name})",
        "curves": {
            "FrontLat": make_slip_curve(0.11, falloff_f, fspeed_f),
            "FrontLong": make_slip_curve(0.095, falloff_f, fspeed_f),
            "RearLat": make_slip_curve(0.10, falloff_r, fspeed_r),
            "RearLong": make_slip_curve(0.095, falloff_r, fspeed_r),
        },
        "front": build_axle(front_sec, "Front"),
        "rear": build_axle(rear_sec, "Rear"),
    }
    return tires_doc, front_sec, rear_sec


# --------------------------------------------------------------------------- Aero (FoxAero v1)

def zero_rake():
    return {"noseDown": [0.0, 0.0, 0.0], "noseUp": [0.0, 0.0, 0.0]}


def zero_yaw(sideways=0.4):
    return {"sideways": sideways, "peakDeg": 0.0, "peakMult": 1.0}


def default_directional(side=0.3, vert=0.4, back=0.2):
    return {
        "left": [side, 0.0, 0.0],
        "right": [-side, 0.0, 0.0],
        "up": [0.0, -vert, 0.0],
        "down": [0.0, vert, 0.0],
        "back": [0.0, 0.0, back],
    }


def parse_2dlut(text: str) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """CSP .2Dlut: a header row of x values, then rows of y and values. Returns (xs, ys, values[y, x])."""
    rows = [[float(v) for v in line.split()] for line in text.splitlines() if line.strip()]
    table = np.array(rows[1:])
    return np.array(rows[0]), table[:, 0], table[:, 1:]


def eval_2dlut(lut, x: float, y: float) -> float:
    xs, ys, values = lut
    return float(np.interp(y, ys, [np.interp(x, xs, row) for row in values]))


def static_ride_heights(data_files: dict[str, bytes]) -> tuple[float, float]:
    """Height of AC's ride pickup points at rest: tire radius - hub height over the CoM - pickup depth."""
    car = parse_ini(data_files["car.ini"].decode("latin-1"))["RIDE"]
    sus = parse_ini(data_files["suspensions.ini"].decode("latin-1"))
    tyres = parse_ini(data_files["tyres.ini"].decode("latin-1"))
    return tuple(get_float(tyres[axle], "RADIUS") - get_float(sus[axle], "BASEY")
                 + get_float(car, f"PICKUP_{axle}_HEIGHT") for axle in ("FRONT", "REAR"))


def build_aero(data_files: dict[str, bytes], layout: dict) -> dict:
    """CSP aero maps: lift, drag and front share over (front, rear) ride height, in m^2.

    The front share acts at the front axle as a height curve; the rear share is a
    quadratic in both ride heights at the rear axle.
    """
    aero_ini = parse_ini(data_files["aero.ini"].decode("latin-1"))
    setup = parse_ini(data_files.get("setup.ini", b"").decode("latin-1"))
    index = int(get_float(setup.get("AEROMAP", {}), "DEFAULT", 0))
    sec = aero_ini.get(f"MAP_{index}")
    if sec is None:
        raise SystemExit("aero.ini has no ride-height maps; cars with wings only are not supported")
    cl_map, cd_map, balance_map = (parse_2dlut(data_files[sec[key]].decode("latin-1"))
                                   for key in ("MAP_CL_RH", "MAP_CD_RH", "MAP_BALANCE_RH"))
    cl_mult, cd_mult = get_float(sec, "CL_MULT", 1.0), get_float(sec, "CD_MULT", 1.0)
    offset = get_float(sec, "BALANCE_OFFSET", 0.0)
    fronts = np.linspace(max(cl_map[0][0], 0.0), cl_map[0][-1], 17)
    rears = np.linspace(max(cl_map[1][0], 0.0), cl_map[1][-1], 17)

    hf, hr = (g.ravel() for g in np.meshgrid(fronts, rears, indexing="ij"))
    cl = cl_mult * np.array([eval_2dlut(cl_map, f, r) for f, r in zip(hf, hr)])
    cd = cd_mult * np.array([eval_2dlut(cd_map, f, r) for f, r in zip(hf, hr)])
    share = offset + np.array([eval_2dlut(balance_map, f, r) for f, r in zip(hf, hr)])

    front = (cl * share).reshape(len(fronts), len(rears)).mean(axis=1)
    rear_terms = np.stack([np.ones_like(hf), hr, hr * hr, hf, hf * hf], axis=1)
    rear, *_ = np.linalg.lstsq(rear_terms, -(cl * (1.0 - share)), rcond=None)
    drag, *_ = np.linalg.lstsq(np.stack([np.ones_like(hf), 0.5 * (hf + hr), hr - hf], axis=1), cd, rcond=None)
    fit_error = np.abs(np.repeat(front, len(rears)) - rear_terms @ rear - cl).max() / cl.max()
    print(f"  Aero map {index} \"{sec.get('NAME', '')}\": Cl*A {cl.min():.2f}..{cl.max():.2f} m^2, "
          f"front share {share.min():.2f}..{share.max():.2f}, worst fit error {fit_error:.1%}")

    yaw_pts = parse_lut(data_files[sec["MAP_YAW_CL"]].decode("latin-1"))
    yaw = {"sideways": 0.3, "peakDeg": yaw_pts[-2][0], "peakMult": yaw_pts[-2][1]}
    front_z, rear_z = layout["wheels"]["fl"]["center"][2], layout["wheels"]["rl"]["center"][2]
    max_height = round(float(max(fronts[-1], rears[-1])), 4)
    front_ref = float(front.max())
    rake, still = zero_rake(), zero_yaw(0.0)
    return {
        "format": "FoxAero",
        "version": 1,
        "source": f"aero.ini MAP_{index} \"{sec.get('NAME', '')}\" (ride-height maps)",
        "airDensity": AIR_DENSITY,
        "staticRideHeight": [round(h, 4) for h in static_ride_heights(data_files)],
        "frontAxleZ": round(front_z, 5),
        "rearAxleZ": round(rear_z, 5),
        "frontWing": {
            "center": [0.0, 0.2, round(front_z, 4)],
            "drag": 0.0,
            "lift": round(-front_ref, 5),
            "rakeDrag": rake,
            "rakeLift": rake,
            "yaw": yaw,
            "directional": default_directional(0.2, 0.4, 0.15),
            "heightLut": {"range": [round(float(fronts[0]), 4), round(float(fronts[-1]), 4)],
                          "values": [round(float(v) / front_ref, 5) for v in front]},
        },
        "rearWing": {
            "center": [0.0, 0.8, round(rear_z, 4)],
            "drag": 0.0,
            "lift": 0.0,
            "rakeDrag": rake,
            "rakeLift": rake,
            "yaw": still,
            "directional": default_directional(0.3, 0.4, 0.2),
        },
        "body": {
            "center": [0.0, 0.35, 0.0],
            "drag": round(float(drag[0]), 5),
            "lift": 0.0,
            "rakeDrag": rake,
            "rakeLift": rake,
            "directional": default_directional(1.4, 0.8, 0.7),
            "dragHeightAvg": round(float(drag[1]), 4),
            "dragHeightDiff": round(float(drag[2]), 4),
            "maxHeight": max_height,
        },
        "diffuser": {
            "center": [0.0, 0.1, round(rear_z, 4)],
            "lift": round(float(rear[0]), 5),
            "yaw": yaw,
            "rearHeight": [0.0, round(float(rear[1]), 4), round(float(rear[2]), 3)],
            "frontHeight": [0.0, round(float(rear[3]), 4), round(float(rear[4]), 3), round(float(fronts[-1]), 4)],
            "rake": [0.0, 0.0, 0.0],
            "limits": [0.0, round(float(rears[-1]), 4), 0.05],
            "stall": [0.0, 0.0],
            "undertrayHalfWidth": 0.75,
        },
    }


# --------------------------------------------------------------------------- vehicle.json

def rotate_about(point: np.ndarray, origin: np.ndarray, axis: np.ndarray, angle: float) -> np.ndarray:
    v = point - origin
    c, s = math.cos(angle), math.sin(angle)
    return origin + v * c + np.cross(axis, v) * s + axis * np.dot(axis, v) * (1.0 - c)


def coilover_motion_ratio(axle: dict[str, str], coilover: dict[str, str]) -> float:
    """Damper travel per wheel travel of a CSP COSMIC double wishbone with a rocker, at the design position.

    Points are relative to the wheel center: the hub's (POS_B of DJ*) move with the
    upright, the rocker's turn about its hinge, the rest are fixed to the chassis.
    """
    def point(sec, key):
        return np.array(get_vec3(sec, key))

    links = [(point(axle, f"{name}_POS_A"), point(axle, f"{name}_POS_B"))
             for name in ("DJ0", "DJ1", "DJ2", "DJ3", "STEER_JOINT_0")]
    lengths = [np.linalg.norm(a - b) for a, b in links]
    hinge = point(axle, "HJ0_POS_A")
    axis = point(axle, "HJ0_POS_B") - hinge
    axis /= np.linalg.norm(axis)
    push_rocker, push_hub = point(axle, "DJ4_POS_A"), point(axle, "DJ4_POS_B")
    push_length = np.linalg.norm(push_rocker - push_hub)
    spring_chassis, spring_rocker = point(coilover, "POS_A"), point(coilover, "POS_B")

    def hub_point(p, q, height):
        """q: hub x, z offset and small rotation vector."""
        return p + np.array([q[0], height, q[1]]) + np.cross(q[2:5], p)

    def residual(q, height):
        out = [np.linalg.norm(a - hub_point(b, q, height)) - length for (a, b), length in zip(links, lengths)]
        out.append(np.linalg.norm(rotate_about(push_rocker, hinge, axis, q[5])
                                  - hub_point(push_hub, q, height)) - push_length)
        return np.array(out)

    def spring_length(height):
        q = np.zeros(6)
        for _ in range(8):
            r = residual(q, height)
            jacobian = np.stack([(residual(q + step, height) - r) / 1e-6 for step in np.eye(6) * 1e-6], axis=1)
            q -= np.linalg.solve(jacobian, r)
        return np.linalg.norm(rotate_about(spring_rocker, hinge, axis, q[5]) - spring_chassis)

    h = 0.005
    return abs(spring_length(h) - spring_length(-h)) / (2.0 * h)


def build_vehicle_json(car_dir: Path, data_files: dict[str, bytes], layout: dict,
                       front_tire_sec: dict, rear_tire_sec: dict, max_steer: float) -> dict:
    car_ini = parse_ini(data_files["car.ini"].decode("latin-1"))
    eng_ini = parse_ini(data_files["engine.ini"].decode("latin-1"))
    drv_ini = parse_ini(data_files["drivetrain.ini"].decode("latin-1"))
    sus_ini = parse_ini(data_files["suspensions.ini"].decode("latin-1"))
    brk_ini = parse_ini(data_files["brakes.ini"].decode("latin-1"))

    ui_path = car_dir / "ui" / "ui_car.json"
    ui_car = json.loads(ui_path.read_text(encoding="utf-8-sig")) if ui_path.is_file() else {}
    car_name = ui_car.get("name", car_ini.get("INFO", {}).get("SCREEN_NAME", car_dir.name))

    # Mass & Inertia (AC INERTIA=w,h,l is an equivalent uniform cuboid)
    mass = get_float(car_ini["BASIC"], "TOTALMASS", 773.0)
    w_box, h_box, l_box = get_vec3(car_ini["BASIC"], "INERTIA", (1.225, 0.6, 4.01))
    ix = mass * (h_box * h_box + l_box * l_box) / 12.0
    iy = mass * (w_box * w_box + l_box * l_box) / 12.0
    iz = mass * (w_box * w_box + h_box * h_box) / 12.0

    wb = get_float(sus_ini["BASIC"], "WHEELBASE", 3.4)
    cg_front = get_float(sus_ini["BASIC"], "CG_LOCATION", 0.45)
    com_z = (cg_front - 0.5) * wb  # relative to axle midpoint
    com_y = abs(get_vec3(car_ini["BASIC"], "GRAPHICS_OFFSET", (0.0, -0.27, 0.0))[1])

    max_boost = get_float(eng_ini.get("TURBO_0", {}), "MAX_BOOST", 0.0)
    torque_curve = [[round(rpm, 1), round(torque * (1.0 + max_boost), 1)]
                    for rpm, torque in parse_lut(data_files["power.lut"].decode("latin-1")) if rpm >= 1.0]

    idle_rpm = get_float(eng_ini["ENGINE_DATA"], "MINIMUM", 3500.0)
    limiter_rpm = get_float(eng_ini["ENGINE_DATA"], "LIMITER", 13050.0)
    eng_inertia = get_float(eng_ini["ENGINE_DATA"], "INERTIA", 0.073)
    coast_rpm = get_float(eng_ini.get("COAST_REF", {}), "RPM", 11000.0)
    coast_tq = get_float(eng_ini.get("COAST_REF", {}), "TORQUE", 110.0)
    coast_rad_s = max(coast_rpm * 2.0 * math.pi / 60.0, 1.0)
    friction_torque = min(15.0, coast_tq)
    friction_per_rad = max(0.01, (coast_tq - friction_torque) / coast_rad_s)

    # Gearbox
    g_sec = drv_ini["GEARS"]
    g_count = int(get_float(g_sec, "COUNT", 8))
    ratios = [round(get_float(g_sec, f"GEAR_{i}"), 4) for i in range(1, g_count + 1)]
    rev_ratio = abs(get_float(g_sec, "GEAR_R", ratios[0]))
    final_drive = get_float(g_sec, "FINAL", 1.08)
    shift_ms = get_float(drv_ini.get("GEARBOX", {}), "CHANGE_UP_TIME", 15.0)
    peak_tq = max(tq for _, tq in torque_curve)
    clutch_tq = max(get_float(drv_ini.get("CLUTCH", {}), "MAX_TORQUE", 652.0), peak_tq * 1.35)
    auto_up = get_float(drv_ini.get("AUTO_SHIFTER", {}), "UP", limiter_rpm * 0.92)
    auto_dn = get_float(drv_ini.get("AUTO_SHIFTER", {}), "DOWN", limiter_rpm * 0.68)

    # Suspension (include half of heave spring/damping into per-wheel rate)
    def axle_susp(sec_name: str, heave_name: str, arb_key: str, rc_height: float):
        s = sus_ini[sec_name]
        h = sus_ini.get(heave_name, {})
        anti_roll = round(get_float(sus_ini.get("ARB", {}), arb_key, 30000.0), 1)
        coilover = sus_ini.get(f"{sec_name}_COILOVER_0")
        if coilover:
            ratio = coilover_motion_ratio(s, coilover)
            print(f"  {sec_name} coilover: {1.0 / ratio:.2f} mm of wheel travel per mm of damper travel")
            to_wheel = ratio * ratio
            return {
                "springRate": round(get_float(coilover, "RATE") * to_wheel, 1),
                "bumpDamping": round(get_float(coilover, "DAMP_BUMP") * to_wheel, 1),
                "reboundDamping": round(get_float(coilover, "DAMP_REBOUND") * to_wheel, 1),
                "fastBumpDamping": round(get_float(coilover, "DAMP_FAST_BUMP") * to_wheel, 1),
                "fastReboundDamping": round(get_float(coilover, "DAMP_FAST_REBOUND") * to_wheel, 1),
                "bumpKnee": round(get_float(coilover, "DAMP_FAST_BUMPTHRESHOLD") / ratio, 4),
                "reboundKnee": round(get_float(coilover, "DAMP_FAST_REBOUNDTHRESHOLD") / ratio, 4),
                "bumpTravel": round(get_float(coilover, "BUMPSTOP_GAP") / ratio, 4),
                "droopTravel": 0.05,
                "bumpStopRate": round(get_float(coilover, "END_RATE") * to_wheel, 1),
                "antiRollRate": anti_roll,
                "rollCenterHeight": rc_height,
            }
        return {
            "springRate": round(get_float(s, "SPRING_RATE", 140000.0) + 0.5 * get_float(h, "SPRING_RATE", 0.0), 1),
            "bumpDamping": round(get_float(s, "DAMP_BUMP", 5000.0) + 0.5 * get_float(h, "DAMP_BUMP", 0.0), 1),
            "reboundDamping": round(get_float(s, "DAMP_REBOUND", 6500.0) + 0.5 * get_float(h, "DAMP_REBOUND", 0.0), 1),
            "bumpTravel": round(min(get_float(s, "PACKER_RANGE", 0.035), 0.045), 4),
            "droopTravel": round(min(get_float(s, "BUMPSTOP_DN", 0.05), 0.055), 4),
            "bumpStopRate": 1200000,
            "antiRollRate": anti_roll,
            "rollCenterHeight": rc_height,
        }

    # Brakes & Steering
    max_brk = get_float(brk_ini["DATA"], "MAX_TORQUE", 5200.0)
    front_share = get_float(brk_ini["DATA"], "FRONT_SHARE", 0.52)
    steer_lock = get_float(car_ini["CONTROLS"], "STEER_LOCK", 250.0)
    steer_ratio = get_float(car_ini["CONTROLS"], "STEER_RATIO", 10.0)
    max_steer_deg = round(min(max_steer, steer_lock / max(steer_ratio, 1.0)), 2)

    # Steering wheel & Mirrors from KN5
    kn5 = Kn5(find_main_kn5(car_dir))
    records, raw_pivots, _wheel_axes, steer_pivot, steer_axis = collect_kn5(kn5)
    wheel_centers = symmetrize_wheel_centers(raw_pivots)
    z_mid = 0.5 * (wheel_centers["fl"][2] + wheel_centers["rl"][2])
    mirrors = fit_mirrors(records, z_mid)

    visual = {
        "body": "body.gltf",
        "wheels": {"fl": "wheel_fl.gltf", "fr": "wheel_fr.gltf", "rl": "wheel_rl.gltf", "rr": "wheel_rr.gltf"},
        "spindles": {"fl": "spindle_fl.gltf", "fr": "spindle_fr.gltf", "rl": "spindle_rl.gltf", "rr": "spindle_rr.gltf"},
    }
    if steer_pivot is not None:
        sp_eng = (steer_pivot - np.array([0.0, 0.0, z_mid])) * np.array([-1.0, 1.0, 1.0])
        sa_eng = steer_axis * np.array([-1.0, 1.0, 1.0])
        sa_eng /= max(np.linalg.norm(sa_eng), 1e-8)
        visual["steeringWheel"] = {
            "mesh": "steering_wheel.gltf",
            "position": rounded(sp_eng, 4),
            "axis": rounded(sa_eng, 4),
            "maxAngleDeg": round(steer_lock, 1),
        }

    # Cameras from car.ini (KN5 ground-plane space -> Engine space: negate X, shift Z by -z_mid)
    g_sec_car = car_ini.get("GRAPHICS", {})
    drv_eye = get_vec3(g_sec_car, "DRIVEREYES", (0.0, 0.735, 0.23))
    bmp_cam = get_vec3(g_sec_car, "BUMPER_CAMERA_POS", (0.0, 0.124, 2.91))
    cameras = {
        "driver": [round(-drv_eye[0], 4), round(drv_eye[1], 4), round(drv_eye[2] - z_mid, 4)],
        "bumper": [round(-bmp_cam[0], 4), round(bmp_cam[1] + 0.15, 4), round(bmp_cam[2] - z_mid, 4)],
    }

    notes = [
        f"Visuals, layout.json and textures are generated by Tools/External/AC/import_ac_vehicle.py from the source's {car_dir.name}.",
        "Physics (tires.json, aero.json, vehicle.json) are generated by Tools/External/AC/export_ac_physics.py from its data.acd.",
        "Not modelled: battery charge, regenerative braking, driver-selected aero modes, tire temperature/wear/pressure, brake temperature.",
    ]
    if "kers_torque.lut" in data_files:
        notes.append("Not modelled: the hybrid motor (kers_torque.lut).")
    # One driven axle per vehicle: an all-wheel-drive car drives the axle that takes the larger share.
    traction = drv_ini.get("TRACTION", {}).get("TYPE", "RWD").upper()
    front_share_drive = get_float(drv_ini.get("AWD", {}), "FRONT_SHARE", 0.0)
    front_driven = traction == "FWD" or (traction.startswith("AWD") and front_share_drive > 50.0)
    diff_sec, diff_prefix = drv_ini["DIFFERENTIAL"], ""
    if traction.startswith("AWD"):
        diff_sec, diff_prefix = drv_ini["AWD"], "FRONT_DIFF_" if front_driven else "REAR_DIFF_"
        notes.append(f"All-wheel drive in the source ({front_share_drive:g}% front); here the "
                     f"{'front' if front_driven else 'rear'} axle gets all of the torque.")

    return {
        "name": car_name,
        "_notes": notes,
        "layout": "layout.json",
        "tires": "tires.json",
        "visual": visual,
        "chassis": {
            "mass": round(mass, 1),
            "centerOfMass": [0.0, round(com_y, 4), round(com_z, 4)],
            "inertia": [round(ix, 1), round(iy, 1), round(iz, 1)],
        },
        "aero": "aero.json",
        "cameras": cameras,
        "mirrors": mirrors,
        "front": {
            "suspension": axle_susp("FRONT", "HEAVE_FRONT", "FRONT", 0.03),
            "relaxationLengthLat": round(max(0.25, get_float(front_tire_sec, "RELAXATION_LENGTH", 0.25)), 4),
            "camberDeg": round(get_float(sus_ini["FRONT"], "STATIC_CAMBER", -2.7), 2),
            "wheelInertia": round(get_float(front_tire_sec, "ANGULAR_INERTIA", 1.7), 3),
            "maxBrakeTorque": round(max_brk * front_share, 1),
            "maxSteerAngleDeg": max_steer_deg,
            "ackermann": 0.4,
            "driven": front_driven,
        },
        "rear": {
            "suspension": axle_susp("REAR", "HEAVE_REAR", "REAR", 0.05),
            "relaxationLengthLat": round(max(0.25, get_float(rear_tire_sec, "RELAXATION_LENGTH", 0.25)), 4),
            "camberDeg": round(get_float(sus_ini["REAR"], "STATIC_CAMBER", -1.8), 2),
            "wheelInertia": round(get_float(rear_tire_sec, "ANGULAR_INERTIA", 1.97), 3),
            "maxBrakeTorque": round(max_brk * (1.0 - front_share), 1),
            "handbrakeTorque": 0,
            "driven": not front_driven,
        },
        "engine": {
            "torqueCurve": torque_curve,
            "idleRpm": round(idle_rpm, 1),
            "limiterRpm": round(limiter_rpm, 1),
            "inertia": round(eng_inertia, 4),
            "frictionTorque": round(friction_torque, 2),
            "frictionPerRad": round(friction_per_rad, 4),
        },
        "gearbox": {
            "ratios": ratios,
            "reverseRatio": round(rev_ratio, 4),
            "finalDrive": round(final_drive, 4),
            "efficiency": 0.94,
            "shiftTime": round(max(0.015, shift_ms * 0.001), 4),
            "clutchMaxTorque": round(clutch_tq, 1),
            "autoUpshiftRpm": round(auto_up, 1),
            "autoDownshiftRpm": round(auto_dn, 1),
        },
        "differential": {
            "preload": round(get_float(diff_sec, f"{diff_prefix}PRELOAD", 25.0), 1),
            "powerLock": round(get_float(diff_sec, f"{diff_prefix}POWER", 0.27), 3),
            "coastLock": round(get_float(diff_sec, f"{diff_prefix}COAST", 0.45), 3),
        },
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("car_dir", type=Path, help="Assetto Corsa car directory")
    ap.add_argument("--out", type=Path, required=True, help="Output FoxEngine vehicle directory (must contain layout.json)")
    ap.add_argument("--compound", type=int, default=None, help="Tyre compound index (default: COMPOUND_DEFAULT)")
    ap.add_argument("--max-steer", type=float, default=16.0,
                    help="Cap on the road-wheel lock in degrees (default: 16, a realistic F1 lock)")
    ap.add_argument("--class", dest="racing_class",
                    help="Racing class, an id of Cars.CLASSES in Game/Cars.lua (default: the one in the existing vehicle.json)")
    args = ap.parse_args()
    definition = args.out / "vehicle.json"
    previous = json.loads(definition.read_text(encoding="utf-8")) if definition.is_file() else {}
    racing_class = args.racing_class or previous.get("game", {}).get("class")
    if not racing_class:
        raise SystemExit("A new car needs --class")

    layout_path = args.out / "layout.json"
    if not layout_path.is_file():
        raise SystemExit(f"Missing {layout_path}; run import_ac_vehicle.py first")
    layout = json.loads(layout_path.read_text(encoding="utf-8"))
    data_files = load_car_data(args.car_dir)

    tires_doc, front_sec, rear_sec = build_tires(data_files, args.compound)
    aero_doc = build_aero(data_files, layout)
    veh_doc = build_vehicle_json(args.car_dir, data_files, layout, front_sec, rear_sec, args.max_steer)

    (args.out / "tires.json").write_text(json.dumps(tires_doc, indent=2), encoding="ascii")
    (args.out / "aero.json").write_text(json.dumps(aero_doc, indent=2), encoding="ascii")
    veh_doc["game"] = {**previous.get("game", {}), "class": racing_class}
    if "audio" in previous:  # import_ac_audio.py owns the sound
        veh_doc["audio"] = previous["audio"]
    definition.write_text(json.dumps(veh_doc, indent=2), encoding="ascii")

    # Sanity summary
    cl_total = -(aero_doc["frontWing"]["lift"] + aero_doc["rearWing"]["lift"] + aero_doc["diffuser"]["lift"])
    cd_total = aero_doc["frontWing"]["drag"] + aero_doc["rearWing"]["drag"] + aero_doc["body"]["drag"]
    peak_kw = max(rpm * tq * 2.0 * math.pi / 60000.0 for rpm, tq in veh_doc["engine"]["torqueCurve"])
    r_rear = layout["wheels"]["rl"]["radius"]
    top_ratio = veh_doc["gearbox"]["ratios"][-1] * veh_doc["gearbox"]["finalDrive"]
    v_redline_kmh = (veh_doc["engine"]["limiterRpm"] / 60.0) / top_ratio * (2.0 * math.pi * r_rear) * 3.6
    print(f"Wrote {args.out / 'tires.json'}, aero.json, vehicle.json")
    print(f"  Mass: {veh_doc['chassis']['mass']} kg, CoM: {veh_doc['chassis']['centerOfMass']}, I: {veh_doc['chassis']['inertia']}")
    print(f"  Power: {peak_kw:.0f} kW ({peak_kw * 1.341:.0f} bhp), limiter {veh_doc['engine']['limiterRpm']} rpm, redline in top gear = {v_redline_kmh:.0f} km/h")
    print(f"  Aero: Cl*A = {cl_total:.2f} m^2, Cd*A = {cd_total:.2f} m^2 (L/D = {cl_total / max(cd_total, 1e-6):.2f})")
    print(f"  Tires: {tires_doc['source']}, F mu={tires_doc['front']['lateral']['mu']:.2f}, R mu={tires_doc['rear']['lateral']['mu']:.2f}")
    print(f"  Mirrors: {len(veh_doc['mirrors'])}, Steering wheel: {'yes' if 'steeringWheel' in veh_doc['visual'] else 'no'}")


if __name__ == "__main__":
    main()
