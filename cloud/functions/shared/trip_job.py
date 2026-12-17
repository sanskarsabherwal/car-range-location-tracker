"""
File:        trip_job.py
Module:      cloud / trip processing
Description: One pass of trip processing for one device (MS2 E4, E5, E8): stores its finished
             trips, refits the range model after each one, saves the new predicted MPG, and
             flags low range. Database access comes in as two functions, so this runs against
             Azure SQL in function_app.py and against a fake database in the tests.
Author(s):   Evan Sipple
Created:     2026-12-14
Revision:    0.1, 2026-12-14, first version
             0.2, 2026-12-15, returns the prediction and tank size for the cfg message
"""

import logging
from dataclasses import dataclass
from datetime import datetime
from typing import Callable, List, Optional, Sequence

from shared import trips as tr
from shared.ingest import Statement
from shared.range_model import TripFeatures, predict_next_mpg

logger = logging.getLogger(__name__)

# query(statement) runs a statement and returns its rows; execute(statement) runs one that
# returns none.
Query = Callable[[Statement], Sequence[Sequence]]
Execute = Callable[[Statement], None]


@dataclass(frozen=True)
class DeviceSettings:
    """What trip processing needs to know about the device's car (dbo.devices + vehicles)."""

    epa_city: Optional[float]  # None if no vehicle is set
    epa_hwy: Optional[float]
    tank_gal: Optional[float]
    mpg_pred: Optional[float]
    low_range_thr_mi: float


@dataclass(frozen=True)
class DeviceResult:
    """What one pass did: counts for the log, and the values for the device's cfg message."""

    inserted: int
    updated: int
    mpg_pred: Optional[float] = None  # predicted MPG after this pass (None if no trip changed)
    tank_gal: Optional[float] = None  # the device's tank size, US gal (None if unknown)


def _float(value) -> Optional[float]:
    """SQL DECIMAL arrives as Decimal; the maths here uses float."""
    return None if value is None else float(value)


def _settings(query: Query, device_id: str) -> DeviceSettings:
    """The device's vehicle ratings, tank size, predicted MPG and low range threshold."""
    row = query(tr.device_settings_sql(device_id))[0]
    return DeviceSettings(epa_city=_float(row[0]), epa_hwy=_float(row[1]),
                          tank_gal=_float(row[2]), mpg_pred=_float(row[3]),
                          low_range_thr_mi=float(row[4]))


def _predict(query: Query, execute: Execute, device_id: str,
             settings: DeviceSettings) -> Optional[float]:
    """
    _predict: Refits the range model on the device's stored trips and saves the predicted MPG.
    returns:  the new predicted MPG, or the old one if the device has no vehicle set (the EPA
              blend needs its ratings)
    """
    if settings.epa_city is None or settings.epa_hwy is None:
        logger.warning("Device %s has no vehicle set; predicted MPG not updated", device_id)
        return settings.mpg_pred

    features: List[TripFeatures] = []
    mpgs: List[float] = []
    for distance_mi, mpg, avg_speed, idle_s, length_s in query(tr.model_trips_sql(device_id)):
        if tr.counts_for_model(float(distance_mi), _float(mpg)):
            features.append(TripFeatures(avg_speed_mph=float(avg_speed), idle_s=float(idle_s),
                                         length_s=float(length_s)))
            mpgs.append(float(mpg))

    prediction = predict_next_mpg(features, mpgs, settings.epa_city, settings.epa_hwy)
    execute(tr.set_prediction_sql(device_id, prediction.mpg))
    return prediction.mpg


def _check(device_id: str, summary: tr.TripSummary) -> None:
    """Logs the GPS cross-check (plan E2)."""
    if tr.gps_disagrees(summary):
        logger.warning("Device %s trip ending %s: speed gives %.2f mi, GPS %.2f mi",
                       device_id, summary.end_ts, summary.distance_mi, summary.gps_mi)


def process_device(query: Query, execute: Execute, device_id: str, now: datetime) -> DeviceResult:
    """
    process_device: Stores a device's finished trips and updates its prediction. Run it in one
                    transaction; running it twice stores nothing twice.
    query, execute: database access (see Query and Execute)
    device_id:      the device
    now:            current time, naive UTC
    returns:        counts of trips inserted and updated
    """
    rows = query(tr.newest_trip_sql(device_id))
    stored = tr.StoredTrip(*rows[0]) if rows else None
    since = stored.start_ts if stored else None
    tels = [tr.TelRow(ts=r[0], seq=r[1], spd=float(r[2]), rpm=float(r[3]), maf=float(r[4]),
                      lat=_float(r[5]), lon=_float(r[6]), fa=r[7], fuel=_float(r[8]))
            for r in query(tr.telemetry_sql(device_id, since))]
    parks = [tr.ParkRow(ts=r[0], lat=_float(r[1]), lon=_float(r[2]), fuel=_float(r[3]))
             for r in query(tr.parks_sql(device_id, since))]
    last_received = query(tr.last_received_sql(device_id))[0][0]

    plan = tr.plan_trips(stored, tels, parks, last_received, now)
    if plan.update is None and not plan.new:
        return DeviceResult(inserted=0, updated=0)

    settings = _settings(query, device_id)
    mpg_pred = settings.mpg_pred
    # The newest trip written in this pass, for the low-range check: only the car's current
    # state matters, not a trip that ended hours ago during an outage.
    newest = None

    if plan.update is not None:
        summary = tr.summarize(plan.update)
        execute(tr.update_trip_sql(stored.trip_id, summary))
        _check(device_id, summary)
        logger.info("Device %s trip %d extended by late messages to %.2f mi",
                    device_id, stored.trip_id, summary.distance_mi)
        mpg_pred = _predict(query, execute, device_id, settings)
        newest = (stored.trip_id, summary)

    inserted = 0
    for trip in plan.new:
        summary = tr.summarize(trip)
        result = query(tr.insert_trip_sql(device_id, summary, mpg_pred))
        if not result:
            continue  # already stored by an earlier pass
        trip_id = int(result[0][0])
        inserted += 1
        _check(device_id, summary)
        logger.info("Device %s trip %d: %.2f mi, %.3f gal, MPG %s", device_id, trip_id,
                    summary.distance_mi, summary.fuel_gal,
                    f"{summary.mpg:.1f}" if summary.mpg else "none")
        # Refit after every trip, so each trip's mpg_pred_at_start is the prediction that was
        # really in use before it (walk-forward, for Success Criterion 4).
        mpg_pred = _predict(query, execute, device_id, settings)
        newest = (trip_id, summary)

    if newest is not None:
        trip_id, summary = newest
        if tr.is_low_range(summary.end_fuel_pct, settings.tank_gal, mpg_pred,
                           settings.low_range_thr_mi):
            execute(tr.low_range_alert_sql(device_id, trip_id, summary))
            logger.info("Device %s low range after trip %d: %.0f mi left", device_id, trip_id,
                        tr.range_mi(summary.end_fuel_pct, settings.tank_gal, mpg_pred))

    return DeviceResult(inserted=inserted, updated=int(plan.update is not None),
                        mpg_pred=mpg_pred, tank_gal=settings.tank_gal)
