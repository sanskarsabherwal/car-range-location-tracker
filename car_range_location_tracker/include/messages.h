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

// What park, theft and hb carry (MS2 §9.5)
struct EventData {
    uint32_t seq;   // counter shared by park, theft and hb (E10)
    uint32_t ts;    // UTC Unix seconds (E16)
    bool hasFix;    // false: lat, lon and fa are left out
    double lat;     // degrees
    double lon;     // degrees
    uint32_t fa;    // GPS fix age, s; not in theft
    bool hasFuel;   // park only. false: fuel is left out
    float fuel;     // park only: fuel tank level, %
    float spd;      // theft only: vehicle speed, mph
    uint16_t rpm;   // theft only: engine RPM
};

// Builds a park message (engine off for 60 s, E2). False if over MSG_MAX_BYTES.
bool buildPark(const char* deviceId, const EventData& data, String& out);

// Builds a theft message (started or moved while armed, E7). False if over MSG_MAX_BYTES.
bool buildTheft(const char* deviceId, const EventData& data, String& out);

// Builds an hb message (every 15 min while parked, E12). False if over MSG_MAX_BYTES.
bool buildHb(const char* deviceId, const EventData& data, String& out);

// Builds an err message into out (ts: UTC Unix s). False if over MSG_MAX_BYTES.
bool buildErr(const char* deviceId, uint32_t seq, uint32_t ts, const char* module, int code,
              String& out);

// Settings from the cloud (MS2 §9.5 "cfg"), sent after each trip and after vehicle setup (E5)
struct CfgData {
    float mpg;   // predicted miles per gallon
    float tank;  // fuel tank size, gallons
};

// What parseCfg() found in a cloud message
enum CfgResult {
    CFG_OK,       // a cfg with valid mpg and tank
    CFG_NOT_CFG,  // some other message type (for example cmd)
    CFG_INVALID,  // a cfg with a missing field or a value out of range
};

// Reads mpg and tank from a cloud message (payload is not zero-terminated).
CfgResult parseCfg(const char* payload, unsigned int length, CfgData& out);

// Commands from the owner (MS2 §9.5 "cmd"), sent from the dashboard (E7, E8, E9)
enum CmdType {
    CMD_ARM,        // start theft alerts (E7)
    CMD_DISARM,     // stop theft alerts
    CMD_THRESHOLD,  // "thr": new low range threshold (E8)
};

struct CmdData {
    CmdType type;
    int val;  // threshold, miles; only for CMD_THRESHOLD
};

// What parseCmd() found in a cloud message
enum CmdResult {
    CMD_OK,       // a known command with valid values
    CMD_NOT_CMD,  // some other message type
    CMD_INVALID,  // a cmd with an unknown command or a threshold out of range
};

// Reads a cmd from a cloud message (payload is not zero-terminated).
CmdResult parseCmd(const char* payload, unsigned int length, CmdData& out);
