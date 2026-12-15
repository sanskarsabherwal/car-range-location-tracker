"""
File:        test_alerts.py
Module:      cloud / tests
Description: Tests for shared/notify.py, shared/alert_job.py and shared/device_messages.py.
             Nothing is sent: the network calls are replaced.
Author(s):   Evan Sipple
Created:     2026-12-15
Revision:    0.1, 2026-12-15, first tests
"""

import json
from datetime import datetime, timedelta, timezone

import pytest

from shared import device_messages as dm
from shared import notify
from shared.alert_job import send_pending

NOW = datetime(2026, 12, 15, 18, 0, 0)  # naive UTC
TOPIC = "ghostriders-test-3f9a2c71b8"


def alert(alert_type="theft", **kw):
    fields = dict(alert_id=1, device_id="C82E18ACA46C", alert_type=alert_type,
                  ts=NOW - timedelta(seconds=20), lat=40.8212, lon=-96.6965, topic=TOPIC,
                  threshold_mi=50)
    fields.update(kw)
    return notify.PendingAlert(**fields)


# ---- notify ----

def test_topic_rules():
    assert notify.valid_topic(TOPIC)
    assert not notify.valid_topic("short")
    assert not notify.valid_topic("has space in the name 123")
    assert not notify.valid_topic(None)


def test_theft_notification():
    n = notify.build(alert())
    assert n.priority == notify.PRIORITY_THEFT
    assert "armed" in n.message and "17:59 UTC" in n.message
    assert n.click.startswith("https://www.openstreetmap.org/?mlat=40.82120&mlon=-96.69650")


def test_low_range_notification_without_position():
    n = notify.build(alert("low_range", lat=None, lon=None, threshold_mi=25))
    assert n.title == "Low range" and "25 mi" in n.message
    assert n.click is None


def test_send_refuses_bad_topic():
    assert not notify.send("nope", notify.build(alert()))


def test_pending_sql():
    st = notify.pending_alerts_sql(NOW, "C82E18ACA46C")
    assert st.sql.count("?") == len(st.params) == 2
    assert st.params[0] == NOW - notify.MAX_ALERT_AGE
    assert notify.pending_alerts_sql(NOW).sql.count("?") == 1


# ---- alert_job.send_pending ----

class FakeAlerts:
    """dbo.alerts rows with notified_at, enough for send_pending."""

    def __init__(self, *alerts):
        self.alerts = {a.alert_id: a for a in alerts}
        self.notified = {a.alert_id: None for a in alerts}
        self.commits = 0
        self.posted = []

    def query(self, st):
        assert st.purpose == "pending alerts"
        return [(a.alert_id, a.device_id, a.alert_type, a.ts, a.lat, a.lon, a.topic,
                 a.threshold_mi)
                for a in self.alerts.values() if self.notified[a.alert_id] is None]

    def execute(self, st):
        alert_id = st.params[-1]
        if st.purpose == "claim alert":
            if self.notified[alert_id] is not None:
                return 0
            self.notified[alert_id] = st.params[0]
            return 1
        assert st.purpose == "unclaim alert"
        self.notified[alert_id] = None
        return 1

    def commit(self):
        self.commits += 1

    def run(self, ok=True):
        def send(topic, n):
            self.posted.append((topic, n.title))
            return ok
        return send_pending(self.query, self.execute, self.commit, NOW, send=send)


def test_sends_and_marks_each_alert_once():
    db = FakeAlerts(alert(), alert("low_range", alert_id=2))
    assert db.run() == 2
    assert db.posted == [(TOPIC, "Car started while armed"), (TOPIC, "Low range")]
    assert all(v == NOW for v in db.notified.values())
    assert db.run() == 0 and len(db.posted) == 2  # nothing sent twice


def test_refused_push_is_retried_later():
    db = FakeAlerts(alert())
    assert db.run(ok=False) == 0
    assert db.notified[1] is None  # put back
    assert db.run() == 1


def test_alert_claimed_elsewhere_is_skipped():
    db = FakeAlerts(alert())
    # Another run claims it between this run's query and its claim
    rows = db.query(notify.pending_alerts_sql(NOW))
    db.notified[1] = NOW
    sent = send_pending(lambda st: rows, db.execute, db.commit, NOW, send=lambda t, n: True)
    assert sent == 0


# ---- device_messages ----

def test_cfg_message():
    text = dm.build_cfg(29.84, 10.8, NOW)
    msg = json.loads(text)
    assert msg == {"v": 1, "t": "cfg", "ts": int(NOW.replace(tzinfo=timezone.utc).timestamp()),
                   "mpg": 29.8, "tank": 10.8}
    assert "id" not in msg and len(text) <= dm.MAX_PAYLOAD_BYTES


def test_cfg_refuses_nonsense():
    with pytest.raises(ValueError):
        dm.build_cfg(0, 10.8, NOW)


def test_cmd_messages():
    assert json.loads(dm.build_cmd("arm", NOW))["cmd"] == "arm"
    assert "val" not in json.loads(dm.build_cmd("disarm", NOW))
    assert json.loads(dm.build_cmd("thr", NOW, 25))["val"] == 25


@pytest.mark.parametrize("cmd,val", [("open", None), ("thr", None), ("thr", 2), ("thr", 900),
                                     ("arm", 5)])
def test_cmd_refuses_bad_input(cmd, val):
    with pytest.raises(ValueError):
        dm.build_cmd(cmd, NOW, val)


def test_send_without_setting_does_nothing(monkeypatch):
    monkeypatch.delenv(dm.SERVICE_SETTING, raising=False)
    assert not dm.send("C82E18ACA46C", dm.build_cmd("arm", NOW))
