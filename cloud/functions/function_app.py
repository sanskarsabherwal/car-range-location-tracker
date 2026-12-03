"""
File:        function_app.py
Module:      cloud / Function App
Description: Azure Functions entry point (Python v2 programming model).
             ingest: reads every device message from IoT Hub's built-in endpoint and stores
             it in Azure SQL by type (MS2 §9.4 step 2, plan E1). Checking and SQL building live
             in shared/ingest.py.
Author(s):   Evan Sipple
Created:     2026-12-03
Revision:    0.1, 2026-12-03, ingest function
"""

import logging
from datetime import datetime, timezone
from typing import List

import azure.functions as func

from shared import db
from shared.ingest import InvalidMessage, device_exists_sql, parse_message, store_statements

app = func.FunctionApp()

# Consumer group the ingest function reads with. Only $Default exists on the hub for now;
# while ingest runs, nothing else (portal, CLI monitor, dashboard) may read with it, or they
# take messages from each other. TODO(Evan): create an "ingest" consumer group and use it.
CONSUMER_GROUP = "$Default"

# IoT Hub system property that holds the device ID the hub authenticated. Source: Microsoft,
# "Understand and use IoT Hub messages" (iothub-connection-device-id); the azure-functions
# library strips the "iothub-" prefix in EventHubEvent.iothub_metadata.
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
# A database error fails the whole batch, and the host runs it again. Safe because every
# statement skips rows already stored (E10). Intervals are our choice: long enough to ride
# out a short Azure SQL outage, short enough to stay inside E1's 30 s target most of the time.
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
                if statement.purpose == "insert theft alert" and cursor.rowcount == 0:
                    logging.info("Theft message %s seq %d not stored: device disarmed or "
                                 "alert already stored", msg.device_id, msg.seq)
            conn.commit()
            stored += 1
    finally:
        conn.close()

    # "stored" includes duplicates that were skipped, since they are already in the database.
    logging.info("Ingest batch: %d stored, %d dropped", stored, dropped)
