"""
File:        notify.py
Module:      cloud / notifications
Description: Owner phone alerts for theft (MS2 E7: push within 60 s) and low range (E8: one per
             trip), sent as ntfy push notifications (team decision, 2026-12-14). ntfy is a free
             push service: the owner installs the ntfy app and subscribes to their topic, a
             long random name saved on the device in the dashboard, and anything posted to
             that topic shows on their phone within seconds. The topic name is the only
             secret, so it is never logged.
             The SQL and the message text are pure Python and unit-tested; send() is the only
             network call. alert_job.py decides what to send.
Author(s):   Evan Sipple
Created:     2026-12-15
Revision:    0.1, 2026-12-15, first version
"""

import logging
import os
import re
import urllib.error
import urllib.request
from dataclasses import dataclass
from datetime import datetime, timedelta
from typing import Optional

from shared.ingest import Statement

logger = logging.getLogger(__name__)

# ntfy server used when the NTFY_SERVER app setting is absent. Source: ntfy docs,
# "Publishing" (POST to https://ntfy.sh/<topic>).
DEFAULT_NTFY_SERVER = "https://ntfy.sh"

# Seconds to wait for ntfy to accept a notification. Our choice: short enough that a slow
# server cannot hold up ingest, which must stay inside E1's 30 s.
SEND_TIMEOUT_S = 10

# Alerts older than this are not sent: after a long outage, a theft alert from yesterday would
# only confuse the owner (the dashboard still lists it). Our choice.
MAX_ALERT_AGE = timedelta(hours=1)

# ntfy topic rules: letters, digits, "-" and "_", up to 64 characters (ntfy docs,
# "Publishing"). The dashboard asks for at least 16 so the name is hard to guess (our choice).
TOPIC_PATTERN = re.compile(r"^[A-Za-z0-9_-]{16,64}$")

# ntfy priorities, 1-5 (ntfy docs, "Message priority"): 5 = urgent (long vibration, pops over
# other apps), 4 = high.
PRIORITY_THEFT = 5
PRIORITY_LOW_RANGE = 4

# Map link for an alert's position. Source: OpenStreetMap, "Browsing" (mlat/mlon put a marker).
MAP_LINK = "https://www.openstreetmap.org/?mlat={lat:.5f}&mlon={lon:.5f}#map=17/{lat:.5f}/{lon:.5f}"


@dataclass(frozen=True)
class PendingAlert:
    """One alert row not yet sent (dbo.alerts joined with its device's settings)."""

    alert_id: int
    device_id: str
    alert_type: str  # "theft" or "low_range"
    ts: datetime  # naive UTC
    lat: Optional[float]
    lon: Optional[float]
    topic: str  # the owner's ntfy topic
    threshold_mi: int  # the device's low-range threshold


@dataclass(frozen=True)
class Notification:
    """What is posted to ntfy."""

    title: str
    message: str
    priority: int
    tags: str  # comma-separated ntfy tags (shown as emoji)
    click: Optional[str]  # link opened when the notification is tapped


def valid_topic(topic: Optional[str]) -> bool:
    """True if `topic` is a usable, hard-to-guess ntfy topic name."""
    return bool(topic) and TOPIC_PATTERN.match(topic) is not None


def build(alert: PendingAlert) -> Notification:
    """
    build: The notification text for one alert.
    alert:   the alert to send
    returns: Notification. Times are in UTC (E16); the phone shows when it arrived anyway.
    """
    click = None
    where = ""
    if alert.lat is not None and alert.lon is not None:
        click = MAP_LINK.format(lat=alert.lat, lon=alert.lon)
        where = " Tap to see where."
    when = alert.ts.strftime("%H:%M UTC")
    if alert.alert_type == "theft":
        return Notification(
            title="Car started while armed",
            message=f"Your car started moving at {when} while the system was armed.{where}"
                    " If this was you, disarm it on the dashboard.",
            priority=PRIORITY_THEFT, tags="rotating_light", click=click)
    return Notification(
        title="Low range",
        message=f"Estimated range is below your {alert.threshold_mi} mi threshold after the"
                f" trip that ended at {when}. Plan to refuel.",
        priority=PRIORITY_LOW_RANGE, tags="fuelpump", click=click)


def send(topic: str, notification: Notification) -> bool:
    """
    send: Posts one notification to the owner's ntfy topic.
    topic:   the owner's topic (checked with valid_topic)
    returns: True if ntfy accepted it. Failures are logged without the topic (it is the secret).
    """
    if not valid_topic(topic):
        logger.warning("Not sending '%s': the device's ntfy topic is not valid",
                       notification.title)
        return False
    server = os.environ.get("NTFY_SERVER", DEFAULT_NTFY_SERVER).rstrip("/")
    headers = {"Title": notification.title, "Priority": str(notification.priority),
               "Tags": notification.tags}
    if notification.click:
        headers["Click"] = notification.click
    request = urllib.request.Request(f"{server}/{topic}", data=notification.message.encode(),
                                     headers=headers, method="POST")
    try:
        with urllib.request.urlopen(request, timeout=SEND_TIMEOUT_S) as response:
            return 200 <= response.status < 300
    except (urllib.error.URLError, TimeoutError, OSError) as exc:
        logger.warning("ntfy did not accept '%s': %s", notification.title, exc)
        return False


# ---------------------------------------------------------------------------------------------
# SQL (pyodbc "?" placeholders)
# ---------------------------------------------------------------------------------------------

def pending_alerts_sql(now: datetime, device_id: Optional[str] = None) -> Statement:
    """Alerts not yet sent, no older than MAX_ALERT_AGE, whose device has a topic; oldest
    first. Only one device's if device_id is given. Columns in PendingAlert order."""
    sql = ("SELECT a.alert_id, a.device_id, a.alert_type, a.ts, a.lat, a.lon, d.ntfy_topic,"
           " d.low_range_thr_mi FROM dbo.alerts AS a"
           " JOIN dbo.devices AS d ON d.device_id = a.device_id"
           " WHERE a.notified_at IS NULL AND d.ntfy_topic IS NOT NULL AND a.ts >= ?")
    params = (now - MAX_ALERT_AGE,)
    if device_id is not None:
        sql += " AND a.device_id = ?"
        params += (device_id,)
    return Statement(sql + " ORDER BY a.ts;", params, "pending alerts")


def claim_sql(alert_id: int, now: datetime) -> Statement:
    """Marks an alert as sent before sending it, so two Functions running at once (ingest and
    the trips timer) never both send it: only the one whose UPDATE changes a row sends."""
    return Statement(
        "UPDATE dbo.alerts SET notified_at = ? WHERE alert_id = ? AND notified_at IS NULL;",
        (now, alert_id), "claim alert")


def unclaim_sql(alert_id: int) -> Statement:
    """Puts an alert back after ntfy refused it, so the next run tries again."""
    return Statement("UPDATE dbo.alerts SET notified_at = NULL WHERE alert_id = ?;",
                     (alert_id,), "unclaim alert")
