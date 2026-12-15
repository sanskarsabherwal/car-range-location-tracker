// display.h: the 2.8" screen showing range, fuel, trip MPG and the alert icon (E6).

#pragma once

// What the screen shows; anything with its "has" flag false is drawn as dashes
struct DisplayData {
    bool hasRange;
    float rangeMi;     // miles left (E5)
    bool lowRange;     // show the low range icon (E8)
    bool hasFuel;
    float fuelPct;     // fuel level, %
    bool hasTripMpg;
    float tripMpg;     // MPG since the trip started
};

// Draws the layout and the device ID (E11). Call once in setup().
void displayBegin(const char* deviceId);

// Redraws the values. Call once a second (E6).
void displayUpdate(const DisplayData& data);
