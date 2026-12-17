"""
File:        test_api.py
Module:      cloud / tests
Description: Tests for the dashboard API: shared/api_logic.py (sign-in header, checks, SQL,
             JSON) and api.py's request handling against a fake database. No Azure needed.
Author(s):   Evan Sipple
Created:     2026-12-15
Revision:    0.1, 2026-12-15, first tests
"""

import json
import re
from datetime import datetime, timedelta
from pathlib import Path

import azure.functions as func
import pytest

import api
from shared import api_logic as al
from shared import db

NOW = datetime(2026, 12, 15, 18, 0, 0)
STATUS_H = (Path(__file__).resolve().parents[3] / "car_range_location_tracker" / "include"
            / "status.h")


def signed_in(user_id="u-123", provider="aad"):
    """The headers App Service authentication adds for a signed-in user."""
    return {"X-MS-CLIENT-PRINCIPAL-ID": user_id, "X-MS-CLIENT-PRINCIPAL-NAME": "evan@example.com",
            "X-MS-CLIENT-PRINCIPAL-IDP": provider}


# ---- sign-in ----

def test_principal_parsed():
    p = al.parse_principal(signed_in())
    assert (p.user_id, p.name, p.provider) == ("aad:u-123", "evan@example.com", "aad")


@pytest.mark.parametrize("headers", [{}, signed_in(user_id=""), signed_in(provider=""),
                                     {"X-MS-CLIENT-PRINCIPAL-NAME": "evan@example.com"}])
def test_not_signed_in(headers):
    with pytest.raises(al.ApiError) as e:
        al.parse_principal(headers)
    assert e.value.status == 401


# ---- checks ----

@pytest.mark.parametrize("raw,clean", [("c82e18aca46c", "C82E18ACA46C"),
                                       ("C8:2E:18:AC:A4:6C", "C82E18ACA46C"),
                                       ("sim-0001", "sim-0001")])
def test_device_ids(raw, clean):
    assert al.check_device_id(raw) == clean


@pytest.mark.parametrize("raw", [None, "", "C82E18", "C82E18ACA46CXX", "'; DROP TABLE x --"])
def test_bad_device_ids(raw):
    with pytest.raises(al.ApiError):
        al.check_device_id(raw)


def test_settings_parsed():
    s = al.parse_settings({"vehicle_id": 2, "tank_gal_manual": 11.04, "low_range_thr_mi": 25,
                           "ntfy_topic": "ghostriders-test-3f9a2c71b8"})
    assert (s.vehicle_id, s.tank_gal_manual, s.low_range_thr_mi) == (2, 11.0, 25)
    st = al.update_settings_sql("C82E18ACA46C", s)
    assert st.sql.count("?") == len(st.params) == 5


def test_settings_clear_values():
    s = al.parse_settings({"tank_gal_manual": None, "ntfy_topic": ""})
    assert s.clear_tank and s.clear_topic
    assert "tank_gal_manual = NULL" in al.update_settings_sql("X", s).sql


@pytest.mark.parametrize("body", [{}, [], {"vehicle_id": "2"}, {"vehicle_id": True},
                                  {"tank_gal_manual": 500}, {"low_range_thr_mi": 1},
                                  {"low_range_thr_mi": 25.5}, {"ntfy_topic": "short"},
                                  {"unknown": 1}])
def test_bad_settings(body):
    with pytest.raises(al.ApiError) as e:
        al.parse_settings(body)
    assert e.value.status == 400


def test_message_window_is_capped():
    assert al.message_window(None, NOW) == NOW - al.DEFAULT_MESSAGE_HISTORY
    assert al.message_window(NOW - timedelta(days=9), NOW) == NOW - al.MAX_MESSAGE_HISTORY
    assert al.message_window(NOW - timedelta(minutes=1), NOW) == NOW - timedelta(minutes=1)


def test_from_unix():
    assert al.from_unix(str(al.unix(NOW))) == NOW
    with pytest.raises(al.ApiError):
        al.from_unix("yesterday")


# ---- JSON ----

def test_messages_in_board_format():
    tel = [(NOW, 4, 40.8, -96.7, 3, 25.0, 1900, 55.0, 8.4, 160.0)]
    parks = [(NOW + timedelta(seconds=70), 5, 40.8, -96.7, 2, 54.9)]
    thefts = [(77, NOW - timedelta(hours=1), None, None)]
    msgs = al.messages_json("C82E18ACA46C", tel, parks, thefts)
    assert [m["t"] for m in msgs] == ["theft", "tel", "park"]
    assert msgs[1] == {"v": 1, "id": "C82E18ACA46C", "t": "tel", "seq": 4,
                       "ts": al.unix(NOW), "lat": 40.8, "lon": -96.7, "fa": 3, "spd": 25.0,
                       "rpm": 1900, "fuel": 55.0, "maf": 8.4, "rng": 160.0}
    assert "lat" not in msgs[0]  # no position: left out, as the board does


def test_all_sql_params_match():
    p = al.Principal("u", "n", "aad")
    for st in (al.upsert_user_sql(p), al.owned_device_sql(1, "X"), al.my_devices_sql(1),
               al.device_sql("X"), al.link_device_sql(1, "X", NOW), al.device_owner_sql("X"),
               al.vehicles_sql(), al.vehicle_exists_sql(1), al.cfg_values_sql("X"),
               al.set_armed_sql("X", True), al.telemetry_rows_sql("X", NOW),
               al.park_rows_sql("X", NOW), al.last_park_sql("X"), al.theft_rows_sql("X", NOW),
               al.trips_sql("X"), al.trip_rows_sql("X", 9), al.alerts_sql("X"),
               al.errors_sql("X")):
        assert st.sql.count("?") == len(st.params), st.purpose


def test_error_names_match_firmware():
    # ERROR_NAMES is a copy of the firmware's status.h codes: every code there has a name here
    codes = {int(n) for n in re.findall(r"^\s*ERR_\w+\s*=\s*(\d+)", STATUS_H.read_text(), re.M)}
    assert codes == set(al.ERROR_NAMES)


# ---- api.py request handling, against a fake database ----

class FakeCursor:
    """Answers the API's SQL by its first words; records what was run."""

    def __init__(self, owner_user_id=1, linked_to=None):
        self.owner_user_id = owner_user_id  # who owns C82E18ACA46C (None = nobody)
        self.linked_to = linked_to
        self.ran = []
        self.rows = []
        self.rowcount = 0

    def execute(self, sql, params):
        self.ran.append(sql)
        self.rowcount, self.rows = 0, []
        if "FROM dbo.users WHERE auth_id" in sql:
            self.rows = [(1,)]
        elif sql.startswith("SELECT 1 FROM dbo.devices WHERE device_id = ? AND user_id"):
            self.rows = [(1,)] if params[1] == self.owner_user_id else []
        elif sql.startswith("SELECT d.device_id") and "WHERE d.device_id" in sql:
            self.rows = [("C82E18ACA46C", None, None, None, None, None, None, True, 50, 29.8, 1,
                          NOW, "tel", 40.8, -96.7, 2, None)]
        elif sql.startswith("SELECT user_id FROM dbo.devices"):
            self.rows = [(self.linked_to,)] if params[0] == "C82E18ACA46C" else []
        elif sql.startswith("UPDATE dbo.devices SET user_id"):
            self.rowcount = 1 if self.linked_to is None else 0
        elif sql.startswith("UPDATE"):
            self.rowcount = 1
        elif "JOIN dbo.telemetry" in sql:
            self.rows = [(40.8, -96.7, 21.5, 61.0), (None, None, 44.2, None),
                         (40.9, -96.6, 30.0, 59.5)]
        elif "FROM dbo.trips" in sql:
            self.rows = [(9, NOW - timedelta(minutes=20), NOW, 40.8, -96.7, 40.9, -96.7, 8.58,
                          0.3, 28.6, 32.5, 120, 950, 29.8)]
        return self

    def fetchall(self):
        return self.rows


class FakeConn:
    def __init__(self, cursor):
        self._cursor = cursor
        self.committed = False

    def cursor(self):
        return self._cursor

    def commit(self):
        self.committed = True

    def close(self):
        pass


def call(monkeypatch, handler, method="GET", url="/api/x", route=None, body=None,
         header=True, content_type="application/json", **cursor_kw):
    cursor = FakeCursor(**cursor_kw)
    conn = FakeConn(cursor)
    monkeypatch.setattr(db, "connect", lambda: conn)
    monkeypatch.setattr(api.device_messages, "send", lambda device_id, payload: True)
    req = func.HttpRequest(method=method, url=url, route_params=route or {},
                           headers={**(signed_in() if header else {}),
                                    "Content-Type": content_type},
                           body=json.dumps(body).encode() if body is not None else b"")
    resp = handler(req)
    return resp.status_code, json.loads(resp.get_body()), cursor, conn


def test_no_sign_in_touches_nothing(monkeypatch):
    status, body, cursor, _ = call(monkeypatch, api.api_trips, route={"device_id": "C82E18ACA46C"},
                                   header=False)
    assert status == 401 and cursor.ran == []


VIEW_ROUTES = [api.api_device, api.api_messages, api.api_trips, api.api_alerts, api.api_health]


@pytest.mark.parametrize("handler", VIEW_ROUTES)
def test_viewer_can_read(monkeypatch, handler):
    status, _, _, _ = call(monkeypatch, handler, owner_user_id=2, linked_to=2,
                           route={"device_id": "C82E18ACA46C"})
    assert status == 200


@pytest.mark.parametrize("handler", VIEW_ROUTES)
@pytest.mark.parametrize("device_id", ["C82E18ACA46C", "AAAAAAAAAAAA"])
def test_unlinked_or_unknown_cannot_be_viewed(monkeypatch, handler, device_id):
    status, _, _, _ = call(monkeypatch, handler, owner_user_id=None,
                           route={"device_id": device_id})
    assert status == 404


@pytest.mark.parametrize("handler", VIEW_ROUTES)
def test_viewing_needs_sign_in(monkeypatch, handler):
    status, _, cursor, _ = call(monkeypatch, handler, header=False, linked_to=2,
                                route={"device_id": "C82E18ACA46C"})
    assert status == 401 and cursor.ran == []


@pytest.mark.parametrize("handler, method, body", [
    (api.api_arm, "POST", {"armed": False}),
    (api.api_settings, "PUT", {"low_range_thr_mi": 60}),
])
def test_viewer_cannot_change_anything(monkeypatch, handler, method, body):
    status, _, cursor, conn = call(monkeypatch, handler, method=method, body=body,
                                   owner_user_id=2, linked_to=2,
                                   route={"device_id": "C82E18ACA46C"})
    assert status == 404 and not conn.committed
    assert not any(s.startswith("UPDATE") for s in cursor.ran)


def test_only_owner_sees_armed(monkeypatch):
    route = {"device_id": "C82E18ACA46C"}
    _, own, _, _ = call(monkeypatch, api.api_device, linked_to=1, route=route)
    _, other, _, _ = call(monkeypatch, api.api_device, owner_user_id=2, linked_to=2, route=route)
    assert own["device"]["armed"] is True and own["device"]["alerts_on"] is True
    assert not {"armed", "alerts_on"} & set(other["device"])


def test_own_trips(monkeypatch):
    status, body, _, _ = call(monkeypatch, api.api_trips, linked_to=1,
                              route={"device_id": "C82E18ACA46C"})
    assert status == 200 and body["trips"][0]["miles"] == 8.58


def test_trip_detail(monkeypatch):
    status, body, _, _ = call(monkeypatch, api.api_trip, linked_to=1,
                              route={"device_id": "C82E18ACA46C", "trip_id": "9"})
    assert status == 200
    assert body == {"route": [[40.8, -96.7], [40.9, -96.6]], "top_speed_mph": 44.2,
                    "fuel_start": 61.0, "fuel_end": 59.5}


@pytest.mark.parametrize("trip_id", ["", "abc", "-1", "1;", "99999999999"])
def test_bad_trip_id(monkeypatch, trip_id):
    status, _, _, _ = call(monkeypatch, api.api_trip, linked_to=1,
                           route={"device_id": "C82E18ACA46C", "trip_id": trip_id})
    assert status == 404


def test_trip_without_rows():
    assert al.trip_detail_json([]) == {"route": [], "top_speed_mph": None, "fuel_start": None,
                                       "fuel_end": None}


def test_link_free_device(monkeypatch):
    status, body, _, conn = call(monkeypatch, api.api_link, method="POST",
                                 body={"device_id": "c8:2e:18:ac:a4:6c"})
    assert status == 201 and body["device_id"] == "C82E18ACA46C" and conn.committed


def test_link_refused_when_taken(monkeypatch):
    status, body, _, _ = call(monkeypatch, api.api_link, method="POST", linked_to=2,
                              body={"device_id": "C82E18ACA46C"})
    assert status == 409


def test_link_unknown_device(monkeypatch):
    status, _, _, _ = call(monkeypatch, api.api_link, method="POST",
                           body={"device_id": "AAAAAAAAAAAA"})
    assert status == 404


def test_arm(monkeypatch):
    status, body, cursor, _ = call(monkeypatch, api.api_arm, method="POST",
                                   route={"device_id": "C82E18ACA46C"}, body={"armed": True})
    assert status == 200 and body == {"armed": True, "sent_to_device": True}
    assert any(s.startswith("UPDATE dbo.devices SET armed") for s in cursor.ran)


def test_arm_needs_a_bool(monkeypatch):
    status, _, _, _ = call(monkeypatch, api.api_arm, method="POST",
                           route={"device_id": "C82E18ACA46C"}, body={"armed": "yes"})
    assert status == 400


def test_other_sites_cannot_post(monkeypatch):
    # A form or script on another site can only send these types without asking first (CSRF)
    status, _, cursor, _ = call(monkeypatch, api.api_arm, method="POST", content_type="text/plain",
                                route={"device_id": "C82E18ACA46C"}, body={"armed": False})
    assert status == 400 and not any(s.startswith("UPDATE") for s in cursor.ran)


# ---- the dashboard's page files ----

def get_page(monkeypatch, tmp_path, path):
    for name, _ in al.PAGE_FILES.values():
        (tmp_path / name).write_text(f"this is {name}")
    (tmp_path / "secret.txt").write_text("no")
    monkeypatch.setattr(api, "SITE_DIR", tmp_path)
    return api.page(func.HttpRequest(method="GET", url="/", route_params={"path": path}, body=b""))


@pytest.mark.parametrize("path,name", [("", "index.html"), (None, "index.html"),
                                       ("account.js", "account.js"), ("route.js", "route.js")])
def test_page_files(monkeypatch, tmp_path, path, name):
    resp = get_page(monkeypatch, tmp_path, path)
    assert resp.status_code == 200 and resp.get_body().decode() == f"this is {name}"


@pytest.mark.parametrize("path", ["secret.txt", "../api.py", "host.json", "api/nothing"])
def test_no_other_files(monkeypatch, tmp_path, path):
    assert get_page(monkeypatch, tmp_path, path).status_code == 404


def test_page_files_exist_and_are_published():
    root = Path(__file__).resolve().parents[3]
    script = (root / "cloud" / "functions" / "publish.ps1").read_text()
    for name, _ in al.PAGE_FILES.values():
        assert (root / "dashboard" / name).exists() and f'"{name}"' in script
