// debug_menu.h: one-letter serial monitor commands for checking the device.

#pragma once

#include <stdint.h>

// What the "s" command prints; main.cpp fills it in
struct DebugStatus {
    bool clockSet;           // clock has real UTC time (E16)
    bool gpsFix;             // GPS has had a fix since startup
    uint32_t gpsFixAgeS;     // seconds since that fix
    bool everSent;           // a message has reached Azure since startup
    uint32_t lastSentAgeS;   // seconds since the last message reached Azure
};

// Fills a DebugStatus when "s" is typed
typedef void (*DebugStatusFiller)(DebugStatus& status);

// Runs the command for a typed key, if any. Call from loop(), since "w" tests that task.
void debugMenuCheck(DebugStatusFiller fillStatus);
