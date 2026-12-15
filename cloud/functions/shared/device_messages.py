"""
File:        device_messages.py
Module:      cloud / cloud-to-device messages
Description: Builds and sends the two messages the cloud sends to the device (MS2 §9.5):
             cfg (predicted MPG and tank size, E5: after each trip and after the vehicle is
             selected) and cmd (arm, disarm, low-range threshold, E9: when the owner changes
             them). Sent as IoT Hub cloud-to-device messages, which reach only the device's
             own authenticated connection (E9), and which the hub keeps until the device next
             connects (up to the message's time to live).
             Format: MS2 §9.5 common fields without "id" (the hub addresses the device), plus
               cfg: mpg (MPG), tank (US gal)
               cmd: cmd ("arm", "disarm" or "thr"), val (threshold, miles; only for "thr")
             The builders are pure and unit-tested; send() is the only network call.
Author(s):   Evan Sipple
Created:     2026-12-15
Revision:    0.1, 2026-12-15, first version
"""

import json
import logging
import os
from datetime import datetime, timezone
from typing import Optional

logger = logging.getLogger(__name__)

# Message format version. Source: MS2 §9.5 ("v": 1); the device drops any other.
MSG_VERSION = 1

# Largest payload, bytes. Source: MS2 E13.
MAX_PAYLOAD_BYTES = 200

# Commands the device understands. Source: MS2 §9.5 (cmd) and E9.
COMMANDS = ("arm", "disarm", "thr")

# Lowest and highest low-range threshold accepted, miles. Our choice: below 5 mi the alert
# comes too late to help; 500 mi is above a full tank of nearly any car.
MIN_THRESHOLD_MI = 5
MAX_THRESHOLD_MI = 500

# App setting with the hub's "service" shared access policy connection string (a secret).
# Not IOTHUB_EVENTS: that one can only read the device-to-cloud stream.
SERVICE_SETTING = "IOTHUB_SERVICE"

# One registry manager per worker process, made on first use
_registry = None


def _payload(t: str, now: datetime, fields: dict) -> str:
    """Compact JSON for one message; raises ValueError if over MAX_PAYLOAD_BYTES."""
    ts = int(now.replace(tzinfo=timezone.utc).timestamp()) if now.tzinfo is None \
        else int(now.timestamp())
    text = json.dumps({"v": MSG_VERSION, "t": t, "ts": ts, **fields}, separators=(",", ":"))
    if len(text.encode("utf-8")) > MAX_PAYLOAD_BYTES:
        raise ValueError(f"{t} message is over {MAX_PAYLOAD_BYTES} bytes")
    return text


def build_cfg(mpg: float, tank_gal: float, now: datetime) -> str:
    """
    build_cfg: The cfg message (E5).
    mpg:      predicted MPG (> 0)
    tank_gal: tank capacity, US gal (> 0)
    now:      send time (naive UTC or aware)
    returns:  JSON text
    raises:   ValueError if a value is not positive
    """
    if mpg <= 0 or tank_gal <= 0:
        raise ValueError("mpg and tank must be positive")
    return _payload("cfg", now, {"mpg": round(mpg, 1), "tank": round(tank_gal, 1)})


def build_cmd(cmd: str, now: datetime, val: Optional[int] = None) -> str:
    """
    build_cmd: The cmd message (E9).
    cmd:     "arm", "disarm" or "thr"
    now:     send time
    val:     threshold, miles; required for "thr", not allowed otherwise
    returns: JSON text
    raises:  ValueError for an unknown command or a bad threshold
    """
    if cmd not in COMMANDS:
        raise ValueError(f"unknown command {cmd!r}")
    if cmd == "thr":
        if val is None or not MIN_THRESHOLD_MI <= val <= MAX_THRESHOLD_MI:
            raise ValueError(f"threshold must be {MIN_THRESHOLD_MI}-{MAX_THRESHOLD_MI} mi")
        return _payload("cmd", now, {"cmd": cmd, "val": int(val)})
    if val is not None:
        raise ValueError(f"{cmd} takes no value")
    return _payload("cmd", now, {"cmd": cmd})


def send(device_id: str, payload: str) -> bool:
    """
    send: Sends one message to a device through IoT Hub.
    device_id: the device's IoT Hub ID
    payload:   from build_cfg or build_cmd
    returns:   True if the hub accepted it (the device gets it when connected). Errors are
               logged, not raised: a missed cfg is sent again after the next trip, and the
               dashboard reports a failed cmd.
    """
    global _registry
    connection = os.environ.get(SERVICE_SETTING)
    if not connection:
        logger.warning("%s is not set; message to %s not sent", SERVICE_SETTING, device_id)
        return False
    try:
        if _registry is None:
            # Imported here so the tests and ingest never load the AMQP library
            from azure.iot.hub import IoTHubRegistryManager
            _registry = IoTHubRegistryManager.from_connection_string(connection)
        _registry.send_c2d_message(device_id, payload,
                                   properties={"contentType": "application/json",
                                               "contentEncoding": "utf-8"})
        return True
    except Exception as exc:  # the SDK raises many types; none must stop the caller
        logger.warning("Message to %s not sent: %s", device_id, exc)
        _registry = None  # a broken connection is rebuilt next time
        return False
