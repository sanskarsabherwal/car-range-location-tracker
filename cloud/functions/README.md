# Azure Functions (cloud processing)

| Function | Trigger | What it does |
|---|---|---|
| `ingest` | IoT Hub messages (built-in endpoint, consumer group `$Default`) | Checks each device message against the MS2 message dictionary and stores it in Azure SQL by type |
| `trips` | Timer, every 30 seconds | Turns finished drives into rows in `trips`, refits the range model, sends the device its predicted MPG, flags low range, sends phone alerts |
| `page` | HTTP, `/` | Serves the dashboard's files (`dashboard/`, copied in by `publish.ps1`) |
| `api_*` | HTTP, `/api/...` | The dashboard API: account, device linking, settings, arm/disarm, live messages, trips, alerts, device health (`api.py`) |

What `ingest` does with each message type:

| `t` | Stored in | Notes |
|---|---|---|
| `tel` | `telemetry` | Driving update, every 10 s (E1) |
| `park` | `parks` | Ends a trip (see `trips` below) |
| `theft` | `alerts` | Only if the device is armed in `devices`; the phone alert goes out in the same run (E7) |
| `err` | `errors` | Device health (E15) |
| `hb` | nothing | Only refreshes the device's latest state |
| every type | `devices.last_*` | Only if newer than what is stored, so replays never move the car back |

- **Duplicates** (E10): every insert skips rows already stored, so replays and retried batches are safe.
- **Device ID** comes from IoT Hub's authenticated connection, not the JSON `id`. A message whose
  `id` names a different device is dropped (impersonation).
- **Unregistered devices** are dropped with a log line. Add the device to `devices` first.
- **Bad messages** (not JSON, wrong version, missing or out-of-range fields, unset clock) are
  logged and dropped. **Database errors** fail the batch, and the host retries it up to 5 times.

What `trips` does on each run, for every device with telemetry newer than its last trip:

- **Splits the `tel` rows into trips.** A trip ends at a `park`, or where no `tel` arrived for
  more than 5 minutes. The firmware sends `park` 60 s
  after the engine stops; the gap covers a `park` that never arrives.
  The dashboard uses the same rule, so both show the same trips.
- **Waits until a trip is finished.** The newest trip is finished at a `park`, or once nothing
  has been *received* from the device for 5 minutes (received time, so a board uploading its
  backlog after an outage is not cut off). A trip shows up about 5.5 minutes after the engine
  turns off, or within 30 seconds of a `park`.
- **Late messages extend the newest trip.** Rows that arrive after an outage and belong to the
  newest stored trip update that row instead of making a second trip (T10). Older trips are final.
- **Stores the trip:** miles from speed × 10 s, gallons from MAF × 10 s ÷ 14.7 ÷ 2799 g/gal, MPG
  (left empty under 0.05 mi), the model features, start and end positions (the park's if there
  is one), and `mpg_pred_at_start`, the prediction in use before the trip.
- **Refits the range model after every trip** (`shared/range_model.py`): EPA blend for the first
  5 trips, BayesianRidge from trip 6. Only trips of at least 1 mile train it and count toward
  the 5. The result goes to `devices.mpg_pred`. Needs the device's vehicle set (EPA ratings).
- **Low range (E8):** if last fuel % × tank × predicted MPG is under the device's threshold,
  adds one `low_range` alert for the trip; the phone alert goes out at the end of the run.
- **GPS cross-check:** logs a warning when GPS distance and speed-based distance differ by more
  than 20%.
- **Sends `cfg`** (MS2 §9.5: `{"v":1,"t":"cfg","ts":…,"mpg":…,"tank":…}`) to the device after
  each refit, so the in-car range uses the new MPG (E5). Needs `IOTHUB_SERVICE`. If the board
  is offline, IoT Hub keeps the message for it. The board saves it to flash.

Each device runs in its own transaction; a failure on one is logged and retried next run.

### Phone alerts (E7, E8)

Alerts go out through [ntfy](https://ntfy.sh): the owner installs the free ntfy app, picks a
topic in the dashboard's Settings (the **New** button makes a random one) and subscribes to it.
The topic is the only secret, so it is long and random, stored in `devices.ntfy_topic`, never
logged and never sent back to the page.

- **Theft** (E7): sent by `ingest` right after storing it, so within seconds of the message.
- **Low range** (E8): sent by `trips` at the end of the run that found it.
- Every alert is sent once: it is marked in `alerts.notified_at` (committed) before sending,
  and unmarked if the send fails, so the next `trips` run retries it. Alerts older than 1 hour
  are not sent (a stale "your car started" is worse than none).
- Devices with no topic store alerts but send nothing; the dashboard still lists them.

### Dashboard API (`api.py`, E9, E11, E15)

This Function App serves the dashboard and its API at one address. **App Service
authentication** (Azure's built-in sign-in, Microsoft accounts) sits in front of both and
passes the signed-in user in `x-ms-client-principal-*` headers, which callers cannot set
themselves ([Microsoft docs](https://learn.microsoft.com/en-us/azure/app-service/configure-authentication-user-identities)).
Every API route checks those headers. Anyone signed in who knows a linked device's ID can view
it (the GET routes), which includes its location. Only the owner can arm it or change settings,
and only the owner is told whether it is armed.

**Without that sign-in in front, anyone could forge the headers.** So the page and the API are
off unless the app setting `DASHBOARD_API` is `on`. Never turn sign-in off while it is on.

(The plan of 2026-12-14 was Azure Static Web Apps. The subscription's policy refuses all five
regions it runs in, so this replaced it on 2026-12-15. It also saves about $9/month.)

| Route | What |
|---|---|
| `GET /api/me` | The user and their devices with settings and latest state |
| `GET /api/vehicles` | Vehicle list for the setup page (E11) |
| `POST /api/devices` `{"device_id"}` | Link a registered device; 409 if it is someone else's (E9) |
| `GET /api/devices/{id}` | One device's latest state, for its owner or a viewer |
| `PUT /api/devices/{id}/settings` | Owner only. Any of `vehicle_id`, `tank_gal_manual` (null clears), `low_range_thr_mi` (5-500), `ntfy_topic` (null or "" turns alerts off). Sends `cfg` on a vehicle or tank change, `cmd thr` on a threshold change |
| `POST /api/devices/{id}/arm` `{"armed": true}` | Owner only. Arms or disarms; sends `cmd arm` / `cmd disarm` (E7) |
| `GET /api/devices/{id}/messages?since=<Unix s>` | `tel`, `park` and `theft` since then (default 6 h, at most 1 day), in the board's own message format, so the dashboard's map reads them like live messages (E1, E2) |
| `GET /api/devices/{id}/trips` | Last 50 trips (E4) |
| `GET /api/devices/{id}/trips/{trip_id}` | One trip's route, top speed and fuel level at each end |
| `GET /api/devices/{id}/alerts` | Last 50 alerts and whether the phone alert went out |
| `GET /api/devices/{id}/health` | Last 50 error uploads, named from the firmware's `status.h` codes (E15) |

Only a device that is already in `devices` can be linked (registering stays a manual step,
see One-time setup), so a typo can't create a device.

Code: `function_app.py` (triggers), `shared/ingest.py` (checks and SQL, unit-tested),
`shared/trips.py` (trip splitting, sums and SQL, unit-tested), `shared/trip_job.py` (one
device's pass, tested against a fake database), `shared/notify.py` and `shared/alert_job.py`
(phone alerts), `shared/device_messages.py` (`cfg` and `cmd` to the device), `api.py` and
`shared/api_logic.py` (dashboard API), `shared/db.py` (connection). The database login uses Microsoft Entra tokens, so no database
password is stored anywhere.

## One-time setup

1. **Database:** run `cloud/sql/schema.sql` and `cloud/sql/seed_vehicles.sql` (a database made
   before 2026-12-15 instead needs only `cloud/sql/2026-12-15_alerts.sql`), then register the
   board (its ID is the MAC it prints at startup):
   ```sql
   INSERT INTO dbo.devices (device_id, vehicle_id)
   SELECT '<BOARD_MAC>', vehicle_id FROM dbo.vehicles
   WHERE [year] = 2008 AND make = N'Honda' AND model = N'Fit' AND [trim] = N'Auto 5-spd';
   ```
2. **Tools** (Windows):
   ```powershell
   winget install Microsoft.Azure.FunctionsCoreTools
   winget install Microsoft.AzureCLI
   ```
3. **Sign in** so the code can get a database token as you: `az login`. Your account must be the
   SQL server's Microsoft Entra admin (or have a database user).
4. **Settings:** copy `local.settings.example.json` to `local.settings.json` (gitignored) and fill
   in the values. The IoT Hub values are under IoT Hub > Hub settings > Built-in endpoints. The
   storage connection string is from the Function App's storage account > Access keys.
   `IOTHUB_SERVICE` is IoT Hub > Security settings > Shared access policies > **service** >
   Primary connection string (the service policy can only send to devices and read feedback,
   not register devices). Its `HostName` must be the hub's **service** host,
   `car-range-tracking-cloud.service.azure-devices.net`; Azure hands out the `.device.` one,
   which refuses `cfg` and `cmd` ("Connection in an unexpected error state" in the logs).
   Never commit `local.settings.json`.

## Run on the laptop

From the repo root, with the project venv:
```powershell
.venv\Scripts\Activate.ps1
pip install -r cloud\functions\requirements.txt
cd cloud\functions
func start
```
Then run the simulator (`python simulator\simulator.py`) and check:
```sql
SELECT TOP 10 * FROM dbo.telemetry ORDER BY ts DESC;
SELECT device_id, last_seen, last_type, last_lat, last_lon FROM dbo.devices;
```
To test `trips` end to end without the car, replay the made-up drive through the hub as the
simulator device (needs `simulator/.env` and `pip install -r simulator/requirements.txt`):
```powershell
python cloud\ml\replay_drive.py --trips 6
```
Add `--no-park` to send no park messages, as when a `park` is lost. About 5.5 minutes later:
```sql
SELECT trip_id, start_ts, end_ts, distance_mi, mpg, mpg_pred_at_start FROM dbo.trips
WHERE device_id = 'sim-0001' ORDER BY end_ts;
SELECT mpg_pred FROM dbo.devices WHERE device_id = 'sim-0001';
```
Each trip should show 8.58 mi and 28.6 MPG, the same as the dashboard's demo drive, and the
log should show the model retrained on the 6th trip.

While `func start` runs, don't watch the hub with `$Default` anywhere else (portal, CLI, a
dashboard reading the hub); readers sharing a consumer group take messages from each other.

## Deploy to Azure

1. Function App `ghost-riders-func`: Python 3.11, Linux **Consumption** plan, region **West US**
   (Denmark East, where the SQL server is, has no Linux Consumption or Flex Consumption),
   resource group `CSCE438`, with Application Insights for the logs.
2. Function App > Settings > Identity: turn on the **system-assigned** managed identity.
3. In the database's Query editor (as the Entra admin), let that identity read and write:
   ```sql
   CREATE USER [<function-app-name>] FROM EXTERNAL PROVIDER;
   ALTER ROLE db_datareader ADD MEMBER [<function-app-name>];
   ALTER ROLE db_datawriter ADD MEMBER [<function-app-name>];
   ```
4. SQL server > Networking: allow Azure services and resources to access this server.
5. Function App > Settings > Environment variables: add `IOTHUB_EVENTS`,
   `IOTHUB_EVENTHUB_NAME`, `IOTHUB_SERVICE`, `SQL_SERVER`, `SQL_DATABASE` (same values as
   local, no `SQL_ODBC_DRIVER`: Azure has driver 18; `NTFY_SERVER` only to use another server).
6. **Sign-in:** Function App > Settings > Authentication > Add identity provider > **Microsoft**.
   Create a new app registration, single tenant (University of Nebraska accounts), **Require
   authentication**, unauthenticated requests: **HTTP 302 redirect**.
7. Only then add two more environment variables: `DASHBOARD_API` = `on` and
   `AzureWebJobsDisableHomepage` = `true` (so `/` shows the dashboard, not Azure's page).
8. Publish, from the repo root. The script copies `dashboard/` in first, so run it after any
   change to the dashboard too:
   ```powershell
   powershell -ExecutionPolicy Bypass -File cloud\functions\publish.ps1
   ```
9. Check that a forged sign-in is refused. This must print 302 or 401, never 200:
   ```powershell
   curl.exe -s -o NUL -w "%{http_code}" -H "X-MS-CLIENT-PRINCIPAL-ID: x" -H "X-MS-CLIENT-PRINCIPAL-IDP: aad" https://ghost-riders-func.azurewebsites.net/api/me
   ```
10. Open https://ghost-riders-func.azurewebsites.net, sign in, enter the board's ID under **Link
    your device**, then turn on phone alerts in **Settings**.
