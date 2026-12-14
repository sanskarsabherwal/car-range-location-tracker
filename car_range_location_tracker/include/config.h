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
