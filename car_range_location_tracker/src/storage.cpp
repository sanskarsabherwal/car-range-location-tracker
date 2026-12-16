// storage.cpp: flash queue for unsent messages (sent oldest first) and saved settings.

#include <LittleFS.h>
#include "storage.h"
#include "error_log.h"

// One message per line
#define QUEUE_PATH "/queue.txt"
// Latest cfg as "mpg tank" (E5)
#define CFG_PATH "/cfg.txt"
// Owner settings from cmd messages as "armed threshold" (E7, E8)
#define OWNER_PATH "/owner.txt"
// Estimated data use this month (E13): "<UTC year x 12 + month> <bytes>"
#define USAGE_PATH "/usage.txt"
// Bytes. 12 h of 200-byte messages every 10 s is 864,000 (E10), leaving room in the
// 1,441,792-byte partition for the error log.
#define QUEUE_MAX_BYTES 1200000

// loop() adds messages while the comms task sends them, so the file is behind a lock
static SemaphoreHandle_t queueLock = nullptr;
static bool queueReady = false;
static bool saveFailureLogged = false;

// Where the oldest unsent message starts. Only kept in RAM, so a restart resends from the top
// and the cloud drops the repeats.
static size_t readOffset = 0;
static size_t waiting = 0;
static size_t peekedBytes = 0;

bool storageBegin() {
    queueLock = xSemaphoreCreateMutex();
    // true = format the partition on first boot
    queueReady = (queueLock != nullptr) && LittleFS.begin(true);
    if (!queueReady) {
        logError("storage", "flash queue failed to start", ERR_STORAGE_MOUNT, "unknown", "");
        return false;
    }
    if (!LittleFS.exists(QUEUE_PATH)) {
        return true;
    }

    int last = '\n';
    File file = LittleFS.open(QUEUE_PATH, FILE_READ);
    uint8_t chunk[256];
    size_t got = 0;
    while ((got = file.read(chunk, sizeof(chunk))) > 0) {
        for (size_t i = 0; i < got; i++) {
            if (chunk[i] == '\n') {
                waiting++;
            }
        }
        last = chunk[got - 1];
    }
    file.close();

    if (last != '\n') {
        // Power was lost mid-write, so end that line before adding more
        File fix = LittleFS.open(QUEUE_PATH, FILE_APPEND);
        fix.print('\n');
        fix.close();
        waiting++;
    }
    Serial.print("Unsent messages from before the restart: ");
    Serial.println(waiting);
    return true;
}

bool queueAdd(const String& message) {
    bool saved = false;
    if (queueReady) {
        xSemaphoreTake(queueLock, portMAX_DELAY);
        File file = LittleFS.open(QUEUE_PATH, FILE_APPEND);
        if (file && file.size() + message.length() + 1 <= QUEUE_MAX_BYTES) {
            saved = file.print(message + "\n") == message.length() + 1;
        }
        file.close();
        if (saved) {
            waiting++;
        }
        xSemaphoreGive(queueLock);
    }

    if (saved) {
        saveFailureLogged = false;
    } else if (!saveFailureLogged) {
        // Once per outage, so a full queue doesn't flood the log
        saveFailureLogged = true;
        logError("storage", "message not saved", ERR_QUEUE_SAVE, "flash queue full or write failed",
                 "");
    }
    return saved;
}

bool queuePeek(String& message) {
    if (!queueReady || queueCount() == 0) {
        return false;
    }
    xSemaphoreTake(queueLock, portMAX_DELAY);
    bool found = false;
    File file = LittleFS.open(QUEUE_PATH, FILE_READ);
    if (file && file.seek(readOffset)) {
        message = file.readStringUntil('\n');
        peekedBytes = message.length() + 1;
        found = true;
    }
    file.close();
    xSemaphoreGive(queueLock);
    return found;
}

void queueMarkSent() {
    xSemaphoreTake(queueLock, portMAX_DELAY);
    if (waiting > 0) {
        readOffset += peekedBytes;
        waiting--;
    }
    peekedBytes = 0;
    if (waiting == 0) {
        // Everything's sent, so start a new file instead of letting it grow forever
        LittleFS.remove(QUEUE_PATH);
        readOffset = 0;
    }
    xSemaphoreGive(queueLock);
}

size_t queueCount() {
    if (!queueReady) {
        return 0;
    }
    xSemaphoreTake(queueLock, portMAX_DELAY);
    size_t count = waiting;
    xSemaphoreGive(queueLock);
    return count;
}

bool cfgSave(const CfgData& cfg) {
    if (!queueReady) {
        return false;
    }
    // Same lock as the queue, so only one task writes to flash at a time
    xSemaphoreTake(queueLock, portMAX_DELAY);
    File file = LittleFS.open(CFG_PATH, FILE_WRITE);
    bool saved = file && file.printf("%.2f %.2f\n", cfg.mpg, cfg.tank) > 0;
    file.close();
    xSemaphoreGive(queueLock);
    return saved;
}

bool cfgLoad(CfgData& cfg) {
    if (!queueReady) {
        return false;
    }
    xSemaphoreTake(queueLock, portMAX_DELAY);
    bool loaded = false;
    if (LittleFS.exists(CFG_PATH)) {
        File file = LittleFS.open(CFG_PATH, FILE_READ);
        String line = file.readStringUntil('\n');
        file.close();
        loaded = sscanf(line.c_str(), "%f %f", &cfg.mpg, &cfg.tank) == 2;
    }
    xSemaphoreGive(queueLock);
    return loaded;
}

bool ownerSave(const OwnerSettings& settings) {
    if (!queueReady) {
        return false;
    }
    xSemaphoreTake(queueLock, portMAX_DELAY);
    File file = LittleFS.open(OWNER_PATH, FILE_WRITE);
    bool saved = file && file.printf("%d %.1f\n", settings.armed ? 1 : 0,
                                     settings.lowRangeMi) > 0;
    file.close();
    xSemaphoreGive(queueLock);
    return saved;
}

bool ownerLoad(OwnerSettings& settings) {
    if (!queueReady) {
        return false;
    }
    xSemaphoreTake(queueLock, portMAX_DELAY);
    bool loaded = false;
    if (LittleFS.exists(OWNER_PATH)) {
        File file = LittleFS.open(OWNER_PATH, FILE_READ);
        String line = file.readStringUntil('\n');
        file.close();
        int armed = 0;
        loaded = sscanf(line.c_str(), "%d %f", &armed, &settings.lowRangeMi) == 2;
        settings.armed = armed != 0;
    }
    xSemaphoreGive(queueLock);
    return loaded;
}

bool usageSave(int month, uint32_t bytes) {
    if (!queueReady) {
        return false;
    }
    xSemaphoreTake(queueLock, portMAX_DELAY);
    File file = LittleFS.open(USAGE_PATH, FILE_WRITE);
    bool saved = file && file.printf("%d %lu\n", month, (unsigned long)bytes) > 0;
    file.close();
    xSemaphoreGive(queueLock);
    return saved;
}

bool usageLoad(int& month, uint32_t& bytes) {
    if (!queueReady) {
        return false;
    }
    xSemaphoreTake(queueLock, portMAX_DELAY);
    bool loaded = false;
    if (LittleFS.exists(USAGE_PATH)) {
        File file = LittleFS.open(USAGE_PATH, FILE_READ);
        String line = file.readStringUntil('\n');
        file.close();
        unsigned long saved = 0;
        loaded = sscanf(line.c_str(), "%d %lu", &month, &saved) == 2;
        bytes = (uint32_t)saved;
    }
    xSemaphoreGive(queueLock);
    return loaded;
}
