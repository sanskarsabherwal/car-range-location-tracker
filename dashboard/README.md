# GPS map (dashboard)

A first version of the dashboard's live map (plan G: "Live map" and "Last parked"). It shows
the car's position and track on OpenStreetMap, the last parked spot, theft alerts, and the
latest car data: range, speed, fuel, engine speed and trip MPG.

The page is `index.html`, with its simulated route in `route.js`, built with [Leaflet](https://leafletjs.com) 1.9.4 and
OpenStreetMap tiles. There is no build step. `live_feed.py` feeds it live messages.

## Running it

Do not open the file directly: OpenStreetMap blocks map tiles for `file://` pages (403), because
they send no Referer. It needs an internet connection for Leaflet and the tiles. Run:

```
python3 -m http.server 8000 --bind 127.0.0.1 --directory dashboard
```

then open http://localhost:8000.

## Data sources

| Source | What it does | Use it for |
| --- | --- | --- |
| Demo drive | Replays `cloud/ml/data/fake_drive.csv` (95 rows, one per 10 s) as `tel` messages along the made-up route in `route.js`, then sends a `park` message. **Next trip** drives it again, 15 min later. Speed: 1×, 10×, 30× or 100×. | The pre-demo backup, and testing the page with no hardware |
| Load messages | Paste text or open a file. Reads a JSON array, one JSON message per line, or the output of `az iot hub monitor-events`. Other lines (such as `hello 3`) are skipped. | Showing a real bench or car run after the fact |
| Live URL | Polls a URL every 10 s (adjustable) that returns a JSON array of messages, or `{"messages": [...]}`. | Live messages with `live_feed.py` |

## Signed in (hosted on the Function App)

When the page is served by the Function App with the dashboard API (`cloud/functions/api.py`,
setup in `cloud/functions/README.md`), `account.js` finds `/api/me` and turns on the account
features: the signed-in name and **Sign out**, **Open a device** (by its ID: links a new
one, or views one someone else has linked), **Arm / Disarm**, **Settings** (vehicle, tank size, low range threshold, ntfy phone
alerts), **Alerts** and **Device health**. The map then follows the linked device from the
database every 10 s, and the Trips list comes from the `trips` table instead of being worked
out in the page. Served any other way (the `http.server` command above), `/api/me` is missing
and the page works as before, demo drive included.

Azure's built-in sign-in requires a login for the page and every API route (E9).
Anyone signed in who knows a device's ID can view it, including its location. Only the owner can
arm it or change settings.
Run `cloud/functions/publish.ps1` to put page changes online.

### Live messages from the board

`live_feed.py` reads IoT Hub and serves the page and its messages on this computer only, exactly as
the board sent them. The board sends `tel` only while the car's engine is running, and has no
made-up data any more: without a GPS fix a message has no position, and on the bench (no car) it
sends nothing. The SIMULATED GPS badge now only shows for the demo drive. Each restart starts with
new messages only.

Once (needs `az login`):

```
az iot hub consumer-group create --hub-name car-range-tracking-cloud --name dashboard
pip install -r dashboard/requirements.txt
```

Each time, from the repo root (the connection string is a secret: never commit or paste it):

```
export IOTHUB_EVENTS="$(az iot hub connection-string show -n car-range-tracking-cloud --default-eventhub -o tsv)"
python dashboard/live_feed.py
```

Open http://localhost:8000, choose **Source**, then **Live URL**, and press **Start**.

To capture a real run for **Load messages**:

```
az iot hub monitor-events -n <hub name> -d <device id> > run.txt
```

Stop it with Ctrl-C, then open `run.txt` in the page.

Messages follow the MS2 message dictionary (§9.5). The page uses `id`, `t`, `seq`, `ts`, and
when present `lat`, `lon`, `fa`, `spd`, `rpm`, `fuel`, `maf` and `rng`. A message with the
same device, `seq` and `ts` as one already shown is skipped, the same rule as the cloud's ingest.

## What it calculates

- **Fuel level and range:** the median of the last 2 minutes of the newest trip, since gas
  sloshing in the tank makes single readings jump. The message log shows the raw values.
- **Range:** the device's `rng` if the message has one. Otherwise fuel % × 10.8 gal × 29.8 MPG,
  the EPA 55/45 city/highway blend that `range_model.py` uses before any trips exist. The
  circle on the map is that range as a straight line, not a driving distance.
- **Trip MPG:** miles from `spd` × 10 s, and gallons from `maf` × 10 s ÷ 14.7 ÷ 2799 g/gal
  (the constants in `cloud/ml/fake_drive.py`), over the `tel` messages since the last park.
  The demo drive comes out at 8.58 mi and 28.6 MPG.
- **Trips:** the `tel` messages split into trips. A trip ends at a `park` message, or where no
  `tel` arrived for more than 5 minutes (the firmware sends no `park` yet, so the gap is how the
  page sees the engine was off; a board restart's gap is shorter and stays in the same trip). Each
  trip shows its start, length, miles and MPG, worked out as for Trip MPG; the newest is marked
  "now" while it is still going. Click a trip to draw its route. In the demo drive, press **Next
  trip** after a trip ends to drive another one from where the car parked. This is the page's own
  calculation from the messages it has; once trip processing (plan E2) stores trips in SQL, the
  list should come from the dashboard API instead.
- **Stale fix:** a fix older than 60 s (`fa`) draws the car grey and dashed.

## Known limits

- The route is made up, but follows real roads.
- The Live URL source needs the server to allow this page's origin (CORS).
- Login only works when hosted on the Function App. Do not host the page anywhere else with a
  live URL that returns real positions.
- OpenStreetMap's tile servers are free for light use only, and their usage policy requires the
  attribution shown on the map. Heavy or production use needs another tile provider.
- The demo data is a copy of `fake_drive.csv` inside `index.html`. If `fake_drive.py` changes the
  drive, update the `FAKE_DRIVE` array too.
