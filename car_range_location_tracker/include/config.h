// config.h: timing values and thresholds used across the firmware.

#pragma once

// Seconds a task can go without feeding the watchdog before the board restarts (E14)
#define WATCHDOG_TIMEOUT_S 10

// ms with messages waiting and signal but no publish before the modem is power cycled (E14)
#define MODEM_WATCHDOG_MS (5UL * 60UL * 1000UL)

// ms the comms task can get stuck before the board restarts. Twice a full network rejoin.
#define COMMS_HANG_RESTART_MS (20UL * 60UL * 1000UL)

// Low range icon shows below this many miles until a "thr" command changes it (E8)
#define LOW_RANGE_DEFAULT_MI 50.0f

// ms without an OBD-II answer before the screen shows dashes (3 missed reads)
#define CAR_DATA_STALE_MS 3000UL

// Fuel burned = MAF / air-fuel ratio / gas density. 14.7 is stoichiometric (14.1 on E10, so up
// to 4% high); 6.17 lb/gal = 2799 g/gal, about 0.74 kg/L (Engineering ToolBox). Same as cloud.
#define AIR_FUEL_RATIO 14.7f
#define GASOLINE_G_PER_GAL 2799.0f
// Gallons burned before trip MPG shows, so it doesn't start out huge
#define TRIP_MPG_MIN_GAL 0.01f
// Longest gap between readings, s, still counted as driving; longer means the car was off
#define TRIP_MAX_STEP_S 5.0f

// Faults kept in RAM until they can be sent as err (E15); extras stay in the flash log
#define ERR_UPLOAD_MAX 16
// ms before the same error code is sent again, to save data (E13)
#define ERR_UPLOAD_GAP_MS 60000UL

// Accepted cfg values (E5): wide enough for any car, narrow enough to catch a bad message
#define CFG_MPG_MIN 5.0f
#define CFG_MPG_MAX 150.0f
#define CFG_TANK_MIN_GAL 2.0f
#define CFG_TANK_MAX_GAL 60.0f

// Accepted "thr" values, miles. Matches the limits in cloud/functions/shared/device_messages.py.
#define CMD_THR_MIN_MI 5
#define CMD_THR_MAX_MI 500

// Armed and faster than this, mph, counts as theft even with the engine off (E7)
#define THEFT_MIN_SPEED_MPH 3.0f
// ms the engine must be off before the car counts as parked (E2)
#define PARK_DELAY_MS 60000UL
// ms after engine off to wait for a fresh GPS fix before sending the last one (E2)
#define PARK_FIX_WAIT_MS 120000UL
// A GPS fix this many seconds old or newer counts as fresh (3 GPS reads)
#define PARK_FIX_FRESH_S 30
// ms of silence from a moving car before it counts as parked anyway. Same as the cloud's
// trip gap (TRIP_GAP_S in trips.py).
#define PARK_NO_DATA_MS (5UL * 60UL * 1000UL)
// ms between heartbeats while parked (E12)
#define HEARTBEAT_PERIOD_MS (15UL * 60UL * 1000UL)

// Deep sleep while parked (E12). The board only sleeps once the car has answered over CAN, so
// it stays awake on the bench.
// ms awake after any start before sleeping. Gives the engine time to start after a CAN wake
// from unlocking the door. Same as PARK_DELAY_MS.
#define SLEEP_AWAKE_MIN_MS 60000UL
// ms after the last send to wait for cmd and cfg from IoT Hub before sleeping. Our choice;
// check on the bench that a waiting cmd arrives in this time.
#define SLEEP_LISTEN_MS 10000UL
// ms awake while parked before sleeping even with messages unsent (no signal). They stay in
// flash for the next wake. Same as MODEM_WATCHDOG_MS.
#define SLEEP_AWAKE_MAX_MS (5UL * 60UL * 1000UL)
// ms CAN RX must stay idle before sleeping, or the board would wake right away. Our choice:
// a running car sends many frames per second.
#define SLEEP_CAN_QUIET_MS 500UL

// ms without a GPS fix before it's logged as a fault (E15). Over the 5.6 min cold start
// measured for MS3, so a normal cold start isn't logged.
#define GPS_NO_FIX_LOG_MS (10UL * 60UL * 1000UL)

// Monthly data cap (E13): past this, tel stops; park, theft, hb and err still go out
#define DATA_CAP_BYTES 25000000UL
// Network bytes counted per published message: payload plus MQTT, TCP and TLS overhead. Same
// 500 bytes the paper's data estimate assumes (Section 3.3). An estimate: the modem library
// doesn't report real usage.
#define DATA_BYTES_PER_MESSAGE 500UL
// Network bytes counted per IoT Hub login (TLS handshake), same 6 KB as Section 3.3
#define DATA_BYTES_PER_LOGIN 6000UL
// Bytes counted between saves to flash, so the counter isn't written every 10 s. Up to this
// much can go uncounted after a crash.
#define DATA_SAVE_EVERY_BYTES 50000UL
