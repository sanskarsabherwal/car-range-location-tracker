# Smart OBD-II Range and Tracking System for Older Cars

**Team Ghost Riders**, CSCE 438, University of Nebraska–Lincoln
Evan Sipple, Sanskar Sabherwal, Elliot Suh

This is a device that plugs into an older car's OBD-II port and adds features that newer cars have:
- a miles-to-empty estimate,
- trip history,
- remote tracking,
- theft and low-range alerts.

It reads the car's data over CAN and its own GPS position, then sends both over LTE-M to Microsoft
Azure. In the cloud, a model learns the driver's real fuel economy, and the owner sees everything on
a web dashboard. The test vehicle is a 2008 Honda Fit.

This README covers the project as of December 16, 2026 (Milestone 4). The design, test plan and full
results are in the final paper.

## Contents

1. [System overview](#1-system-overview)
2. [Status](#2-status)
3. [Results](#3-results)
4. [Changes since Milestone 3](#4-changes-since-milestone-3)
5. [Known issues](#5-known-issues)
6. [Repository layout](#6-repository-layout)
7. [Building and running](#7-building-and-running)
8. [References](#8-references)

## 1. System overview

```
Car OBD-II port (12 V, CAN 500 kbit/s, 29-bit IDs)
     |
OBD-II to DE9 cable -> DE9 breakout -> Adafruit CAN Pal + SparkFun BabyBuck (5 V)
     |
LilyGO T-SIM7000G (ESP32 + SIM7000G LTE-M modem with GPS)
     |  MQTT over TLS (the ESP32 does TLS), 1GLOBAL SIM on LTE-M
Azure IoT Hub -> Azure Functions -> Azure SQL -> range model
     |                                   |
     +-- cfg / cmd back to the device    +-- dashboard (Function App, Microsoft sign-in) + ntfy phone alerts
```

| Layer | What it does |
|---|---|
| Firmware | Reads speed, RPM, fuel level and air flow every second, and computes range. Sends `tel` every 10 s while the engine runs, plus `park`, `theft`, `hb` and `err`. Every message goes through a flash queue first. |
| Cloud | Checks and stores messages, splits them into trips, computes MPG and refits the range model after each trip. Sends `cfg` (predicted MPG, tank size) and `cmd` (arm, disarm, low-range threshold) back to the device, and sends theft and low-range phone alerts. |
| Dashboard | Live map, last parked spot, trips, alerts, device health, arm/disarm and settings. Behind Microsoft sign-in. Only the owner can arm the device or change its settings, but anyone signed in who has the device ID can view it, so everyone who drives the car can see where it is. |

## 2. Status

| Part | Requirement | Status |
|---|---|---|
| OBD-II over CAN (speed, RPM, fuel level) | E3 | Works in the Fit |
| Air flow | E3 | The Fit has no MAF sensor, so air flow is estimated from MAP and intake temperature |
| GPS position and clock | E1, E16 | Works |
| LTE-M + MQTT/TLS to IoT Hub | E1 | Works on the bench and in the car |
| Range on the device, from `cfg` | E5 | Works; `cfg` is saved in flash |
| Screen | E6 | Not used in this version. The screen stayed white in testing |
| Theft alert | E7 | Works in the car: armed with the engine running, the phone got the ntfy alert (Dec 16). Time from engine start not measured |
| Low-range alert and threshold `cmd` | E8 | Threshold from the dashboard works end to end. Phone alert while driving and at trip end written; not yet tested in the car |
| Commands only from IoT Hub | E9 | Arm, disarm and threshold reach the device from the dashboard |
| Flash queue, oldest first | E10 | Works |
| Device ID = MAC | E11 | Works |
| Parked sleep and heartbeat | E12 | Deep sleep written: the modem is powered off, and the board wakes every 15 min for `hb` or on CAN traffic. Parked current not measured |
| 25 MB monthly data cap | E13 | Written (counts 500 bytes per message and 6 KB per login); the stop has not been tested |
| Task watchdog, modem watchdog, reset reason | E14 | Works |
| Error log uploaded as `err` | E15 | Works |
| Cloud ingest, trips, range model, alerts | E4, E5, E7, E8 | Deployed |
| Dashboard with sign-in | E1, E2, E9 | Deployed |

## 3. Results

All the results below are from our own bench runs, the first in-car test on December 15, 2026, and a real drive in the Fit on December 16. In the car the board ran on a USB power bank, because the BabyBuck got no power from the DE9 breakout.

| What we checked | Result |
|---|---|
| CAN in the Fit | It answers only 29-bit OBD requests (`0x18DB33F1`) at 500 kbit/s. Idle RPM read as 751 to 853 |
| Fuel level PID 0x2F | Supported. First `tel` from the car: 92.94% fuel, 299.1 mi range |
| `tel` from the car to Azure | Received with a GPS fix. On the Dec 16 drive it arrived about every 10 s and the car moved on the dashboard map |
| Trips from real drives | Two trips stored on Dec 16: 1.38 mi at 13.4 MPG and 0.95 mi at 14.5 MPG |
| Theft alert | Armed from the dashboard with the engine running: the cloud sent the ntfy alert in the same second it got the theft message, and the phone received it |
| `cfg` from the cloud | Device applied 33 MPG / 10.8 gal and kept it after a reset |
| `cmd` from the dashboard | Arm, disarm and an 80 mi threshold reached the device and were saved |
| Reconnect after Azure drops the device | Device disabled in IoT Hub; it reconnected 10 s after being re-enabled, with no watchdog reset |
| Modem watchdog during a long drop | No false modem restart in a 2.5 min outage. Reconnected 17 s after the device was re-enabled |
| Error upload | Codes 3, 21 and 53 reached IoT Hub with UTC times |
| Range model (made-up driver) | MPG error was 8.1% with the EPA blend and 3.3% with the model. This is not yet evidence from real trips |

## 4. Changes since Milestone 3

- **CAN wiring.** On our DE9 breakout, labels 1 and 5 are swapped compared with the cable's pin table, so the wiring now follows the breakout.
- **CAN IDs.** The Fit uses 29-bit OBD IDs, not 11-bit, so the firmware now sends 29-bit requests.
- **Air flow.** The Fit has a MAP sensor instead of MAF, so air flow is now estimated from MAP.
- **New firmware.** Added GPS, `park`, `theft`, `hb` and `err` messages, `cfg` and `cmd` handling, task and modem watchdogs, and a 30 s login retry while the device is disconnected.
- **Cloud.** Finished ingest, trips, the range model refit, phone alerts through ntfy, and the dashboard API.
- **Dashboard hosting.** The dashboard is served from the Function App behind App Service sign-in, because the subscription's policy blocks Static Web Apps in every region it runs in. The Streamlit pre-demo page was dropped.
- **Shared viewing.** A car can have more than one driver, so anyone signed in can open a device by its ID and see its map, trips and last known location. Only the owner can arm it or change settings.
- **Trip details.** Clicking a trip on the dashboard shows its route on the map, its top speed and the fuel level at the start and end.
- **Model training.** The model trains inside the trips Function instead of Azure ML, because Azure ML has no free tier.
- **Screen dropped.** The ILI9341 screen stayed white and never answered over SPI, so it is not used. Range, fuel and alerts are on the dashboard and phone alerts instead.
- **Low-range alert while driving.** The cloud now also sends a phone alert as soon as range drops below the threshold during a drive, not only at the end of the trip.
- **Deep sleep (E12).** When parked, the modem is powered off and the ESP32 deep sleeps. It wakes every 15 min for `hb`, or when CAN traffic starts.
- **Data cap (E13).** Non-critical `tel` uploads stop once the monthly count reaches 25 MB.
- **More error codes (E15).** Added codes for no CAN reply while moving (5), no GPS fix for 10 min (12) and a failed data-use save (42).

## 5. Known issues

- **Parked current not measured.** Deep sleep is written, but the 10 mA average (E12) has not been measured.
- **Messages can still be lost.** Messages are published at MQTT QoS 0. If the link dies right after a publish looks successful, that message is lost.
- **Data use is estimated.** The 25 MB cap counts a fixed 500 bytes per message and 6 KB per login, not the modem's real byte count.
- **SAS token renewal.** The device's token expires and has to be replaced by hand.
- **Slow arming when parked.** A sleeping device only checks for commands when it wakes, so arming can take up to 15 min to reach it.
- **GPS delays.** GPS and LTE share the modem's radio, so fixes can be slow while the modem is sending.
- **Estimated fuel use.** Air flow is estimated from MAP with an assumed volumetric efficiency of 0.85. It has not been checked against pump fill-ups.
- **No 12 V at the DE9 breakout.** The BabyBuck got no power from breakout labels 9 or 6 in the car, so the board ran on a USB power bank. The cause is not found yet. Next step: measure every breakout label against ground with the ignition on.
- **Screen not working.** The screen stayed white and never answered over SPI, even after moving its CS pin and slowing the SPI clock. It is not used in this version.

## 6. Repository layout

| Folder | Contents |
|---|---|
| `car_range_location_tracker/` | ESP32 firmware (PlatformIO), with host tests in `test/host/` |
| `cloud/functions/` | Azure Functions: ingest, trips, alerts, dashboard API ([README](cloud/functions/README.md)) |
| `cloud/sql/` | Database schema, vehicle seed data, migration |
| `cloud/ml/` | Made-up drive, replay script, model tests, accuracy notebook ([README](cloud/ml/README.md)) |
| `dashboard/` | Web dashboard and local live feed ([README](dashboard/README.md)) |
| `simulator/` | Laptop stand-in for the board |
| `docs/` | Milestone 2 design document and block diagram |

## 7. Building and running

Credentials are never committed.

**Firmware.**
1. Copy `car_range_location_tracker/include/secrets.example.h` to `secrets.h` and fill in the device's
   SAS token and key.
2. Then, from `car_range_location_tracker/`:

```
pio run -t upload
pio device monitor
```

**Watch messages arrive in Azure:**

```
az iot hub monitor-events -n <hub name> -d <device id>
```

**Simulator:**
1. Create `simulator/.env`.
2. Then, from the repo folder:

```
pip install -r simulator/requirements.txt
python simulator/simulator.py
```

**Tests:** these cover the cloud, the model and the firmware's message and state code on the laptop.

```
pip install -r cloud/ml/requirements.txt -r cloud/functions/requirements.txt
pytest
pytest car_range_location_tracker/test/host
```

**Cloud and dashboard:** setup and deployment steps are in [cloud/functions/README.md](cloud/functions/README.md)
and [dashboard/README.md](dashboard/README.md).

## 8. References

1. SIMCom, SIM7000 Series AT Command Manual
2. LilyGO, [LilyGO-T-SIM7000G](https://github.com/Xinyuan-LilyGO/LilyGO-T-SIM7000G), examples and
   schematic
3. Microsoft, [Communicate with an IoT hub using the MQTT protocol](https://learn.microsoft.com/en-us/azure/iot/iot-mqtt-connect-to-iot-hub)
4. Microsoft, [IoT Hub TLS support](https://learn.microsoft.com/en-us/azure/iot-hub/iot-hub-tls-support)
5. Microsoft, [App Service authentication user identities](https://learn.microsoft.com/en-us/azure/app-service/configure-authentication-user-identities)
6. ISO 15765-4 and SAE J1979 OBD-II PIDs, via [Wikipedia: OBD-II PIDs](https://en.wikipedia.org/wiki/OBD-II_PIDs)
7. [TinyGSM](https://github.com/vshymanskyy/TinyGSM) 0.12.0, SSLClient (govorox) 1.4.0, PubSubClient
   2.8, TFT_eSPI 2.5.43
8. U.S. DOE and EPA, [FuelEconomy.gov Web Services](https://www.fueleconomy.gov/feg/ws/)
9. [ntfy](https://ntfy.sh) and [Leaflet](https://leafletjs.com) with OpenStreetMap tiles
