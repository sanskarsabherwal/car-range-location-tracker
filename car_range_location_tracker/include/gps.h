// gps.h: gets GPS position and time from the SIM7000G GNSS.

#pragma once

#include <Arduino.h>

// Powers the GPS antenna and turns GPS on. Returns false if the modem refused.
// Call only from commsTask, after modemPowerOn().
bool gpsOn();

// Reads the position in degrees. Returns false if there is no fix yet.
// Call only from commsTask.
bool gpsRead(float* lat, float* lon);

// Returns the modem's full GPS reply (AT+CGNSINF), or "" if it did not answer.
// Call only from commsTask.
String gpsRaw();
