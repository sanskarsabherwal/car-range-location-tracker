"""
File:        test_ingest.py
Module:      cloud / tests
Description: Tests for shared/ingest.py (message checks and SQL building). No Azure or
             database needed.
Author(s):   Evan Sipple
Created:     2026-12-03
Revision:    0.1, 2026-12-03, first tests
"""

import json
from datetime import datetime, timezone

import pytest

from shared.ingest import (
    InvalidMessage,
    device_exists_sql,
    latest_state_statement,
    parse_message,
    store_statements,
)

DEVICE = "A4CF12345678"
# Fixed "now" so timestamp checks do not depend on when the tests run.
NOW = datetime(2026, 12, 3, 18, 0, 0, tzinfo=timezone.utc)
TS = int(NOW.timestamp()) - 60


def tel(**changes):
    """MS2 §9.5 example tel message, with optional field changes (None removes a field)."""
    msg = {"v": 1, "id": DEVICE, "t": "tel", "seq": 1042, "ts": TS, "lat": 40.81952,
           "lon": -96.70051, "fa": 3, "spd": 42, "rpm": 2150, "fuel": 63.5, "maf": 8.42}
    msg.update(changes)
    return {k: v for k, v in msg.items() if v is not None}


def body(msg):
    """Encodes a message dict the way IoT Hub delivers it."""
    return json.dumps(msg).encode("utf-8")


def parse(msg, device=DEVICE):
    return parse_message(body(msg), device, NOW)


# ---- parse_message: valid messages ----

def test_tel_from_ms2_example_parses():
    m = parse(tel())
    assert (m.device_id, m.t, m.seq) == (DEVICE, "tel", 1042)
    assert m.ts == datetime.fromtimestamp(TS, tz=timezone.utc).replace(tzinfo=None)
    assert m.get("spd") == 42.0 and m.get("rpm") == 2150 and m.get("fa") == 3
    assert m.has_position


def test_simulator_tel_with_rng_parses():
    m = parse(tel(rng=210.0))
    assert m.get("rng") == 210.0


def test_tel_without_gps_or_fuel_parses():
    m = parse(tel(lat=None, lon=None, fa=None, fuel=None))
    assert not m.has_position
    assert m.get("fuel") is None


def test_json_id_is_optional():
    assert parse(tel(id=None)).device_id == DEVICE


def test_fractional_rpm_is_rounded():
    assert parse(tel(rpm=2150.75)).get("rpm") == 2151


def test_half_a_position_is_dropped():
    m = parse(tel(lon=None))
    assert m.get("lat") is None and not m.has_position


def test_err_parses():
    m = parse({"v": 1, "id": DEVICE, "t": "err", "seq": 7, "ts": TS, "mod": "modem_mqtt",
               "code": 12})
    assert (m.t, m.get("mod"), m.get("code")) == ("err", "modem_mqtt", 12)


def test_hb_parses():
    m = parse({"v": 1, "id": DEVICE, "t": "hb", "seq": 8, "ts": TS, "lat": 40.8,
               "lon": -96.7, "fa": 900})
    assert m.t == "hb" and m.has_position


# ---- parse_message: rejected messages ----

@pytest.mark.parametrize("raw", [
    b"hello 1",          # the board's test messages before real tel exists
    b"\xff\xfe",         # not UTF-8
    b"[1, 2]",           # JSON but not an object
])
def test_non_message_bodies_are_rejected(raw):
    with pytest.raises(InvalidMessage):
        parse_message(raw, DEVICE, NOW)


def test_missing_authenticated_device_is_rejected():
    with pytest.raises(InvalidMessage, match="authenticated"):
        parse(tel(), device=None)


def test_impersonation_is_rejected():
    with pytest.raises(InvalidMessage, match="does not match"):
        parse(tel(id="SOMEONEELSE1"))


@pytest.mark.parametrize("changes, reason", [
    ({"v": 2}, "version"),
    ({"t": "xyz"}, "type"),
    ({"seq": None}, "seq"),
    ({"seq": -1}, "seq"),
    ({"seq": 1.5}, "whole"),
    ({"ts": None}, "ts"),
    ({"ts": 12}, "clock"),                 # device clock never set (E16)
    ({"ts": TS + 3600}, "future"),
    ({"spd": True}, "not a number"),       # JSON true is not a speed
    ({"spd": "42"}, "not a number"),
    ({"spd": 500}, "outside"),
    ({"lat": 91}, "outside"),
    ({"fuel": 101}, "outside"),
    ({"maf": None}, "missing maf"),
])
def test_bad_fields_are_rejected(changes, reason):
    with pytest.raises(InvalidMessage, match=reason):
        parse(tel(**changes))


def test_nan_is_rejected():
    raw = body(tel()).replace(b'"spd": 42', b'"spd": NaN')
    with pytest.raises(InvalidMessage, match="finite"):
        parse_message(raw, DEVICE, NOW)


def test_err_module_name_too_long_is_rejected():
    with pytest.raises(InvalidMessage, match="mod"):
        parse({"v": 1, "t": "err", "seq": 1, "ts": TS, "mod": "x" * 17, "code": 1})


# ---- SQL building ----

def placeholders_match(statement):
    return statement.sql.count("?") == len(statement.params)


@pytest.mark.parametrize("msg, first_table", [
    (tel(), "dbo.telemetry"),
    ({"v": 1, "t": "park", "seq": 2, "ts": TS, "lat": 40.8, "lon": -96.7, "fa": 5,
      "fuel": 60.0}, "dbo.parks"),
    ({"v": 1, "t": "theft", "seq": 3, "ts": TS, "lat": 40.8, "lon": -96.7, "spd": 5,
      "rpm": 900}, "dbo.alerts"),
    ({"v": 1, "t": "err", "seq": 4, "ts": TS, "mod": "gps", "code": 3}, "dbo.errors"),
])
def test_each_type_inserts_then_updates_latest_state(msg, first_table):
    statements = store_statements(parse(msg))
    assert len(statements) == 2
    assert statements[0].sql.startswith(f"INSERT INTO {first_table}")
    assert "NOT EXISTS" in statements[0].sql  # safe to run twice (E10)
    assert statements[1].sql.startswith("UPDATE dbo.devices")
    assert all(placeholders_match(s) for s in statements)


def test_hb_only_updates_latest_state():
    statements = store_statements(parse({"v": 1, "t": "hb", "seq": 9, "ts": TS}))
    assert len(statements) == 1
    assert statements[0].sql.startswith("UPDATE dbo.devices")
    assert placeholders_match(statements[0])


def test_theft_needs_device_armed():
    statements = store_statements(parse({"v": 1, "t": "theft", "seq": 3, "ts": TS}))
    assert "armed = 1" in statements[0].sql


def test_tel_with_rng_checks_low_range():
    statements = store_statements(parse(tel(rng=40.0)))
    assert len(statements) == 3
    alert = statements[1]
    assert alert.purpose == "insert low-range alert"
    assert "'low_range'" in alert.sql and "low_range_thr_mi" in alert.sql
    assert "NOT EXISTS" in alert.sql  # one per drive, and safe to run twice (E8, E10)
    assert 40.0 in alert.params
    assert all(placeholders_match(s) for s in statements)


def test_tel_without_rng_has_no_low_range_check():
    statements = store_statements(parse(tel()))
    assert all(s.purpose != "insert low-range alert" for s in statements)


def test_latest_state_never_goes_back_in_time():
    s = latest_state_statement(parse(tel()))
    assert "last_seen <= ?" in s.sql
    assert placeholders_match(s)


def test_latest_state_keeps_old_position_when_message_has_none():
    s = latest_state_statement(parse(tel(lat=None, lon=None)))
    assert "last_lat" not in s.sql
    assert placeholders_match(s)


def test_tel_values_are_passed_in_column_order():
    s = store_statements(parse(tel(rng=210.0)))[0]
    # device_id, ts, seq, lat, lon, fa, spd, rpm, fuel, maf, rng, then the dedup key
    assert s.params[0] == DEVICE and s.params[2] == 1042
    assert s.params[3:11] == (40.81952, -96.70051, 3, 42.0, 2150, 63.5, 8.42, 210.0)
    assert s.params[11:] == s.params[:3]


def test_device_check_is_parameterized():
    s = device_exists_sql(DEVICE)
    assert s.params == (DEVICE,) and placeholders_match(s)
