// messages.cpp: builds and reads the JSON messages from the MS2 design.

#include "messages.h"

#include <stdlib.h>
#include <string.h>
#include "config.h"

bool buildTel(const char* deviceId, const TelData& data, String& out) {
    out = "";
    // Fields as in the MS2 design. 5 decimals of a degree is about 1 m, finer than GPS can tell.
    char position[80] = "";
    if (data.hasFix) {
        snprintf(position, sizeof(position), "\"lat\":%.5f,\"lon\":%.5f,\"fa\":%lu,", data.lat,
                 data.lon, (unsigned long)data.fa);
    }

    // Range comes from fuel level, so both are left out if the car has no fuel PID
    char fuel[40] = "";
    if (data.hasFuel) {
        snprintf(fuel, sizeof(fuel), ",\"fuel\":%.2f,\"rng\":%.1f", data.fuel, data.rng);
    }

    // +1 for the terminating zero
    char buffer[MSG_MAX_BYTES + 1];
    int length = snprintf(buffer, sizeof(buffer),
                          "{\"v\":%d,\"id\":\"%s\",\"t\":\"tel\",\"seq\":%lu,\"ts\":%lu,%s"
                          "\"spd\":%.1f,\"rpm\":%u,\"maf\":%.2f%s}",
                          MSG_VERSION, deviceId, (unsigned long)data.seq,
                          (unsigned long)data.ts, position, data.spd, (unsigned)data.rpm,
                          data.maf, fuel);

    // snprintf returns the length it wanted, so a cut-off message shows up here
    if (length < 0 || length > MSG_MAX_BYTES) {
        return false;
    }
    out = buffer;
    return true;
}

// Builds a message of `type`: the common fields, then `fields` ("" or ",\"name\":value...")
static bool buildEvent(const char* deviceId, const char* type, const EventData& data,
                       const char* fields, String& out) {
    out = "";
    // +1 for the terminating zero
    char buffer[MSG_MAX_BYTES + 1];
    int length = snprintf(buffer, sizeof(buffer),
                          "{\"v\":%d,\"id\":\"%s\",\"t\":\"%s\",\"seq\":%lu,\"ts\":%lu%s}",
                          MSG_VERSION, deviceId, type, (unsigned long)data.seq,
                          (unsigned long)data.ts, fields);
    if (length < 0 || length > MSG_MAX_BYTES) {
        return false;
    }
    out = buffer;
    return true;
}

// Writes the lat, lon and fa fields into `text`, or "" with no fix. Returns the length.
static int positionFields(const EventData& data, char* text, size_t size) {
    text[0] = '\0';
    if (!data.hasFix) {
        return 0;
    }
    return snprintf(text, size, ",\"lat\":%.5f,\"lon\":%.5f,\"fa\":%lu", data.lat, data.lon,
                    (unsigned long)data.fa);
}

bool buildPark(const char* deviceId, const EventData& data, String& out) {
    char fields[100];
    int used = positionFields(data, fields, sizeof(fields));
    if (data.hasFuel) {
        snprintf(fields + used, sizeof(fields) - used, ",\"fuel\":%.2f", data.fuel);
    }
    return buildEvent(deviceId, "park", data, fields, out);
}

bool buildTheft(const char* deviceId, const EventData& data, String& out) {
    // theft has no fix age in the MS2 design
    char fields[100];
    int used = 0;
    if (data.hasFix) {
        used = snprintf(fields, sizeof(fields), ",\"lat\":%.5f,\"lon\":%.5f", data.lat, data.lon);
    }
    snprintf(fields + used, sizeof(fields) - used, ",\"spd\":%.1f,\"rpm\":%u", data.spd,
             (unsigned)data.rpm);
    return buildEvent(deviceId, "theft", data, fields, out);
}

bool buildHb(const char* deviceId, const EventData& data, String& out) {
    char fields[100];
    positionFields(data, fields, sizeof(fields));
    return buildEvent(deviceId, "hb", data, fields, out);
}

bool buildErr(const char* deviceId, uint32_t seq, uint32_t ts, const char* module, int code,
              String& out) {
    out = "";
    // +1 for the terminating zero
    char buffer[MSG_MAX_BYTES + 1];
    int length = snprintf(buffer, sizeof(buffer),
                          "{\"v\":%d,\"id\":\"%s\",\"t\":\"err\",\"seq\":%lu,\"ts\":%lu,"
                          "\"mod\":\"%s\",\"code\":%d}",
                          MSG_VERSION, deviceId, (unsigned long)seq, (unsigned long)ts, module,
                          code);
    if (length < 0 || length > MSG_MAX_BYTES) {
        return false;
    }
    out = buffer;
    return true;
}

// Returns where the value of "key" starts, or nullptr if it's not there. Skips the spaces
// Python's json.dumps puts after ':'.
static const char* findValue(const char* json, const char* key) {
    char quoted[16];
    snprintf(quoted, sizeof(quoted), "\"%s\"", key);
    // The same text can be a value too ("t":"cmd" before "cmd":"arm"), so it's only the key
    // if a ':' follows
    const char* match = strstr(json, quoted);
    while (match != nullptr) {
        const char* at = match + strlen(quoted);
        while (*at == ' ') {
            at++;
        }
        if (*at == ':') {
            at++;
            while (*at == ' ') {
                at++;
            }
            return at;
        }
        match = strstr(match + 1, quoted);
    }
    return nullptr;
}

// Reads the number in "key" into `out`. False if it's missing or not a number.
static bool readNumber(const char* json, const char* key, float& out) {
    const char* at = findValue(json, key);
    if (at == nullptr) {
        return false;
    }
    char* end = nullptr;
    out = strtof(at, &end);
    return end != at;
}

// Copies a payload into `json` with a zero at the end. False if it's over MSG_MAX_BYTES.
static bool copyPayload(const char* payload, unsigned int length, char* json) {
    if (length > MSG_MAX_BYTES) {
        return false;
    }
    memcpy(json, payload, length);
    json[length] = '\0';
    return true;
}

// True if the string value of "key" is exactly `expected`
static bool stringIs(const char* json, const char* key, const char* expected) {
    const char* at = findValue(json, key);
    if (at == nullptr || *at != '"') {
        return false;
    }
    size_t length = strlen(expected);
    return strncmp(at + 1, expected, length) == 0 && at[1 + length] == '"';
}

CfgResult parseCfg(const char* payload, unsigned int length, CfgData& out) {
    // +1 for the terminating zero; messages are at most MSG_MAX_BYTES (E13)
    char json[MSG_MAX_BYTES + 1];
    if (!copyPayload(payload, length, json)) {
        return CFG_INVALID;
    }
    if (!stringIs(json, "t", "cfg")) {
        return CFG_NOT_CFG;
    }
    float version = 0;
    CfgData cfg;
    if (!readNumber(json, "v", version) || (int)version != MSG_VERSION ||
        !readNumber(json, "mpg", cfg.mpg) || !readNumber(json, "tank", cfg.tank)) {
        return CFG_INVALID;
    }
    if (cfg.mpg < CFG_MPG_MIN || cfg.mpg > CFG_MPG_MAX || cfg.tank < CFG_TANK_MIN_GAL ||
        cfg.tank > CFG_TANK_MAX_GAL) {
        return CFG_INVALID;
    }
    out = cfg;
    return CFG_OK;
}

CmdResult parseCmd(const char* payload, unsigned int length, CmdData& out) {
    // +1 for the terminating zero
    char json[MSG_MAX_BYTES + 1];
    if (!copyPayload(payload, length, json)) {
        return CMD_INVALID;
    }
    if (!stringIs(json, "t", "cmd")) {
        return CMD_NOT_CMD;
    }
    float version = 0;
    if (!readNumber(json, "v", version) || (int)version != MSG_VERSION) {
        return CMD_INVALID;
    }
    // Command names from the MS2 design and COMMANDS in device_messages.py
    CmdData cmd = {CMD_ARM, 0};
    if (stringIs(json, "cmd", "arm")) {
        cmd.type = CMD_ARM;
    } else if (stringIs(json, "cmd", "disarm")) {
        cmd.type = CMD_DISARM;
    } else if (stringIs(json, "cmd", "thr")) {
        float val = 0;
        if (!readNumber(json, "val", val) || val < CMD_THR_MIN_MI || val > CMD_THR_MAX_MI) {
            return CMD_INVALID;
        }
        cmd.type = CMD_THRESHOLD;
        cmd.val = (int)val;
    } else {
        return CMD_INVALID;
    }
    out = cmd;
    return CMD_OK;
}
