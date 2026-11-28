"""
File:        range_model.py
Module:      ML / range model
Description: Predicts the driver's MPG for the range estimate (MS2 E5).
             Trips 1-5 use the EPA city/highway blend; from trip 6 on, a
             scikit-learn BayesianRidge model trained on the driver's past trips.
             Lives in the Function App so trip processing can import it; the
             notebook in cloud/ml/ imports the same code.
Author(s):   Evan Sipple
Created:     2026-11-28
Revision:    0.2, 2026-11-28, features, EPA blend, train/predict, next-trip prediction
"""

import logging
from dataclasses import dataclass
from typing import Optional, Sequence

import numpy as np
from sklearn.linear_model import BayesianRidge
from sklearn.preprocessing import StandardScaler

logger = logging.getLogger(__name__)

# Trips recorded before the model replaces the EPA blend. Source: MS2 E5 / T5
# ("Until 5 trips are recorded ..."; "Trip 6 uses the Bayesian ridge regression model").
MIN_TRIPS_FOR_MODEL = 5

# Time covered by one tel message, s. Source: MS2 E1 / §9.5 (one tel every 10 s, and
# spd and maf are 10 s averages). Each row counts as exactly one window, so rows lost
# in transit are left out of duration the same way they are left out of fuel used.
TEL_PERIOD_S = 10.0

# Below this 10 s average speed, mph, the car counts as idling (engine on, not moving).
# Not 0 exactly so sensor rounding while creeping in traffic does not count as moving.
IDLE_SPEED_MPH = 1.0

# Average speeds of the EPA test cycles, mph, used as the all-city and all-highway
# anchors of the blend. Source: EPA dynamometer drive schedules, FTP-75 (city) and
# HWFET (highway). TODO(Evan): confirm both values on epa.gov and cite in docs/.
EPA_CITY_CYCLE_SPEED_MPH = 21.2
EPA_HWY_CYCLE_SPEED_MPH = 48.3

# City share used when no trip history exists yet (trip 1). Source: EPA "combined"
# fuel economy, a 55% city / 45% highway harmonic weighting (fueleconomy.gov).
EPA_COMBINED_CITY_SHARE = 0.55

# Number of recent trips averaged to guess the next trip's features.
# TODO(Evan): team decision (plan F); recent averages are the proposed default.
NEXT_TRIP_WINDOW = 5


@dataclass(frozen=True)
class TripFeatures:
    """Model inputs for one trip (MS2 E5 features)."""

    avg_speed_mph: float  # time-weighted mean vehicle speed, mph
    idle_s: float  # time with rpm > 0 and speed below IDLE_SPEED_MPH, s
    length_s: float  # trip duration, s (TODO(Evan): confirm duration vs miles with team)

    def as_row(self) -> list:
        """Feature vector in the fixed column order the model uses."""
        return [self.avg_speed_mph, self.idle_s, self.length_s]


@dataclass(frozen=True)
class MpgPrediction:
    """Predicted MPG with its uncertainty, sent to the device as cfg.mpg."""

    mpg: float  # predicted miles per gallon
    std: float  # one standard deviation, MPG (0 for the EPA blend)
    source: str  # "epa" or "model"


@dataclass(frozen=True)
class RangeModel:
    """A fitted model: feature scaling plus the BayesianRidge regressor."""

    scaler: StandardScaler
    regressor: BayesianRidge
    n_trips: int  # number of trips it was trained on


def trip_features(tel_rows: Sequence[dict]) -> TripFeatures:
    """
    trip_features: Builds model features from one trip's telemetry rows.
    tel_rows: tel messages of one trip (fields per MS2 §9.5: ts in Unix s,
              spd in mph as a 10 s average, rpm). Any order; sorted by ts here.
    returns:  TripFeatures for the trip
    raises:   ValueError if tel_rows is empty; KeyError if a row lacks spd or rpm
    """
    if not tel_rows:
        raise ValueError("trip has no tel rows")

    rows = sorted(tel_rows, key=lambda r: r["ts"])
    speeds = np.array([float(r["spd"]) for r in rows])
    rpms = np.array([float(r["rpm"]) for r in rows])

    length_s = len(rows) * TEL_PERIOD_S
    avg_speed_mph = float(speeds.mean())  # equal windows, so the plain mean is time-weighted
    idle_windows = np.count_nonzero((rpms > 0) & (speeds < IDLE_SPEED_MPH))
    idle_s = float(idle_windows * TEL_PERIOD_S)

    return TripFeatures(avg_speed_mph=avg_speed_mph, idle_s=idle_s, length_s=length_s)


def _harmonic_blend(city_share: float, epa_city: float, epa_hwy: float) -> float:
    """
    _harmonic_blend: Mixes city and highway MPG by share of miles driven.
    city_share: fraction of miles driven in city conditions, 0 to 1
    epa_city:   EPA city rating, MPG
    epa_hwy:    EPA highway rating, MPG
    returns:    blended MPG

    Harmonic, not arithmetic: fuel per mile adds up across miles, MPG does not.
    This is the same method EPA uses for its combined rating.
    """
    return 1.0 / (city_share / epa_city + (1.0 - city_share) / epa_hwy)


def epa_blend_mpg(avg_speed_mph: Optional[float], epa_city: float, epa_hwy: float) -> float:
    """
    epa_blend_mpg: EPA city/highway MPG weighted by average speed (trips 1-5).
    avg_speed_mph: average speed used for the weighting, mph; None when there is
                   no trip history yet, which uses EPA's combined weighting
    epa_city:      EPA city rating, MPG (must be > 0)
    epa_hwy:       EPA highway rating, MPG (must be > 0)
    returns:       blended MPG
    raises:        ValueError if a rating is not positive

    City share is 1 at or below the city-cycle speed, 0 at or above the
    highway-cycle speed, and linear in between.
    TODO(Evan): formula is a team decision (plan F1); document it in docs/.
    """
    if epa_city <= 0 or epa_hwy <= 0:
        raise ValueError("EPA ratings must be positive")

    if avg_speed_mph is None:
        city_share = EPA_COMBINED_CITY_SHARE
    else:
        span = EPA_HWY_CYCLE_SPEED_MPH - EPA_CITY_CYCLE_SPEED_MPH
        city_share = (EPA_HWY_CYCLE_SPEED_MPH - avg_speed_mph) / span
        city_share = min(1.0, max(0.0, city_share))

    return _harmonic_blend(city_share, epa_city, epa_hwy)


def train(features: Sequence[TripFeatures], mpg: Sequence[float]) -> RangeModel:
    """
    train: Fits a BayesianRidge model on the driver's past trips.
    features: one TripFeatures per past trip
    mpg:      measured MPG of each of those trips (same order)
    returns:  fitted RangeModel (refit after every trip; nothing is saved to disk)
    raises:   ValueError if fewer than MIN_TRIPS_FOR_MODEL trips are given, the two
              lists differ in length, or an MPG value is not positive
    """
    if len(features) != len(mpg):
        raise ValueError("features and mpg must have the same length")
    if len(features) < MIN_TRIPS_FOR_MODEL:
        raise ValueError(f"need at least {MIN_TRIPS_FOR_MODEL} trips, got {len(features)}")
    if any(m <= 0 for m in mpg):
        raise ValueError("trip MPG values must be positive")

    x = np.array([f.as_row() for f in features], dtype=float)
    y = np.array(mpg, dtype=float)

    # Scaling matters with few trips: idle_s and length_s are in the hundreds or
    # thousands while speed is in tens, and the ridge prior treats all weights alike.
    scaler = StandardScaler().fit(x)
    regressor = BayesianRidge().fit(scaler.transform(x), y)
    return RangeModel(scaler=scaler, regressor=regressor, n_trips=len(features))


def predict(model: RangeModel, features: TripFeatures) -> MpgPrediction:
    """
    predict: Predicts MPG for one trip with a fitted model.
    model:    result of train()
    features: expected features of the trip
    returns:  MpgPrediction with source "model"
    raises:   ValueError if the predicted MPG is not positive (caller falls back to EPA)
    """
    x = model.scaler.transform(np.array([features.as_row()], dtype=float))
    mean, std = model.regressor.predict(x, return_std=True)
    mpg = float(mean[0])
    if mpg <= 0:
        raise ValueError(f"model predicted non-positive MPG ({mpg:.2f})")
    return MpgPrediction(mpg=mpg, std=float(std[0]), source="model")


def expected_next_features(past: Sequence[TripFeatures]) -> Optional[TripFeatures]:
    """
    expected_next_features: Guesses the next trip's features before it happens.
    past:    the driver's past trips, oldest first
    returns: mean features of the last NEXT_TRIP_WINDOW trips, or None with no history

    The range shown during a trip must be predicted before that trip's own speed,
    idle time and length are known, so recent habits stand in for them.
    """
    if not past:
        return None
    recent = np.array([f.as_row() for f in past[-NEXT_TRIP_WINDOW:]], dtype=float)
    avg_speed_mph, idle_s, length_s = recent.mean(axis=0)
    return TripFeatures(
        avg_speed_mph=float(avg_speed_mph), idle_s=float(idle_s), length_s=float(length_s)
    )


def predict_next_mpg(
    past: Sequence[TripFeatures],
    past_mpg: Sequence[float],
    epa_city: float,
    epa_hwy: float,
) -> MpgPrediction:
    """
    predict_next_mpg: The MPG to send to the device after a trip (cfg.mpg).
    past:     the driver's past trips, oldest first, including the trip just ended
    past_mpg: measured MPG of each past trip (same order)
    epa_city: EPA city rating of the vehicle, MPG
    epa_hwy:  EPA highway rating of the vehicle, MPG
    returns:  MpgPrediction; source "epa" until MIN_TRIPS_FOR_MODEL trips exist,
              then "model" (or "epa" if the model's output is unusable)
    raises:   ValueError for bad EPA ratings or mismatched inputs (from train)

    Logs one line per call; these are the retraining logs T5 asks to verify.
    """
    next_features = expected_next_features(past)
    n_trips = len(past)

    if n_trips >= MIN_TRIPS_FOR_MODEL:
        model = train(past, past_mpg)
        try:
            result = predict(model, next_features)
        except ValueError as err:
            logger.warning("range model unusable after %d trips (%s); using EPA blend",
                           n_trips, err)
        else:
            logger.info("range model retrained on %d trips: mpg=%.2f std=%.2f",
                        n_trips, result.mpg, result.std)
            return result

    speed = next_features.avg_speed_mph if next_features else None
    mpg = epa_blend_mpg(speed, epa_city, epa_hwy)
    logger.info("EPA blend after %d trips: mpg=%.2f", n_trips, mpg)
    return MpgPrediction(mpg=mpg, std=0.0, source="epa")
