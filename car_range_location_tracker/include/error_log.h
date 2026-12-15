// error_log.h: logs faults to flash and lines them up to be sent as err messages (E15).

#pragma once

#include <Arduino.h>
#include "status.h"

// Longest module name, characters (matches the errors.module column in schema.sql)
#define ERR_MODULE_MAX 16

// One fault waiting to be sent
struct ErrorUpload {
    char module[ERR_MODULE_MAX + 1];
    ErrorCode code;
    uint32_t ageS;  // seconds since the fault happened
};

// Mounts flash. Call once at startup, before logError().
void errorLogBegin();

// Logs a fault to serial and flash and queues it for upload. detail only goes to flash.
void logError(const char* module, const char* what, ErrorCode code, const char* reason,
              const String& detail);

// Takes the oldest fault waiting to be sent. False if none.
bool errorLogNextUpload(ErrorUpload& out);

// Prints the saved log
void errorLogPrint();

// Deletes the saved log
void errorLogClear();
