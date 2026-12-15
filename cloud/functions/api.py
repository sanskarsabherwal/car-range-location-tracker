"""
File:        api.py
Module:      cloud / dashboard API
Description: The dashboard site: its page files at / and its API at /api/... (MS2 E9, E11,
             E15, plan E3). App Service authentication signs the user in before any request
             gets here and passes who they are; every API route checks it, and every device
             route checks the user owns the device. Checks, SQL and JSON live in shared/api_logic.py.
               GET  /                                the dashboard page and its scripts
               GET  /api/me                          the user and their devices
               GET  /api/vehicles                    vehicle lookup table (E11)
               POST /api/devices                     link a device {"device_id"} (E9, E11)
               PUT  /api/devices/{id}/settings       vehicle, tank, threshold, alert topic
               POST /api/devices/{id}/arm            {"armed": true|false} (E7, E9)
               GET  /api/devices/{id}/messages       tel/park/theft since ?since=<Unix s>
               GET  /api/devices/{id}/trips          trip history (E4)
               GET  /api/devices/{id}/alerts         theft and low-range alerts (E7, E8)
               GET  /api/devices/{id}/health         error log uploads, last seen (E15)
Author(s):   Evan Sipple
Created:     2026-12-15
Revision:    0.1, 2026-12-15, first version
"""

import json
import logging
from datetime import datetime, timezone
from pathlib import Path
from typing import Callable

import azure.functions as func

from shared import api_logic as api
from shared import db, device_messages
from shared.range_model import epa_blend_mpg

bp = func.Blueprint()

# Every route is anonymous at the Functions level (no function key): App Service
# authentication does the sign-in. function_app.py registers these only when DASHBOARD_API is
# on, which must wait until that sign-in is on (see shared/api_logic.py).
AUTH = func.AuthLevel.ANONYMOUS


# Copies of the dashboard's files, put here by publish.ps1 (gitignored)
SITE_DIR = Path(__file__).resolve().parent / "site_files"


def _json(body, status: int = 200) -> func.HttpResponse:
    return func.HttpResponse(json.dumps(body), status_code=status, mimetype="application/json",
                             headers={"Cache-Control": "no-store"})


def _now() -> datetime:
    """Current time, naive UTC (as SQL stores it)."""
    return datetime.now(timezone.utc).replace(tzinfo=None)


def _handle(req: func.HttpRequest, work: Callable, owned: bool = True) -> func.HttpResponse:
    """
    _handle: Runs one API request: signs the user in, opens the database, checks the device
             is theirs (if the route has one), runs `work`, and turns errors into responses.
    work:    function(query, execute, user_id, device_id) returning (body, status) or a body
    owned:   True if the route has a {device_id} the user must own
    """
    try:
        principal = api.parse_principal(req.headers)
        device_id = api.check_device_id(req.route_params.get("device_id")) if owned else None
        conn = db.connect()
        try:
            cursor = conn.cursor()

            def query(statement):
                return cursor.execute(statement.sql, statement.params).fetchall()

            def execute(statement):
                return cursor.execute(statement.sql, statement.params).rowcount

            user_id = int(query(api.upsert_user_sql(principal))[0][0])
            if owned and not query(api.owned_device_sql(user_id, device_id)):
                # Same answer whether it is someone else's or not registered, so the API
                # does not tell strangers which device IDs exist
                raise api.ApiError(404, "No such device on your account")
            result = work(query, execute, user_id, device_id)
            conn.commit()
        finally:
            conn.close()
    except api.ApiError as exc:
        return _json({"error": exc.message}, exc.status)
    except Exception:
        logging.exception("API request failed: %s %s", req.method, req.url)
        return _json({"error": "Server error, try again"}, 500)
    body, status = result if isinstance(result, tuple) else (result, 200)
    return _json(body, status)


def _body(req: func.HttpRequest) -> dict:
    """The request's JSON object; ApiError 400 if it is not one. The JSON content type is
    required because other sites' pages cannot send it here without the browser asking first,
    so they cannot, say, disarm the car with the user's own sign-in (CSRF)."""
    if not req.headers.get("Content-Type", "").lower().startswith("application/json"):
        raise api.ApiError(400, "Send JSON")
    try:
        body = req.get_json()
    except ValueError:
        raise api.ApiError(400, "Send JSON")
    if not isinstance(body, dict):
        raise api.ApiError(400, "Send a JSON object")
    return body


def _send_cfg(query, device_id: str) -> bool:
    """Sends the device its predicted MPG and tank size (E5: also after the vehicle is set).
    Before any trip, the MPG is the vehicle's EPA blend. False if not sent or not known."""
    mpg_pred, epa_city, epa_hwy, tank = query(api.cfg_values_sql(device_id))[0]
    if tank is None:
        return False
    mpg = float(mpg_pred) if mpg_pred is not None else (
        epa_blend_mpg(None, float(epa_city), float(epa_hwy)) if epa_city else None)
    if not mpg:
        return False
    return device_messages.send(device_id, device_messages.build_cfg(mpg, float(tank), _now()))


@bp.route(route="api/me", methods=["GET"], auth_level=AUTH)
def api_me(req: func.HttpRequest) -> func.HttpResponse:
    def work(query, execute, user_id, _):
        principal = api.parse_principal(req.headers)
        return {"name": principal.name, "provider": principal.provider,
                "devices": [api.device_json(r) for r in query(api.my_devices_sql(user_id))]}
    return _handle(req, work, owned=False)


@bp.route(route="api/vehicles", methods=["GET"], auth_level=AUTH)
def api_vehicles(req: func.HttpRequest) -> func.HttpResponse:
    def work(query, execute, user_id, _):
        return {"vehicles": [api.vehicle_json(r) for r in query(api.vehicles_sql())]}
    return _handle(req, work, owned=False)


@bp.route(route="api/devices", methods=["POST"], auth_level=AUTH)
def api_link(req: func.HttpRequest) -> func.HttpResponse:
    """Links a device to the signed-in user. Refused if it is linked already (E9)."""
    def work(query, execute, user_id, _):
        device_id = api.check_device_id(_body(req).get("device_id"))
        owner = query(api.device_owner_sql(device_id))
        if not owner:
            raise api.ApiError(404, "That device is not registered. Check the ID on the screen.")
        if owner[0][0] == user_id:
            return {"device_id": device_id, "linked": True}
        if execute(api.link_device_sql(user_id, device_id, _now())) != 1:
            raise api.ApiError(409, "That device is already linked to another account")
        return {"device_id": device_id, "linked": True}, 201
    return _handle(req, work, owned=False)


@bp.route(route="api/devices/{device_id}/settings", methods=["PUT"], auth_level=AUTH)
def api_settings(req: func.HttpRequest) -> func.HttpResponse:
    """Changes vehicle, tank size, low-range threshold or alert topic. Sends cfg after a
    vehicle or tank change (E5) and cmd thr after a threshold change (E8, E9)."""
    def work(query, execute, user_id, device_id):
        s = api.parse_settings(_body(req))
        if s.vehicle_id is not None and not query(api.vehicle_exists_sql(s.vehicle_id)):
            raise api.ApiError(400, "Pick a vehicle from the list")
        execute(api.update_settings_sql(device_id, s))
        sent = {}
        if s.vehicle_id is not None or s.tank_gal_manual is not None or s.clear_tank:
            sent["cfg"] = _send_cfg(query, device_id)
        if s.low_range_thr_mi is not None:
            sent["thr"] = device_messages.send(
                device_id, device_messages.build_cmd("thr", _now(), s.low_range_thr_mi))
        return {"saved": True, "sent_to_device": sent}
    return _handle(req, work)


@bp.route(route="api/devices/{device_id}/arm", methods=["POST"], auth_level=AUTH)
def api_arm(req: func.HttpRequest) -> func.HttpResponse:
    """Arms or disarms. The cloud's own flag decides whether theft alerts are stored (ingest);
    the cmd tells the device whether to send them (E7, E9)."""
    def work(query, execute, user_id, device_id):
        armed = _body(req).get("armed")
        if not isinstance(armed, bool):
            raise api.ApiError(400, "armed must be true or false")
        execute(api.set_armed_sql(device_id, armed))
        sent = device_messages.send(
            device_id, device_messages.build_cmd("arm" if armed else "disarm", _now()))
        return {"armed": armed, "sent_to_device": sent}
    return _handle(req, work)


@bp.route(route="api/devices/{device_id}/messages", methods=["GET"], auth_level=AUTH)
def api_messages(req: func.HttpRequest) -> func.HttpResponse:
    """Messages since ?since= (Unix s), in the board's own format, for the live map (E1, E2)."""
    def work(query, execute, user_id, device_id):
        since = req.params.get("since")
        start = api.message_window(api.from_unix(since) if since else None, _now())
        parks = list(query(api.park_rows_sql(device_id, start)))
        if not since:
            # First load: include the newest park even if older, for "last parked" (E2)
            last = query(api.last_park_sql(device_id))
            if last and all(p[0] != last[0][0] for p in parks):
                parks = list(last) + parks
        return {"messages": api.messages_json(device_id,
                                              query(api.telemetry_rows_sql(device_id, start)),
                                              parks, query(api.theft_rows_sql(device_id, start)))}
    return _handle(req, work)


@bp.route(route="api/devices/{device_id}/trips", methods=["GET"], auth_level=AUTH)
def api_trips(req: func.HttpRequest) -> func.HttpResponse:
    def work(query, execute, user_id, device_id):
        return {"trips": [api.trip_json(r) for r in query(api.trips_sql(device_id))]}
    return _handle(req, work)


@bp.route(route="api/devices/{device_id}/alerts", methods=["GET"], auth_level=AUTH)
def api_alerts(req: func.HttpRequest) -> func.HttpResponse:
    def work(query, execute, user_id, device_id):
        return {"alerts": [api.alert_json(r) for r in query(api.alerts_sql(device_id))]}
    return _handle(req, work)


@bp.route(route="api/devices/{device_id}/health", methods=["GET"], auth_level=AUTH)
def api_health(req: func.HttpRequest) -> func.HttpResponse:
    def work(query, execute, user_id, device_id):
        return {"errors": [api.error_json(r) for r in query(api.errors_sql(device_id))]}
    return _handle(req, work)


@bp.route(route="{*path}", methods=["GET"], auth_level=AUTH)
def page(req: func.HttpRequest) -> func.HttpResponse:
    """The dashboard's page and scripts. Every other path is a 404."""
    found = api.PAGE_FILES.get(req.route_params.get("path") or "")
    if found is None:
        return func.HttpResponse("Not found", status_code=404)
    name, mimetype = found
    # no-cache: browsers check for a new version after each publish.
    # Referrer-Policy: OpenStreetMap refuses map tiles to pages that send no Referer.
    return func.HttpResponse((SITE_DIR / name).read_bytes(), mimetype=mimetype, charset="utf-8",
                             headers={"Cache-Control": "no-cache",
                                      "X-Content-Type-Options": "nosniff",
                                      "X-Frame-Options": "DENY",
                                      "Referrer-Policy": "strict-origin-when-cross-origin"})
