"""
File:        test_replay_drive.py
Module:      ML / tests
Description: Tests for replay_drive.py's messages, and that trip processing turns them into
             the expected trips. Nothing is sent.
Author(s):   Evan Sipple
Created:     2026-12-14
Revision:    0.1, 2026-12-14, first tests
"""

import json
from datetime import datetime, timezone

from replay_drive import MAX_PAYLOAD_BYTES, build_messages, load_drive
from shared import trips as tr

END_TS = 1797300000


def as_rows(messages):
    """The replayed messages as the rows trip processing reads back from SQL."""
    when = lambda m: datetime.fromtimestamp(m["ts"], tz=timezone.utc).replace(tzinfo=None)
    tels = [tr.TelRow(ts=when(m), seq=m["seq"], spd=m["spd"], rpm=m["rpm"], maf=m["maf"],
                      lat=m["lat"], lon=m["lon"], fa=m["fa"], fuel=m["fuel"])
            for m in messages if m["t"] == "tel"]
    parks = [tr.ParkRow(ts=when(m), lat=m["lat"], lon=m["lon"], fuel=m["fuel"])
             for m in messages if m["t"] == "park"]
    return tels, parks


def test_messages_fit_and_are_in_order():
    msgs = build_messages("sim-0001", load_drive(), 3, END_TS, park=True)
    assert len(msgs) == 3 * 96
    assert all(len(json.dumps(m, separators=(",", ":"))) <= MAX_PAYLOAD_BYTES for m in msgs)
    assert [m["seq"] for m in msgs] == list(range(len(msgs)))
    assert all(a["ts"] < b["ts"] for a, b in zip(msgs, msgs[1:]))
    assert msgs[-1]["t"] == "park" and msgs[-1]["ts"] == END_TS


def test_replay_makes_the_expected_trips():
    for park in (True, False):
        tels, parks = as_rows(build_messages("sim-0001", load_drive(), 6, END_TS, park))
        trips = tr.split_trips(tels, parks)
        assert len(trips) == 6
        for trip in trips:
            s = tr.summarize(trip)
            assert round(s.distance_mi, 2) == 8.58 and round(s.mpg, 1) == 28.6
            assert not tr.gps_disagrees(s)  # positions follow the speed
