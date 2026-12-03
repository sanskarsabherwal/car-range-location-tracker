"""
File:        fake_drive.py
Module:      ML / development data
Description: Generates one made-up drive in a 2008 Honda Fit, one row per 10 s tel message
             (MS2 E1): speed, RPM, fuel level and mass air flow. The board plays it back in
             order in place of real OBD-II data until CAN works (plan, pre-demo step 3), and
             the cloud can use it to test trip processing. Speed, RPM, air flow and fuel are
             computed from each other, so the trip's MPG comes out realistic.
             Run: python cloud/ml/fake_drive.py  (writes cloud/ml/data/fake_drive.csv and
             the firmware table car_range_location_tracker/include/fake_drive.h)
             Development only; never deployed.
Author(s):   Evan Sipple
Created:     2026-12-03
Revision:    0.2, 2026-12-03, also writes the firmware header
"""

import csv
from pathlib import Path

import numpy as np

# Seconds per row: one tel message every 10 s. Source: MS2 E1 / §9.5.
ROW_PERIOD_S = 10

# Simulation step inside a row, s. Rows hold 10 s averages of these (MS2 §9.5: spd and maf
# are 10 s averages).
STEP_S = 1

# Drive plan: (seconds, speed at the end of the segment in mph). Speed changes linearly
# within a segment. Our choice: a ~17 minute Lincoln-style drive with stops, a 40 mph
# arterial, and a short 62 mph highway stretch.
SEGMENTS = [
    (30, 0),    # engine on, idling
    (20, 25), (60, 25), (20, 0), (30, 0),         # city block, stop sign
    (30, 40), (120, 40), (20, 0), (40, 0),        # arterial, red light
    (40, 62), (240, 62), (30, 35),                # highway on-ramp and cruise, exit
    (90, 35), (20, 0), (30, 0),                   # back road, light
    (20, 25), (60, 25), (20, 0), (30, 0),         # last block, parked with engine on
]

# Engine idle speed, rpm. Typical warm idle for the Fit's 1.5 L L15A (our assumption).
IDLE_RPM = 750

# Engine rpm per mph in each gear of the 5-speed automatic, with the top speed of each
# gear, mph. Our approximation, chosen so 62 mph cruises near 2600 rpm.
GEARS = [(12, 120), (25, 75), (38, 55), (50, 48), (200, 42)]

# Extra rpm per mph/s of acceleration (the transmission holds a lower ratio while
# accelerating). Our choice.
ACCEL_RPM_PER_MPHPS = 150

# Air flow model, g/s. Idle air flow for a warm 1.5 L engine, plus cruise terms (rolling
# resistance ~ speed, aerodynamic drag ~ speed squared) and an acceleration term. Tuned so
# steady 62 mph gives ~36 MPG and the whole drive lands near the Fit's EPA combined 30 MPG
# (FuelEconomy.gov ID 24920: 27 city / 34 highway / 30 combined).
IDLE_MAF_GPS = 2.5
MAF_PER_MPH = 0.2
MAF_PER_MPH2 = 0.0018
MAF_PER_ACCEL = 0.5         # g/s per (mph/s x mph)
DECEL_MAF_SHARE = 0.4       # share of cruise air flow while slowing (light throttle)

# Fuel from air: stoichiometric air-fuel ratio of gasoline, and gasoline density.
# Sources: AFR 14.7 is the standard stoichiometric ratio for gasoline; 6.17 lb/gal
# (2799 g/gal) is the density used by the common OBD-II MPG formula
# MPG = 7.718 x VSS(km/h) / MAF(g/s). TODO(Evan): cite a primary source for both in docs/.
AIR_FUEL_RATIO = 14.7
GASOLINE_G_PER_GAL = 2799.0

# Fuel tank capacity, US gal (cloud/sql/seed_vehicles.sql; TODO there to confirm it).
TANK_GAL = 10.8

# Fuel level at the start of the drive, %.
START_FUEL_PCT = 62.7

# PID 0x2F step: the level is one byte, A x 100 / 255 %. Source: SAE J1979.
FUEL_STEP_PCT = 100 / 255

# Sensor noise, one standard deviation. Our choice, small enough to keep the drive smooth.
NOISE_SPD_MPH = 0.3
NOISE_RPM = 25
NOISE_MAF_SHARE = 0.03

OUT_PATH = Path(__file__).resolve().parent / "data" / "fake_drive.csv"
HEADER_PATH = (Path(__file__).resolve().parents[2] / "car_range_location_tracker" / "include"
               / "fake_drive.h")


def speed_profile() -> np.ndarray:
    """Speed every STEP_S seconds, mph, following SEGMENTS."""
    speeds = []
    current = 0.0
    for duration_s, end_mph in SEGMENTS:
        steps = duration_s // STEP_S
        speeds.extend(np.linspace(current, end_mph, steps, endpoint=False) + 0.0)
        current = float(end_mph)
    return np.array(speeds)


def engine_rpm(speed_mph: float, accel_mphps: float) -> float:
    """Engine rpm for a speed and acceleration (gear chosen by speed)."""
    if speed_mph < 1:
        return IDLE_RPM
    ratio = next(r for top, r in GEARS if speed_mph <= top)
    return max(IDLE_RPM, speed_mph * ratio + ACCEL_RPM_PER_MPHPS * max(accel_mphps, 0))


def air_flow(speed_mph: float, accel_mphps: float) -> float:
    """Mass air flow, g/s, for a speed and acceleration."""
    if speed_mph < 1:
        return IDLE_MAF_GPS
    cruise = IDLE_MAF_GPS + MAF_PER_MPH * speed_mph + MAF_PER_MPH2 * speed_mph ** 2
    if accel_mphps < 0:
        return max(IDLE_MAF_GPS, cruise * DECEL_MAF_SHARE)
    return cruise + MAF_PER_ACCEL * accel_mphps * speed_mph


def make_drive(seed: int = 438) -> list:
    """
    make_drive: Builds the drive, one row per tel message.
    seed:    random seed, so the same file is produced every time
    returns: list of dicts with elapsed_s, spd (mph), rpm, fuel (%), maf (g/s)
    """
    rng = np.random.default_rng(seed)
    speed = speed_profile()
    accel = np.gradient(speed, STEP_S)
    rpm = np.array([engine_rpm(v, a) for v, a in zip(speed, accel)])
    maf = np.array([air_flow(v, a) for v, a in zip(speed, accel)])

    per_row = ROW_PERIOD_S // STEP_S
    rows = []
    fuel_gal = START_FUEL_PCT / 100 * TANK_GAL
    for start in range(0, len(speed) - per_row + 1, per_row):
        window = slice(start, start + per_row)
        # Fuel burned in this 10 s window comes from the true (noise-free) air flow.
        fuel_gal -= maf[window].sum() * STEP_S / AIR_FUEL_RATIO / GASOLINE_G_PER_GAL
        fuel_pct = round(fuel_gal / TANK_GAL * 100 / FUEL_STEP_PCT) * FUEL_STEP_PCT

        spd = max(0.0, speed[window].mean() + rng.normal(0, NOISE_SPD_MPH))
        if speed[window].max() < 1:
            spd = 0.0  # a stopped car reads exactly 0
        rows.append({
            "elapsed_s": start * STEP_S + ROW_PERIOD_S,
            "spd": round(float(spd), 1),
            "rpm": int(round(rpm[window].mean() + rng.normal(0, NOISE_RPM))),
            "fuel": round(float(fuel_pct), 2),
            "maf": round(float(maf[window].mean() * (1 + rng.normal(0, NOISE_MAF_SHARE))), 2),
        })
    return rows


def summary(rows: list) -> dict:
    """Trip totals computed the way trip processing will (E4), for checking the data."""
    hours = len(rows) * ROW_PERIOD_S / 3600
    miles = float(sum(r["spd"] for r in rows)) * ROW_PERIOD_S / 3600
    gallons = (float(sum(r["maf"] for r in rows)) * ROW_PERIOD_S / AIR_FUEL_RATIO
               / GASOLINE_G_PER_GAL)
    return {"rows": len(rows), "minutes": round(hours * 60, 1), "miles": round(miles, 2),
            "gallons": round(gallons, 3), "mpg": round(miles / gallons, 1),
            "fuel_start": rows[0]["fuel"], "fuel_end": rows[-1]["fuel"]}


def firmware_header(rows: list) -> str:
    """
    firmware_header: Turns the drive into a C++ header the board compiles in, so the board
                     and the CSV always hold the same rows.
    rows:    rows from make_drive()
    returns: header file text
    """
    lines = [
        "// fake_drive.h: made-up 2008 Fit drive the board plays back in place of OBD-II data",
        "// until CAN works (pre-demo). One row per 10 s tel message.",
        "// GENERATED by cloud/ml/fake_drive.py, same rows as cloud/ml/data/fake_drive.csv.",
        "// Do not edit by hand: change fake_drive.py and run it again.",
        "",
        "#pragma once",
        "",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
        "// spd: mph, 10 s average (PID 0x0D); rpm (PID 0x0C); fuel: % (PID 0x2F);",
        "// maf: g/s, 10 s average (PID 0x10)",
        "struct FakeDriveRow {",
        "    float spd;",
        "    uint16_t rpm;",
        "    float fuel;",
        "    float maf;",
        "};",
        "",
        "static const FakeDriveRow FAKE_DRIVE[] = {",
    ]
    lines += [f"    {{{r['spd']:.1f}f, {r['rpm']}, {r['fuel']:.2f}f, {r['maf']:.2f}f}},"
              for r in rows]
    lines += [
        "};",
        "",
        "static const size_t FAKE_DRIVE_ROWS = sizeof(FAKE_DRIVE) / sizeof(FAKE_DRIVE[0]);",
        "",
    ]
    return "\n".join(lines)


def main() -> None:
    """Writes the drive to OUT_PATH and HEADER_PATH and prints its totals."""
    rows = make_drive()
    OUT_PATH.parent.mkdir(exist_ok=True)
    with OUT_PATH.open("w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    HEADER_PATH.write_text(firmware_header(rows), newline="\n")
    print(f"Wrote {OUT_PATH}")
    print(f"Wrote {HEADER_PATH}")
    print(summary(rows))


if __name__ == "__main__":
    main()
