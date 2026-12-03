# Smart OBD-II Range and Tracking System for Older Cars

**Team Ghost Riders**, CSCE 438, University of Nebraska–Lincoln
Evan Sipple, Sanskar Sabherwal, Elliot Suh, Issak Hopp

Our project is a device that plugs into an older car's OBD-II port and gives it features newer cars
have: a miles-to-empty estimate, trip history and remote tracking. It reads the car's data and its
own GPS position and sends them over the cell network to Microsoft Azure. A model predicts how far
the car can go on the fuel left, and a web dashboard shows the owner where the car is.

This report covers the project up to December 3, 2026. The device now sends encrypted messages to
Azure over the cell network, saves messages to flash and resends them after a connection drop, and
logs why a drop happened. GPS, the dashboard and the connection to the car are still to come.

## Contents

1. [Introduction](#1-introduction)
2. [Requirements](#2-requirements)
3. [System design](#3-system-design)
4. [What we have built](#4-what-we-have-built)
5. [Design decisions](#5-design-decisions)
6. [Problems and how we solved them](#6-problems-and-how-we-solved-them)
7. [Results so far](#7-results-so-far)
8. [Current status and known issues](#8-current-status-and-known-issues)
9. [Next steps](#9-next-steps)
10. [Building and running](#10-building-and-running)
11. [References](#11-references)

## 1. Introduction

Many people, including most college students, drive older cars. These cars often have no range
display, no record of trips or fuel economy, and no way to be found if they are moved. Drivers have
to guess how far they can go on the fuel left.

Our solution is one plug-in device with its own cell connection, so it needs neither WiFi nor the
driver's phone. It reads speed, engine speed, fuel level and air flow from the car, adds its GPS
position, and sends them to Azure. It learns the driver's real fuel economy over time, so the range
estimate should improve with use. The result is an ordinary older car that can tell its owner where
it is, how far it can go, and whether someone has moved it.

Our test vehicle is a 2008 Honda Fit, which has no built-in range display.

## 2. Requirements

The customer requirements, from Milestone 2, come from what drivers of older cars are missing. Each
one leads to engineering requirements with measurable targets.

| Customer need | Engineering requirements | Main targets |
|---|---|---|
| C1 Live location | E1, E14, E16 | Position every 10 s, on the dashboard within 30 s |
| C2 Last parked location | E2, E16 | Sent after the engine is off for 60 s |
| C3 Range estimate | E3, E5 | Car data read and range updated every second |
| C4 Trip fuel economy and history | E3, E4, E5, E16 | A record stored for every trip |
| C5 In-car screen | E6 | Digits at least 40 px tall, updated every second |
| C6 Theft alert, no false alarms | E3, E7 | Sent within 10 s, owner notified within 60 s |
| C7 Low range alert | E5, E8 | Default 50 miles, one notification per trip |
| C8 Owner-only access | E9, E15 | Login, and unique credentials per device |
| C9 Cellular, no lost data | E1, E10, E14, E15 | At least 12 hours of driving stored offline |
| C10 Plug-in install | E11 | Under 5 minutes, no tools |
| C11 No battery drain | E12 | 10 mA or less when parked |
| C12 Low cost | E13 | Under $100 in parts, 200 byte messages, 25 MB per month |

## 3. System design

The system has three layers: the device in the car, the cell network, and the cloud.

```
Car OBD-II port
     |  12 V power and CAN bus
5 V regulator and CAN transceiver
     |
LilyGO T-SIM7000G (ESP32 + SIM7000G cell modem with GPS) -> in-car screen
     |  MQTT over TLS, on LTE-M
Azure IoT Hub -> Azure Functions -> SQL database -> range model -> web dashboard
```

### Hardware

The main board is the **LilyGO T-SIM7000G**. It combines an ESP32, an LTE-M modem, GPS and a microSD
slot, which costs less and takes less space than separate parts. A **1GLOBAL IoT SIM** provides pay
as you go cell service. An **OBD-II to DE9 cable** connects to the car without cutting any wires, an
**Adafruit CAN Pal** lets the ESP32 read the car's CAN bus, a **SparkFun BabyBuck** regulator turns
the car's 9 to 16 V into 5 V, and a **2.8 inch touchscreen** will show the driver the range. The
parts purchased through the course cost $94.82.

### Pre-demo system

The car connection is not wired yet, so the pre-demo uses a made-up drive played back by the board.
GPS, the cell connection and Azure are real.

```
made-up drive + real GPS -> board -> cell network -> Azure IoT Hub -> Streamlit dashboard + range model
```

## 4. What we have built

### Approach

We worked from both ends. On one side we brought the board up one layer at a time: the modem, the
SIM, the cell network, the internet connection, encryption, then Azure. On the other side we wrote
a laptop simulator that logs in to Azure the same way the board does, so cloud work did not have to
wait for the hardware. The simulator also proved useful for debugging: when the board could not
connect, the simulator could, which showed the problem was not in Azure.

Pins, modem commands and Azure settings were taken from LilyGO, SIMCom and Microsoft documents. The
modem pins were also checked against the board's schematic. Library versions are fixed so builds
are repeatable. AI tools were used to help write code and documentation.

### Cell connection

The ESP32 controls the modem with AT commands over a serial line, using the TinyGSM library. It turns
the modem on, selects LTE-M, requests AT&T, and opens a data connection through the SIM's access
point (`iot.truphone.com`).

### Secure connection to Azure

The modem carries only a plain TCP connection. The ESP32 does the encryption and MQTT itself:

```
PubSubClient (MQTT) -> SSLClient (TLS) -> TinyGSM (TCP) -> SIM7000G modem
```

The device checks Azure's certificate against the DigiCert Global Root G2 certificate and logs in with
its own SAS token. Data is encrypted before it reaches the modem, and the code never skips the
certificate check.

### Saving data during a drop

Every message is written to a queue in flash before it is sent, so a drop makes data late instead of
lost. The work is split into two FreeRTOS tasks:

```
loop()       every 10 s: make a message and add it to the end of the queue
commsTask    read the oldest message and send it
               sent:   move on to the next one
               failed: wait 2 s, reconnect, try the same one again
```

Because sending has its own task, new messages keep being saved while the board reconnects. Both
tasks use the same file, so a mutex allows only one to use it at a time. Without it, one task could
delete the file just after the other added a message. The queue is a text file with one message per
line, stored with LittleFS, and it survives a restart. Its limit is 1.2 MB. Twelve hours of messages
need 864,000 bytes (4,320 messages of 200 bytes).

### Error log

When joining the network, connecting, sending or saving fails, the device writes an entry to a log in
flash with the time since startup, the module, what failed, a code and the reason. For modem
failures it also saves the signal reading and up to the last 4,096 characters between the ESP32 and
the modem. The reason is named only when that text shows it, and is "unknown" otherwise. Pressing `l`
in the serial monitor prints the log, which starts over past 64 KB.

### Range model

Range is the fuel level times the tank size times the predicted MPG. For the first trips, predicted
MPG is a blend of the car's EPA ratings (27 city and 34 highway for the 2008 Fit with the 5-speed
automatic), weighted by average speed. Once five trips are recorded, a Bayesian ridge regression
model takes over, trained on average speed, idle time and trip length, and refit after every trip.
We chose it because it works with little data and gives an uncertainty with each prediction. The model
code and 14 unit tests are written. It has not yet been used with real trips.

### Database

The SQL schema is written, including tables for vehicles, users, devices, telemetry and parked
locations. The Fit's EPA ratings are included from FuelEconomy.gov. The function that moves messages
from IoT Hub into the database has not been written.

## 5. Design decisions

**The ESP32 does the encryption, not the modem.** Our original plan was to use the modem's built-in
secure MQTT. On our modem's firmware (1529B08) it fails immediately, and LilyGO describes newer
firmware as fixing it. Updating needs soldering and a Windows tool that can erase the modem's radio
calibration if the wrong version is used. Moving encryption to the ESP32 avoids that risk. It uses
more of the ESP32's memory and processing, and keeps TLS from the device to Azure.

**Cell only, no WiFi backup.** The product has to work anywhere with cell coverage (C9), so we spent
the time making the cell connection work.

**Every message goes to flash first.** The alternative was to save only after a send fails. Saving
everything is simpler and survives a restart. The cost is more flash writes, and some messages may be
sent twice after a restart.

**A separate task for sending.** One reconnect attempt took 87 seconds before giving up. In a single
loop that would stop readings for the whole time. Two tasks keep them going, at the cost of a lock and
more memory.

**Log modem traffic only on failure.** Printing everything made the serial monitor unreadable. The
device keeps recent traffic in memory and saves it only when something fails.

**The original TinyGSM library.** We tried a modified copy with a longer wait for send confirmations.
Keeping our own copy of the library caused confusion, and the queue already resends failed messages,
so we went back to the original.

**Streamlit for the pre-demo.** The final dashboard is planned in HTML and JavaScript, backed by the
database. For the pre-demo, a Streamlit page will read straight from IoT Hub and run the range model,
so it does not depend on unfinished cloud parts.

## 6. Problems and how we solved them

### Joining the cell network

At first the modem reported no signal. It was set to NB-IoT, and switching it to LTE-M (Cat-M)
brought the signal back. Registration was then refused until the SIM was activated in the 1GLOBAL
portal. Letting the modem choose a carrier was sometimes denied as well, so the firmware now requests
AT&T. Later, a loose antenna connector caused another loss of signal, which reseating it fixed.

### The modem's secure MQTT

With encryption on, the modem refused to connect with "operation not allowed". With encryption off, it
connected to a public test server, so the SIM, network and MQTT all worked and only the modem's
secure MQTT was at fault. We moved encryption to the ESP32.

### Staying connected to Azure

The first working version dropped after about eight messages with a timeout. We raised the MQTT
keepalive from the 15 second default to 60 seconds and the message buffer from 256 to 512 bytes, which
the long login token needed. Other drops continued.

Some messages reported as failed had in fact reached Azure, while others never arrived. Messages 16
and 17 of one run were lost. We needed the data to survive a drop and a record of why drops
happened, so we built the flash queue and the error log.

### Finding the cause of a drop

The next drop was captured in the error log:

1. The connection was open, and the modem accepted the command to send message 22.
2. TinyGSM waited one second for the modem to confirm the data, gave up and closed the connection.
3. The modem then confirmed all 78 bytes, an estimated 10 to 13 seconds after the send.
4. When the board tried to reconnect, the modem answered `ALREADY CONNECT`: the original connection was
   still open.

So our side ended a working connection because it did not wait long enough. A longer wait is the
likely fix and has not been tested. The drop that lost messages 16 and 17 may have had another cause.

### Slow reconnects

In two earlier drops, the first reconnect attempt gave up 87.0 seconds after the failure. That fits
TinyGSM's 75 second connection wait plus shorter waits. Outages that long miss our 30 second
location target, even though the queue protects the data.

### One unexplained startup failure

Once, the board could not find a signal at startup. It joined after the modem was fully restarted, but
the firmware had been changed at the same time, so we cannot say which one helped. The board now keeps
trying to join instead of giving up.

### What we learned

- Record evidence at the moment of failure. The error log showed what earlier guesses had missed.
- Change one thing at a time, or the result cannot be explained.
- Compare the device's output with what Azure received. "Failed" did not always mean lost.
- Design for drops. Recovering matters as much as connecting.

## 7. Results so far

These are informal bench runs from one location with test messages every 10 seconds. They are not the
formal tests in our test plan.

| What we checked | Result |
|---|---|
| Board to Azure over LTE-M with TLS | Works |
| Before the queue: messages per connection | 15, 15, then at least 21 |
| Before the queue: data lost | Messages 16 and 17 (4 to 22 were captured in Azure) |
| Before the queue: recovery | Automatic. First attempt failed after 87.0 s in two drops; a later drop reconnected at once |
| Queue at startup | Messages 1 and 2 were held while joining, then sent in order |
| Queue during a drop | Message 22 failed, 23 was held, then both were sent in order. The board continued to at least 45 |
| Error log | Recorded the cause of that drop |
| SIM data used, last checked | 89 KB of 5 MB |

The results after the queue was added are from the device's output. They still need to be compared with
what Azure received.

## 8. Current status and known issues

| Part | Status |
|---|---|
| Cell connection and secure messages to Azure | Working, with drops |
| Flash queue and error log | Working on the bench |
| Laptop simulator | Sends a message in the real format |
| Range model and database schema | Written |
| GPS, real messages, made-up drive, dashboard | Next |
| Car connection, screen, trips, alerts, login, watchdogs, sleep mode | Not started |

**Known issues**

- The cell connection still drops. One cause is known, and the queue handles it.
- Reconnecting can take more than 87 seconds.
- A message can be lost if the connection dies just after a send looks successful, because the device
  does not wait for Azure to confirm each message.
- Messages can repeat after a restart until real messages carry a sequence number.
- If flash fills up in the middle of a write, part of a message can join the next one.
- The error log does not use UTC times or shared error codes yet, and is not uploaded to Azure.
- Pressing the modem's power key while it is busy can turn it off.
- The device's login token expires and has to be replaced by hand.
- GPS and LTE share the modem's radio, so GPS fixes may be slow while sending.
- Fuel level support and CAN settings are not confirmed on the Fit.
- Waking on CAN activity in sleep mode is not designed.
- Arming can take up to 15 minutes to reach a sleeping device.
- The schema and Milestone 2 disagree on how often heartbeats are sent, and the schema and plan
  disagree on how duplicates are identified.

Two Milestone 2 bugs are closed: the missing DE9 connector, and the missing fuse, since the car already
fuses OBD-II pin 16.

**Changes since Milestone 2:** encryption moved to the ESP32, the flash queue and error log were added
as a two-task design, and the pre-demo uses simulated car data and Streamlit. CAN, the screen, GPS, the
database pipeline, login and watchdogs were planned for this milestone and are not finished, because
getting the modem online took longer than planned. Firmware was pushed directly to main instead of
through the reviewed pull requests our plan calls for.

## 9. Next steps

1. Read the GPS position and time from the modem.
2. Replace the test message with the real telemetry message.
3. Play back a made-up drive on the board.
4. Build the pre-demo dashboard with the range model.
5. Fix the one second wait and shorten reconnects.
6. Connect to the car over CAN, then add the screen, watchdogs and sleep mode.
7. Finish the cloud: message ingest, trips, alerts, login and the final dashboard.
8. Run the formal bench and vehicle tests.

The detailed plan is in [docs/project-plan.md](docs/project-plan.md).

## 10. Building and running

| Folder | Contents |
|---|---|
| `car_range_location_tracker/` | ESP32 firmware (PlatformIO) |
| `simulator/` | Laptop stand-in for the board |
| `cloud/` | Range model, tests and database schema |
| `dashboard/` | Dashboard (empty so far) |
| `docs/` | Project plan |

**Firmware:** create `car_range_location_tracker/include/secrets.h` with the device's credentials, then
from `car_range_location_tracker/`:

```
pio run -t upload
pio device monitor
```

**Watch messages arrive in Azure:**

```
az iot hub monitor-events -n <hub name> -d <device id>
```

**Simulator:** create `simulator/.env`, then from the repo folder:

```
pip install -r simulator/requirements.txt
python simulator/simulator.py
```

**Model tests:**

```
pip install -r cloud/ml/requirements.txt
pytest
```

Credentials are never committed.

## 11. References

1. SIMCom, SIM7000 Series AT Command Manual and MQTT(S) Application Note
2. LilyGO, [LilyGO-T-SIM7000G](https://github.com/Xinyuan-LilyGO/LilyGO-T-SIM7000G), examples and
   schematic T-SIM7000G-200415
3. Microsoft, [IoT Hub TLS support](https://learn.microsoft.com/en-us/azure/iot-hub/iot-hub-tls-support)
4. Microsoft, [Read device-to-cloud messages from the built-in
   endpoint](https://learn.microsoft.com/en-us/azure/iot-hub/iot-hub-devguide-messages-read-builtin)
5. [TinyGSM](https://github.com/vshymanskyy/TinyGSM) 0.12.0, SSLClient (govorox) 1.4.0, PubSubClient
   2.8 and StreamDebugger 1.0.1
6. U.S. DOE and EPA, [FuelEconomy.gov Web Services](https://www.fueleconomy.gov/feg/ws/)
