# Azure Functions (cloud processing)

| Function | Trigger | What it does |
|---|---|---|
| `ingest` | IoT Hub messages (built-in endpoint, consumer group `$Default`) | Checks each device message against the MS2 message dictionary and stores it in Azure SQL by type |

What `ingest` does with each message type:

| `t` | Stored in | Notes |
|---|---|---|
| `tel` | `telemetry` | Driving update, every 10 s (E1) |
| `park` | `parks` | Trip processing on park is still to do (E4) |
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

Code: `function_app.py` (trigger), `shared/ingest.py` (checks and SQL, unit-tested),
`shared/db.py` (connection). The database login uses Microsoft Entra tokens, so no database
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
