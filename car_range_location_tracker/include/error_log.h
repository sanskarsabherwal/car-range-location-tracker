// error_log.h: logs faults with timestamp, module and code to flash for upload as err messages.

#pragma once

#include <Arduino.h>
#include "status.h"

// Longest module name, characters (cloud errors.module column, schema.sql)
#define ERR_MODULE_MAX 16

// One fault waiting to be sent as an err message (E15)
struct ErrorUpload {
    char module[ERR_MODULE_MAX + 1];
    ErrorCode code;
    uint32_t ageS;  // seconds since the fault happened
};

// Mounts flash. Call once at startup, before logError().
void errorLogBegin();

// Logs a fault to serial and flash and lines it up for upload. detail goes to flash only.
void logError(const char* module, const char* what, ErrorCode code, const char* reason,
              const String& detail);

// Takes the oldest fault waiting for upload. False if none.
bool errorLogNextUpload(ErrorUpload& out);

// Prints the saved log
void errorLogPrint();

// Deletes the saved log
void errorLogClear();
