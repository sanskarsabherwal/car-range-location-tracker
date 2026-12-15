// messages.cpp: builds the JSON messages the cloud's ingest Function accepts (MS2 §9.5).

#include "messages.h"

#include <stdlib.h>
#include <string.h>
#include "config.h"

bool buildTel(const char* deviceId, const TelData& data, String& out) {
    out = "";
    // Field names, units and decimals as in MS2 §9.5. 5 decimal places of a degree is about
    // 1 m, finer than the GPS can tell.
    char position[80] = "";
    if (data.hasFix) {
        snprintf(position, sizeof(position), "\"lat\":%.5f,\"lon\":%.5f,\"fa\":%lu,", data.lat,
                 data.lon, (unsigned long)data.fa);
    }

    // Range comes from fuel level, so both are left out when the car has no fuel PID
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

    // snprintf returns the length it wanted to write, so a cut-off message shows up here
    if (length < 0 || length > MSG_MAX_BYTES) {
        return false;
    }
    out = buffer;
    return true;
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

// Returns where the value of "key" starts in a JSON text, or nullptr if the key is not there.
// Skips the spaces Python's json.dumps puts after ':' so cloud messages from either format work.
static const char* findValue(const char* json, const char* key) {
    char quoted[16];
    snprintf(quoted, sizeof(quoted), "\"%s\"", key);
    const char* at = strstr(json, quoted);
    if (at == nullptr) {
        return nullptr;
    }
    at += strlen(quoted);
    while (*at == ' ') {
        at++;
    }
    if (*at != ':') {
        return nullptr;
    }
    at++;
    while (*at == ' ') {
        at++;
    }
    return at;
}

// Reads the number value of "key" into `out`. Returns false if missing or not a number.
static bool readNumber(const char* json, const char* key, float& out) {
    const char* at = findValue(json, key);
    if (at == nullptr) {
        return false;
    }
    char* end = nullptr;
    out = strtof(at, &end);
    return end != at;
}

CfgResult parseCfg(const char* payload, unsigned int length, CfgData& out) {
    // +1 for the terminating zero; MS2 messages are at most MSG_MAX_BYTES (E13)
    char json[MSG_MAX_BYTES + 1];
    if (length > MSG_MAX_BYTES) {
        return CFG_INVALID;
    }
    memcpy(json, payload, length);
    json[length] = '\0';

    const char* type = findValue(json, "t");
    if (type == nullptr || strncmp(type, "\"cfg\"", 5) != 0) {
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
