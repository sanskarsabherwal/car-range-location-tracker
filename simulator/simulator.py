"""
File:        simulator.py
Module:      simulator
Description: Laptop stand-in for the car device. Connects to Azure IoT Hub as sim-0001 over
             MQTT/TLS using the same settings the ESP32 will use, and sends one MS2 tel message.
Author(s):   Sanskar Sabherwal
Created:     2026-11-28
Revision:    1
"""

import base64
import hashlib
import hmac
import json
import ssl
import sys
import threading
import time
import urllib.parse
from pathlib import Path

import paho.mqtt.client as mqtt
from paho.mqtt.enums import CallbackAPIVersion

HERE = Path(__file__).resolve().parent

# Local secrets (gitignored). Format shown in .env.example.
ENV_PATH = HERE / ".env"

# Root CA that IoT Hub's TLS certificate chains to.
# Source: https://learn.microsoft.com/en-us/azure/iot-hub/iot-hub-tls-support
CA_CERT_PATH = HERE / "certs" / "DigiCertGlobalRootG2.pem"

# MQTT over TLS port. Source: Microsoft "Communicate with an IoT hub using MQTT" doc.
MQTT_PORT = 8883

# api-version in the MQTT username. Source: same MQTT doc (updated 2026-11-24).
API_VERSION = "2021-04-12"

# SAS token lifetime, seconds. Short on purpose: this is a bench test.
SAS_TTL_S = 3600

# MQTT keep-alive, seconds. The MQTT doc gives a maximum of 1177 s.
KEEPALIVE_S = 60

# Seconds to wait for CONNACK and for the hub's QoS 1 PUBACK.
NET_TIMEOUT_S = 10

# Largest allowed payload, bytes. Source: MS2 requirement E13.
MAX_PAYLOAD_BYTES = 200

# 'v' field: MS2 message format version.
MSG_VERSION = 1


def load_env(path):
    """
    Read KEY=VALUE lines from a .env file. A small parser instead of a library, so the
    simulator depends only on paho-mqtt.

    path: Path to the .env file.
    Returns: dict of key -> value strings.
    Errors: exits with a message if the file is missing or a required key is empty.
    """
    if not path.exists():
        sys.exit(f"Missing {path}. Copy .env.example to .env and fill it in.")
    env = {}
    for line in path.read_text().splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, value = line.split("=", 1)
        env[key.strip()] = value.strip()
    for key in ("IOTHUB_HOST", "DEVICE_ID", "DEVICE_KEY"):
        if not env.get(key):
            sys.exit(f"{key} is missing or empty in {path}")
    return env


def make_sas_token(host, device_id, key_b64, ttl_s):
    """
    Build a device SAS token for the MQTT password, following Microsoft's
    "Control access to IoT Hub with SAS" doc: HMAC-SHA256 over
    "<url-encoded resource URI>\\n<expiry>", keyed with the base64-decoded device key.

    host: IoT Hub host name, e.g. "myhub.azure-devices.net".
    device_id: device ID registered in the hub.
    key_b64: the device's primary symmetric key (base64 text from the portal).
    ttl_s: token lifetime in seconds.
    Returns: token string "SharedAccessSignature sr=...&sig=...&se=...".
    Errors: raises binascii.Error if the key is not valid base64.
    """
    # The doc asks for lower-case URL-encoding of the lower-case resource URI.
    resource_uri = f"{host}/devices/{device_id}".lower()
    sr = urllib.parse.quote(resource_uri, safe="")
    expiry = int(time.time()) + ttl_s
    to_sign = f"{sr}\n{expiry}".encode("utf-8")
    digest = hmac.new(base64.b64decode(key_b64), to_sign, hashlib.sha256).digest()
    # Microsoft's sample leaves this as bytes; decode so the token holds text, not b'...'.
    sig = urllib.parse.quote(base64.b64encode(digest).decode("ascii"), safe="")
    return f"SharedAccessSignature sr={sr}&sig={sig}&se={expiry}"


def build_tel(device_id, seq):
    """
    Build one MS2 'tel' message with fake values.

    device_id: device ID for the 'id' field.
    seq: sequence number for the 'seq' field.
    Returns: compact JSON string.
    Errors: exits if the payload is over MAX_PAYLOAD_BYTES (E13).
    """
    msg = {
        "v": MSG_VERSION,
        "id": device_id,
        "t": "tel",
        "seq": seq,
        "ts": int(time.time()),
        "lat": 40.8202,   # fake: near UNL campus
        "lon": -96.7005,
        "fa": 0,          # TODO(sanskar): confirm fa unit from the MS2 doc
        "spd": 25.0,      # mph
        "rpm": 1800,
        "fuel": 62.5,     # %
        "maf": 4.2,       # g/s
        "rng": 210.0,     # miles
    }
    payload = json.dumps(msg, separators=(",", ":"))
    if len(payload.encode("utf-8")) > MAX_PAYLOAD_BYTES:
        sys.exit(f"tel payload is {len(payload)} bytes, over {MAX_PAYLOAD_BYTES}")
    return payload


def main():
    """
    Connect to IoT Hub as the simulated device, send one tel, wait for the hub's ack, and
    disconnect.

    Returns: process exit code 0 on success, 1 on any failure (printed to the console).
    """
    env = load_env(ENV_PATH)
    host = env["IOTHUB_HOST"]
    device_id = env["DEVICE_ID"]

    connected = threading.Event()
    result = {"rc": None}

    def on_connect(client, userdata, flags, reason_code, properties):
        result["rc"] = reason_code
        connected.set()

    client = mqtt.Client(CallbackAPIVersion.VERSION2, client_id=device_id,
                         protocol=mqtt.MQTTv311)
    client.on_connect = on_connect
    client.username_pw_set(
        username=f"{host}/{device_id}/?api-version={API_VERSION}",
        password=make_sas_token(host, device_id, env["DEVICE_KEY"], SAS_TTL_S),
    )
    client.tls_set(ca_certs=str(CA_CERT_PATH), cert_reqs=ssl.CERT_REQUIRED,
                   tls_version=ssl.PROTOCOL_TLSv1_2)

    client.connect(host, port=MQTT_PORT, keepalive=KEEPALIVE_S)
    client.loop_start()
    try:
        if not connected.wait(NET_TIMEOUT_S):
            print("No reply from the hub (CONNACK timeout)")
            return 1
        if result["rc"].is_failure:
            print(f"Hub refused the connection: {result['rc']}")
            return 1
        print("Connected to", host)

        payload = build_tel(device_id, seq=1)
        info = client.publish(f"devices/{device_id}/messages/events/", payload, qos=1)
        info.wait_for_publish(NET_TIMEOUT_S)
        if not info.is_published():
            print("Hub did not acknowledge the message (PUBACK timeout)")
            return 1
        print(f"Sent {len(payload)} bytes: {payload}")
        return 0
    finally:
        client.disconnect()
        client.loop_stop()


if __name__ == "__main__":
    sys.exit(main())
