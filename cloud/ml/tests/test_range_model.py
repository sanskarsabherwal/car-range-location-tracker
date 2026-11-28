"""Smoke tests: the environment and module layout work. Real tests come with the logic."""

from sklearn.linear_model import BayesianRidge

from shared import range_model


def test_min_trips_matches_ms2():
    # MS2 E5/T5: trips 1-5 use EPA, trip 6 uses the model.
    assert range_model.MIN_TRIPS_FOR_MODEL == 5


def test_bayesian_ridge_available():
    model = BayesianRidge().fit([[0.0], [1.0], [2.0]], [0.0, 1.0, 2.0])
    mean, std = model.predict([[3.0]], return_std=True)
    assert mean.shape == (1,) and std.shape == (1,)
