"""
File:        test_fake_drive.py
Module:      ML / tests
Description: Checks the made-up drive: every row, sent as a tel message, passes the ingest
             Function's checks, and the drive's totals are realistic for a 2008 Fit.
Author(s):   Evan Sipple
Created:     2026-12-03
Revision:    0.1, 2026-12-03, first tests
"""

import csv
import json
from datetime import datetime, timezone

import fake_drive
from shared.ingest import parse_message

DEVICE = "C82E18ACA46C"
NOW = datetime(2026, 12, 4, 18, 0, 0, tzinfo=timezone.utc)


def test_csv_matches_generator():
    """The committed CSV is what the generator makes, so nobody edits it by hand."""
    with fake_drive.OUT_PATH.open(newline="") as f:
        saved = [{k: float(v) for k, v in row.items()} for row in csv.DictReader(f)]
    fresh = [{k: float(v) for k, v in row.items()} for row in fake_drive.make_drive()]
    assert saved == fresh


def test_firmware_header_matches_generator():
    """The board's compiled-in table is the same drive as the CSV."""
    rows = fake_drive.make_drive()
    assert fake_drive.HEADER_PATH.read_text() == fake_drive.firmware_header(rows)


def test_every_row_is_a_valid_tel_message():
    start = int(NOW.timestamp()) - 2000
    for seq, row in enumerate(fake_drive.make_drive()):
        msg = {"v": 1, "id": DEVICE, "t": "tel", "seq": seq, "ts": start + row["elapsed_s"],
               "lat": 40.82, "lon": -96.70, "fa": 1, "spd": row["spd"], "rpm": row["rpm"],
               "fuel": row["fuel"], "maf": row["maf"]}
        payload = json.dumps(msg, separators=(",", ":")).encode()
        assert len(payload) <= 200  # E13
        parse_message(payload, DEVICE, NOW)  # raises if ingest would drop it


def test_drive_is_realistic():
    totals = fake_drive.summary(fake_drive.make_drive())
    assert 25 <= totals["mpg"] <= 34        # between the Fit's EPA city and highway ratings
    assert totals["fuel_end"] < totals["fuel_start"]
    assert 8 <= totals["miles"] <= 10
