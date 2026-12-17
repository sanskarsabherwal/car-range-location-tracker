"""
File:        live_feed.py
Module:      dashboard
Description: Shows live device messages on the GUI. Reads them from IoT Hub's built-in endpoint
             and serves them, with the GUI, at http://localhost:8000.
             Messages are passed on exactly as the board sent them.
Author(s):   Sanskar Sabherwal
Created:     2026-12-03
"""

import json
import os
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from azure.eventhub import EventHubConsumerClient

HERE = Path(__file__).parent

# Environment variable with the hub's Event Hub-compatible connection string (a secret)
CONNECTION_VAR = "IOTHUB_EVENTS"
# Own consumer group, so this and Evan's ingest do not take messages from each other
CONSUMER_GROUP = "dashboard"
# System property holding the device ID the hub authenticated. Source: Microsoft,
# "Understand and use IoT Hub messages".
DEVICE_ID_PROPERTY = b"iothub-connection-device-id"

# Only this computer can open the page (there is no login yet, E9)
HOST = "127.0.0.1"
PORT = 8000
# Newest messages kept (our choice): about 2.7 hours of tel
MAX_MESSAGES = 1000

FILES = {
    "/": ("index.html", "text/html; charset=utf-8"),
    "/route.js": ("route.js", "text/javascript; charset=utf-8"),
}


class Feed:
    """The newest messages. Messages arrive on one thread and the page reads on another."""

    def __init__(self):
        """An empty feed."""
        self.lock = threading.Lock()
        self.messages = []
        self.seen = set()

    def add(self, msg: dict) -> bool:
        """Stores one message. Returns False if it is not usable or was already stored."""
        key = (msg.get("id"), msg.get("seq"), msg.get("ts"))
        if None in key or "t" not in msg:
            return False
        with self.lock:
            if key in self.seen:
                return False
            self.seen.add(key)
            self.messages = (self.messages + [msg])[-MAX_MESSAGES:]
        return True

    def as_json(self) -> bytes:
        """Returns all stored messages as a JSON array."""
        with self.lock:
            return json.dumps(self.messages).encode()


def make_handler(feed: Feed) -> type:
    """Returns the web request handler for this feed."""

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            """Serves /messages as JSON, the page's own files, and 404 for anything else."""
            path = self.path.split("?")[0]
            if path == "/messages":
                body, kind = feed.as_json(), "application/json"
            elif path in FILES:
                name, kind = FILES[path]
                body = (HERE / name).read_bytes()
            else:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *args):
            """Turns off the per-request log."""
            pass  # one line per poll would hide the messages

    return Handler


def receive(client: EventHubConsumerClient, feed: Feed) -> None:
    """Adds every new message to the feed. Runs until the program stops."""

    def on_event(context, event):
        """Checks one hub message and adds it to the feed; skips bad ones."""
        try:
            msg = json.loads(event.body_as_str())
            if not isinstance(msg, dict):
                raise ValueError("not a JSON object")
            device = event.system_properties.get(DEVICE_ID_PROPERTY)
            device = device.decode() if isinstance(device, bytes) else device
            if device and msg.get("id") != device:
                raise ValueError("id does not match the device that sent it")
            if feed.add(msg):
                print(f"{msg['id']} {msg['t']} seq {msg['seq']}"
                      + (" (simulated GPS)" if msg.get("sim") else ""), flush=True)
        except (ValueError, TypeError, UnicodeDecodeError) as err:
            print(f"Skipped a message: {err}", flush=True)

    def on_error(context, err):
        """Prints an IoT Hub error."""
        print(f"IoT Hub error: {err}", flush=True)

    client.receive(on_event=on_event, on_error=on_error, starting_position="@latest")


def main() -> None:
    """Starts the IoT Hub reader and the web page."""
    connection = os.environ.get(CONNECTION_VAR)
    if not connection:
        sys.exit(f"Set {CONNECTION_VAR} first, see dashboard/README.md")

    feed = Feed()
    client = EventHubConsumerClient.from_connection_string(connection, CONSUMER_GROUP)
    server = ThreadingHTTPServer((HOST, PORT), make_handler(feed))
    threading.Thread(target=receive, args=(client, feed), daemon=True).start()
    print(f"Open http://localhost:{PORT}  (Ctrl+C to stop)", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    server.server_close()
    client.close()


if __name__ == "__main__":
    main()
