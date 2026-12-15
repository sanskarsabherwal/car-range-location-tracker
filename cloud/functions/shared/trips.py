"""
File:        trips.py
Module:      cloud / trip processing
Description: Turns a device's stored telemetry into trips (MS2 E4, plan E2): splits the tel
             rows into trips, decides which trips are finished, and works out each trip's
             distance, fuel, MPG and model features. Also the low-range check (E8) and the
             SQL that stores trips (schema in cloud/sql/schema.sql). Pure Python with no Azure
             or database calls, so it is unit-tested on the laptop; function_app.py runs it.
             The splitting rule is the same as the dashboard's (dashboard/index.html,
             splitTrips), so both show the same trips.
Author(s):   Evan Sipple
Created:     2026-12-14
Revision:    0.1, 2026-12-14, first version
"""

import math
from dataclasses import dataclass, field
from datetime import datetime, timedelta
from typing import List, Optional, Sequence

from shared.ingest import Statement
from shared.range_model import TEL_PERIOD_S, TripFeatures, trip_features

# A gap between tel messages longer than this ends a trip, s. The firmware sends no park
# message yet, so a gap is the only sign the engine was off (tel is sent only while
# RPM > 0, E1). Our choice: longer than a board restart, shorter than most stops. Same value
# as TRIP_GAP_S in dashboard/index.html.
TRIP_GAP_S = 300

# Fuel from air: stoichiometric air-fuel ratio of gasoline, and grams of gasoline per US gal.
# Source: cloud/ml/fake_drive.py (AIR_FUEL_RATIO, GASOLINE_G_PER_GAL), which cites them.
AIR_FUEL_RATIO = 14.7
GASOLINE_G_PER_GAL = 2799.0

# Miles below which a trip's MPG is left NULL: too little driving to mean anything. Same as
# MIN_TRIP_MI in dashboard/index.html.
MIN_MPG_TRIP_MI = 0.05

# Shortest trip that trains the range model and counts toward its first 5 trips, miles.
# Our choice (team decision, cloud/ml/README.md): MPG over a few hundred yards is mostly
# noise from idling and the engine warming up.
MIN_MODEL_TRIP_MI = 1.0

# GPS cross-check of the speed-based distance. A fix counts if it is at most this old, s
# (the board reads GPS every 10 s, main.cpp GPS_PERIOD_MS; our choice allows a few misses).
GPS_MAX_FIX_AGE_S = 30
# The check runs only when at least this share of the trip's rows have a fresh fix, and the
# trip is at least this long, miles; otherwise GPS gaps or jitter would dominate. Our choice.
GPS_MIN_FIX_SHARE = 0.8
GPS_MIN_TRIP_MI = 0.5
# Relative difference above which the two distances are reported as disagreeing. Our choice.
GPS_TOLERANCE = 0.2

# Mean Earth radius, statute miles (6371.0 km / 1.609344). Source: IUGG mean radius.
EARTH_RADIUS_MI = 3958.8


@dataclass(frozen=True)
class TelRow:
    """One telemetry row (columns of dbo.telemetry). Times are naive UTC (E16)."""

    ts: datetime
    seq: int
    spd: float  # mph, 10 s average
    rpm: float
    maf: float  # g/s, 10 s average
    lat: Optional[float] = None
    lon: Optional[float] = None
    fa: Optional[int] = None  # GPS fix age, s
    fuel: Optional[float] = None  # tank level, %; None if the car lacks PID 0x2F


@dataclass(frozen=True)
class ParkRow:
    """One park row (columns of dbo.parks)."""

    ts: datetime
    lat: Optional[float] = None
    lon: Optional[float] = None
    fuel: Optional[float] = None


@dataclass
class Trip:
    """Telemetry rows of one trip, oldest first, and the park that ended it, if any."""

    tels: List[TelRow] = field(default_factory=list)
    park: Optional[ParkRow] = None

    @property
    def start_ts(self) -> datetime:
        """Start of the trip: the start of its first 10 s window."""
        return self.tels[0].ts - timedelta(seconds=TEL_PERIOD_S)

    @property
    def end_ts(self) -> datetime:
        """End of the trip: its last tel message. Not the park time, so a trip extended by
        late messages (see plan_trips) keeps a consistent end."""
        return self.tels[-1].ts


@dataclass(frozen=True)
class StoredTrip:
    """The newest trip already in dbo.trips for a device."""

    trip_id: int
    start_ts: datetime
    end_ts: datetime


@dataclass(frozen=True)
class TripSummary:
    """Everything stored in a dbo.trips row, plus values used for checks."""

    start_ts: datetime
    end_ts: datetime
    start_lat: Optional[float]
    start_lon: Optional[float]
    end_lat: Optional[float]
    end_lon: Optional[float]
    distance_mi: float  # from speed x time
    fuel_gal: float  # from MAF
    mpg: Optional[float]  # None when too short or no fuel used
    features: TripFeatures
    gps_mi: Optional[float]  # GPS distance, None when the GPS check cannot run
    end_fuel_pct: Optional[float]  # last fuel level seen, %


@dataclass
class TripPlan:
    """What to write for one device: an update of its newest stored trip, if late messages
    extended it, and the new finished trips, oldest first."""

    update: Optional[Trip] = None
    new: List[Trip] = field(default_factory=list)


def split_trips(tels: Sequence[TelRow], parks: Sequence[ParkRow]) -> List[Trip]:
    """
    split_trips: Splits tel rows into trips. A trip ends at a park, or where no tel arrived
                 for more than TRIP_GAP_S.
    tels:    telemetry rows, any order
    parks:   park rows, any order
    returns: trips oldest first; a park before any tel ends nothing and is ignored
    """
    # Parks sort after tel rows with the same second, so a park ends the trip it follows.
    events = sorted([(t.ts, 0, t.seq, t) for t in tels] + [(p.ts, 1, 0, p) for p in parks],
                    key=lambda e: e[:3])
    trips: List[Trip] = []
    current: Optional[Trip] = None
    for _, _, _, row in events:
        if isinstance(row, TelRow):
            if current and (row.ts - current.tels[-1].ts).total_seconds() > TRIP_GAP_S:
                current = None
            if current is None:
                current = Trip()
                trips.append(current)
            current.tels.append(row)
        elif current is not None:
            current.park = row
            current = None
    return trips


def is_finished(trip: Trip, is_newest: bool, last_received: Optional[datetime],
                now: datetime) -> bool:
    """
    is_finished: True once a trip can no longer grow.
    trip:          a trip from split_trips
    is_newest:     True for the newest trip of the device
    last_received: when the cloud last stored a tel row from the device (received_at), naive
                   UTC. Received time, not ts: a board uploading its backlog after an outage
                   sends old ts values, and its trip must not be cut while it is still sending.
    now:           current time, naive UTC
    returns:       True if the trip ended at a park, is followed by another trip, or nothing
                   has been received from the device for TRIP_GAP_S
    """
    if trip.park is not None or not is_newest:
        return True
    quiet_since = max(trip.end_ts, last_received) if last_received else trip.end_ts
    return (now - quiet_since).total_seconds() > TRIP_GAP_S


def plan_trips(stored: Optional[StoredTrip], tels: Sequence[TelRow], parks: Sequence[ParkRow],
               last_received: Optional[datetime], now: datetime) -> TripPlan:
    """
    plan_trips: Decides which trips to insert or update for one device.
    stored:  the device's newest trip in dbo.trips, or None if it has none
    tels:    the device's tel rows from stored.start_ts on (all rows if stored is None)
    parks:   the device's park rows from the same time on
    last_received, now: see is_finished
    returns: a TripPlan. Rows that arrive late (after an outage) and join the newest stored
             trip become an update of that trip instead of a second, overlapping trip. Older
             trips are final.
    """
    trips = split_trips(tels, parks)
    plan = TripPlan()
    for i, trip in enumerate(trips):
        if not is_finished(trip, i == len(trips) - 1, last_received, now):
            break  # only the newest can be unfinished, and nothing follows it
        if stored is not None and trip.start_ts <= stored.end_ts:
            # The stored trip, maybe with late rows added
            if trip.end_ts != stored.end_ts and plan.update is None:
                plan.update = trip
            continue
        plan.new.append(trip)
    return plan


def _haversine_mi(a: TelRow, b: TelRow) -> float:
    """Great-circle distance between two positions, miles."""
    lat1, lon1, lat2, lon2 = map(math.radians, (a.lat, a.lon, b.lat, b.lon))
    h = (math.sin((lat2 - lat1) / 2) ** 2
         + math.cos(lat1) * math.cos(lat2) * math.sin((lon2 - lon1) / 2) ** 2)
    return 2 * EARTH_RADIUS_MI * math.asin(math.sqrt(h))


def gps_distance_mi(tels: Sequence[TelRow]) -> Optional[float]:
    """
    gps_distance_mi: Distance along the trip's fresh GPS fixes, miles.
    tels:    one trip's rows, oldest first
    returns: the distance, or None if too few rows have a fresh fix to compare
    """
    fresh = [t for t in tels if t.lat is not None and t.lon is not None
             and (t.fa is None or t.fa <= GPS_MAX_FIX_AGE_S)]
    if not tels or len(fresh) < 2 or len(fresh) / len(tels) < GPS_MIN_FIX_SHARE:
        return None
    return sum(_haversine_mi(a, b) for a, b in zip(fresh, fresh[1:]))


def summarize(trip: Trip) -> TripSummary:
    """
    summarize: Works out one trip's row for dbo.trips.
    trip:    a trip from split_trips (at least one tel row)
    returns: TripSummary. spd and maf are 10 s averages (MS2 §9.5), so each row is one 10 s
             window: miles = mph x 10 / 3600, grams of air = g/s x 10.
    """
    tels = trip.tels
    distance_mi = sum(t.spd for t in tels) * TEL_PERIOD_S / 3600
    fuel_gal = sum(t.maf for t in tels) * TEL_PERIOD_S / AIR_FUEL_RATIO / GASOLINE_G_PER_GAL
    mpg = distance_mi / fuel_gal if fuel_gal > 0 and distance_mi > MIN_MPG_TRIP_MI else None

    placed = [t for t in tels if t.lat is not None and t.lon is not None]
    start = placed[0] if placed else None
    end_lat, end_lon = (placed[-1].lat, placed[-1].lon) if placed else (None, None)
    if trip.park is not None and trip.park.lat is not None and trip.park.lon is not None:
        end_lat, end_lon = trip.park.lat, trip.park.lon

    fuels = [t.fuel for t in tels if t.fuel is not None]
    end_fuel = trip.park.fuel if trip.park is not None and trip.park.fuel is not None else None
    if end_fuel is None and fuels:
        end_fuel = fuels[-1]

    features = trip_features([{"ts": t.ts, "spd": t.spd, "rpm": t.rpm} for t in tels])
    gps_mi = gps_distance_mi(tels) if distance_mi >= GPS_MIN_TRIP_MI else None

    return TripSummary(
        start_ts=trip.start_ts, end_ts=trip.end_ts,
        start_lat=start.lat if start else None, start_lon=start.lon if start else None,
        end_lat=end_lat, end_lon=end_lon,
        distance_mi=distance_mi, fuel_gal=fuel_gal, mpg=mpg, features=features,
        gps_mi=gps_mi, end_fuel_pct=end_fuel,
    )


def gps_disagrees(summary: TripSummary) -> bool:
    """True if the GPS distance differs from the speed-based distance by more than
    GPS_TOLERANCE (plan E2's cross-check). False when the check could not run."""
    if summary.gps_mi is None or summary.distance_mi <= 0:
        return False
    return abs(summary.gps_mi - summary.distance_mi) / summary.distance_mi > GPS_TOLERANCE


def counts_for_model(distance_mi: float, mpg: Optional[float]) -> bool:
    """True if a stored trip trains the range model (and counts toward its first 5 trips)."""
    return mpg is not None and mpg > 0 and distance_mi >= MIN_MODEL_TRIP_MI


def range_mi(fuel_pct: float, tank_gal: float, mpg: float) -> float:
    """Range left, miles: fuel % x tank size x predicted MPG (MS2 E5)."""
    return fuel_pct / 100.0 * tank_gal * mpg


def is_low_range(fuel_pct: Optional[float], tank_gal: Optional[float], mpg: Optional[float],
                 threshold_mi: float) -> bool:
    """True if the range is below the owner's threshold (E8). False when any input is
    missing, e.g. a car without PID 0x2F."""
    if fuel_pct is None or tank_gal is None or mpg is None:
        return False
    return range_mi(fuel_pct, tank_gal, mpg) < threshold_mi


# ---------------------------------------------------------------------------------------------
# SQL (pyodbc "?" placeholders). Every insert is safe to run twice.
# ---------------------------------------------------------------------------------------------

def devices_to_process_sql() -> Statement:
    """Devices with telemetry newer than their newest trip's end (or with no trip yet)."""
    return Statement(
        "SELECT d.device_id FROM dbo.devices AS d"
        " WHERE EXISTS (SELECT 1 FROM dbo.telemetry AS t WHERE t.device_id = d.device_id"
        " AND t.ts > COALESCE((SELECT MAX(tr.end_ts) FROM dbo.trips AS tr"
        " WHERE tr.device_id = d.device_id), '2000-01-01'));",
        (), "devices to process")


def newest_trip_sql(device_id: str) -> Statement:
    """The device's newest stored trip: trip_id, start_ts, end_ts."""
    return Statement(
        "SELECT TOP 1 trip_id, start_ts, end_ts FROM dbo.trips WHERE device_id = ?"
        " ORDER BY end_ts DESC;",
        (device_id,), "newest trip")


def telemetry_sql(device_id: str, since: Optional[datetime]) -> Statement:
    """The device's tel rows after `since` (all if None), in TelRow field order."""
    return Statement(
        "SELECT ts, seq, spd, rpm, maf, lat, lon, fa, fuel FROM dbo.telemetry"
        " WHERE device_id = ? AND ts > ? ORDER BY ts, seq;",
        (device_id, since or datetime(2000, 1, 1)), "telemetry")


def parks_sql(device_id: str, since: Optional[datetime]) -> Statement:
    """The device's park rows after `since` (all if None), in ParkRow field order."""
    return Statement(
        "SELECT ts, lat, lon, fuel FROM dbo.parks WHERE device_id = ? AND ts > ? ORDER BY ts;",
        (device_id, since or datetime(2000, 1, 1)), "parks")


def last_received_sql(device_id: str) -> Statement:
    """When the cloud last stored a tel row from the device."""
    return Statement("SELECT MAX(received_at) FROM dbo.telemetry WHERE device_id = ?;",
                     (device_id,), "last received")


def device_settings_sql(device_id: str) -> Statement:
    """EPA ratings, tank size, current prediction and low-range threshold of a device.
    Tank size typed in by the owner wins over the lookup table (E5)."""
    return Statement(
        "SELECT v.epa_city, v.epa_hwy, COALESCE(d.tank_gal_manual, v.tank_gal),"
        " d.mpg_pred, d.low_range_thr_mi"
        " FROM dbo.devices AS d LEFT JOIN dbo.vehicles AS v ON v.vehicle_id = d.vehicle_id"
        " WHERE d.device_id = ?;",
        (device_id,), "device settings")


def _decimal(value: Optional[float], places: int) -> Optional[float]:
    """Rounds for a DECIMAL column, keeping None."""
    return None if value is None else round(value, places)


def _trip_values(s: TripSummary) -> tuple:
    """Values of a trip row in the column order of insert_trip_sql and update_trip_sql."""
    return (s.start_ts, s.end_ts,
            _decimal(s.start_lat, 6), _decimal(s.start_lon, 6),
            _decimal(s.end_lat, 6), _decimal(s.end_lon, 6),
            round(s.distance_mi, 2), round(s.fuel_gal, 3), _decimal(s.mpg, 2),
            round(s.features.avg_speed_mph, 1), int(s.features.idle_s),
            int(s.features.length_s))


def insert_trip_sql(device_id: str, s: TripSummary, mpg_pred_at_start: Optional[float]) -> Statement:
    """Inserts a trip unless one with the same end is stored (uq_trips_end). Returns the new
    trip_id as one row, or no row if it was already stored."""
    return Statement(
        "INSERT INTO dbo.trips (device_id, start_ts, end_ts, start_lat, start_lon, end_lat,"
        " end_lon, distance_mi, fuel_gal, mpg, avg_speed_mph, idle_s, length_s,"
        " mpg_pred_at_start) OUTPUT INSERTED.trip_id"
        " SELECT ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?"
        " WHERE NOT EXISTS (SELECT 1 FROM dbo.trips WHERE device_id = ? AND end_ts = ?);",
        (device_id,) + _trip_values(s) + (_decimal(mpg_pred_at_start, 2), device_id, s.end_ts),
        "insert trip")


def update_trip_sql(trip_id: int, s: TripSummary) -> Statement:
    """Rewrites a stored trip that late messages extended. mpg_pred_at_start is kept: it is
    the prediction that was in use when the trip started."""
    return Statement(
        "UPDATE dbo.trips SET start_ts = ?, end_ts = ?, start_lat = ?, start_lon = ?,"
        " end_lat = ?, end_lon = ?, distance_mi = ?, fuel_gal = ?, mpg = ?, avg_speed_mph = ?,"
        " idle_s = ?, length_s = ? WHERE trip_id = ?;",
        _trip_values(s) + (trip_id,), "update trip")


def model_trips_sql(device_id: str) -> Statement:
    """The device's stored trips, oldest first: distance, MPG and the model features."""
    return Statement(
        "SELECT distance_mi, mpg, avg_speed_mph, idle_s, length_s FROM dbo.trips"
        " WHERE device_id = ? ORDER BY end_ts;",
        (device_id,), "model trips")


def set_prediction_sql(device_id: str, mpg: float) -> Statement:
    """Stores the new predicted MPG (sent to the device as cfg.mpg once that exists, E5)."""
    return Statement("UPDATE dbo.devices SET mpg_pred = ? WHERE device_id = ?;",
                     (round(mpg, 2), device_id), "set prediction")


def low_range_alert_sql(device_id: str, trip_id: int, s: TripSummary) -> Statement:
    """Inserts the trip's low-range alert unless it already has one (one per trip, E8)."""
    return Statement(
        "INSERT INTO dbo.alerts (device_id, trip_id, alert_type, ts, lat, lon)"
        " SELECT ?, ?, 'low_range', ?, ?, ?"
        " WHERE NOT EXISTS (SELECT 1 FROM dbo.alerts WHERE trip_id = ?"
        " AND alert_type = 'low_range');",
        (device_id, trip_id, s.end_ts, _decimal(s.end_lat, 6), _decimal(s.end_lon, 6), trip_id),
        "insert low-range alert")
