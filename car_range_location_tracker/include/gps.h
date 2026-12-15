// gps.h: gets GPS position and time from the SIM7000G GNSS.

#pragma once

#include <Arduino.h>

// Turns on GPS and its antenna. commsTask only, after modemPowerOn(). False if refused.
bool gpsOn();

// Reads the position, degrees. commsTask only. False if no fix yet.
bool gpsRead(float* lat, float* lon);

// Returns the raw AT+CGNSINF reply, or "" if none. commsTask only.
String gpsRaw();
