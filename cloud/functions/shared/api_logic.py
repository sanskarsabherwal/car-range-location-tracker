"""
File:        api_logic.py
Module:      cloud / dashboard API
Description: The dashboard API's checks, SQL and JSON shapes (MS2 E9, E11, E15, plan E3), with
             no Azure or database calls, so they are unit-tested on the laptop; api.py runs them.
             Sign-in is done by App Service authentication, the login Azure runs in front of
             this Function App. It adds the signed-in user in x-ms-client-principal-* headers,
             which callers cannot set themselves while it is on. Source: Microsoft, "Work with
             user identities in Azure App Service authentication".
             Every device route checks that the signed-in user owns the device (E9).
Author(s):   Evan Sipple
Created:     2026-12-15
Revision:    0.1, 2026-12-15, first version
             0.2, 2026-12-15, App Service sign-in instead of Static Web Apps (not available
             in the subscription's regions); page files
"""

import re
from dataclasses import dataclass
from datetime import datetime, timedelta, timezone
from typing import Any, Mapping, Optional, Sequence

from shared import device_messages as dm
from shared import notify
from shared.ingest import Statement

# Headers App Service authentication adds for a signed-in user. Source: Microsoft, "Work with
# user identities in Azure App Service authentication".
USER_ID_HEADER = "x-ms-client-principal-id"
USER_NAME_HEADER = "x-ms-client-principal-name"
PROVIDER_HEADER = "x-ms-client-principal-idp"

# The dashboard's files the site serves, with their types. A fixed list, so no request can
# read any other file of the app. "" is the home page.
PAGE_FILES = {
    "": ("index.html", "text/html"),
    "index.html": ("index.html", "text/html"),
    "account.js": ("account.js", "text/javascript"),
    "route.js": ("route.js", "text/javascript"),
}

# Device IDs: 12 hex digits of the ESP32 MAC (E11), or the simulator's sim-0001.
DEVICE_ID_PATTERN = re.compile(r"^([0-9A-F]{12}|sim-[0-9]{4})$")

# Most history the messages route returns, and the default. A day covers "where was it
# parked this morning"; the live map only asks for new rows after that.
MAX_MESSAGE_HISTORY = timedelta(days=1)
DEFAULT_MESSAGE_HISTORY = timedelta(hours=6)
# Most rows one call returns, per table. Our choice: a day of tel at one per 10 s is 8640.
MAX_ROWS = 9000
# Rows the trips, alerts and health routes return (newest first). Our choice.
LIST_ROWS = 50

# Manual tank sizes accepted, US gal (E5, cars not in the lookup table). Our choice: from a
# small motorcycle to a large truck.
MIN_TANK_GAL = 2.0
MAX_TANK_GAL = 60.0

# Firmware error codes (car_range_location_tracker/include/status.h), for device health
# (E15). A copy: tests/test_api.py checks it still matches status.h.
ERROR_NAMES = {
    1: "CAN driver install failed", 2: "CAN driver start failed",
    3: "CAN bus off", 4: "CAN paused after repeated bus off",
    5: "Car stopped answering while moving",
    10: "GPS antenna power refused", 11: "GPS would not turn on",
    12: "No GPS fix for 10 minutes",
    20: "Modem did not power off", 21: "Could not join the cell network",
    22: "No data connection", 23: "Could not reach the time server",
    24: "Time server reply unusable", 25: "IoT Hub login failed", 26: "Publish failed",
    27: "Modem power cycled by watchdog",
    28: "Could not subscribe to cloud messages",
    40: "Flash queue could not start", 41: "Message not saved to flash",
    42: "Data use count not saved to flash",
    50: "Task watchdog could not be set", 51: "Task not added to watchdog",
    52: "Restarted after a crash", 53: "Restarted by task watchdog",
    54: "Restarted by interrupt watchdog", 55: "Restarted by other watchdog",
    56: "Restarted after low voltage (brownout)",
    60: "Message too long", 61: "Out of memory", 62: "Comms task stuck, restarted",
    63: "Watchdog test failed",
    70: "Settings from the cloud were invalid", 71: "Settings from the cloud not saved",
    72: "Command from the cloud was invalid", 73: "Command from the cloud not saved",
    80: "Sleep wake could not be set",
}


class ApiError(Exception):
    """A request the API refuses; api.py turns it into an HTTP response."""

    def __init__(self, status: int, message: str):
        """status is the HTTP status to answer with."""
        super().__init__(message)
        self.status = status
        self.message = message


@dataclass(frozen=True)
class Principal:
    """The signed-in user, from App Service authentication."""

    user_id: str  # stable per user and provider; stored as users.auth_id
    name: str  # e.g. the email address
    provider: str  # e.g. "aad" or "github"


def parse_principal(headers: Mapping[str, str]) -> Principal:
    """
    parse_principal: Reads the signed-in user from App Service authentication's headers.
    headers: the request's headers (names in any case)
    returns: Principal; user_id is "<provider>:<id>", so IDs of two providers cannot clash
    raises:  ApiError 401 if the headers are missing (not signed in)
    """
    low = {k.lower(): v for k, v in headers.items()}
    user_id, provider = low.get(USER_ID_HEADER), low.get(PROVIDER_HEADER)
    if not user_id or not provider:
        raise ApiError(401, "Sign in first")
    return Principal(user_id=f"{provider}:{user_id}"[:128],
                     name=(low.get(USER_NAME_HEADER) or "")[:254], provider=provider)


def check_device_id(device_id: Any) -> str:
    """A well-formed device ID, upper-cased MAC; ApiError 400 if not (E11)."""
    text = str(device_id or "").strip()
    if not text.startswith("sim-"):
        text = text.replace(":", "").replace("-", "").upper()
    if not DEVICE_ID_PATTERN.match(text):
        raise ApiError(400, "A device ID is 12 characters, 0-9 and A-F")
    return text


def unix(ts: Optional[datetime]) -> Optional[int]:
    """Naive-UTC SQL time to Unix seconds."""
    return None if ts is None else int(ts.replace(tzinfo=timezone.utc).timestamp())


def from_unix(value: Any) -> datetime:
    """Unix seconds from a query string to naive UTC; ApiError 400 if not a number."""
    try:
        return datetime.fromtimestamp(int(value), tz=timezone.utc).replace(tzinfo=None)
    except (TypeError, ValueError, OverflowError, OSError):
        raise ApiError(400, "since must be Unix seconds")


def _num(value: Any) -> Optional[float]:
    """SQL DECIMAL to float for JSON."""
    return None if value is None else float(value)


# --- Users and ownership ---

def upsert_user_sql(p: Principal) -> Statement:
    """Adds the user on first sign-in (E9). Returns their user_id as one row."""
    return Statement(
        # NOCOUNT: otherwise the INSERT's row count comes back first and pyodbc's fetchall()
        # finds no rows
        "SET NOCOUNT ON; IF NOT EXISTS (SELECT 1 FROM dbo.users WHERE auth_id = ?)"
        " INSERT INTO dbo.users (auth_id, email) VALUES (?, ?);"
        " SELECT user_id FROM dbo.users WHERE auth_id = ?;",
        (p.user_id, p.user_id, p.name or None, p.user_id), "upsert user")


def owned_device_sql(user_id: int, device_id: str) -> Statement:
    """One row if the user owns the device."""
    return Statement("SELECT 1 FROM dbo.devices WHERE device_id = ? AND user_id = ?;",
                     (device_id, user_id), "owned device")


# Columns in device_json order
_DEVICE_SELECT = (
    "SELECT d.device_id, d.vehicle_id, v.[year], v.make, v.model, v.[trim],"
    " COALESCE(d.tank_gal_manual, v.tank_gal), d.armed, d.low_range_thr_mi, d.mpg_pred,"
    " CASE WHEN d.ntfy_topic IS NULL THEN 0 ELSE 1 END, d.last_seen, d.last_type,"
    " d.last_lat, d.last_lon, d.last_fa, d.tank_gal_manual"
    " FROM dbo.devices AS d LEFT JOIN dbo.vehicles AS v ON v.vehicle_id = d.vehicle_id")


def my_devices_sql(user_id: int) -> Statement:
    """The user's devices with their settings and latest state."""
    return Statement(_DEVICE_SELECT + " WHERE d.user_id = ? ORDER BY d.device_id;",
                     (user_id,), "my devices")


def device_sql(device_id: str) -> Statement:
    """One device with its settings and latest state."""
    return Statement(_DEVICE_SELECT + " WHERE d.device_id = ?;", (device_id,), "device")


def device_json(row: Sequence) -> dict:
    """One row of my_devices_sql or device_sql as JSON."""
    vehicle = None
    if row[1] is not None:
        vehicle = {"vehicle_id": row[1], "year": row[2], "make": row[3], "model": row[4],
                   "trim": row[5]}
    return {"device_id": row[0], "vehicle": vehicle, "tank_gal": _num(row[6]),
            "armed": bool(row[7]), "low_range_thr_mi": row[8], "mpg_pred": _num(row[9]),
            "alerts_on": bool(row[10]), "last_seen": unix(row[11]), "last_type": row[12],
            "last_lat": _num(row[13]), "last_lon": _num(row[14]), "last_fa": row[15],
            "tank_gal_manual": _num(row[16])}


def viewer_json(device: dict) -> dict:
    """device_json without what only the owner should know: a thief could check whether
    theft alerts are on."""
    return {k: v for k, v in device.items() if k not in ("armed", "alerts_on")}


def link_device_sql(user_id: int, device_id: str, now: datetime) -> Statement:
    """Links a registered, unlinked device to the user (E9, E11). Changes one row, or none
    if the device is linked already (to anyone)."""
    return Statement(
        "UPDATE dbo.devices SET user_id = ?, linked_at = ? WHERE device_id = ?"
        " AND user_id IS NULL;", (user_id, now, device_id), "link device")


def device_owner_sql(device_id: str) -> Statement:
    """The device's owner (user_id, may be NULL), or no row if it is not registered."""
    return Statement("SELECT user_id FROM dbo.devices WHERE device_id = ?;", (device_id,),
                     "device owner")


# --- Vehicles and settings ---

def vehicles_sql() -> Statement:
    return Statement(
        "SELECT vehicle_id, [year], make, model, [trim], tank_gal, epa_city, epa_hwy"
        " FROM dbo.vehicles ORDER BY [year] DESC, make, model, [trim];", (), "vehicles")


def vehicle_json(row: Sequence) -> dict:
    """One vehicles_sql row as JSON."""
    return {"vehicle_id": row[0], "year": row[1], "make": row[2], "model": row[3],
            "trim": row[4], "tank_gal": _num(row[5]), "epa_city": _num(row[6]),
            "epa_hwy": _num(row[7])}


@dataclass(frozen=True)
class Settings:
    """Changes to a device's settings; None = leave as is."""

    vehicle_id: Optional[int] = None
    tank_gal_manual: Optional[float] = None
    clear_tank: bool = False  # true: forget the manual tank size
    low_range_thr_mi: Optional[int] = None
    ntfy_topic: Optional[str] = None
    clear_topic: bool = False  # true: turn phone alerts off


def parse_settings(body: Any) -> Settings:
    """
    parse_settings: Checks a settings request body.
    body:    parsed JSON object with any of vehicle_id, tank_gal_manual (number or null),
             low_range_thr_mi, ntfy_topic (text or null)
    returns: Settings
    raises:  ApiError 400 with a message the page can show
    """
    if not isinstance(body, dict) or not body:
        raise ApiError(400, "Nothing to change")
    s = {}
    if "vehicle_id" in body:
        if not isinstance(body["vehicle_id"], int) or isinstance(body["vehicle_id"], bool):
            raise ApiError(400, "Pick a vehicle from the list")
        s["vehicle_id"] = body["vehicle_id"]
    if "tank_gal_manual" in body:
        tank = body["tank_gal_manual"]
        if tank is None:
            s["clear_tank"] = True
        elif isinstance(tank, (int, float)) and not isinstance(tank, bool) \
                and MIN_TANK_GAL <= tank <= MAX_TANK_GAL:
            s["tank_gal_manual"] = round(float(tank), 1)
        else:
            raise ApiError(400, f"Tank size must be {MIN_TANK_GAL:g}-{MAX_TANK_GAL:g} gallons")
    if "low_range_thr_mi" in body:
        thr = body["low_range_thr_mi"]
        if not isinstance(thr, int) or isinstance(thr, bool) \
                or not dm.MIN_THRESHOLD_MI <= thr <= dm.MAX_THRESHOLD_MI:
            raise ApiError(400, f"Threshold must be {dm.MIN_THRESHOLD_MI}-"
                                f"{dm.MAX_THRESHOLD_MI} miles")
        s["low_range_thr_mi"] = thr
    if "ntfy_topic" in body:
        topic = body["ntfy_topic"]
        if topic is None or topic == "":
            s["clear_topic"] = True
        elif notify.valid_topic(topic):
            s["ntfy_topic"] = topic
        else:
            raise ApiError(400, "Alert topic: 16-64 letters, digits, - or _")
    if not s:
        raise ApiError(400, "Nothing to change")
    return Settings(**s)


def vehicle_exists_sql(vehicle_id: int) -> Statement:
    """Returns one row if the vehicle ID is in the lookup table."""
    return Statement("SELECT 1 FROM dbo.vehicles WHERE vehicle_id = ?;", (vehicle_id,),
                     "vehicle exists")


def update_settings_sql(device_id: str, s: Settings) -> Statement:
    """One UPDATE for the fields that change."""
    sets, params = [], []
    if s.vehicle_id is not None:
        sets.append("vehicle_id = ?")
        params.append(s.vehicle_id)
    if s.tank_gal_manual is not None:
        sets.append("tank_gal_manual = ?")
        params.append(s.tank_gal_manual)
    if s.clear_tank:
        sets.append("tank_gal_manual = NULL")
    if s.low_range_thr_mi is not None:
        sets.append("low_range_thr_mi = ?")
        params.append(s.low_range_thr_mi)
    if s.ntfy_topic is not None:
        sets.append("ntfy_topic = ?")
        params.append(s.ntfy_topic)
    if s.clear_topic:
        sets.append("ntfy_topic = NULL")
    return Statement(f"UPDATE dbo.devices SET {', '.join(sets)} WHERE device_id = ?;",
                     tuple(params) + (device_id,), "update settings")


def cfg_values_sql(device_id: str) -> Statement:
    """What a cfg message needs: predicted MPG, EPA ratings and tank size."""
    return Statement(
        "SELECT d.mpg_pred, v.epa_city, v.epa_hwy, COALESCE(d.tank_gal_manual, v.tank_gal)"
        " FROM dbo.devices AS d LEFT JOIN dbo.vehicles AS v ON v.vehicle_id = d.vehicle_id"
        " WHERE d.device_id = ?;", (device_id,), "cfg values")


def set_armed_sql(device_id: str, armed: bool) -> Statement:
    """Stores the armed flag the dashboard set (E7, E9)."""
    return Statement("UPDATE dbo.devices SET armed = ? WHERE device_id = ?;",
                     (1 if armed else 0, device_id), "set armed")


# --- Data for the dashboard ---

def message_window(since: Optional[datetime], now: datetime) -> datetime:
    """Start of the messages route's window: `since`, but no more than a day back."""
    start = since if since is not None else now - DEFAULT_MESSAGE_HISTORY
    return max(start, now - MAX_MESSAGE_HISTORY)


def telemetry_rows_sql(device_id: str, start: datetime) -> Statement:
    """The device's tel rows newer than `start`, oldest first."""
    return Statement(
        f"SELECT TOP {MAX_ROWS} ts, seq, lat, lon, fa, spd, rpm, fuel, maf, rng"
        " FROM dbo.telemetry WHERE device_id = ? AND ts > ? ORDER BY ts, seq;",
        (device_id, start), "telemetry rows")


def park_rows_sql(device_id: str, start: datetime) -> Statement:
    """The device's park rows newer than `start`, oldest first."""
    return Statement(
        f"SELECT TOP {MAX_ROWS} ts, seq, lat, lon, fa, fuel FROM dbo.parks"
        " WHERE device_id = ? AND ts > ? ORDER BY ts, seq;", (device_id, start), "park rows")


def last_park_sql(device_id: str) -> Statement:
    """The newest park, so "last parked" shows even when it is older than the window (E2)."""
    return Statement("SELECT TOP 1 ts, seq, lat, lon, fa, fuel FROM dbo.parks"
                     " WHERE device_id = ? ORDER BY ts DESC;", (device_id,), "last park")


def theft_rows_sql(device_id: str, start: datetime) -> Statement:
    """The device's theft alerts newer than `start`, oldest first."""
    return Statement(
        f"SELECT TOP {MAX_ROWS} alert_id, ts, lat, lon FROM dbo.alerts WHERE device_id = ?"
        " AND alert_type = 'theft' AND ts > ? ORDER BY ts;", (device_id, start), "theft rows")


def _drop_none(d: dict) -> dict:
    """The dict without its None values, so absent fields stay absent."""
    return {k: v for k, v in d.items() if v is not None}


def messages_json(device_id: str, tel: Sequence, parks: Sequence, thefts: Sequence) -> list:
    """
    messages_json: Stored rows back in the MS2 §9.5 message shape, oldest first, so the
                   dashboard's "Live URL" source reads them like the board's own messages.
    returns:       list of message dicts
    """
    out = []
    for r in tel:
        out.append(_drop_none({"v": 1, "id": device_id, "t": "tel", "seq": r[1],
                               "ts": unix(r[0]), "lat": _num(r[2]), "lon": _num(r[3]),
                               "fa": r[4], "spd": _num(r[5]), "rpm": r[6], "fuel": _num(r[7]),
                               "maf": _num(r[8]), "rng": _num(r[9])}))
    for r in parks:
        out.append(_drop_none({"v": 1, "id": device_id, "t": "park", "seq": r[1],
                               "ts": unix(r[0]), "lat": _num(r[2]), "lon": _num(r[3]),
                               "fa": r[4], "fuel": _num(r[5])}))
    for r in thefts:
        # Alerts have no seq; the alert ID keeps the dashboard's (id, seq, ts) key unique
        out.append(_drop_none({"v": 1, "id": device_id, "t": "theft", "seq": r[0],
                               "ts": unix(r[1]), "lat": _num(r[2]), "lon": _num(r[3])}))
    # Same order the dashboard uses: time, then sequence number
    return sorted(out, key=lambda m: (m["ts"], m["seq"]))


def trips_sql(device_id: str) -> Statement:
    """The device's newest trips, newest first."""
    return Statement(
        f"SELECT TOP {LIST_ROWS} trip_id, start_ts, end_ts, start_lat, start_lon, end_lat,"
        " end_lon, distance_mi, fuel_gal, mpg, avg_speed_mph, idle_s, length_s,"
        " mpg_pred_at_start FROM dbo.trips WHERE device_id = ? ORDER BY end_ts DESC;",
        (device_id,), "trips")


def trip_json(r: Sequence) -> dict:
    """One trips_sql row as JSON. Times are Unix seconds."""
    return {"trip_id": r[0], "start": unix(r[1]), "end": unix(r[2]),
            "start_lat": _num(r[3]), "start_lon": _num(r[4]), "end_lat": _num(r[5]),
            "end_lon": _num(r[6]), "miles": _num(r[7]), "gallons": _num(r[8]),
            "mpg": _num(r[9]), "avg_speed_mph": _num(r[10]), "idle_s": r[11],
            "length_s": r[12], "mpg_pred_at_start": _num(r[13])}


def check_trip_id(raw: Optional[str]) -> int:
    """The {trip_id} of a route as a number; ApiError 404 if it can't be one."""
    if not raw or not re.fullmatch(r"[0-9]{1,9}", raw):
        raise ApiError(404, "No such trip")
    return int(raw)


def trip_rows_sql(device_id: str, trip_id: int) -> Statement:
    """The tel rows of one trip, oldest first. None if the trip is another device's."""
    return Statement(
        f"SELECT TOP {MAX_ROWS} m.lat, m.lon, m.spd, m.fuel FROM dbo.trips AS t"
        " JOIN dbo.telemetry AS m ON m.device_id = t.device_id"
        " AND m.ts BETWEEN t.start_ts AND t.end_ts"
        " WHERE t.trip_id = ? AND t.device_id = ? ORDER BY m.ts, m.seq;",
        (trip_id, device_id), "trip rows")


def trip_detail_json(rows: Sequence) -> dict:
    """What the trips table doesn't hold, from trip_rows_sql's rows: the route, the fastest
    10 s average speed, and the fuel level at each end (None if never reported)."""
    fuel = [_num(r[3]) for r in rows if r[3] is not None]
    return {"route": [[_num(r[0]), _num(r[1])] for r in rows
                      if r[0] is not None and r[1] is not None],
            "top_speed_mph": max((_num(r[2]) for r in rows if r[2] is not None), default=None),
            "fuel_start": fuel[0] if fuel else None, "fuel_end": fuel[-1] if fuel else None}


def alerts_sql(device_id: str) -> Statement:
    """The device's newest alerts, newest first."""
    return Statement(
        f"SELECT TOP {LIST_ROWS} alert_id, alert_type, ts, lat, lon, trip_id, notified_at"
        " FROM dbo.alerts WHERE device_id = ? ORDER BY ts DESC;", (device_id,), "alerts")


def alert_json(r: Sequence) -> dict:
    """One alerts_sql row as JSON. Times are Unix seconds."""
    return {"alert_id": r[0], "type": r[1], "ts": unix(r[2]), "lat": _num(r[3]),
            "lon": _num(r[4]), "trip_id": r[5], "notified": unix(r[6])}


def errors_sql(device_id: str) -> Statement:
    """The device's newest logged faults, newest first."""
    return Statement(
        f"SELECT TOP {LIST_ROWS} ts, module, code FROM dbo.errors WHERE device_id = ?"
        " ORDER BY ts DESC, seq DESC;", (device_id,), "errors")


def error_json(r: Sequence) -> dict:
    """One errors_sql row as JSON, with the fault's name."""
    return {"ts": unix(r[0]), "module": r[1], "code": r[2],
            "what": ERROR_NAMES.get(r[2], f"Error {r[2]}")}
