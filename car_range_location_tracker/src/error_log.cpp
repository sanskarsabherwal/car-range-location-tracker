// error_log.cpp: logs faults with timestamp, module and code to flash for upload as err messages.

#include <LittleFS.h>
#include <time.h>
#include "error_log.h"
#include "config.h"
#include "messages.h"

#define ERROR_LOG_PATH "/errors.log"
// Bytes. The log starts over at this size so it cannot fill the flash (our choice).
#define ERROR_LOG_MAX_BYTES 65536

static bool logReady = false;
// loop() and the comms task can both log or print, so only one may use the log at a time
static SemaphoreHandle_t logLock = nullptr;

// Faults waiting for upload, oldest at `pendingStart`. Kept in memory: main.cpp sends them
// once the clock is set, because the cloud drops messages without a real timestamp.
struct PendingError {
    char module[ERR_MODULE_MAX + 1];
    ErrorCode code;
    unsigned long ms;  // millis() when it happened
};
static PendingError pending[ERR_UPLOAD_MAX];
static int pendingStart = 0;
static int pendingCount = 0;
// millis() of the last upload of each code, so a repeating fault is sent once per gap
static unsigned long lastUploadMs[ERR_CODE_LIMIT];
static bool everUploaded[ERR_CODE_LIMIT];

void errorLogBegin() {
    logLock = xSemaphoreCreateMutex();
    // true = format the partition if it has no file system yet (first boot)
    logReady = (logLock != nullptr) && LittleFS.begin(true);
    if (!logReady) {
        Serial.println("Error log: flash mount failed");
    }
}

// Returns the time for a log line: UTC once the clock is set (E16), else seconds since boot
static String timeText() {
    time_t now = time(nullptr);
    if (now < (time_t)MIN_VALID_UTC) {
        return String(millis() / 1000.0f, 1) + " s after boot";
    }
    struct tm utc;
    gmtime_r(&now, &utc);
    char text[24];
    strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S UTC", &utc);
    return text;
}

// Lines the fault up for upload, unless the same code was lined up less than
// ERR_UPLOAD_GAP_MS ago. Call with logLock held.
static void addPending(const char* module, ErrorCode code) {
    unsigned long now = millis();
    if (code > 0 && code < ERR_CODE_LIMIT) {
        if (everUploaded[code] && now - lastUploadMs[code] < ERR_UPLOAD_GAP_MS) {
            return;
        }
        everUploaded[code] = true;
        lastUploadMs[code] = now;
    }
    if (pendingCount == ERR_UPLOAD_MAX) {
        // Full: the oldest is dropped, it is still in the flash log
        pendingStart = (pendingStart + 1) % ERR_UPLOAD_MAX;
        pendingCount--;
    }
    PendingError& slot = pending[(pendingStart + pendingCount) % ERR_UPLOAD_MAX];
    strlcpy(slot.module, module, sizeof(slot.module));
    slot.code = code;
    slot.ms = now;
    pendingCount++;
}

void logError(const char* module, const char* what, ErrorCode code, const char* reason,
              const String& detail) {
    String line = "[" + timeText() + "] " + module + " " + what + ", code " + (int)code +
                  ", reason: " + reason;

    bool saved = false;
    if (logLock != nullptr) {
        xSemaphoreTake(logLock, portMAX_DELAY);
        addPending(module, code);
        if (logReady) {
            const char* mode = FILE_APPEND;
            if (LittleFS.exists(ERROR_LOG_PATH)) {
                File old = LittleFS.open(ERROR_LOG_PATH, FILE_READ);
                if (old && old.size() > ERROR_LOG_MAX_BYTES) {
                    mode = FILE_WRITE;
                }
                old.close();
            }
            File file = LittleFS.open(ERROR_LOG_PATH, mode);
            if (file) {
                saved = file.println(line) > 0;
                if (detail.length() > 0) {
                    saved = (file.println(detail) > 0) && saved;
                }
                file.println("----");
                file.close();
            }
        }
        xSemaphoreGive(logLock);
    }

    Serial.print("FAILED: ");
    Serial.print(line);
    Serial.println(saved ? " (saved to error log)" : " (NOT saved)");
}

bool errorLogNextUpload(ErrorUpload& out) {
    if (logLock == nullptr) {
        return false;
    }
    bool found = false;
    xSemaphoreTake(logLock, portMAX_DELAY);
    if (pendingCount > 0) {
        const PendingError& oldest = pending[pendingStart];
        strlcpy(out.module, oldest.module, sizeof(out.module));
        out.code = oldest.code;
        out.ageS = (millis() - oldest.ms) / 1000;
        pendingStart = (pendingStart + 1) % ERR_UPLOAD_MAX;
        pendingCount--;
        found = true;
    }
    xSemaphoreGive(logLock);
    return found;
}

void errorLogPrint() {
    Serial.println("===== error log =====");
    if (logReady) {
        xSemaphoreTake(logLock, portMAX_DELAY);
        if (LittleFS.exists(ERROR_LOG_PATH)) {
            File file = LittleFS.open(ERROR_LOG_PATH, FILE_READ);
            while (file.available()) {
                Serial.write(file.read());
            }
            file.close();
        } else {
            Serial.println("(empty)");
        }
        xSemaphoreGive(logLock);
    }
    Serial.println("===== end =====");
}

void errorLogClear() {
    bool cleared = false;
    if (logReady) {
        xSemaphoreTake(logLock, portMAX_DELAY);
        cleared = !LittleFS.exists(ERROR_LOG_PATH) || LittleFS.remove(ERROR_LOG_PATH);
        xSemaphoreGive(logLock);
    }
    Serial.println(cleared ? "Error log cleared" : "Error log NOT cleared");
}
