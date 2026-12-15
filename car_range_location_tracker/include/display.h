// display.h: the 2.8" ILI9341 screen: range, fuel, trip MPG and alert icon (E6).

#pragma once

// What the screen shows. A value whose "has" flag is false is drawn as dashes.
struct DisplayData {
    bool hasRange;
    float rangeMi;     // miles left (E5)
    bool lowRange;     // true: show the low range icon (E8)
    bool hasFuel;
    float fuelPct;     // fuel tank level, %
    bool hasTripMpg;
    float tripMpg;     // miles per gallon since the trip started
};

// Turns the screen on and draws the labels, dashes for every value, and the device ID, which
// is shown at startup (E11). Call once in setup().
// deviceId: the ESP32 MAC address as 12 hex digits
void displayBegin(const char* deviceId);

// Redraws the values. Call once per second (E6). Works with no cell connection (E5).
void displayUpdate(const DisplayData& data);
