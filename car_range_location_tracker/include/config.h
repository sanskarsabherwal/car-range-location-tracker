// config.h: all timing values and thresholds (loop rates, timeouts, low range default).

#pragma once

// Seconds a watched task may go without feeding the task watchdog before the board restarts
// (E14, MS2)
#define WATCHDOG_TIMEOUT_S 10

// Milliseconds with messages waiting and no successful publish, while the modem reports
// signal, before the modem is power cycled (E14, MS2)
#define MODEM_WATCHDOG_MS (5UL * 60UL * 1000UL)

// Milliseconds the comms task may go without finishing a pass before the board restarts.
// Our choice: longer than the slowest normal pass, a full network rejoin (two 120 s
// registration waits around a modem restart, then data connection tries, about 10 min;
// modem_mqtt.cpp)
#define COMMS_HANG_RESTART_MS (20UL * 60UL * 1000UL)

// Range below which the screen shows the low range icon, miles (E8, MS2 default).
// TODO(sanskar): use the threshold from the latest cmd message (E8, E9).
#define LOW_RANGE_DEFAULT_MI 50.0f

// Milliseconds without an OBD-II answer before the screen shows dashes instead of car data.
// Our choice: three missed 1 s reads.
#define CAR_DATA_STALE_MS 3000UL

// Trip MPG on the screen: fuel burned = MAF / air-fuel ratio / gasoline density.
// TODO(sanskar): confirm both values and cite a source; the Fit may also burn E10, whose
// ratio is lower. Commonly used figures: 14.7 g air per g gasoline (stoichiometric), and
// 0.74 kg/L x 3.785 L/gal = 2801 g/gal.
#define AIR_FUEL_RATIO 14.7f
#define GASOLINE_G_PER_GAL 2801.0f
// Trip MPG is shown only after this much fuel, gallons, so the first seconds do not show a
// huge number (our choice)
#define TRIP_MPG_MIN_GAL 0.01f
// Longest gap between two OBD-II readings, s, that still counts as driving; a longer gap
// (car was off) is skipped (our choice)
#define TRIP_MAX_STEP_S 5.0f
