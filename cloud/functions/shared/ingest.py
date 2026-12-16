"""
File:        ingest.py
Module:      cloud / ingest
Description: Checks one device message from IoT Hub against the MS2 message dictionary (§9.5)
             and builds the SQL that stores it (schema in cloud/sql/schema.sql). Pure Python
             with no Azure or database calls, so it is unit-tested on the laptop;
             function_app.py runs the statements.
Author(s):   Evan Sipple
Created:     2026-12-03
Revision:    0.1, 2026-12-03, tel/park/theft/err/hb parsing and SQL
             0.2, 2026-12-16, low-range alert while driving, from each tel's rng (E8)
"""

import json
import math
from dataclasses import dataclass, field
from datetime import datetime, timezone
from typing import Any, Mapping, Optional

# Message format version this code understands. Source: MS2 §9.5 ("v": 1).
MSG_VERSION = 1

# Device-to-cloud message types. Source: MS2 §9.5 and plan "Shared contract".
MSG_TYPES = ("tel", "park", "theft", "hb", "err")

# Oldest timestamp accepted, Unix s (2026-01-01 00:00 UTC). Anything older means the device
# clock was never set (E16), e.g. 0 or seconds since boot.
MIN_TS = 1767225600

# How far ahead of the cloud clock a timestamp may be, s. Allows for clock drift; anything
# further means a bad clock.
MAX_FUTURE_S = 300

# Largest value the SQL INT columns hold (seq).
MAX_SQL_INT = 2_147_483_647

# Longest module name the errors.module column holds, characters (schema.sql).
MAX_MODULE_LEN = 16

# Allowed (min, max) for each field, inclusive. The OBD limits are the most each PID's bytes
# can hold (SAE J1979).
RANGES = {
    "lat": (-90.0, 90.0),
    "lon": (-180.0, 180.0),
    "spd": (0.0, 158.4),  # PID 0x0D: 0-255 km/h in mph
    "rpm": (0.0, 16383.75),  # PID 0x0C: (256A+B)/4
    "fuel": (0.0, 100.0),  # PID 0x2F, %
    "maf": (0.0, 655.35),  # PID 0x10: (256A+B)/100 g/s
    "rng": (0.0, 2000.0),  # miles; anything bigger is a bug
    "fa": (0, 2_592_000),  # GPS fix age, s; older than 30 days is meaningless
}

# Fields each type must have, and fields it may have (MS2 §9.5). GPS is optional since there
# may be no fix yet, and fuel since some cars lack PID 0x2F.
REQUIRED = {
    "tel": ("spd", "rpm", "maf"),
    "park": (),
    "theft": (),
    "hb": (),
    "err": ("mod", "code"),
}
OPTIONAL = {
    "tel": ("lat", "lon", "fa", "fuel", "rng"),
    "park": ("lat", "lon", "fa", "fuel"),
    "theft": ("lat", "lon", "spd", "rpm"),
    "hb": ("lat", "lon", "fa"),
    "err": (),
}


class InvalidMessage(ValueError):
    """The message breaks the MS2 message format; it is logged and dropped, not retried."""


@dataclass(frozen=True)
class Message:
    """One checked device message."""

    device_id: str  # ID IoT Hub authenticated (not the JSON "id", which a device could fake)
    t: str  # message type, one of MSG_TYPES
    seq: int  # device sequence number (E10)
    ts: datetime  # UTC, naive, for SQL DATETIME2 (E16)
    fields: Mapping[str, Any] = field(default_factory=dict)  # type-specific fields

    def get(self, name: str) -> Any:
        """Field value, or None if the message did not carry it."""
        return self.fields.get(name)

    @property
    def has_position(self) -> bool:
        """True if the message carries a GPS position."""
        return self.get("lat") is not None and self.get("lon") is not None


@dataclass(frozen=True)
class Statement:
    """One parameterized SQL statement (pyodbc "?" placeholders)."""

    sql: str
    params: tuple
    purpose: str  # short label for logs


def _number(name: str, value: Any, integer: bool = False) -> float:
    """
    _number: Checks one numeric field.
    name:    field name, used in RANGES and error text
    value:   value from the JSON
    integer: True if the field must be a whole number
    returns: the value as float (or int if integer)
    raises:  InvalidMessage if it is not a finite number, not whole when it must be, or out
             of its range in RANGES
    """
    # JSON true/false load as bool, which Python counts as int; they are not numbers here.
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise InvalidMessage(f"{name} is not a number: {value!r}")
    if not math.isfinite(value):
        raise InvalidMessage(f"{name} is not finite: {value!r}")
    if integer and value != int(value):
        raise InvalidMessage(f"{name} is not a whole number: {value!r}")
    if name in RANGES:
        low, high = RANGES[name]
        if not low <= value <= high:
            raise InvalidMessage(f"{name}={value!r} outside {low}..{high}")
    return int(value) if integer else float(value)


def parse_message(body: bytes, hub_device_id: Optional[str], now: datetime) -> Message:
    """
    parse_message: Checks one IoT Hub message body against MS2 §9.5.
    body:          raw message body (UTF-8 JSON)
    hub_device_id: device ID IoT Hub authenticated (iothub-connection-device-id)
    now:           current UTC time, timezone-aware, for the timestamp check
    returns:       the checked Message
    raises:        InvalidMessage for anything that breaks the format, including a JSON "id"
                   that differs from the authenticated device (impersonation)
    """
    if not hub_device_id:
        raise InvalidMessage("no authenticated device ID from IoT Hub")

    try:
        msg = json.loads(body.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise InvalidMessage(f"not JSON: {exc}") from exc
    if not isinstance(msg, dict):
        raise InvalidMessage("JSON is not an object")

    if msg.get("v") != MSG_VERSION:
        raise InvalidMessage(f"unsupported version v={msg.get('v')!r}")

    # The JSON id is only a cross-check: a device holding its own key must not write rows
    # for another device.
    if "id" in msg and msg["id"] != hub_device_id:
        raise InvalidMessage(f"id {msg['id']!r} does not match device {hub_device_id!r}")

    t = msg.get("t")
    if t not in MSG_TYPES:
        raise InvalidMessage(f"unknown type t={t!r}")

    if "seq" not in msg:
        raise InvalidMessage("missing seq")
    seq = int(_number("seq", msg["seq"], integer=True))
    if not 0 <= seq <= MAX_SQL_INT:
        raise InvalidMessage(f"seq={seq} outside 0..{MAX_SQL_INT}")

    if "ts" not in msg:
        raise InvalidMessage("missing ts")
    ts_s = int(_number("ts", msg["ts"], integer=True))
    if ts_s < MIN_TS:
        raise InvalidMessage(f"ts={ts_s} before {MIN_TS}; device clock not set")
    if ts_s > now.timestamp() + MAX_FUTURE_S:
        raise InvalidMessage(f"ts={ts_s} is in the future")
    ts = datetime.fromtimestamp(ts_s, tz=timezone.utc).replace(tzinfo=None)

    fields = {}
    for name in REQUIRED[t]:
        if msg.get(name) is None:
            raise InvalidMessage(f"{t} missing {name}")
    for name in REQUIRED[t] + OPTIONAL[t]:
        value = msg.get(name)
        if value is None:
            continue
        if name == "mod":
            if not isinstance(value, str) or not 0 < len(value) <= MAX_MODULE_LEN:
                raise InvalidMessage(f"mod must be text of 1..{MAX_MODULE_LEN} characters")
            fields[name] = value
        elif name == "code":
            fields[name] = _number(name, value, integer=True)
            if not -32768 <= fields[name] <= 32767:  # SQL SMALLINT
                raise InvalidMessage(f"code={value!r} outside SMALLINT")
        elif name == "fa":
            fields[name] = _number(name, value, integer=True)
        elif name == "rpm":
            # PID 0x0C has 0.25 rpm steps, so the device may send a fraction; SQL keeps whole rpm
            fields[name] = round(_number(name, value))
        else:
            fields[name] = _number(name, value)

    # A position needs both halves; half a position is dropped rather than stored wrong.
    if ("lat" in fields) != ("lon" in fields):
        fields.pop("lat", None)
        fields.pop("lon", None)

    return Message(device_id=hub_device_id, t=t, seq=seq, ts=ts, fields=fields)


def device_exists_sql(device_id: str) -> Statement:
    """Statement that returns one row if the device is registered in the devices table."""
    return Statement("SELECT 1 FROM dbo.devices WHERE device_id = ?;", (device_id,),
                     "device check")


def store_statements(m: Message) -> list:
    """
    store_statements: Builds the SQL that stores one message. Every statement is safe to run
                      twice (E10): rows already stored are skipped, so a retried batch or a
                      message replayed after an outage never makes a duplicate.
    m:                a checked Message
    returns:          list of Statement, run in order in one transaction
    """
    key = (m.device_id, m.ts, m.seq)
    statements = []

    if m.t == "tel":
        statements.append(Statement(
            "INSERT INTO dbo.telemetry (device_id, ts, seq, lat, lon, fa, spd, rpm, fuel, maf,"
            " rng) SELECT ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?"
            " WHERE NOT EXISTS (SELECT 1 FROM dbo.telemetry"
            " WHERE device_id = ? AND ts = ? AND seq = ?);",
            key + (m.get("lat"), m.get("lon"), m.get("fa"), m.get("spd"), m.get("rpm"),
                   m.get("fuel"), m.get("maf"), m.get("rng")) + key,
            "insert telemetry"))
        # Low range while driving (E8): alerts as soon as a tel's range is under the owner's
        # threshold, instead of waiting for the trip to end. One per drive: skipped if the
        # device already has a low-range alert since its last park or stored trip end.
        # function_app.py sends the phone alert after this insert.
        if m.get("rng") is not None:
            statements.append(Statement(
                "INSERT INTO dbo.alerts (device_id, alert_type, ts, lat, lon)"
                " SELECT d.device_id, 'low_range', ?, ?, ? FROM dbo.devices AS d"
                " WHERE d.device_id = ? AND ? < d.low_range_thr_mi"
                " AND NOT EXISTS (SELECT 1 FROM dbo.alerts AS a"
                " WHERE a.device_id = ? AND a.alert_type = 'low_range'"
                " AND a.ts > COALESCE((SELECT MAX(b.drive_start) FROM ("
                " SELECT MAX(p.ts) AS drive_start FROM dbo.parks AS p"
                " WHERE p.device_id = ? AND p.ts < ?"
                " UNION ALL SELECT MAX(t.end_ts) FROM dbo.trips AS t"
                " WHERE t.device_id = ? AND t.end_ts < ?) AS b), '1900-01-01'));",
                (m.ts, m.get("lat"), m.get("lon"), m.device_id, m.get("rng"), m.device_id,
                 m.device_id, m.ts, m.device_id, m.ts),
                "insert low-range alert"))
    elif m.t == "park":
        # The trips timer Function (function_app.py) ends the trip at this park on its next run.
        statements.append(Statement(
            "INSERT INTO dbo.parks (device_id, ts, seq, lat, lon, fa, fuel)"
            " SELECT ?, ?, ?, ?, ?, ?, ?"
            " WHERE NOT EXISTS (SELECT 1 FROM dbo.parks"
            " WHERE device_id = ? AND ts = ? AND seq = ?);",
            key + (m.get("lat"), m.get("lon"), m.get("fa"), m.get("fuel")) + key,
            "insert park"))
    elif m.t == "theft":
        # Only stored if the cloud also has the device armed, so no false alarms (E7)
        # function_app.py sends the phone alert after this insert (notify.py, E7).
        statements.append(Statement(
            "INSERT INTO dbo.alerts (device_id, alert_type, ts, lat, lon)"
            " SELECT d.device_id, 'theft', ?, ?, ? FROM dbo.devices AS d"
            " WHERE d.device_id = ? AND d.armed = 1"
            " AND NOT EXISTS (SELECT 1 FROM dbo.alerts AS a"
            " WHERE a.device_id = ? AND a.alert_type = 'theft' AND a.ts = ?);",
            (m.ts, m.get("lat"), m.get("lon"), m.device_id, m.device_id, m.ts),
            "insert theft alert"))
    elif m.t == "err":
        statements.append(Statement(
            "INSERT INTO dbo.errors (device_id, ts, seq, module, code)"
            " SELECT ?, ?, ?, ?, ?"
            " WHERE NOT EXISTS (SELECT 1 FROM dbo.errors"
            " WHERE device_id = ? AND ts = ? AND seq = ?);",
            key + (m.get("mod"), m.get("code")) + key,
            "insert error"))
    # hb has no table of its own: it only refreshes the device's latest state below.

    statements.append(latest_state_statement(m))
    return statements


def latest_state_statement(m: Message) -> Statement:
    """
    latest_state_statement: Updates the device's last_* columns, but only with a message at
                            least as new as the one already recorded, so messages replayed
                            oldest-first after an outage (E10) never move the car back in time.
    m:                      a checked Message
    returns:                the UPDATE Statement
    """
    newer = " WHERE device_id = ? AND (last_seen IS NULL OR last_seen <= ?);"
    if m.has_position:
        return Statement(
            "UPDATE dbo.devices SET last_seen = ?, last_type = ?, last_lat = ?, last_lon = ?,"
            " last_fa = ?" + newer,
            (m.ts, m.t, m.get("lat"), m.get("lon"), m.get("fa"), m.device_id, m.ts),
            "update latest state")
    # No position (err, or no GPS fix): keep the last known position.
    return Statement(
        "UPDATE dbo.devices SET last_seen = ?, last_type = ?" + newer,
        (m.ts, m.t, m.device_id, m.ts),
        "update latest state")
