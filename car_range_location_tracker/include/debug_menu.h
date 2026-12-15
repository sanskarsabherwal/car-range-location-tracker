// debug_menu.h: one-letter commands typed in the serial monitor to check and test the device.

#pragma once

#include <stdint.h>

// What the "s" command prints; filled by main.cpp, which owns this state
struct DebugStatus {
    bool clockSet;           // ESP32 clock holds real UTC time (E16)
    bool gpsFix;             // GPS has given at least one position since startup
    uint32_t gpsFixAgeS;     // seconds since that position, if gpsFix
    bool everSent;           // at least one message reached Azure since startup
    uint32_t lastSentAgeS;   // seconds since the last message reached Azure, if everSent
};

// Fills a DebugStatus when "s" is typed
typedef void (*DebugStatusFiller)(DebugStatus& status);

// Runs the command for a typed key, if any. Call from loop() (the "w" test needs that task).
void debugMenuCheck(DebugStatusFiller fillStatus);
