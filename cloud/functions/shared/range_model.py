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
Revision:    0.1, 2026-11-28, scaffold only (signatures, no logic yet)
"""

from dataclasses import dataclass
from typing import Sequence

# Trips recorded before the model replaces the EPA blend. Source: MS2 E5 / T5
# ("Until 5 trips are recorded ..."; "Trip 6 uses the Bayesian ridge regression model").
MIN_TRIPS_FOR_MODEL = 5


@dataclass(frozen=True)
class TripFeatures:
    """Model inputs for one trip (MS2 E5 features)."""

    avg_speed_mph: float  # mean vehicle speed over the trip, mph
    idle_s: float  # time with rpm > 0 and speed == 0, seconds
    length_s: float  # trip duration, seconds (TODO(Evan): confirm duration vs miles)


@dataclass(frozen=True)
class MpgPrediction:
    """Predicted MPG with its uncertainty, sent to the device as cfg.mpg."""

    mpg: float  # predicted miles per gallon
    std: float  # one standard deviation, MPG (0 for the EPA blend)
    source: str  # "epa" or "model"


def trip_features(tel_rows: Sequence[dict]) -> TripFeatures:
    """
    trip_features: Builds model features from one trip's telemetry rows.
    tel_rows: tel messages of one trip, oldest first (fields per MS2 §9.5:
              ts in Unix s, spd in mph, rpm)
    returns:  TripFeatures for the trip
    raises:   ValueError if tel_rows is empty
    """
    raise NotImplementedError("TODO(Evan): implement trip_features")


def epa_blend_mpg(avg_speed_mph: float, epa_city: float, epa_hwy: float) -> float:
    """
    epa_blend_mpg: EPA city/highway MPG weighted by average speed (trips 1-5).
    avg_speed_mph: average speed used for the weighting, mph
    epa_city:      EPA city rating, MPG
    epa_hwy:       EPA highway rating, MPG
    returns:       blended MPG
    """
    # TODO(Evan): formula is a team decision (plan F1); document it in docs/.
    raise NotImplementedError("TODO(Evan): implement epa_blend_mpg")


def train(features: Sequence[TripFeatures], mpg: Sequence[float]):
    """
    train: Fits a BayesianRidge model on the driver's past trips.
    features: one TripFeatures per past trip
    mpg:      measured MPG of each of those trips
    returns:  fitted model (refit after every trip; nothing is saved to disk)
    raises:   ValueError if fewer than MIN_TRIPS_FOR_MODEL trips are given
    """
    raise NotImplementedError("TODO(Evan): implement train")


def predict(model, features: TripFeatures) -> MpgPrediction:
    """
    predict: Predicts MPG for the next trip with a fitted model.
    model:    result of train()
    features: expected features of the next trip (TODO(Evan): decide, e.g. recent averages)
    returns:  MpgPrediction with source "model"
    """
    raise NotImplementedError("TODO(Evan): implement predict")
