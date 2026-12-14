// debug_menu.h: one-letter commands typed in the serial monitor to check and test the device.

#pragma once

#include <stdint.h>

// What the "s" command prints. main.cpp fills it, because it owns the clock and GPS state.
struct DebugStatus {
    bool clockSet;           // ESP32 clock holds real UTC time (E16)
    bool gpsFix;             // GPS has given at least one position since startup
    uint32_t gpsFixAgeS;     // seconds since that position, if gpsFix
    bool everSent;           // at least one message reached Azure since startup
    uint32_t lastSentAgeS;   // seconds since the last message reached Azure, if everSent
};

// Fills a DebugStatus. Called only when "s" is typed.
typedef void (*DebugStatusFiller)(DebugStatus& status);

// Reads one typed key, if any, and runs its command. Call once per pass of loop(), from the
// Arduino loop task (the "w" test stops that task feeding the watchdog).
void debugMenuCheck(DebugStatusFiller fillStatus);
