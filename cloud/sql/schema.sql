/*
File:        schema.sql
Module:      cloud / sql
Description: Azure SQL tables for the Smart OBD-II Range and Tracking System (MS2 §9.4).
             Run once on an empty database (Azure portal > SQL database > Query editor),
             then run seed_vehicles.sql. Re-running fails on the first CREATE, by design,
             so existing data is never dropped by accident.
Author(s):   Evan Sipple
Created:     2026-11-30
Revision:    0.1, 2026-11-30, first version

Conventions:
- All times are UTC (E16) as DATETIME2(0). The device sends Unix seconds; ingest converts.
- Device messages (telemetry, parks, errors) use the key (device_id, ts, seq) so replays
  after an outage are dropped as duplicates (E10). ts is in the key in case seq restarts
  at 0 after a reboot (TODO(Evan): confirm with Sanskar whether seq survives a reset).
- Heartbeats (hb, every 10-12 h) have no table: ingest only updates the last_* columns on
  devices, so parked heartbeats never grow the database.
- Field names and units follow the MS2 message dictionary (§9.5).
*/

/* Vehicle lookup: tank size and EPA ratings by year/make/model/trim (E5, E11). */
CREATE TABLE dbo.vehicles (
    vehicle_id  INT IDENTITY(1, 1) NOT NULL CONSTRAINT pk_vehicles PRIMARY KEY,
    [year]      SMALLINT       NOT NULL,
    make        NVARCHAR(40)   NOT NULL,
    model       NVARCHAR(40)   NOT NULL,
    [trim]      NVARCHAR(60)   NOT NULL,
    tank_gal    DECIMAL(4, 1)  NOT NULL,  -- fuel tank capacity, US gallons
    epa_city    DECIMAL(4, 1)  NOT NULL,  -- EPA city rating, MPG
    epa_hwy     DECIMAL(4, 1)  NOT NULL,  -- EPA highway rating, MPG
    CONSTRAINT uq_vehicles UNIQUE ([year], make, model, [trim])
);

/* Dashboard accounts (E9). Passwords are never stored: App Service
   authentication handles sign-in and gives a stable ID per user, stored as auth_id
   ("<provider>:<id>"). The
   API adds the row on first sign-in. */
CREATE TABLE dbo.users (
    user_id     INT IDENTITY(1, 1) NOT NULL CONSTRAINT pk_users PRIMARY KEY,
    auth_id     NVARCHAR(128)  NOT NULL CONSTRAINT uq_users_auth UNIQUE,
    email       NVARCHAR(254)  NULL,
    created_at  DATETIME2(0)   NOT NULL CONSTRAINT df_users_created DEFAULT SYSUTCDATETIME()
);

/* One row per device, plus its latest known state (updated by every message, including
   hb). A single user_id column means a device has at most one owner (E9); the link API
   refuses a device whose user_id is already set. */
CREATE TABLE dbo.devices (
    device_id         VARCHAR(32)    NOT NULL CONSTRAINT pk_devices PRIMARY KEY,  -- MAC or sim-0001
    user_id           INT            NULL CONSTRAINT fk_devices_user REFERENCES dbo.users (user_id),
    vehicle_id        INT            NULL
        CONSTRAINT fk_devices_vehicle REFERENCES dbo.vehicles (vehicle_id),
    tank_gal_manual   DECIMAL(4, 1)  NULL,  -- typed in if vehicle not listed (E5)
    armed             BIT            NOT NULL CONSTRAINT df_devices_armed DEFAULT 0,
    low_range_thr_mi  SMALLINT       NOT NULL
        CONSTRAINT df_devices_thr DEFAULT 50,  -- E8 default, miles
    mpg_pred          DECIMAL(5, 2)  NULL,  -- latest MPG sent as cfg.mpg (E5)
    linked_at         DATETIME2(0)   NULL,
    last_seen         DATETIME2(0)   NULL,  -- ts of the newest message of any type
    last_type         VARCHAR(8)     NULL,  -- t of that message (tel, park, theft, hb, err)
    last_lat          DECIMAL(9, 6)  NULL,  -- degrees
    last_lon          DECIMAL(9, 6)  NULL,  -- degrees
    last_fa           INT            NULL,  -- GPS fix age, s (E2)
    -- ntfy topic for phone alerts (E7, E8), chosen in the dashboard. A secret: anyone who
    -- knows it can read the alerts, so it is never logged or sent back to the page.
    -- NULL = alerts off. Added 2026-12-15 (2026-12-15_alerts.sql for older databases).
    ntfy_topic        NVARCHAR(64)   NULL
);

/* Driving updates, one every 10 s while RPM > 0 (E1). Raw buffer for trip processing (E4);
   old rows can be deleted after a few days once trips are computed.
   TODO(Evan): add the cleanup job and pick the retention period. */
CREATE TABLE dbo.telemetry (
    device_id    VARCHAR(32)    NOT NULL
        CONSTRAINT fk_telemetry_device REFERENCES dbo.devices (device_id),
    ts           DATETIME2(0)   NOT NULL,
    seq          INT            NOT NULL,
    lat          DECIMAL(9, 6)  NULL,  -- degrees
    lon          DECIMAL(9, 6)  NULL,  -- degrees
    fa           INT            NULL,  -- GPS fix age, s
    spd          DECIMAL(5, 1)  NULL,  -- vehicle speed, mph, 10 s average (PID 0x0D)
    rpm          SMALLINT       NULL,  -- engine RPM (PID 0x0C)
    fuel         DECIMAL(5, 2)  NULL,  -- fuel tank level, % (PID 0x2F); NULL if unsupported
    maf          DECIMAL(6, 2)  NULL,  -- mass air flow, g/s, 10 s average (PID 0x10)
    rng          DECIMAL(6, 1)  NULL,  -- range shown on the device, miles
    received_at  DATETIME2(0)   NOT NULL CONSTRAINT df_telemetry_recv DEFAULT SYSUTCDATETIME(),
    CONSTRAINT pk_telemetry PRIMARY KEY (device_id, ts, seq)
);

/* Parked messages (E2). A park also ends a trip and starts trip processing. */
CREATE TABLE dbo.parks (
    device_id    VARCHAR(32)    NOT NULL
        CONSTRAINT fk_parks_device REFERENCES dbo.devices (device_id),
    ts           DATETIME2(0)   NOT NULL,
    seq          INT            NOT NULL,
    lat          DECIMAL(9, 6)  NULL,  -- degrees
    lon          DECIMAL(9, 6)  NULL,  -- degrees
    fa           INT            NULL,  -- GPS fix age, s; large when parked indoors (E2)
    fuel         DECIMAL(5, 2)  NULL,  -- fuel tank level, %
    received_at  DATETIME2(0)   NOT NULL CONSTRAINT df_parks_recv DEFAULT SYSUTCDATETIME(),
    CONSTRAINT pk_parks PRIMARY KEY (device_id, ts, seq)
);

/* One row per trip, written by trip processing on park (E4). Also the ML training data
   (E5): avg_speed_mph, idle_s, length_s -> mpg. */
CREATE TABLE dbo.trips (
    trip_id            INT IDENTITY(1, 1) NOT NULL CONSTRAINT pk_trips PRIMARY KEY,
    device_id          VARCHAR(32)    NOT NULL
        CONSTRAINT fk_trips_device REFERENCES dbo.devices (device_id),
    start_ts           DATETIME2(0)   NOT NULL,
    end_ts             DATETIME2(0)   NOT NULL,
    start_lat          DECIMAL(9, 6)  NULL,
    start_lon          DECIMAL(9, 6)  NULL,
    end_lat            DECIMAL(9, 6)  NULL,
    end_lon            DECIMAL(9, 6)  NULL,
    distance_mi        DECIMAL(7, 2)  NOT NULL,  -- miles, from speed x time, checked against GPS
    fuel_gal           DECIMAL(6, 3)  NOT NULL,  -- US gallons, from MAF
    mpg                DECIMAL(5, 2)  NULL,      -- NULL when fuel_gal is 0
    avg_speed_mph      DECIMAL(5, 1)  NOT NULL,  -- model feature
    idle_s             INT            NOT NULL,  -- model feature, s
    length_s           INT            NOT NULL,  -- model feature, s
    -- Prediction in use before this trip, for the "estimate gets closer" check (Success
    -- Criterion 4).
    mpg_pred_at_start  DECIMAL(5, 2)  NULL,
    created_at         DATETIME2(0)   NOT NULL CONSTRAINT df_trips_created DEFAULT SYSUTCDATETIME(),
    CONSTRAINT uq_trips_end UNIQUE (device_id, end_ts)  -- a park processed twice makes one trip
);

/* Theft and low-range alerts and whether the owner was notified (E7, E8). */
CREATE TABLE dbo.alerts (
    alert_id     INT IDENTITY(1, 1) NOT NULL CONSTRAINT pk_alerts PRIMARY KEY,
    device_id    VARCHAR(32)    NOT NULL
        CONSTRAINT fk_alerts_device REFERENCES dbo.devices (device_id),
    trip_id      INT            NULL CONSTRAINT fk_alerts_trip REFERENCES dbo.trips (trip_id),
    alert_type   VARCHAR(16)    NOT NULL
        CONSTRAINT ck_alerts_type CHECK (alert_type IN ('theft', 'low_range')),
    ts           DATETIME2(0)   NOT NULL,
    lat          DECIMAL(9, 6)  NULL,
    lon          DECIMAL(9, 6)  NULL,
    notified_at  DATETIME2(0)   NULL  -- NULL until the notification is sent
);

/* At most one low-range alert per trip (E8). */
CREATE UNIQUE INDEX uq_alerts_low_range_per_trip
    ON dbo.alerts (trip_id, alert_type)
    WHERE trip_id IS NOT NULL;

/* Theft alerts replayed after an outage are not stored twice (E10). */
CREATE UNIQUE INDEX uq_alerts_theft_ts
    ON dbo.alerts (device_id, ts)
    WHERE alert_type = 'theft';

/* Device error log uploads (E15), shown as device health on the dashboard. */
CREATE TABLE dbo.errors (
    device_id    VARCHAR(32)    NOT NULL
        CONSTRAINT fk_errors_device REFERENCES dbo.devices (device_id),
    ts           DATETIME2(0)   NOT NULL,
    seq          INT            NOT NULL,
    module       VARCHAR(16)    NOT NULL,  -- firmware module name (can_obd, gps, modem_mqtt, ...)
    code         SMALLINT       NOT NULL,  -- status code from firmware status.h
    received_at  DATETIME2(0)   NOT NULL CONSTRAINT df_errors_recv DEFAULT SYSUTCDATETIME(),
    CONSTRAINT pk_errors PRIMARY KEY (device_id, ts, seq)
);

/* Fill-ups logged on the dashboard, for cars without PID 0x2F (constraint 3, E5). */
CREATE TABLE dbo.fillups (
    fillup_id  INT IDENTITY(1, 1) NOT NULL CONSTRAINT pk_fillups PRIMARY KEY,
    device_id  VARCHAR(32)    NOT NULL
        CONSTRAINT fk_fillups_device REFERENCES dbo.devices (device_id),
    ts         DATETIME2(0)   NOT NULL,
    gallons    DECIMAL(5, 2)  NOT NULL,  -- US gallons added
    full_tank  BIT            NOT NULL CONSTRAINT df_fillups_full DEFAULT 1
);

/* Dashboard lookups: newest trips and alerts per device. */
CREATE INDEX ix_trips_device_end ON dbo.trips (device_id, end_ts DESC);
CREATE INDEX ix_alerts_device_ts ON dbo.alerts (device_id, ts DESC);
