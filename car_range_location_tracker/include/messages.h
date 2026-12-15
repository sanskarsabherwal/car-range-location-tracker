// messages.h: the MS2 message formats (tel, park, theft, hb, err, cmd, cfg) and their fields.

#pragma once

#include <Arduino.h>

// Message format version (MS2 §9.5); the cloud drops any other
#define MSG_VERSION 1

// Largest message payload, bytes (E13)
#define MSG_MAX_BYTES 200

// Earliest valid UTC time, Unix s (2026-01-01). Earlier means the clock isn't set (E16).
#define MIN_VALID_UTC 1767225600UL

// One driving update (MS2 §9.5 "tel"), sent every 10 s while RPM > 0 (E1)
struct TelData {
    uint32_t seq;   // message counter; the cloud drops repeats (E10)
    uint32_t ts;    // UTC Unix seconds when the reading was taken (E16)
    bool hasFix;    // false: lat, lon and fa are left out of the message
    double lat;     // degrees
    double lon;     // degrees
    uint32_t fa;    // GPS fix age, s
    float spd;      // vehicle speed, mph, 10 s average (PID 0x0D)
    uint16_t rpm;   // engine RPM (PID 0x0C)
    bool hasFuel;   // false: fuel and rng are left out (car without PID 0x2F)
    float fuel;     // fuel tank level, % (PID 0x2F)
    float maf;      // mass air flow, g/s, 10 s average (PID 0x10)
    float rng;      // estimated range, miles (E5)
};

// Builds a tel message into out. False if over MSG_MAX_BYTES.
bool buildTel(const char* deviceId, const TelData& data, String& out);

// Builds an err message into out (ts: UTC Unix s). False if over MSG_MAX_BYTES.
bool buildErr(const char* deviceId, uint32_t seq, uint32_t ts, const char* module, int code,
              String& out);
