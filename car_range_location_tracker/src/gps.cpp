// gps.cpp: gets GPS position and time from the SIM7000G GNSS.

#include <Arduino.h>
#include "modem_mqtt.h"
#include "error_log.h"
#include "gps.h"

// Milliseconds to wait for the modem to power the antenna (our choice)
#define GPS_POWER_TIMEOUT_MS 10000

bool gpsOn() {
    // Antenna power first, then GPS. Same order as LilyGO's Arduino_GPSTest example.
    modem.sendAT("+CGPIO=0,48,1,1");
    if (modem.waitResponse(GPS_POWER_TIMEOUT_MS) != 1) {
        logError("gps", "antenna power failed", ERR_GPS_ANTENNA, "unknown", "");
        return false;
    }
    if (!modem.enableGPS()) {
        logError("gps", "GPS did not turn on", ERR_GPS_ENABLE, "unknown", "");
        return false;
    }
    Serial.println("GPS on");
    return true;
}

bool gpsRead(float* lat, float* lon) {
    return modem.getGPS(lat, lon);
}

String gpsRaw() {
    return modem.getGPSraw();
}
