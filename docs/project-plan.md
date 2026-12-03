# Ghost Riders: Whole-Project Plan (Smart OBD-II Range & Tracking)

## Context
MS2 (submitted Nov 20) defines the system: an ESP32 device in a 2008 Honda Fit reads OBD-II over CAN and GPS, shows range on a screen, and sends JSON over LTE-M/MQTT to Azure IoT Hub. Azure stores trips, computes MPG, predicts range with a Bayesian ridge model, and sends alerts, and a web dashboard shows everything.

As of Nov 26:
- Only an empty PlatformIO template is in the repo.
- An Azure subscription exists, but there is no IoT Hub yet.
- No cloud or dashboard code exists.

Deadlines:
- **Dec 1:** bench tests
- **Dec 4:** MS3 pre-demo with live data reaching the dashboard
- **Dec 11:** vehicle tests
- **Dec 15:** final paper and repo
- **Dec 16:** demo

This plan is written **as if one person does everything**, in dependency order. The team splits the work at the meetup. Every specific command, API, pin, or setting is checked against official docs when its step is done, never taken from memory.

## Key idea: build the pipeline from both ends at once
The firmware is the slowest and riskiest part: modem TLS, the CAN pin map, and the DE9 cable that hasn't arrived. If the cloud and dashboard wait for it, nothing works until Dec 3.

The fix is a **laptop device simulator**: a small Python script that connects to IoT Hub as a fake device and sends real MS2-format messages (`tel`, `park`, `theft`, `hb`, `err`), and receives `cmd`/`cfg`.
- With it, the cloud and dashboard can be built and tested from day 1.
- It is also the **demo backup** (MS2 §12.6 asks for one) and the "unauthenticated client" for test T9.
- When the real device works, it simply replaces the simulator. Nothing else changes.

## Repo layout (one repo, per MS4)
```
car-range-location-tracker/
  car_range_location_tracker/   firmware (PlatformIO); kept as is
  cloud/
    functions/                  Azure Functions (Python)
    sql/                        schema.sql, seed_vehicles.sql
    ml/                         model training code + notebook
  dashboard/                    HTML/JS web app
  simulator/                    laptop device simulator (Python)
  docs/                         this plan, message dictionary, test records
  README.md                     setup instructions (MS4)
```
Each folder gets its own `.gitignore` entries for its build output and secrets: `local.settings.json`, `.env`, `secrets.h`.

## Shared contract: decided once, used by every part
1. **Message formats** from the MS2 PDF (§9.5). Common fields: `v`, `id`, `t`, `seq`, `ts`.
   - `tel`: lat, lon, fa, spd (mph, 10 s avg), rpm, fuel (%), maf (g/s, 10 s avg), rng (mi)
   - `park`: lat, lon, fa, fuel
   - `theft`: lat, lon, spd, rpm
   - `hb`: lat, lon, fa
   - `err`: mod, code
   - `cmd` (to the device, no `id`): cmd ∈ {arm, disarm, thr}, val
   - `cfg` (to the device, no `id`): mpg, tank (gal)
2. **Status/error code table.** Firmware `status.h` is the source; `docs/` holds a copy for the cloud and dashboard.
3. **Device ID:** 12 hex digits of the ESP32 MAC (`A4CF12345678`). Use `sim-0001` for the simulator.
4. **SQL schema** (below). The ingest Function and the dashboard API both depend on it.

## Workstreams

### A. Hardware
1. DE9 breakout is ordered; CAN on the car waits for it. Bugs #4 and #5 come out of the MS3 paper (see README).
2. Bench wiring on the T-SIM7000G (pins only from LilyGO's official examples and the part datasheets):
   - screen + touch (SPI)
   - CAN Pal (TWAI TX/RX, 3.3 V), with its termination switch **OFF** for the car
   - BabyBuck regulator
3. Find the OBD-II→DE9 pin mapping with a multimeter as soon as the cable is in hand.
4. Enclosure and cable routing (away from the pedals, per the user guide).

### B. Azure IoT Hub
1. Create a resource group and an **F1 free-tier** IoT Hub (one free hub per subscription).
2. Register devices with symmetric-key auth: `sim-0001` now, and the real MAC after firmware step 1.
3. Generate SAS tokens on the laptop for the simulator and for `secrets.h`. Long expiry for the prototype, plus a TODO for rotation.
4. **Routing**: `err` messages go to a separate endpoint (E15's "separate error topic"), and everything else to the built-in endpoint. Add consumer groups so the ingest Function and CLI monitoring don't compete.
5. Confirm the current root CA and MQTT details (api-version, topics) from Microsoft's "IoT Hub MQTT" doc, and record them in `docs/`.

### C. Device simulator (`simulator/`)
1. A Python script that uses Microsoft's device SDK (or plain MQTT, whichever the docs make simpler) and the `sim-0001` credentials.
2. Scenarios:
   - a drive (tel every 10 s along a recorded route around campus, then park)
   - a theft
   - a parked heartbeat
   - an error burst
   - going offline, then catching up oldest-first with duplicate `seq` numbers (exercises E10 dedup)
3. Prints any `cmd`/`cfg` it receives.

### D. Database (Azure SQL free offer)
Tables:
- `vehicles`: year, make, model, trim, tank_gal, epa_city, epa_hwy. Seed the 2008 Fit from FuelEconomy.gov and the manufacturer's tank spec.
- `users`, `devices` (device_id, owner, vehicle, armed, low_range_thr, mpg_pred, linked_at); a device can be linked to only one owner (E9)
- `telemetry` (device_id, seq, ts, lat, lon, fa, spd, rpm, fuel, maf, rng); **unique (device_id, seq)**, so duplicates are dropped (E10)
- `parks`, `alerts`, `errors`, `fillups`
- `trips` (start/end ts, start/end location, distance_mi, fuel_gal, mpg, avg_speed, idle_s, length_s)

Watch vCore-second use during testing, because it's the tightest free-tier limit (MS2 §2.3).

### E. Cloud Functions (`cloud/functions/`, Python)
1. **Ingest** (IoT Hub trigger): validate JSON, then insert into the right table by `t`, ignoring duplicates.
   - `theft` → send a notification right away (E7: under 60 s).
   - `err` (from its route) → `errors` table, which feeds the dashboard's device health.
2. **Trip processing** (runs on `park`, MS2 Fig. 4):
   - Collect the trip's `tel` rows.
   - distance from speed × time, cross-checked with GPS
   - fuel used from MAF: MAF ÷ air-fuel ratio ÷ gasoline density, with constants cited in code
   - MPG
   - Store the trip, check low range (one notification per trip, E8), then compute the predicted MPG (see F) and send `cfg` to the device.
3. **Dashboard API** (HTTP triggers, login required):
   - live position, last park, trips, device health
   - link device; refused if already linked
   - set vehicle → sends `cfg`
   - arm / disarm / threshold → sends `cmd`
4. **Notifications** to the owner's phone or email for theft and low range. The channel is decided at the meetup.

### F. Range model (`cloud/ml/`)
1. **Trips 1–5:** predicted MPG = EPA city/highway blend weighted by the trip's average speed (E5). Write the blend formula down in `docs/` so the team agrees on it.
2. **Trip 6+:** scikit-learn `BayesianRidge` on (avg speed, idle time, trip length) → MPG, retrained after each trip.
3. A notebook that checks prediction vs actual on recorded trips, for the paper's "estimate gets closer" success criterion. Use simulator trips until real ones exist.

### G. Dashboard (`dashboard/`, HTML + JS)
1. Login (E9). Hosting and auth are decided at the meetup; a free static host with built-in auth is simplest.
2. Pages:
   - **Setup:** enter device ID, pick the vehicle, set the threshold
   - **Live map:** position updated within 30 s
   - **Last parked:** location plus "last seen X ago"
   - **Trips:** history with MPG
   - **Arm/disarm** toggle
   - **Device health** from `errors`, including when the device was last seen
   - **Fill-up logging**, for cars without PID 0x2F
3. Map with a free tile source (e.g. Leaflet + OpenStreetMap).

### H. Firmware (`car_range_location_tracker/`)
Split into **pure logic** in `lib/core/`, unit-tested on the laptop with a PlatformIO `native` env, and **hardware drivers** in `src/`.
- Core logic: status codes, OBD encode/decode, range math, message build/parse, the driving/parked/armed state machine, and queue indexing.
- Two FreeRTOS tasks:
  - **vehicleTask** (1 Hz): CAN → range → state → screen
  - **commsTask**: the only owner of the SIM7000G UART; handles GPS + MQTT + flash queue + `cmd`/`cfg`
- Both tasks feed the 10 s task watchdog.

Bring-up order (risk first, each step verified on the board):
1. `platformio.ini`: pin TinyGSM 0.12.0, TFT_eSPI 2.5.43, PubSubClient 2.8, ArduinoJson 7.4.3; warnings on our code; `native` test env.
2. `status.h`, `config.h`, core logic + unit tests.
3. Hello over serial: confirm the board revision (WROVER vs S3), print the MAC → register it in IoT Hub. Write `pins.h` from LilyGO's examples.
4. Modem power-on + LTE-M attach + GPS fix (same modem, same UART). Set the clock from GPS/network (E16).
5. MQTT/TLS to IoT Hub sending real `tel`. From here on the real device replaces the simulator.
6. Flash queue + error log on LittleFS (E10, E15), plus a monthly data counter with the 25 MB cap (E13).
7. Display + touch (E6), and show the device ID on first boot (E11).
8. Watchdogs + reset reason (E14).
9. CAN: bench self-test with the TWAI self-test mode before the DE9 arrives, then the car (bitrate, PID 0x00 bitmask, check whether 0x2F is supported).
10. Power: deep sleep with a 15 min timer wake + `hb`, and modem power saving (E12). Wake-on-CAN stays a known open bug.

### I. Testing & documentation
- Each test T1–T16 has a witness and a signed record in `docs/tests/`. Failures become GitHub issues (MS2 §7.1).
- Use a PR for every feature branch, approved by someone other than the author (MS2 §5.6).
- MS3 paper v1: MS2 feedback, bench results, new bugs. MS4: final results, README, video.

## Pre-demo plan (Friday, December 4)

We can't read data from the car yet, so the pre-demo shows the full path from the board to the
dashboard, using a made-up drive played back by the board. **The board runs live in lab**, with a
recorded video as the backup in case the cell connection drops at the wrong moment.

**How the data flows:**

```
Made-up past trips ──► range prediction model ──► predicted miles per gallon ─┐
                                                                               ▼
Made-up drive ──► board (adds its real GPS location) ──► cell network ──► Azure hub ──► dashboard
                                      range = fuel % × tank size (10.8 gal) × predicted miles per gallon
```

**Where things stand (Dec 3):**

| Part | Status |
|---|---|
| Board joins the cell network | Works (AT&T, through the 1GLOBAL SIM). One run had no signal; it joined again after the modem was fully restarted |
| Board sends messages securely to the Azure hub | Works. The connection still drops, and the board reconnects by itself |
| Save messages during a drop, send them after | Built and running. Messages saved during startup were sent in order. Not yet tested with a drop in the middle of a run |
| Error log | Built and running. Not yet tested with a real failure |
| Made-up drive data | Not started |
| Prediction model | Model code is done. The made-up past trips it trains on are not written yet |
| GPS on the board | Not started |
| Dashboard | Not started |

**To do, in this order:**

1. **Test saving during a drop, and the error log** (both described in the next section)
   - Wait for a drop or briefly remove the cell antenna, then check that every message number
     reaches Azure. Use the error log to find why the connection drops.
2. **GPS on the board**
   - Turn on power to the GPS antenna, then turn on GPS, then read the location every 10 seconds.
   - For now the GPS code goes in the same file as the cell connection code
     (`modem_mqtt.cpp`), because GPS is part of the same modem chip. It moves to its own file
     after the demo.
   - First test: print the location over USB, with the GPS antenna by a window or outside.
3. **Made-up drive on the board**
   - A made-up drive (a row every 10 seconds: speed, engine speed, fuel level, air flow) saved as
     a spreadsheet file.
   - Turned into a list inside the board's code. The board plays it back **in order** (not
     random rows, so speed and fuel change like a real drive), adds the real GPS location, and
     sends it as a driving update.
   - The exact message fields must match the database's telemetry table and be agreed before
     the code is written.
4. **Prediction model**
   - Write the made-up past trips the model trains on.
   - Until those exist, the model code already falls back to the official city/highway fuel
     economy numbers for the 2008 Fit (27 city, 34 highway).
5. **Dashboard** (Streamlit, a Python web page)
   - Reads messages straight from the Azure hub (no database needed for the demo).
   - Runs the prediction model code and shows: range, fuel level, speed, engine speed, a map with
     the GPS trail, the time of the last message, and a table of recent messages.
6. **Record the demo video**
   - Phone shot of the board with its antennas, then the screen: the board's output next to
     the messages arriving in Azure, then the dashboard updating.
   - Make sure no passwords or keys are on screen.

**Also needed for Milestone 3:**
- A 10 minute presentation: introduction, customer requirements, engineering requirements and the
  demo. Everyone presents a part.
- The paper, Full Paper v.1, as one PDF named `GhostRiders-MS3.pdf`.

**Backup:** the laptop program that pretends to be the board sends the same messages if the
real board can't be recorded in time.

## Connection drops, flash queue and error log (Dec 3)

**What we saw:** one run on the original TinyGSM library, sending a numbered test message every
10 seconds. These are observations from one spot, not a measured average.

| What happened | Result |
|---|---|
| First two connections | Each sent 15 messages, then dropped (`write failed`, -78) |
| Third connection | Sent at least 21, so there is no fixed limit of 15 |
| First two drops | The first try to reconnect gave up 87.0 seconds after each drop; the next try worked |
| A later drop | Reconnected on the first try |
| Messages 16 and 17 | Never reached Azure, so that drop really lost data |

**What we know and don't know:**
- The cause of the drops is still unknown.
- TinyGSM waits up to 75 seconds for an answer when it opens a connection. That fits the 87
  seconds, so giving up sooner may shorten an outage. Not tried yet.
- **The 10 second change is not in the code.** On Dec 1 we changed TinyGSM to wait 10 seconds
  instead of 1 for the modem to accept a send, because some "failed" messages had arrived. We went
  back to the original library on Dec 3. It can be tested again by itself later.
- While the connection is down, nothing from the board is live. Long drops miss the 30 second
  location target (E1), and an alert during one would be late (E7).

**Flash queue (E10): a drop makes data late instead of lost**

```
loop()      every 10 s: make a message -> add it to the end of /queue.txt
commsTask   read the oldest message -> send it
              sent:   move to the next one (delete the file when none are left)
              failed: wait 2 s, reconnect, try the same one again
```

- Messages are made in one task and sent in another, so a reconnect doesn't stop new messages from
  being saved. Only `commsTask` uses the modem.
- Both tasks use the same file, so a lock (a FreeRTOS mutex) lets only one use it at a time.
- The file is in flash (LittleFS), so it survives a restart. It stops at 1.2 MB, which is over
  12 hours of 200 byte messages.
- After 3 failed logins in a row, or if it never got online, the board joins the cell network again.

**Error log (E15, partly done)**
- Each failed network join, data connection, Azure login, send or save adds an entry to
  `/errors.log` in flash: seconds since startup, module, what failed, a code and the reason.
- Modem failures also save the signal and up to the last 4,096 characters to and from the modem. The
  reason is only named when that text shows it; otherwise it says "unknown".
- Press `l` in the serial monitor to print it. It starts over past 64 KB.

**Known gaps:**
- A message can still be lost if the connection dies just after a send looks successful (we don't
  wait for Azure to confirm each message).
- After a restart, some messages may be sent twice. The cloud can drop repeats once real messages
  carry a sequence number. The test message count also restarts at 1.
- If flash fills up in the middle of a write, half a message can be joined to the next one.
- The error log doesn't use UTC times or the shared status codes yet, and isn't uploaded to Azure.

**Where it is:** `storage` (queue), `error_log` (log), `modem_mqtt` (sending, reconnecting, failure
reasons) and `main.cpp` (the two tasks). Adds one library, StreamDebugger 1.0.1, to copy the modem
traffic into the log.

## Decision (Nov 30): the ESP32 does the secure connection, not the modem

**What we planned:** use the SIM7000G modem's built-in MQTT with TLS (the `AT+SM...` commands
from SIMCom's MQTT(S) Application Note). The ESP32 would only send AT commands, and the modem
would do the encryption and MQTT itself.

**What happened when we tested it by hand:**
- The board joins the cell network (LTE-M through the 1GLOBAL SIM; first tested on T-Mobile,
  now AT&T) and gets an IP address. This works.
- The Azure root certificate uploads to the modem. This works.
- `AT+SMCONN` with TLS turned on fails instantly with `+CME ERROR: operation not allowed`, even
  with a fake password, so the modem refuses before it ever contacts Azure.
- The same `AT+SMCONN` with TLS turned off connects to a public test server
  (`broker.hivemq.com`). So the network and the modem's MQTT work; only "MQTT + TLS" is broken.

**Why:** the modem runs firmware `1529B08`. LilyGO's SIM7000 upgrade guide offers a newer
firmware, `1529B11`, described as "Fixed MQTTS, HTTPS", which points to a bug in our version.
Other users report the same error with a SIM7000 and Azure (botletics/SIM7000-LTE-Shield #187)
and problems with B08 (TinyGSM #437).

**Why we didn't update the modem firmware:** it needs a USB cable soldered to pads on the board
and SIMCom's flashing tool, which only runs on Windows. LilyGO warns that the wrong tool
version can erase the modem's radio calibration. That is too risky before the Dec 4 pre-demo.
We can revisit it after the demo.

**New approach:** the modem only opens a plain internet connection (the part we proved works),
and the ESP32 does the TLS encryption and MQTT itself, the same way the laptop simulator does.
This needs two libraries on the ESP32: one for TLS over the modem connection and one MQTT
client. Exact libraries and versions to be checked against their official docs and agreed
before adding them to `platformio.ini`.

**Is it as secure?** Yes, the security guarantees are the same:
- The connection is still TLS 1.2 from the device all the way to Azure.
- The device still checks Azure's identity with the DigiCert Global Root G2 certificate.
- The device still logs in with its SAS token (no shared passwords).
- The data is encrypted on the ESP32 before it reaches the modem, so the modem and the cell
  network only ever carry encrypted bytes.

What changes is which chip does the encryption. The ESP32's encryption code is the standard,
widely used one built into its software, instead of the modem firmware that has the bug. The
costs are some extra memory and processing on the ESP32 (it has plenty), and one rule: the
code must check Azure's certificate, never use an "insecure / skip checking" mode.

## Schedule (dependency order)
| Dates | Goal | Work |
|---|---|---|
| **Nov 27–28** | Foundations | Repo folders; IoT Hub + `sim-0001`; simulator sends `tel`; SQL schema + seed; ingest Function; firmware H1–H3; bench wiring |
| **Nov 29–Dec 1** | Bench pipeline + bench tests | Firmware H4–H8; dashboard live map + last parked fed by the simulator; `cmd` path (T9); run T6, T9, T11, T13–T16. T3 and T12 are likely partial; record them as scheduled |
| **Dec 2–4** | **MS3 pre-demo** | Real device → hub → SQL → dashboard live map; trip processing + `cfg` back to the device; login + trip history; model v1 on simulator/early trips; CAN on the car if the DE9 has arrived; paper v1 |
| **Dec 5–11** | Vehicle tests | Install in the Fit; T1, T2, T4, T5 (needs 6 trips; start driving early), T7, T8, T10; notifications; H10 power + T12; fix bugs |
| **Dec 12–16** | Finish | Remove TODOs, zero warnings, README, video, final paper; demo prep with simulator replay as the backup |

**Biggest risks:**
- SIM7000G TLS to Azure: tried first in H5, and the simulator keeps the cloud moving if it's slow.
- DE9 delivery, which blocks T3 on the car.
- T5 needs 6 real trips, so driving has to start Dec 5 at the latest.
- Deep sleep current for T12.

## Decisions for the team meetup
1. Who does what (this plan is written person-agnostic on purpose).
2. Whose Azure subscription holds the hub (only one free hub per subscription).
3. Where the model trains. Recommend **inside the trip-processing Function** for the prototype, because Azure ML has no free tier (MS2 §2.3). If we do this, note it as a design change in the MS3 paper.
4. Notification channel for theft/low range (phone push vs email) and which service.
5. Dashboard hosting and login method.
6. The EPA city/highway blend formula for trips 1–5.

## Verification (end to end)
- `pio test -e native` passes; `pio run` builds the firmware with zero warnings.
- Simulator drive → rows appear in `telemetry` with no duplicates → the dashboard map moves within 30 s → `park` creates a trip row with MPG → the device or simulator receives `cfg`.
- Dashboard arm → the device receives `cmd` → a simulated engine start produces `theft` → a notification arrives within 60 s.
- Antenna pulled on the real device → messages queue → antenna back → they upload oldest-first with no duplicate rows (T10).
- Each T1–T16 passes against the MS2 pass criteria and is recorded in `docs/tests/`.
