// gps.h: GPS position from the SIM7000G's built-in GNSS.

#pragma once

#include <Arduino.h>

// Turns on GPS and its antenna. commsTask only, after modemPowerOn(). False if refused.
bool gpsOn();

// Reads the position in degrees. commsTask only. False if there's no fix yet.
bool gpsRead(float* lat, float* lon);

// Returns the raw AT+CGNSINF reply, or "" if none. commsTask only.
String gpsRaw();
