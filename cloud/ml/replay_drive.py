"""
File:        replay_drive.py
Module:      ML / development data
Description: End-to-end test of trip processing without the car. Sends the made-up drive
             (data/fake_drive.csv) to IoT Hub as the simulator device, one tel message per
             row, so it goes through the real path: hub -> ingest -> SQL -> trips Function.
             Timestamps are set in the recent past (ingest refuses future ones), so a drive
             of about 16 minutes is sent in seconds. Several trips are sent 30 minutes
             apart, oldest first, and each can end with a park message.
             Connects with the simulator's settings and helpers (simulator/.env and
             simulator/simulator.py), which it imports and does not change.
             Run from the repo root:
                 python cloud/ml/replay_drive.py --trips 6
             then, about 5.5 minutes later, check dbo.trips.
             Development only; never deployed.
Author(s):   Evan Sipple
Created:     2026-12-14
Revision:    0.1, 2026-12-14, first version
"""

import argparse
import csv
import json
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
DRIVE_CSV = HERE / "data" / "fake_drive.csv"
SIMULATOR_DIR = HERE.parents[1] / "simulator"

# Seconds between tel messages. Source: MS2 E1 / §9.5.
TEL_PERIOD_S = 10

# Seconds from the end of one replayed trip to the start of the next. Our choice: well over
# the 5 minute gap that ends a trip (cloud/functions/shared/trips.py TRIP_GAP_S).
TRIP_SPACING_S = 30 * 60

# Seconds after the last tel that the park message is sent: the engine has been off for 60 s
# (MS2 E2).
PARK_DELAY_S = 60

# Start of the made-up route, degrees: Kiewit Hall, where the demo is. Source: OpenStreetMap.
START_LAT = 40.82120
START_LON = -96.69646
# Miles per degree of latitude (used to move the car north at its speed). 69.05 mi at 40.8° N.
MI_PER_DEG_LAT = 69.05

# Largest allowed payload, bytes. Source: MS2 requirement E13.
MAX_PAYLOAD_BYTES = 200

# Seconds to wait for the hub's CONNACK and each PUBACK.
NET_TIMEOUT_S = 10


def load_drive(path: Path = DRIVE_CSV) -> list:
    """Rows of fake_drive.csv as dicts of floats: spd, rpm, fuel, maf."""
    with path.open() as f:
        return [{k: float(r[k]) for k in ("spd", "rpm", "fuel", "maf")} for r in csv.DictReader(f)]


def build_messages(device_id: str, rows: list, trips: int, end_ts: int, park: bool) -> list:
    """
    build_messages: Makes the messages for `trips` replays of the drive, oldest first.
    device_id: the simulator's device ID (the hub checks it)
    rows:      the drive, from load_drive
    trips:     number of trips (at least 1)
    end_ts:    Unix s of the newest trip's last message; earlier trips are TRIP_SPACING_S apart
    park:      True to end each trip with a park message
    returns:   message dicts, each within MAX_PAYLOAD_BYTES as JSON
    raises:    ValueError if a message would be too big
    """
    trip_s = len(rows) * TEL_PERIOD_S + (PARK_DELAY_S if park else 0)
    messages = []
    seq = 0
    lat = START_LAT
    for k in range(trips):
        trip_end = end_ts - (trips - 1 - k) * (trip_s + TRIP_SPACING_S)
        first_ts = trip_end - trip_s + TEL_PERIOD_S
        for i, row in enumerate(rows):
            lat += row["spd"] * TEL_PERIOD_S / 3600 / MI_PER_DEG_LAT
            messages.append({"v": 1, "id": device_id, "t": "tel", "seq": seq,
                             "ts": first_ts + i * TEL_PERIOD_S, "lat": round(lat, 5),
                             "lon": START_LON, "fa": 1, "spd": row["spd"], "rpm": row["rpm"],
                             "fuel": row["fuel"], "maf": row["maf"]})
            seq += 1
        if park:
            last = messages[-1]
            messages.append({"v": 1, "id": device_id, "t": "park", "seq": seq,
                             "ts": last["ts"] + PARK_DELAY_S, "lat": last["lat"],
                             "lon": last["lon"], "fa": 1, "fuel": last["fuel"]})
            seq += 1

    for m in messages:
        size = len(json.dumps(m, separators=(",", ":")))
        if size > MAX_PAYLOAD_BYTES:
            raise ValueError(f"message seq {m['seq']} is {size} bytes, over {MAX_PAYLOAD_BYTES}")
    return messages


def send(messages: list) -> int:
    """
    send: Publishes the messages to IoT Hub as the simulator device, waiting for each ack.
    returns: process exit code, 0 if every message was acknowledged
    """
    import ssl
    import threading

    import paho.mqtt.client as mqtt
    from paho.mqtt.enums import CallbackAPIVersion

    sys.path.insert(0, str(SIMULATOR_DIR))
    import simulator as sim  # simulator/simulator.py: settings and SAS token

    env = sim.load_env(sim.ENV_PATH)
    host, device_id = env["IOTHUB_HOST"], env["DEVICE_ID"]
    connected = threading.Event()
    result = {}

    def on_connect(client, userdata, flags, reason_code, properties):
        """Called by paho when the hub answers the login; wakes the waiting code."""
        result["rc"] = reason_code
        connected.set()

    client = mqtt.Client(CallbackAPIVersion.VERSION2, client_id=device_id, protocol=mqtt.MQTTv311)
    client.on_connect = on_connect
    client.username_pw_set(f"{host}/{device_id}/?api-version={sim.API_VERSION}",
                           sim.make_sas_token(host, device_id, env["DEVICE_KEY"], sim.SAS_TTL_S))
    client.tls_set(ca_certs=str(sim.CA_CERT_PATH), cert_reqs=ssl.CERT_REQUIRED,
                   tls_version=ssl.PROTOCOL_TLSv1_2)
    client.connect(host, port=sim.MQTT_PORT, keepalive=sim.KEEPALIVE_S)
    client.loop_start()
    try:
        if not connected.wait(NET_TIMEOUT_S) or result["rc"].is_failure:
            print(f"Hub refused or did not answer: {result.get('rc')}")
            return 1
        topic = f"devices/{device_id}/messages/events/"
        for i, m in enumerate(messages, 1):
            m["id"] = device_id
            info = client.publish(topic, json.dumps(m, separators=(",", ":")), qos=1)
            info.wait_for_publish(NET_TIMEOUT_S)
            if not info.is_published():
                print(f"No ack for message {i} of {len(messages)}; stopping")
                return 1
            print(f"\rSent {i}/{len(messages)}", end="", flush=True)
        print()
        return 0
    finally:
        client.disconnect()
        client.loop_stop()


def main() -> int:
    """Builds the drive from the command line options and sends or prints it."""
    parser = argparse.ArgumentParser(description=__doc__.split("Run from")[0],
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--trips", type=int, default=1, help="number of trips (default 1)")
    parser.add_argument("--no-park", action="store_true",
                        help="send no park messages, as when a park is lost")
    parser.add_argument("--dry-run", action="store_true", help="print the messages, send nothing")
    args = parser.parse_args()
    if args.trips < 1:
        parser.error("--trips must be at least 1")

    # The newest trip ends now, so it is finished 5 minutes after the last message arrives
    messages = build_messages("sim-0001", load_drive(), args.trips, int(time.time()),
                              park=not args.no_park)
    if args.dry_run:
        for m in messages:
            print(json.dumps(m, separators=(",", ":")))
        return 0
    print(f"Sending {len(messages)} messages ({args.trips} trip(s))")
    return send(messages)


if __name__ == "__main__":
    sys.exit(main())
