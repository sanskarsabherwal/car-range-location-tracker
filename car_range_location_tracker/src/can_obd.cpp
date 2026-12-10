// can_obd.cpp: reads OBD-II PIDs (speed, RPM, fuel, MAF) over CAN through the TWAI controller.

#include "can_obd.h"

#include <Arduino.h>
#include <driver/twai.h>

#include "error_log.h"
#include "pins.h"

// OBD-II over CAN (ISO 15765-4), 11-bit IDs. The 2008 Fit is a CAN car (US cars are, from
// model year 2008), and ISO 15765-4 allows 500 or 250 kbit/s. 500 is assumed here.
// TODO(Evan): confirm 500 kbit/s on the car; if nothing ever answers, try 250.
// Never guess bitrates by sending on a live car: a wrong bitrate makes error frames on its bus.
#define OBD_TIMING TWAI_TIMING_CONFIG_500KBITS()

// Functional (broadcast) request ID, and the range engine computers answer from (ISO 15765-4)
#define OBD_REQUEST_ID 0x7DF
#define OBD_REPLY_ID_FIRST 0x7E8
#define OBD_REPLY_ID_LAST 0x7EF

// SAE J1979 service 01 ("show current data"); a reply's service byte is this + 0x40
#define OBD_SERVICE_CURRENT 0x01
#define OBD_REPLY_OFFSET 0x40

// SAE J1979 service 01 PIDs
#define PID_SUPPORTED_21_40 0x20
#define PID_RPM 0x0C
#define PID_SPEED 0x0D
#define PID_MAF 0x10
#define PID_FUEL 0x2F

// Milliseconds to wait for a reply: ISO 15765-4 P2 max is 50 ms
#define OBD_REPLY_TIMEOUT_MS 50
// Unused bytes of a request are padded with this (ISO 15765-4 recommends 0x55 or 0xAA)
#define OBD_PAD_BYTE 0x55
// TWAI driver queues, frames (our choice; the OBD port carries little else)
#define CAN_TX_QUEUE_LEN 5
#define CAN_RX_QUEUE_LEN 10
#define KMH_TO_MPH 0.621371f

static bool driverRunning = false;
static bool everAnswered = false;
// Whether PID 0x20 has been read yet, and what it said about fuel level
static bool fuelChecked = false;
static bool fuelSupported = false;

bool canBegin() {
    twai_general_config_t general =
        TWAI_GENERAL_CONFIG_DEFAULT((gpio_num_t)CAN_TX_PIN, (gpio_num_t)CAN_RX_PIN,
                                    TWAI_MODE_NORMAL);
    general.tx_queue_len = CAN_TX_QUEUE_LEN;
    general.rx_queue_len = CAN_RX_QUEUE_LEN;
    twai_timing_config_t timing = OBD_TIMING;
    // Only accept 11-bit IDs 0x7E8-0x7EF. In single-filter mode the 11-bit ID is in bits
    // 31-21; mask bits set to 1 are "don't care" (ESP-IDF TWAI docs, "Acceptance Filter").
    twai_filter_config_t filter = {};
    filter.acceptance_code = (uint32_t)OBD_REPLY_ID_FIRST << 21;
    filter.acceptance_mask = ((uint32_t)0x007 << 21) | 0x001FFFFF;
    filter.single_filter = true;

    esp_err_t err = twai_driver_install(&general, &timing, &filter);
    if (err != ESP_OK) {
        logError("can", "driver install failed", (int)err, esp_err_to_name(err), "");
        return false;
    }
    err = twai_start();
    if (err != ESP_OK) {
        logError("can", "driver start failed", (int)err, esp_err_to_name(err), "");
        twai_driver_uninstall();
        return false;
    }
    driverRunning = true;
    return true;
}

// Restarts the controller after bus-off. A request with no car on the bus (no ACK) only makes
// the controller error passive, but real bus faults can take it bus-off.
static void recoverIfNeeded() {
    twai_status_info_t status;
    if (twai_get_status_info(&status) != ESP_OK) {
        return;
    }
    if (status.state == TWAI_STATE_BUS_OFF) {
        logError("can", "bus off", (int)status.tx_error_counter, "too many bus errors", "");
        twai_initiate_recovery();
    } else if (status.state == TWAI_STATE_STOPPED) {
        // Recovery finished; the controller waits stopped until started again
        twai_start();
    }
}

// Sends one service 01 request and waits for its reply. On success copies the reply's data
// bytes (A, B, ...) into `data` and returns how many there are; returns 0 on no reply.
static int requestPid(uint8_t pid, uint8_t* data, int maxBytes) {
    // Drop stale frames: an unanswered earlier request (no car) would block the queue, and
    // late replies to it must not be read as this one's.
    twai_clear_transmit_queue();
    twai_clear_receive_queue();

    twai_message_t request = {};
    request.identifier = OBD_REQUEST_ID;
    request.data_length_code = 8;
    // ISO 15765-2 single frame: byte 0 is the number of bytes that follow
    request.data[0] = 2;
    request.data[1] = OBD_SERVICE_CURRENT;
    request.data[2] = pid;
    for (int i = 3; i < 8; i++) {
        request.data[i] = OBD_PAD_BYTE;
    }
    if (twai_transmit(&request, 0) != ESP_OK) {
        return 0;
    }

    unsigned long startMs = millis();
    while (millis() - startMs < OBD_REPLY_TIMEOUT_MS) {
        twai_message_t reply;
        TickType_t left = pdMS_TO_TICKS(OBD_REPLY_TIMEOUT_MS - (millis() - startMs));
        if (twai_receive(&reply, left == 0 ? 1 : left) != ESP_OK) {
            break;
        }
        // The filter lets some other frames through, so check everything
        if (reply.extd || reply.rtr || reply.identifier < OBD_REPLY_ID_FIRST ||
            reply.identifier > OBD_REPLY_ID_LAST || reply.data_length_code < 3) {
            continue;
        }
        int length = reply.data[0];
        if (length < 2 || length > 7 || reply.data[1] != OBD_SERVICE_CURRENT + OBD_REPLY_OFFSET ||
            reply.data[2] != pid) {
            continue;
        }
        // length counts the service and PID bytes too
        int count = length - 2;
        if (count > maxBytes) {
            count = maxBytes;
        }
        memcpy(data, &reply.data[3], count);
        if (!everAnswered) {
            everAnswered = true;
            Serial.println("CAN: the car answered");
        }
        return count;
    }
    return 0;
}

// Reads PID 0x20 once to learn whether the car reports fuel level (PID 0x2F)
static void checkFuelSupport() {
    uint8_t data[4];
    if (requestPid(PID_SUPPORTED_21_40, data, 4) < 4) {
        // Try again next time
        return;
    }
    fuelChecked = true;
    // Bit 31 of A..D is PID 0x21, so PID p is bit (p - 0x21) counting from A's top bit
    int index = PID_FUEL - 0x21;
    fuelSupported = (data[index / 8] >> (7 - index % 8)) & 1;
    Serial.print("CAN: fuel level (PID 0x2F) is ");
    Serial.println(fuelSupported ? "supported" : "not supported");
}

bool obdRead(ObdReading* out) {
    if (!driverRunning) {
        return false;
    }
    recoverIfNeeded();

    uint8_t data[2];
    // RPM first: with no car or the ignition off, stop after one wasted wait
    if (requestPid(PID_RPM, data, 2) < 2) {
        return false;
    }
    // SAE J1979: RPM = (256 A + B) / 4
    out->rpm = (uint16_t)(((uint16_t)data[0] << 8 | data[1]) / 4);

    if (requestPid(PID_SPEED, data, 1) < 1) {
        return false;
    }
    // SAE J1979: speed = A, km/h
    out->spdMph = data[0] * KMH_TO_MPH;

    if (requestPid(PID_MAF, data, 2) < 2) {
        return false;
    }
    // SAE J1979: MAF = (256 A + B) / 100, g/s
    out->mafGps = ((uint16_t)data[0] << 8 | data[1]) / 100.0f;

    if (!fuelChecked) {
        checkFuelSupport();
    }
    out->hasFuel = false;
    out->fuelPct = 0;
    if (fuelSupported && requestPid(PID_FUEL, data, 1) >= 1) {
        // SAE J1979: fuel level = 100 A / 255, %
        out->hasFuel = true;
        out->fuelPct = data[0] * 100.0f / 255.0f;
    }
    return true;
}

bool obdEverAnswered() {
    return everAnswered;
}
