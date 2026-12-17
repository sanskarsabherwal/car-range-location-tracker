"""
File:        function_app.py
Module:      cloud / Function App
Description: Azure Functions entry point (Python v2 programming model).
             ingest: reads every device message from IoT Hub's built-in endpoint and stores
             it in Azure SQL by type (MS2 §9.4 step 2, plan E1). Checking and SQL building live
             in shared/ingest.py.
             trips: every 30 seconds, turns finished drives into trips, refits the range model,
             sends the device its new predicted MPG (cfg) and flags low range (MS2 E4, E5,
             E8). Logic in shared/trips.py and shared/trip_job.py.
             Both send the owner's phone alerts (E7, E8) through shared/alert_job.py.
             api_*: the dashboard API (api.py), registered from there.
Author(s):   Evan Sipple
Created:     2026-12-03
Revision:    0.1, 2026-12-03, ingest function
             0.2, 2026-12-14, trips function
             0.3, 2026-12-15, phone alerts, cfg to the device, dashboard API
             0.4, 2026-12-16, low-range alert pushed while driving (E8)
             0.5, 2026-12-16, trips every 30 s instead of 2 min
"""

import logging
import os
from datetime import datetime, timezone
from typing import List

import azure.functions as func

import api
from shared import db, device_messages
from shared.alert_job import send_pending
from shared.ingest import InvalidMessage, device_exists_sql, parse_message, store_statements
from shared.trip_job import process_device
from shared.trips import devices_to_process_sql

app = func.FunctionApp()
# Dashboard API (api.py), off unless DASHBOARD_API is "on". It trusts the sign-in header, so only
# turn it on once App Service sign-in is in front of it.
if os.environ.get("DASHBOARD_API", "").lower() == "on":
    app.register_functions(api.bp)


def _db_functions(conn, cursor):
    """query, execute and commit functions over one connection, for the shared/*_job.py code.
    execute returns the number of rows changed."""
    def query(statement):
        """Runs a SELECT and returns its rows."""
        return cursor.execute(statement.sql, statement.params).fetchall()

    def execute(statement):
        """Runs a change and returns how many rows it touched."""
        return cursor.execute(statement.sql, statement.params).rowcount

    return query, execute, conn.commit

# Ingest reads with $Default. dashboard/live_feed.py reads with its own "dashboard" group, so
# the two never take each other's messages.
CONSUMER_GROUP = "$Default"

# The device ID IoT Hub authenticated (iothub-connection-device-id in Microsoft's docs; the
# library drops the "iothub-" prefix)
DEVICE_ID_PROPERTY = "connection-device-id"


@app.function_name("ingest")
@app.event_hub_message_trigger(
    arg_name="events",
    # App settings: the hub's Event Hub-compatible name and connection string
    # (IoT Hub > Hub settings > Built-in endpoints).
    event_hub_name="%IOTHUB_EVENTHUB_NAME%",
    connection="IOTHUB_EVENTS",
    consumer_group=CONSUMER_GROUP,
    cardinality="many",
)
# A database error retries the whole batch, which is safe since stored rows are skipped (E10).
# Long enough to ride out a short SQL outage, short enough to usually meet E1's 30 s.
@app.retry(strategy="exponential_backoff", max_retry_count="5",
           minimum_interval="00:00:02", maximum_interval="00:01:00")
def ingest(events: List[func.EventHubEvent]) -> None:
    """
    ingest: Stores one batch of device messages.
    events: messages from IoT Hub, oldest first within each device
    returns: nothing
    errors: bad messages are logged and dropped; database errors are raised so the batch is
            retried
    """
    now = datetime.now(timezone.utc)
    stored = dropped = 0

    # pyodbc's "with" only commits; it does not close, so close explicitly.
    conn = db.connect()
    try:
        cursor = conn.cursor()
        known_devices = set()
        # Devices with a new theft or low-range alert in this batch, to push right away
        # (E7: <= 60 s; E8 while driving)
        alert_devices = set()

        for event in events:
            device_id = (event.iothub_metadata or {}).get(DEVICE_ID_PROPERTY)
            try:
                msg = parse_message(event.get_body(), device_id, now)
            except InvalidMessage as exc:
                logging.warning("Dropped message from %s: %s", device_id, exc)
                dropped += 1
                continue

            # Every table points at devices, so an unregistered device's rows would be
            # refused anyway; drop them here with a clear log line (E9, E11).
            if msg.device_id not in known_devices:
                check = device_exists_sql(msg.device_id)
                if cursor.execute(check.sql, check.params).fetchone() is None:
                    logging.warning("Dropped %s seq %d: device %s is not in the devices table",
                                    msg.t, msg.seq, msg.device_id)
                    dropped += 1
                    continue
                known_devices.add(msg.device_id)

            for statement in store_statements(msg):
                cursor.execute(statement.sql, statement.params)
                if statement.purpose == "insert theft alert":
                    if cursor.rowcount == 0:
                        logging.info("Theft message %s seq %d not stored: device disarmed or "
                                     "alert already stored", msg.device_id, msg.seq)
                    else:
                        alert_devices.add(msg.device_id)
                elif statement.purpose == "insert low-range alert" and cursor.rowcount > 0:
                    alert_devices.add(msg.device_id)
            conn.commit()
            stored += 1

        # After the rows are committed. A failed push must not fail the batch (that would
        # store it again for nothing): the trips timer retries it within 30 seconds.
        for device_id in alert_devices:
            try:
                send_pending(*_db_functions(conn, cursor), now.replace(tzinfo=None), device_id)
            except Exception:
                logging.exception("Alert push failed for device %s", device_id)
    finally:
        conn.close()

    # "stored" includes duplicates that were skipped, since they are already in the database.
    logging.info("Ingest batch: %d stored, %d dropped", stored, dropped)


# Trip processing every 30 s (NCRONTAB, seconds first), so a trip is stored within 30 s of its
# park message, or ~5.5 min after the last tel if no park arrives. ~86,000 runs a month.
TRIPS_SCHEDULE = "*/30 * * * * *"


@app.function_name("trips")
# Azure only runs one copy of a timer function at a time, so two runs never process the same
# trip (Microsoft, "Timer trigger for Azure Functions")
@app.timer_trigger(arg_name="timer", schedule=TRIPS_SCHEDULE, run_on_startup=False)
def trips(timer: func.TimerRequest) -> None:
    """
    trips: Stores finished trips for every device with new telemetry.
    timer:   timer details (unused)
    returns: nothing
    errors:  a database error on one device is logged and rolled back, and the other devices
             still run; that device is tried again on the next run (safe: nothing is stored
             twice)
    """
    # SQL DATETIME2 columns hold naive UTC (schema.sql)
    now = datetime.now(timezone.utc).replace(tzinfo=None)
    inserted = updated = failed = 0

    conn = db.connect()
    try:
        cursor = conn.cursor()
        query, execute, commit = _db_functions(conn, cursor)

        devices = [row[0] for row in query(devices_to_process_sql())]
        for device_id in devices:
            try:
                result = process_device(query, execute, device_id, now)
                conn.commit()
            except Exception:  # one device's bad data must not stop the others
                conn.rollback()
                logging.exception("Trip processing failed for device %s", device_id)
                failed += 1
                continue
            inserted += result.inserted
            updated += result.updated
            # After the commit, so the device never gets a prediction from a rolled-back trip.
            # A failed send is logged; the next trip sends a newer one anyway.
            if result.mpg_pred and result.tank_gal:
                device_messages.send(device_id, device_messages.build_cfg(
                    result.mpg_pred, result.tank_gal, now))

        # Low-range alerts from this run, and any push that failed earlier
        try:
            send_pending(query, execute, commit, now)
        except Exception:
            logging.exception("Sending alerts failed")
    finally:
        conn.close()

    if devices:
        logging.info("Trips run: %d devices, %d trips stored, %d extended, %d failed",
                     len(devices), inserted, updated, failed)
