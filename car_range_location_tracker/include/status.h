// status.h: error codes for every logged fault, sent as "code" in err messages (E15).
// Grouped by module. Never reuse a number.

#pragma once

enum ErrorCode {
    // can_obd
    ERR_CAN_INSTALL = 1,       // CAN driver install failed
    ERR_CAN_START = 2,         // CAN driver start failed
    ERR_CAN_BUS_OFF = 3,       // bus off: wiring, transceiver power or bitrate
    ERR_CAN_PAUSED = 4,        // bus off over and over, CAN paused
    ERR_CAN_NO_REPLY = 5,      // car stopped answering while moving (E15 CAN timeout)

    // gps
    ERR_GPS_ANTENNA = 10,      // modem wouldn't power the GPS antenna
    ERR_GPS_ENABLE = 11,       // modem wouldn't turn GPS on
    ERR_GPS_NO_FIX = 12,       // no GPS fix for GPS_NO_FIX_LOG_MS (E15)

    // modem_mqtt
    ERR_MODEM_POWER_OFF = 20,  // modem didn't confirm power off
    ERR_NET_REGISTER = 21,     // couldn't join the cell network
    ERR_DATA_CONNECT = 22,     // joined the network but got no data connection
    ERR_TIME_CONNECT = 23,     // couldn't reach the time server
    ERR_TIME_REPLY = 24,       // time server reply had no usable date
    ERR_MQTT_CONNECT = 25,     // Azure IoT Hub login failed
    ERR_MQTT_PUBLISH = 26,     // publish failed
    ERR_MODEM_WATCHDOG = 27,   // no publish for 5 min with signal, modem power cycled (E14)
    ERR_MQTT_SUBSCRIBE = 28,   // couldn't subscribe to cloud messages

    // storage
    ERR_STORAGE_MOUNT = 40,    // flash queue couldn't start
    ERR_QUEUE_SAVE = 41,       // message not saved: queue full or write failed
    ERR_USAGE_SAVE = 42,       // monthly data count not saved (E13)

    // watchdog, and why the board last restarted (E14)
    ERR_WDT_INIT = 50,         // task watchdog couldn't be set up
    ERR_WDT_ADD = 51,          // a task couldn't be added to the watchdog
    ERR_RESET_CRASH = 52,
    ERR_RESET_TASK_WDT = 53,
    ERR_RESET_INT_WDT = 54,
    ERR_RESET_OTHER_WDT = 55,
    ERR_RESET_BROWNOUT = 56,

    // main
    ERR_TEL_TOO_LONG = 60,     // tel message over MSG_MAX_BYTES
    ERR_NO_MEMORY = 61,        // a lock or task couldn't be created
    ERR_COMMS_HUNG = 62,       // comms task stuck, board restarted
    ERR_WDT_TEST_FAILED = 63,  // "w" debug test ran but the watchdog didn't fire

    // cfg from the cloud (E5)
    ERR_CFG_INVALID = 70,      // missing field or value out of range, ignored
    ERR_CFG_SAVE = 71,         // used but not saved to flash

    // cmd from the cloud (E8, E9)
    ERR_CMD_INVALID = 72,      // unknown command or threshold out of range, ignored
    ERR_CMD_SAVE = 73,         // used but not saved to flash

    // power (E12)
    ERR_SLEEP_SETUP = 80,      // a sleep wake source couldn't be set
};

// One more than the largest code, for tables indexed by code
#define ERR_CODE_LIMIT 81
