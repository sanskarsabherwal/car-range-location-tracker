// error_log.cpp: logs faults with timestamp, module and code to flash for upload as err messages.

#include <LittleFS.h>
#include "error_log.h"

#define ERROR_LOG_PATH "/errors.log"
// Bytes. The log starts over at this size so it cannot fill the flash (our choice).
#define ERROR_LOG_MAX_BYTES 65536

static bool logReady = false;
// loop() and the comms task can both log or print, so only one may use the file at a time
static SemaphoreHandle_t logLock = nullptr;

void errorLogBegin() {
    logLock = xSemaphoreCreateMutex();
    // true = format the partition if it has no file system yet (first boot)
    logReady = (logLock != nullptr) && LittleFS.begin(true);
    if (!logReady) {
        Serial.println("Error log: flash mount failed");
    }
}

void logError(const char* module, const char* what, int code, const char* reason,
              const String& detail) {
    // TODO(sanskar): use UTC once the clock is set (E16); seconds since boot until then
    String line = "[" + String(millis() / 1000.0f, 1) + " s] " + module + " " + what + ", code " +
                  code + ", reason: " + reason;

    bool saved = false;
    if (logReady) {
        xSemaphoreTake(logLock, portMAX_DELAY);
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
        xSemaphoreGive(logLock);
    }

    Serial.print("FAILED: ");
    Serial.print(line);
    Serial.println(saved ? " (saved to error log)" : " (NOT saved)");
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
