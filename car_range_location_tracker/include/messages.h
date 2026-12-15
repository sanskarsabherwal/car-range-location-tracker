// messages.h: builds and reads the JSON messages from the MS2 design (tel, park, theft, hb,
// err, cmd, cfg).

#pragma once

#include <Arduino.h>

// Message format version; the cloud drops anything else
#define MSG_VERSION 1

// Largest message, bytes (E13)
#define MSG_MAX_BYTES 200

// 2026-01-01 in Unix seconds. Anything earlier means the clock isn't set yet (E16).
#define MIN_VALID_UTC 1767225600UL

// One driving update, sent every 10 s while the engine runs (E1)
struct TelData {
    uint32_t seq;   // counter the cloud uses to drop repeats (E10)
    uint32_t ts;    // UTC Unix seconds (E16)
    bool hasFix;    // false leaves out lat, lon and fa
    double lat;     // degrees
    double lon;     // degrees
    uint32_t fa;    // GPS fix age, s
    float spd;      // speed, mph, 10 s average
    uint16_t rpm;   // engine RPM
    bool hasFuel;   // false leaves out fuel and rng
    float fuel;     // fuel level, %
    float maf;      // air flow, g/s, 10 s average
    float rng;      // range, miles (E5)
};

// Builds a tel message. False if it's over MSG_MAX_BYTES.
bool buildTel(const char* deviceId, const TelData& data, String& out);

// Fields for park, theft and hb
struct EventData {
    uint32_t seq;   // counter shared by park, theft and hb (E10)
    uint32_t ts;    // UTC Unix seconds (E16)
    bool hasFix;    // false leaves out lat, lon and fa
    double lat;     // degrees
    double lon;     // degrees
    uint32_t fa;    // GPS fix age, s (not in theft)
    bool hasFuel;   // park only; false leaves out fuel
    float fuel;     // park only: fuel level, %
    float spd;      // theft only: speed, mph
    uint16_t rpm;   // theft only: engine RPM
};

// Builds a park message (engine off for 60 s, E2). False if it's over MSG_MAX_BYTES.
bool buildPark(const char* deviceId, const EventData& data, String& out);

// Builds a theft message (started or moved while armed, E7). False if it's over MSG_MAX_BYTES.
bool buildTheft(const char* deviceId, const EventData& data, String& out);

// Builds an hb message (every 15 min while parked, E12). False if it's over MSG_MAX_BYTES.
bool buildHb(const char* deviceId, const EventData& data, String& out);

// Builds an err message (ts in UTC Unix seconds). False if it's over MSG_MAX_BYTES.
bool buildErr(const char* deviceId, uint32_t seq, uint32_t ts, const char* module, int code,
              String& out);

// Settings the cloud sends after each trip and after vehicle setup (E5)
struct CfgData {
    float mpg;   // predicted MPG
    float tank;  // tank size, gallons
};

// What parseCfg() found
enum CfgResult {
    CFG_OK,       // a cfg with valid mpg and tank
    CFG_NOT_CFG,  // some other message type
    CFG_INVALID,  // a cfg with a missing field or a value out of range
};

// Reads mpg and tank from a cloud message (payload isn't zero-terminated)
CfgResult parseCfg(const char* payload, unsigned int length, CfgData& out);

// Commands the owner sends from the dashboard (E7, E8, E9)
enum CmdType {
    CMD_ARM,        // turn theft alerts on (E7)
    CMD_DISARM,     // turn theft alerts off
    CMD_THRESHOLD,  // "thr": new low range threshold (E8)
};

struct CmdData {
    CmdType type;
    int val;  // threshold in miles, only for CMD_THRESHOLD
};

// What parseCmd() found
enum CmdResult {
    CMD_OK,       // a known command with valid values
    CMD_NOT_CMD,  // some other message type
    CMD_INVALID,  // an unknown command or a threshold out of range
};

// Reads a cmd from a cloud message (payload isn't zero-terminated)
CmdResult parseCmd(const char* payload, unsigned int length, CmdData& out);
