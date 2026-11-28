"""
File:        fake_trips.py
Module:      ML / development data
Description: Generates made-up trips (features + MPG) for developing and testing
             the range model before real trips from the 2008 Fit exist.
             Development only; never deployed.
Author(s):   Evan Sipple
Created:     2026-11-28
Revision:    0.1, 2026-11-28, scaffold only
"""


def make_trips(n: int, seed: int = 0):
    """
    make_trips: Builds n fake trips.
    n:       number of trips
    seed:    random seed, so results repeat
    returns: (list of TripFeatures, list of MPG floats)
    """
    raise NotImplementedError("TODO(Evan): implement make_trips")
