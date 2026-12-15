// debug_menu.cpp: one-letter commands typed in the serial monitor to check and test the device.

#include "debug_menu.h"

#include <Arduino.h>

#include "can_obd.h"
#include "config.h"
#include "error_log.h"
#include "storage.h"

// How long the "w" test holds the loop task without feeding the watchdog, ms. Longer than
// WATCHDOG_TIMEOUT_S so the watchdog must fire first.
#define WATCHDOG_TEST_HOLD_MS ((WATCHDOG_TIMEOUT_S + 5) * 1000UL)

// Prints the list of commands
static void printHelp() {
    Serial.println("---- commands ----");
    Serial.println("h  this list");
    Serial.println("s  status");
    Serial.println("l  print error log");
    Serial.println("c  clear error log");
    Serial.println("w  watchdog test (board should restart in about 10 s)");
    Serial.println("r  restart");
    Serial.println("------------------");
}

// Prints "yes" or "no"
static void printYesNo(bool value) {
    Serial.println(value ? "yes" : "no");
}

// Prints the one-screen status
static void printStatus(DebugStatusFiller fillStatus) {
    DebugStatus status = {};
    fillStatus(status);

    Serial.println("---- status ----");
    Serial.print("clock set:        ");
    printYesNo(status.clockSet);

    Serial.print("last sent:        ");
    if (status.everSent) {
        Serial.print(status.lastSentAgeS);
        Serial.println(" s ago");
    } else {
        Serial.println("nothing sent yet");
    }

    Serial.print("waiting to send:  ");
    Serial.println(queueCount());

    Serial.print("GPS fix:          ");
    if (status.gpsFix) {
        Serial.print("yes, ");
        Serial.print(status.gpsFixAgeS);
        Serial.println(" s old");
    } else {
        Serial.println("no");
    }

    Serial.print("car answered:     ");
    printYesNo(obdEverAnswered());

    Serial.print("fuel level PID:   ");
    if (!obdFuelChecked()) {
        Serial.println("not checked yet");
    } else {
        Serial.println(obdFuelSupported() ? "supported" : "not supported");
    }

    Serial.print("air flow:         ");
    switch (obdAirFlowSource()) {
        case AIR_FLOW_MAF:
            Serial.println("MAF sensor (PID 0x10)");
            break;
        case AIR_FLOW_ESTIMATED:
            Serial.println("estimated from MAP and intake temp (PIDs 0x0B, 0x0F)");
            break;
        case AIR_FLOW_NONE:
            Serial.println("none: no MAF, MAP or intake temp answer (trips get no MPG)");
            break;
        default:
            Serial.println("not read yet");
            break;
    }
    Serial.println("----------------");
}

// Stops feeding the watchdog from this task, so it must restart the board (E14)
static void watchdogTest() {
    Serial.println("Watchdog test: not feeding the watchdog. Expect a restart and");
    Serial.println("\"Reset reason: task watchdog\" after the boot text.");
    delay(WATCHDOG_TEST_HOLD_MS);
    // Only reached if the watchdog did not fire
    logError("debug", "watchdog test failed", ERR_WDT_TEST_FAILED, "no restart", "");
}

void debugMenuCheck(DebugStatusFiller fillStatus) {
    if (!Serial.available()) {
        return;
    }
    char key = Serial.read();
    if (key == 'h') {
        printHelp();
    } else if (key == 's') {
        printStatus(fillStatus);
    } else if (key == 'l') {
        errorLogPrint();
    } else if (key == 'c') {
        errorLogClear();
    } else if (key == 'w') {
        watchdogTest();
    } else if (key == 'r') {
        Serial.println("Restarting");
        // Lets the line above finish printing before the restart
        Serial.flush();
        esp_restart();
    }
}
