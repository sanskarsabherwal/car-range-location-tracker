// config.h: all timing values and thresholds (loop rates, timeouts, low range default).

#pragma once

// Seconds a task may go without feeding the watchdog before a restart (E14)
#define WATCHDOG_TIMEOUT_S 10

// ms with messages waiting, signal, and no publish before the modem is power cycled (E14)
#define MODEM_WATCHDOG_MS (5UL * 60UL * 1000UL)

// ms the comms task may go without finishing a pass before a restart. Our choice: twice the
// slowest normal pass, a full network rejoin (~10 min, modem_mqtt.cpp)
#define COMMS_HANG_RESTART_MS (20UL * 60UL * 1000UL)

// Range below which the low range icon shows, miles (E8, MS2 default), until a cmd "thr" sets it
#define LOW_RANGE_DEFAULT_MI 50.0f

// ms without an OBD-II answer before the screen shows dashes. Our choice: 3 missed reads.
#define CAR_DATA_STALE_MS 3000UL

// Trip MPG on the screen: fuel burned = MAF / air-fuel ratio / gasoline density.
// TODO(sanskar): confirm both values and cite a source; the Fit may also burn E10, whose
// ratio is lower. Commonly used figures: 14.7 g air per g gasoline (stoichiometric), and
// 0.74 kg/L x 3.785 L/gal = 2801 g/gal.
#define AIR_FUEL_RATIO 14.7f
#define GASOLINE_G_PER_GAL 2801.0f
// Gallons burned before trip MPG is shown, so it doesn't start huge (our choice)
#define TRIP_MPG_MIN_GAL 0.01f
// Longest gap between OBD-II readings, s, counted as driving; longer = car was off (our choice)
#define TRIP_MAX_STEP_S 5.0f

// Faults held in RAM until they can be queued as err (E15). Our choice; extras stay in flash.
#define ERR_UPLOAD_MAX 16
// ms before the same error code is uploaded again, to save data (E13). Our choice.
#define ERR_UPLOAD_GAP_MS 60000UL

// Accepted ranges for cfg values (E5). Our choice: wide enough for any car, narrow enough to
// reject a broken message. MPG, and tank size in gallons.
#define CFG_MPG_MIN 5.0f
#define CFG_MPG_MAX 150.0f
#define CFG_TANK_MIN_GAL 2.0f
#define CFG_TANK_MAX_GAL 60.0f

// Accepted low range thresholds in a cmd "thr", miles. Same as MIN_THRESHOLD_MI and
// MAX_THRESHOLD_MI in cloud/functions/shared/device_messages.py, which sends them.
#define CMD_THR_MIN_MI 5
#define CMD_THR_MAX_MI 500

// Armed and faster than this, mph, means the car is being stolen, even with the engine off (E7)
#define THEFT_MIN_SPEED_MPH 3.0f
// ms the engine must be off before the car counts as parked (E2)
#define PARK_DELAY_MS 60000UL
// ms after engine off to wait for a fresh GPS position before sending the last one (E2)
#define PARK_FIX_WAIT_MS 120000UL
// A GPS position this old, s, or newer counts as fresh. Our choice: 3 GPS reads.
#define PARK_FIX_FRESH_S 30
// ms without an answer from a moving car before it counts as parked anyway. Same as the gap
// that ends a trip in the cloud (TRIP_GAP_S, cloud/functions/shared/trips.py).
#define PARK_NO_DATA_MS (5UL * 60UL * 1000UL)
// ms between heartbeats while parked (E12)
#define HEARTBEAT_PERIOD_MS (15UL * 60UL * 1000UL)
