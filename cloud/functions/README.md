# Azure Functions (cloud processing)

| Function | Trigger | What it does |
|---|---|---|
| `ingest` | IoT Hub messages (built-in endpoint, consumer group `$Default`) | Checks each device message against the MS2 message dictionary and stores it in Azure SQL by type |
| `trips` | Timer, every 2 minutes | Turns finished drives into rows in `trips`, refits the range model, saves the predicted MPG, flags low range |

What `ingest` does with each message type:

| `t` | Stored in | Notes |
|---|---|---|
| `tel` | `telemetry` | Driving update, every 10 s (E1) |
| `park` | `parks` | Ends a trip (see `trips` below) |
| `theft` | `alerts` | Only if the device is armed in `devices`; notification still to do (E7) |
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
  more than 5 minutes. The firmware sends no `park` yet, so the gap is how a trip ends today.
  The dashboard uses the same rule, so both show the same trips.
- **Waits until a trip is finished.** The newest trip is finished at a `park`, or once nothing
  has been *received* from the device for 5 minutes (received time, so a board uploading its
  backlog after an outage is not cut off). A trip shows up about 7 minutes after the engine
  turns off, or about 2 minutes after a `park`.
- **Late messages extend the newest trip.** Rows that arrive after an outage and belong to the
  newest stored trip update that row instead of making a second trip (T10). Older trips are final.
- **Stores the trip:** miles from speed × 10 s, gallons from MAF × 10 s ÷ 14.7 ÷ 2799 g/gal, MPG
  (left empty under 0.05 mi), the model features, start and end positions (the park's if there
  is one), and `mpg_pred_at_start`, the prediction in use before the trip.
- **Refits the range model after every trip** (`shared/range_model.py`): EPA blend for the first
  5 trips, BayesianRidge from trip 6. Only trips of at least 1 mile train it and count toward
  the 5. The result goes to `devices.mpg_pred`. Needs the device's vehicle set (EPA ratings).
- **Low range (E8):** if last fuel % × tank × predicted MPG is under the device's threshold,
  adds one `low_range` alert for the trip. Sending the notification is still to do.
- **GPS cross-check:** logs a warning when GPS distance and speed-based distance differ by more
  than 20%.
- Not yet: sending `cfg` to the device (the firmware does not read it yet).

Each device runs in its own transaction; a failure on one is logged and retried next run.

Code: `function_app.py` (triggers), `shared/ingest.py` (checks and SQL, unit-tested),
`shared/trips.py` (trip splitting, sums and SQL, unit-tested), `shared/trip_job.py` (one
device's pass, tested against a fake database), `shared/db.py` (connection). The database login uses Microsoft Entra tokens, so no database
password is stored anywhere.

## One-time setup

1. **Database:** run `cloud/sql/schema.sql` and `cloud/sql/seed_vehicles.sql`, then register the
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
   storage connection string is from the Function App's storage account > Access keys. Never
   commit `local.settings.json`.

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
Add `--no-park` to send no park messages, like the firmware today. About 7 minutes later:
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

1. Function App: Python 3.11, Linux, region **Denmark East** (same as the SQL server), resource
   group `CSCE438`.
2. Function App > Settings > Identity: turn on the **system-assigned** managed identity.
3. In the database's Query editor (as the Entra admin), let that identity read and write:
   ```sql
   CREATE USER [<function-app-name>] FROM EXTERNAL PROVIDER;
   ALTER ROLE db_datareader ADD MEMBER [<function-app-name>];
   ALTER ROLE db_datawriter ADD MEMBER [<function-app-name>];
   ```
4. SQL server > Networking: allow Azure services and resources to access this server.
5. Function App > Settings > Environment variables: add `IOTHUB_EVENTS`,
   `IOTHUB_EVENTHUB_NAME`, `SQL_SERVER`, `SQL_DATABASE` (same values as local, no
   `SQL_ODBC_DRIVER`: Azure has driver 18).
6. Publish from `cloud\functions`: `func azure functionapp publish <function-app-name>`.
