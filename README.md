# GPS map (dashboard)

A first version of the dashboard's live map (plan G: "Live map" and "Last parked"). It shows
the car's position and track on OpenStreetMap, the last parked spot, theft alerts, and the
latest car data: range, speed, fuel, engine speed and trip MPG.

It is one static file, `index.html`, built with [Leaflet](https://leafletjs.com) 1.9.4 and
OpenStreetMap tiles. There is no build step and no server code.

## Running it

Open `dashboard/index.html` in a browser. It needs an internet connection for Leaflet and the
map tiles.

To serve it locally instead (needed for some browsers' file security rules):

```
python -m http.server 8000 --directory dashboard
```

then open http://localhost:8000.

## Data sources

| Source | What it does | Use it for |
| --- | --- | --- |
| Demo drive | Replays `cloud/ml/data/fake_drive.csv` (95 rows, one per 10 s) as `tel` messages along a made-up route in Lincoln, then sends a `park` message. Speed: 1×, 10×, 30× or 100×. | The pre-demo backup, and testing the page with no hardware |
| Load messages | Paste text or open a file. Reads a JSON array, one JSON message per line, or the output of `az iot hub monitor-events`. Other lines (such as `hello 3`) are skipped. | Showing a real bench or car run after the fact |
| Live URL | Polls a URL every 10 s (adjustable) that returns a JSON array of messages, or `{"messages": [...]}`. | The planned dashboard API Function (plan E3) |

To capture a real run for **Load messages**:

```
az iot hub monitor-events -n <hub name> -d <device id> > run.txt
```

Stop it with Ctrl-C, then open `run.txt` in the page.

Messages follow the MS2 message dictionary (§9.5). The page uses `id`, `t`, `seq`, `ts`, and
when present `lat`, `lon`, `fa`, `spd`, `rpm`, `fuel`, `maf` and `rng`. A message with the
same device, `seq` and `ts` as one already shown is skipped, the same rule as the cloud's ingest.

## What it calculates

- **Range:** the device's `rng` if the message has one. Otherwise fuel % × 10.8 gal × 29.8 MPG,
  the EPA 55/45 city/highway blend that `range_model.py` uses before any trips exist. The
  circle on the map is that range as a straight line, not a driving distance.
- **Trip MPG:** miles from `spd` × 10 s, and gallons from `maf` × 10 s ÷ 14.7 ÷ 2799 g/gal
  (the constants in `cloud/ml/fake_drive.py`), over the `tel` messages since the last park.
  The demo drive comes out at 8.58 mi and 28.6 MPG.
- **Stale fix:** a fix older than 60 s (`fa`) draws the car grey and dashed.

## Known limits

- The demo route is straight east, north, east, south and west legs from the UNL City Campus.
  It does not follow real roads.
- The Live URL source needs the server to allow this page's origin (CORS). No dashboard API
  exists yet.
- No login yet (E9). Do not host this page publicly with a live URL that returns real
  positions until login is in place.
- OpenStreetMap's tile servers are free for light use only, and their usage policy requires the
  attribution shown on the map. Heavy or production use needs another tile provider.
- The demo data is a copy of `fake_drive.csv` inside `index.html`. If `fake_drive.py` changes the
  drive, update the `FAKE_DRIVE` array too.
