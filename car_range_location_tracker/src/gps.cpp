// gps.cpp: gets GPS position and time from the SIM7000G GNSS.

#include <Arduino.h>
#include "modem_mqtt.h"
#include "error_log.h"
#include "gps.h"

// Milliseconds to wait for the modem to power the antenna (our choice)
#define GPS_POWER_TIMEOUT_MS 10000

// XTRA = satellite orbits downloaded over LTE, so GPS need not read them from a weak signal.
// Server, file and save path: SIM7000 GNSS Application Note V1.03 section 4.8. Valid for 3 days.
#define XTRA_URL "http://xtrapath1.izatcloud.net/xtra3grc.bin"
#define XTRA_FILE "/customer/xtra3grc.bin"
// Milliseconds to wait for the data connection, download, copy and load (our choice)
#define XTRA_CONNECT_TIMEOUT_MS 15000
#define XTRA_DOWNLOAD_TIMEOUT_MS 60000
#define XTRA_COPY_TIMEOUT_MS 10000
#define XTRA_LOAD_TIMEOUT_MS 30000
// HTTP status for a successful download
#define XTRA_HTTP_OK 200
// Longest number line to read after a reply, milliseconds (our choice)
#define XTRA_LINE_TIMEOUT_MS 1000

bool gpsOn() {
    // Antenna power first, then GPS. Same order as LilyGO's Arduino_GPSTest example.
    modem.sendAT("+CGPIO=0,48,1,1");
    if (modem.waitResponse(GPS_POWER_TIMEOUT_MS) != 1) {
        logError("gps", "antenna power failed", 0, "unknown", "");
        return false;
    }
    if (!modem.enableGPS()) {
        logError("gps", "GPS did not turn on", 0, "unknown", "");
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

// Waits for `reply` and returns the number after it, or -1 if it did not come in time.
static int waitForNumber(uint32_t timeoutMs, const char* reply) {
    if (modem.waitResponse(timeoutMs, reply) != 1) {
        return -1;
    }
    modem.stream.setTimeout(XTRA_LINE_TIMEOUT_MS);
    return modem.stream.readStringUntil('\n').toInt();
}

bool gpsLoadXtra(const char* apn) {
    Serial.println("Downloading GPS orbit file...");
    modem.sendAT("+CNACT=1,\"", apn, "\"");
    if (modem.waitResponse(XTRA_CONNECT_TIMEOUT_MS, "+APP PDP: ACTIVE") != 1) {
        // It may already be open from before a restart, so try the download anyway
        Serial.println("XTRA: no reply from CNACT, trying the download anyway");
    }

    modem.sendAT("+HTTPTOFS=\"" XTRA_URL "\",\"" XTRA_FILE "\"");
    int http = waitForNumber(XTRA_DOWNLOAD_TIMEOUT_MS, "+HTTPTOFS:");
    if (http != XTRA_HTTP_OK) {
        logError("gps", "XTRA download failed", http, "unknown", "");
        return false;
    }

    modem.sendAT("+CGNSCPY");
    int copied = waitForNumber(XTRA_COPY_TIMEOUT_MS, "+CGNSCPY:");
    if (copied != 0) {
        logError("gps", "XTRA copy failed", copied, "unknown", "");
        return false;
    }
    // The OK that follows +CGNSCPY
    modem.waitResponse();

    modem.sendAT("+CGNSXTRA=1");
    if (modem.waitResponse() != 1) {
        logError("gps", "XTRA did not turn on", 0, "unknown", "");
        return false;
    }

    // Restarts the search so GPS uses the new file
    modem.sendAT("+CGNSCOLD");
    int loaded = waitForNumber(XTRA_LOAD_TIMEOUT_MS, "+CGNSXTRA:");
    if (loaded != 0) {
        logError("gps", "XTRA file not used", loaded, "unknown", "");
        return false;
    }
    Serial.println("XTRA loaded, GPS search restarted");
    return true;
}
