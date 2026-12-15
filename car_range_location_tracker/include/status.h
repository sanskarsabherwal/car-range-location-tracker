// status.h: error codes for every logged fault (E15), sent as "code" in err messages.
// Grouped by module; numbers are never reused.

#pragma once

enum ErrorCode {
    // can_obd
    ERR_CAN_INSTALL = 1,       // TWAI driver install failed
    ERR_CAN_START = 2,         // TWAI driver start failed
    ERR_CAN_BUS_OFF = 3,       // controller went bus-off: wiring, transceiver power or bitrate
    ERR_CAN_PAUSED = 4,        // bus-off again and again, CAN paused

    // gps
    ERR_GPS_ANTENNA = 10,      // modem refused to power the GPS antenna
    ERR_GPS_ENABLE = 11,       // modem refused to turn GPS on

    // modem_mqtt
    ERR_MODEM_POWER_OFF = 20,  // modem did not confirm power off
    ERR_NET_REGISTER = 21,     // could not join the cell network
    ERR_DATA_CONNECT = 22,     // joined the network but got no data connection
    ERR_TIME_CONNECT = 23,     // could not reach the time server
    ERR_TIME_REPLY = 24,       // time server reply had no usable date
    ERR_MQTT_CONNECT = 25,     // Azure IoT Hub login failed
    ERR_MQTT_PUBLISH = 26,     // publish failed
    ERR_MODEM_WATCHDOG = 27,   // no publish for 5 min with signal, modem power cycled (E14)
    ERR_MQTT_SUBSCRIBE = 28,   // could not subscribe to cloud-to-device messages

    // storage
    ERR_STORAGE_MOUNT = 40,    // flash queue could not start
    ERR_QUEUE_SAVE = 41,       // message not saved: queue full or write failed

    // watchdog: why the board last restarted, if it was a fault (E14)
    ERR_WDT_INIT = 50,         // task watchdog could not be set
    ERR_WDT_ADD = 51,          // a task could not be added to the watchdog
    ERR_RESET_CRASH = 52,
    ERR_RESET_TASK_WDT = 53,
    ERR_RESET_INT_WDT = 54,
    ERR_RESET_OTHER_WDT = 55,
    ERR_RESET_BROWNOUT = 56,

    // main
    ERR_TEL_TOO_LONG = 60,     // tel message over MSG_MAX_BYTES
    ERR_NO_MEMORY = 61,        // a lock or task could not be created
    ERR_COMMS_HUNG = 62,       // comms task stuck, board restarted
    ERR_WDT_TEST_FAILED = 63,  // "w" debug test ran and the watchdog did not fire

    // cfg message from the cloud (E5)
    ERR_CFG_INVALID = 70,      // cfg missing a field or a value out of range, not used
    ERR_CFG_SAVE = 71,         // cfg used but not saved to flash

    // cmd message from the cloud (E8, E9)
    ERR_CMD_INVALID = 72,      // cmd unknown or threshold out of range, not used
    ERR_CMD_SAVE = 73,         // cmd used but not saved to flash
};

// One more than the largest code, for tables indexed by code
#define ERR_CODE_LIMIT 74
