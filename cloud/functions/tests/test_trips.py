"""
File:        test_trips.py
Module:      cloud / tests
Description: Tests for shared/trips.py (splitting, sums, checks) and shared/trip_job.py (one
             processing pass, against a fake database). No Azure or database needed.
Author(s):   Evan Sipple
Created:     2026-12-14
Revision:    0.1, 2026-12-14, first tests
"""

import csv
from datetime import datetime, timedelta
from pathlib import Path

import pytest

from shared import trips as tr
from shared.trip_job import process_device

DEVICE = "A4CF12345678"
T0 = datetime(2026, 12, 14, 15, 0, 0)  # naive UTC, as SQL returns it
FAKE_DRIVE_CSV = Path(__file__).resolve().parents[2] / "ml" / "data" / "fake_drive.csv"


def tel(seconds, spd=30.0, maf=10.0, rpm=1900.0, lat=40.82, lon=-96.70, fa=3, fuel=55.0, seq=0):
    """A tel row `seconds` after T0."""
    return tr.TelRow(ts=T0 + timedelta(seconds=seconds), seq=seq, spd=spd, rpm=rpm, maf=maf,
                     lat=lat, lon=lon, fa=fa, fuel=fuel)


def drive(start_s, count, **kw):
    """`count` tel rows 10 s apart, starting `start_s` after T0."""
    return [tel(start_s + 10 * i, seq=i, **kw) for i in range(count)]


def park(seconds, **kw):
    return tr.ParkRow(ts=T0 + timedelta(seconds=seconds), **kw)


def fake_drive_rows():
    """cloud/ml/data/fake_drive.csv as one trip of tel rows (the dashboard's demo drive)."""
    with FAKE_DRIVE_CSV.open() as f:
        return [tel(int(r["elapsed_s"]), spd=float(r["spd"]), rpm=float(r["rpm"]),
                    maf=float(r["maf"]), fuel=float(r["fuel"]), seq=i)
                for i, r in enumerate(csv.DictReader(f))]


# ---- summarize: the numbers ----

def test_fake_drive_matches_dashboard():
    # The dashboard README gives 8.58 mi and 28.6 MPG for the same drive.
    s = tr.summarize(tr.Trip(tels=fake_drive_rows()))
    assert round(s.distance_mi, 2) == 8.58
    assert round(s.mpg, 1) == 28.6
    assert s.features.length_s == 950


def test_mpg_by_hand():
    # 30 mph for 10 s = 1/12 mi; 10 g/s for 10 s = 100 g air = 100/14.7/2799 gal
    s = tr.summarize(tr.Trip(tels=drive(0, 60)))
    assert s.distance_mi == pytest.approx(5.0)
    assert s.fuel_gal == pytest.approx(60 * 100 / 14.7 / 2799)
    assert s.mpg == pytest.approx(5.0 / s.fuel_gal)


def test_start_and_end_times():
    s = tr.summarize(tr.Trip(tels=drive(100, 3)))
    assert s.start_ts == T0 + timedelta(seconds=90)  # start of the first 10 s window
    assert s.end_ts == T0 + timedelta(seconds=120)


def test_short_trip_has_no_mpg():
    s = tr.summarize(tr.Trip(tels=drive(0, 2, spd=5.0)))  # 0.028 mi
    assert s.distance_mi < tr.MIN_MPG_TRIP_MI
    assert s.mpg is None


def test_no_fuel_used_has_no_mpg():
    assert tr.summarize(tr.Trip(tels=drive(0, 60, maf=0.0))).mpg is None


def test_positions_and_park_position_wins():
    tels = [tel(0, lat=None, lon=None), tel(10, lat=40.1, lon=-96.1), tel(20, lat=40.2, lon=-96.2)]
    s = tr.summarize(tr.Trip(tels=tels))
    assert (s.start_lat, s.start_lon, s.end_lat, s.end_lon) == (40.1, -96.1, 40.2, -96.2)
    s = tr.summarize(tr.Trip(tels=tels, park=park(90, lat=40.3, lon=-96.3, fuel=50.0)))
    assert (s.end_lat, s.end_lon, s.end_fuel_pct) == (40.3, -96.3, 50.0)


def test_no_gps_at_all():
    s = tr.summarize(tr.Trip(tels=drive(0, 60, lat=None, lon=None, fuel=None)))
    assert s.start_lat is None and s.end_lat is None
    assert s.gps_mi is None and s.end_fuel_pct is None
    assert not tr.gps_disagrees(s)


# ---- GPS cross-check ----

def moving(count, mph, gps_mph, **kw):
    """Rows heading north at `gps_mph` by GPS while the car reports `mph`."""
    deg_per_row = gps_mph * 10 / 3600 / 69.05  # 69.05 mi per degree of latitude
    return [tel(10 * i, spd=mph, lat=40.0 + deg_per_row * i, lon=-96.7, seq=i, **kw)
            for i in range(count)]


def test_gps_agrees():
    s = tr.summarize(tr.Trip(tels=moving(120, 30, 30)))
    assert s.gps_mi == pytest.approx(s.distance_mi, rel=0.02)
    assert not tr.gps_disagrees(s)


def test_gps_disagrees():
    assert tr.gps_disagrees(tr.summarize(tr.Trip(tels=moving(120, 30, 20))))


def test_gps_check_skipped_with_old_fixes():
    s = tr.summarize(tr.Trip(tels=moving(120, 30, 20, fa=600)))
    assert s.gps_mi is None and not tr.gps_disagrees(s)


# ---- split_trips ----

def test_gap_splits_trips():
    trips = tr.split_trips(drive(0, 30) + drive(300 + 20 * 60, 20), [])
    assert [len(t.tels) for t in trips] == [30, 20]


def test_restart_gap_stays_one_trip():
    # A board restart: 2 min with no tel, and seq back to 0 (main.cpp telSeq)
    trips = tr.split_trips(drive(0, 30) + drive(290 + 120, 10), [])
    assert [len(t.tels) for t in trips] == [40]


def test_park_ends_trip():
    trips = tr.split_trips(drive(0, 10) + drive(200, 10), [park(150)])
    assert [len(t.tels) for t in trips] == [10, 10]
    assert trips[0].park is not None and trips[1].park is None


def test_park_in_same_second_ends_the_trip_before_it():
    trips = tr.split_trips(drive(0, 10) + [tel(100)], [park(90)])
    assert [len(t.tels) for t in trips] == [10, 1]


def test_park_with_no_trip_is_ignored():
    assert len(tr.split_trips(drive(100, 5), [park(0)])) == 1


def test_split_sorts_rows():
    rows = drive(0, 10)
    assert [t.ts for t in tr.split_trips(rows[::-1], [])[0].tels] == [t.ts for t in rows]


# ---- is_finished / plan_trips ----

def test_trip_still_driving_is_not_finished():
    trip = tr.Trip(tels=drive(0, 10))
    now = trip.end_ts + timedelta(seconds=30)
    assert not tr.is_finished(trip, True, trip.end_ts, now)
    assert tr.is_finished(trip, True, trip.end_ts, trip.end_ts + timedelta(seconds=301))


def test_backlog_upload_is_not_cut():
    # Old ts, but rows still arriving: the board is uploading after an outage
    trip = tr.Trip(tels=drive(0, 10))
    now = trip.end_ts + timedelta(hours=2)
    assert not tr.is_finished(trip, True, now - timedelta(seconds=20), now)


def test_park_or_later_trip_finishes_a_trip():
    trip = tr.Trip(tels=drive(0, 10), park=park(200))
    assert tr.is_finished(trip, True, trip.end_ts, trip.end_ts)
    assert tr.is_finished(tr.Trip(tels=drive(0, 10)), False, None, T0)


def test_plan_new_trips_leaves_the_running_one():
    tels = drive(0, 30) + drive(2000, 30) + drive(4000, 5)
    now = T0 + timedelta(seconds=4060)
    plan = tr.plan_trips(None, tels, [], now - timedelta(seconds=5), now)
    assert plan.update is None
    assert [len(t.tels) for t in plan.new] == [30, 30]


def test_plan_skips_the_stored_trip():
    tels = drive(0, 30) + drive(2000, 30)
    first = tr.Trip(tels=tels[:30])
    stored = tr.StoredTrip(1, first.start_ts, first.end_ts)
    now = T0 + timedelta(hours=3)
    plan = tr.plan_trips(stored, tels, [], now - timedelta(hours=2), now)
    assert plan.update is None
    assert [len(t.tels) for t in plan.new] == [30]


def test_plan_late_rows_extend_the_stored_trip():
    # 30 rows were processed, then 20 more of the same trip arrived after an outage
    tels = drive(0, 50)
    first = tr.Trip(tels=tels[:30])
    stored = tr.StoredTrip(7, first.start_ts, first.end_ts)
    now = T0 + timedelta(hours=1)
    plan = tr.plan_trips(stored, tels, [], now - timedelta(minutes=10), now)
    assert plan.update is not None and len(plan.update.tels) == 50
    assert plan.new == []


def test_plan_nothing_to_do():
    plan = tr.plan_trips(None, [], [], None, T0)
    assert plan.update is None and plan.new == []


# ---- model and low range ----

def test_counts_for_model():
    assert tr.counts_for_model(1.0, 30.0)
    assert not tr.counts_for_model(0.9, 30.0)
    assert not tr.counts_for_model(5.0, None)


def test_low_range():
    assert tr.range_mi(50, 10.8, 30) == pytest.approx(162)
    assert tr.is_low_range(10, 10.8, 30, 50)  # 32.4 mi
    assert not tr.is_low_range(50, 10.8, 30, 50)
    assert not tr.is_low_range(None, 10.8, 30, 50)


# ---- SQL ----

def test_insert_sql_params_match_placeholders():
    s = tr.summarize(tr.Trip(tels=fake_drive_rows()))
    st = tr.insert_trip_sql(DEVICE, s, 29.8)
    assert st.sql.count("?") == len(st.params)
    assert st.params[0] == DEVICE and st.params[-1] == s.end_ts


def test_all_sql_params_match_placeholders():
    s = tr.summarize(tr.Trip(tels=drive(0, 60)))
    for st in (tr.devices_to_process_sql(), tr.newest_trip_sql(DEVICE),
               tr.telemetry_sql(DEVICE, None), tr.parks_sql(DEVICE, T0),
               tr.last_received_sql(DEVICE), tr.device_settings_sql(DEVICE),
               tr.update_trip_sql(3, s), tr.model_trips_sql(DEVICE),
               tr.set_prediction_sql(DEVICE, 30.123), tr.low_range_alert_sql(DEVICE, 3, s)):
        assert st.sql.count("?") == len(st.params), st.purpose


# ---- process_device against a fake database ----

class FakeDb:
    """Just enough of the database for process_device, keyed on Statement.purpose."""

    def __init__(self, tels, parks=(), vehicle=True, mpg_pred=None, threshold=50):
        self.tels = list(tels)
        self.parks = list(parks)
        self.trips = []  # dicts
        self.alerts = []
        self.vehicle = vehicle
        self.mpg_pred = mpg_pred
        self.threshold = threshold
        self.last_received = max(t.ts for t in self.tels) if self.tels else None

    def query(self, st):
        if st.purpose == "newest trip":
            if not self.trips:
                return []
            t = max(self.trips, key=lambda t: t["end_ts"])
            return [(t["trip_id"], t["start_ts"], t["end_ts"])]
        if st.purpose == "telemetry":
            since = st.params[1]
            return [(t.ts, t.seq, t.spd, t.rpm, t.maf, t.lat, t.lon, t.fa, t.fuel)
                    for t in sorted(self.tels, key=lambda t: (t.ts, t.seq)) if t.ts > since]
        if st.purpose == "parks":
            return [(p.ts, p.lat, p.lon, p.fuel) for p in self.parks if p.ts > st.params[1]]
        if st.purpose == "last received":
            return [(self.last_received,)]
        if st.purpose == "device settings":
            if self.vehicle:
                return [(27, 34, 10.8, self.mpg_pred, self.threshold)]
            return [(None, None, None, self.mpg_pred, self.threshold)]
        if st.purpose == "insert trip":
            end_ts = st.params[2]
            if any(t["end_ts"] == end_ts for t in self.trips):
                return []
            trip_id = len(self.trips) + 1
            p = st.params
            self.trips.append({"trip_id": trip_id, "start_ts": p[1], "end_ts": p[2],
                               "distance_mi": p[7], "mpg": p[9], "avg_speed_mph": p[10],
                               "idle_s": p[11], "length_s": p[12], "mpg_pred_at_start": p[13]})
            return [(trip_id,)]
        if st.purpose == "model trips":
            return [(t["distance_mi"], t["mpg"], t["avg_speed_mph"], t["idle_s"], t["length_s"])
                    for t in sorted(self.trips, key=lambda t: t["end_ts"])]
        raise AssertionError(f"unexpected query {st.purpose}")

    def execute(self, st):
        if st.purpose == "set prediction":
            self.mpg_pred = st.params[0]
        elif st.purpose == "update trip":
            trip = next(t for t in self.trips if t["trip_id"] == st.params[-1])
            trip.update(start_ts=st.params[0], end_ts=st.params[1], distance_mi=st.params[6],
                        mpg=st.params[8])
        elif st.purpose == "insert low-range alert":
            if not any(a == st.params[1] for a in self.alerts):
                self.alerts.append(st.params[1])
        else:
            raise AssertionError(f"unexpected statement {st.purpose}")

    def run(self, now):
        return process_device(self.query, self.execute, DEVICE, now)


def seven_trips():
    """Seven 5-minute trips, 30 min apart, each a mile or more."""
    return [row for k in range(7) for row in drive(k * 1800, 30, spd=25.0 + k)]


def test_job_stores_trips_and_walks_the_prediction_forward():
    db = FakeDb(seven_trips())
    now = T0 + timedelta(hours=6)
    result = db.run(now)
    assert result.inserted == 7 and result.updated == 0
    # The first trip had no prediction yet; each later one got the previous pass's
    assert db.trips[0]["mpg_pred_at_start"] is None
    assert all(t["mpg_pred_at_start"] is not None for t in db.trips[1:])
    assert db.mpg_pred is not None
    # Running again stores nothing twice
    assert db.run(now).inserted == 0 and len(db.trips) == 7


def test_job_waits_for_the_running_trip():
    db = FakeDb(drive(0, 30))
    assert db.run(T0 + timedelta(seconds=320)).inserted == 0  # 30 s after the last row
    assert db.run(T0 + timedelta(seconds=700)).inserted == 1


def test_job_extends_a_trip_with_late_rows():
    rows = drive(0, 50)
    db = FakeDb(rows[:30])
    db.run(T0 + timedelta(hours=1))
    assert len(db.trips) == 1 and db.trips[0]["distance_mi"] == pytest.approx(2.5)
    db.tels = rows
    db.last_received = T0 + timedelta(hours=1)
    result = db.run(T0 + timedelta(hours=2))
    assert (result.inserted, result.updated) == (0, 1)
    assert len(db.trips) == 1 and db.trips[0]["distance_mi"] == pytest.approx(50 / 12, abs=0.01)


def test_job_flags_low_range_once():
    db = FakeDb(drive(0, 30, fuel=5.0))
    now = T0 + timedelta(hours=1)
    db.run(now)
    assert db.alerts == [1]


def test_job_no_low_range_with_fuel_left():
    db = FakeDb(drive(0, 30, fuel=80.0))
    db.run(T0 + timedelta(hours=1))
    assert db.alerts == []


def test_job_without_vehicle_still_stores_trips():
    db = FakeDb(drive(0, 30), vehicle=False)
    assert db.run(T0 + timedelta(hours=1)).inserted == 1
    assert db.mpg_pred is None
