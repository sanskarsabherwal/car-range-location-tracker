"""
File:        test_range_model.py
Module:      ML / tests
Description: Tests for shared/range_model.py.
Author(s):   Evan Sipple
Created:     2026-11-28
Revision:    0.2, 2026-11-28, tests for features, EPA blend, train/predict
"""

import logging

import numpy as np
import pytest

from shared import range_model as rm
from shared.range_model import TripFeatures


def make_trips(n, seed=0, noise_mpg=1.0):
    """Synthetic trips where MPG rises with speed and falls with idling."""
    rng = np.random.default_rng(seed)
    feats, mpgs = [], []
    for _ in range(n):
        speed = rng.uniform(15, 60)
        length = rng.uniform(300, 3600)
        idle = rng.uniform(0, 0.3) * length
        mpg = 22 + 0.25 * speed - 20 * idle / length + rng.normal(0, noise_mpg)
        feats.append(TripFeatures(avg_speed_mph=speed, idle_s=idle, length_s=length))
        mpgs.append(mpg)
    return feats, mpgs


# ---- trip_features ----

def test_trip_features_basic():
    rows = [
        {"ts": 20, "spd": 60, "rpm": 2500},
        {"ts": 0, "spd": 0, "rpm": 800},  # out of order on purpose
        {"ts": 10, "spd": 30, "rpm": 1800},
    ]
    f = rm.trip_features(rows)
    assert f.avg_speed_mph == pytest.approx(30.0)
    assert f.idle_s == pytest.approx(10.0)
    assert f.length_s == pytest.approx(30.0)


def test_trip_features_empty_raises():
    with pytest.raises(ValueError):
        rm.trip_features([])


# ---- epa_blend_mpg ----

def test_epa_blend_anchors():
    assert rm.epa_blend_mpg(10, 28, 34) == pytest.approx(28)  # slower than city cycle
    assert rm.epa_blend_mpg(70, 28, 34) == pytest.approx(34)  # faster than highway cycle


def test_epa_blend_is_harmonic_between_anchors():
    mid = (rm.EPA_CITY_CYCLE_SPEED_MPH + rm.EPA_HWY_CYCLE_SPEED_MPH) / 2
    blended = rm.epa_blend_mpg(mid, 28, 34)
    assert 28 < blended < 34
    assert blended < (28 + 34) / 2  # harmonic mean is below the arithmetic mean


def test_epa_blend_no_history_uses_combined_weighting():
    expected = 1 / (0.55 / 28 + 0.45 / 34)
    assert rm.epa_blend_mpg(None, 28, 34) == pytest.approx(expected)


def test_epa_blend_rejects_bad_ratings():
    with pytest.raises(ValueError):
        rm.epa_blend_mpg(30, 0, 34)


# ---- train / predict ----

def test_train_needs_min_trips():
    feats, mpgs = make_trips(rm.MIN_TRIPS_FOR_MODEL - 1)
    with pytest.raises(ValueError):
        rm.train(feats, mpgs)


def test_train_rejects_mismatched_lengths():
    feats, mpgs = make_trips(6)
    with pytest.raises(ValueError):
        rm.train(feats, mpgs[:-1])


def test_model_learns_relationship():
    feats, mpgs = make_trips(60, noise_mpg=0.5)
    model = rm.train(feats, mpgs)
    probe = TripFeatures(avg_speed_mph=40, idle_s=120, length_s=1200)
    truth = 22 + 0.25 * 40 - 20 * 120 / 1200
    result = rm.predict(model, probe)
    assert result.source == "model"
    assert result.mpg == pytest.approx(truth, abs=1.0)
    assert result.std > 0


def test_uncertainty_narrows_with_more_trips():
    # MS2 §1.2: the confidence range narrows as more trips are recorded.
    feats, mpgs = make_trips(60, seed=1)
    probe = TripFeatures(avg_speed_mph=35, idle_s=100, length_s=1500)
    std_few = rm.predict(rm.train(feats[:6], mpgs[:6]), probe).std
    std_many = rm.predict(rm.train(feats, mpgs), probe).std
    assert std_many < std_few


# ---- predict_next_mpg (trips 1-5 EPA, trip 6+ model) ----

@pytest.mark.parametrize("n_past", [0, 1, 4])
def test_next_mpg_uses_epa_before_min_trips(n_past):
    feats, mpgs = make_trips(n_past)
    result = rm.predict_next_mpg(feats, mpgs, 28, 34)
    assert result.source == "epa"
    assert result.std == 0


def test_next_mpg_uses_model_from_trip_six():
    feats, mpgs = make_trips(rm.MIN_TRIPS_FOR_MODEL)  # trips 1-5 done -> predicting trip 6
    assert rm.predict_next_mpg(feats, mpgs, 28, 34).source == "model"


def test_next_mpg_logs_each_retrain(caplog):
    feats, mpgs = make_trips(6)
    with caplog.at_level(logging.INFO, logger=rm.__name__):
        rm.predict_next_mpg(feats, mpgs, 28, 34)
    assert "retrained on 6 trips" in caplog.text


def test_expected_next_features_uses_recent_window():
    old = [TripFeatures(10, 0, 100)] * 3
    recent = [TripFeatures(50, 60, 1000)] * rm.NEXT_TRIP_WINDOW
    guess = rm.expected_next_features(old + recent)
    assert guess.avg_speed_mph == pytest.approx(50)
    assert rm.expected_next_features([]) is None
