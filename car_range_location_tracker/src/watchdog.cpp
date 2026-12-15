// watchdog.cpp: task watchdog, modem watchdog and reset reason recording.

#include "watchdog.h"

#include <Arduino.h>
#include <esp_system.h>
#include <esp_task_wdt.h>

#include "config.h"
#include "error_log.h"

// Restart instead of only printing when a task stops feeding (esp_task_wdt_init "panic" flag)
#define WATCHDOG_RESTART_ON_TIMEOUT true

bool watchdogBegin() {
    // The Arduino core already starts the task watchdog at 5 s (sdkconfig
    // CONFIG_ESP_TASK_WDT_TIMEOUT_S=5); calling init again only changes the timeout and panic
    // setting (esp_task_wdt.h, esp_task_wdt_init()).
    esp_err_t err = esp_task_wdt_init(WATCHDOG_TIMEOUT_S, WATCHDOG_RESTART_ON_TIMEOUT);
    if (err != ESP_OK) {
        logError("watchdog", "init failed", ERR_WDT_INIT, esp_err_to_name(err), "");
        return false;
    }
    return true;
}

bool watchdogWatchThisTask() {
    // NULL means the calling task (esp_task_wdt.h)
    esp_err_t err = esp_task_wdt_add(NULL);
    if (err != ESP_OK) {
        logError("watchdog", "add task failed", ERR_WDT_ADD, esp_err_to_name(err), "");
        return false;
    }
    return true;
}

void watchdogFeed() {
    esp_task_wdt_reset();
}

void watchdogPause() {
    esp_task_wdt_delete(NULL);
}

void watchdogResume() {
    esp_task_wdt_add(NULL);
}

// Returns a short name for a reset reason (names from esp_system.h, esp_reset_reason_t)
static const char* resetReasonName(esp_reset_reason_t reason) {
    switch (reason) {
        case ESP_RST_POWERON:
            return "power on";
        case ESP_RST_SW:
            return "software restart";
        case ESP_RST_PANIC:
            return "crash";
        case ESP_RST_INT_WDT:
            return "interrupt watchdog";
        case ESP_RST_TASK_WDT:
            return "task watchdog";
        case ESP_RST_WDT:
            return "other watchdog";
        case ESP_RST_DEEPSLEEP:
            return "deep sleep wake";
        case ESP_RST_BROWNOUT:
            return "brownout (power dipped)";
        default:
            return "unknown";
    }
}

void watchdogRecordResetReason() {
    esp_reset_reason_t reason = esp_reset_reason();
    Serial.print("Reset reason: ");
    Serial.println(resetReasonName(reason));

    // Normal starts are not faults, so they stay out of the error log (it is uploaded as err)
    ErrorCode code;
    switch (reason) {
        case ESP_RST_PANIC:
            code = ERR_RESET_CRASH;
            break;
        case ESP_RST_TASK_WDT:
            code = ERR_RESET_TASK_WDT;
            break;
        case ESP_RST_INT_WDT:
            code = ERR_RESET_INT_WDT;
            break;
        case ESP_RST_WDT:
            code = ERR_RESET_OTHER_WDT;
            break;
        case ESP_RST_BROWNOUT:
            code = ERR_RESET_BROWNOUT;
            break;
        default:
            return;
    }
    logError("watchdog", "restarted", code, resetReasonName(reason), "");
}
