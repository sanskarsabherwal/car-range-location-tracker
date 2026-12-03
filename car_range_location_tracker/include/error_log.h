// error_log.h: logs faults with timestamp, module and code to flash for upload as err messages.

#pragma once

#include <Arduino.h>

// Mounts the flash file system. Call once at startup, before logError().
void errorLogBegin();

// Saves one failure to flash and prints one line to the monitor.
// module: which module failed; what: what failed; code: that module's error code;
// reason: cause if known; detail: extra text saved to flash only
void logError(const char* module, const char* what, int code, const char* reason,
              const String& detail);

// Prints the saved log to the monitor.
void errorLogPrint();

// Deletes the saved log.
void errorLogClear();
