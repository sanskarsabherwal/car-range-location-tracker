// messages.cpp: builds the JSON messages the cloud's ingest Function accepts (MS2 §9.5).

#include "messages.h"

bool buildTel(const char* deviceId, const TelData& data, String& out) {
    out = "";
    // +1 for the terminating zero
    char buffer[MSG_MAX_BYTES + 1];
    int length;

    // Field names, units and decimals as in MS2 §9.5. 5 decimal places of a degree is about
    // 1 m, finer than the GPS can tell.
    if (data.hasFix) {
        length = snprintf(buffer, sizeof(buffer),
                          "{\"v\":%d,\"id\":\"%s\",\"t\":\"tel\",\"seq\":%lu,\"ts\":%lu,"
                          "\"lat\":%.5f,\"lon\":%.5f,\"fa\":%lu,"
                          "\"spd\":%.1f,\"rpm\":%u,\"fuel\":%.2f,\"maf\":%.2f}",
                          MSG_VERSION, deviceId, (unsigned long)data.seq,
                          (unsigned long)data.ts, data.lat, data.lon, (unsigned long)data.fa,
                          data.spd, (unsigned)data.rpm, data.fuel, data.maf);
    } else {
        length = snprintf(buffer, sizeof(buffer),
                          "{\"v\":%d,\"id\":\"%s\",\"t\":\"tel\",\"seq\":%lu,\"ts\":%lu,"
                          "\"spd\":%.1f,\"rpm\":%u,\"fuel\":%.2f,\"maf\":%.2f}",
                          MSG_VERSION, deviceId, (unsigned long)data.seq,
                          (unsigned long)data.ts, data.spd, (unsigned)data.rpm, data.fuel,
                          data.maf);
    }

    // snprintf returns the length it wanted to write, so a cut-off message shows up here
    if (length < 0 || length > MSG_MAX_BYTES) {
        return false;
    }
    out = buffer;
    return true;
}
