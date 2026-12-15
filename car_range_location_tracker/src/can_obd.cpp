// can_obd.cpp: reads OBD-II PIDs (speed, RPM, fuel, MAF) over CAN through the TWAI controller.

#include "can_obd.h"

#include <Arduino.h>
#include <driver/twai.h>

#include "error_log.h"
#include "pins.h"

// OBD-II over CAN (ISO 15765-4) with 29-bit IDs at 500 kbit/s. Tested on the 2008 Fit
// (Dec 15): 250 kbit/s went bus off, and 11-bit requests (0x7DF, 0x7E0) got no answer. Matches
// FitFreak forum post #12 ("ISO 15765-4 (CAN 29/500)").
#define OBD_TIMING TWAI_TIMING_CONFIG_500KBITS()

// 29-bit functional (broadcast) request ID, tester address 0xF1 (ISO 15765-4)
#define OBD_REQUEST_ID 0x18DB33F1
// Replies come from 0x18DAF1xx, xx = the answering computer (0x0E on the Fit, seen Dec 15)
#define OBD_REPLY_ID_BASE 0x18DAF100
#define OBD_REPLY_ID_MASK 0xFFFFFF00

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
// TWAI driver queues, frames (our choice)
#define CAN_TX_QUEUE_LEN 5
#define CAN_RX_QUEUE_LEN 10
#define KMH_TO_MPH 0.621371f
// Bus-offs in a row, with no good reply between, before CAN pauses (our choice)
#define CAN_BUS_OFF_LIMIT 3
// Milliseconds CAN stays silent after that, so a wiring fault or wrong bitrate does not keep
// putting error frames on the car's bus (our choice)
#define CAN_PAUSE_MS 60000

static bool driverRunning = false;
// True if the driver could not be installed at all; then CAN is never tried again
static bool driverBroken = false;
static bool everAnswered = false;
// Whether PID 0x20 has been read yet, and what it said about fuel level
static bool fuelChecked = false;
static bool fuelSupported = false;
// Bus-offs since the last good reply; while paused, millis() when the pause started
static int busOffStreak = 0;
static bool paused = false;
static unsigned long pauseStartMs = 0;

// Installs and starts the TWAI driver. Returns false (and logs why) on failure.
static bool startDriver() {
    twai_general_config_t general =
        TWAI_GENERAL_CONFIG_DEFAULT((gpio_num_t)CAN_TX_PIN, (gpio_num_t)CAN_RX_PIN,
                                    TWAI_MODE_NORMAL);
    general.tx_queue_len = CAN_TX_QUEUE_LEN;
    general.rx_queue_len = CAN_RX_QUEUE_LEN;
    twai_timing_config_t timing = OBD_TIMING;
    // Accept everything and pick out replies in requestPid(): this is how it was tested on the
    // car; the Fit's other traffic is on 11-bit IDs and is skipped there.
    twai_filter_config_t filter = TWAI_FILTER_CONFIG_ACCEPT_ALL();

    esp_err_t err = twai_driver_install(&general, &timing, &filter);
    if (err != ESP_OK) {
        logError("can", "driver install failed", ERR_CAN_INSTALL, esp_err_to_name(err), "");
        return false;
    }
    err = twai_start();
    if (err != ESP_OK) {
        logError("can", "driver start failed", ERR_CAN_START, esp_err_to_name(err), "");
        twai_driver_uninstall();
        return false;
    }
    driverRunning = true;
    return true;
}

bool canBegin() {
    if (!startDriver()) {
        driverBroken = true;
        return false;
    }
    return true;
}

// Returns true if the controller may send now, and handles bus-off. With no other node on the
// bus a request only goes unacknowledged, which makes the controller error passive but not
// bus-off; bus-off means the board cannot read back what it sends (wiring, transceiver power,
// no termination) or the bitrate is wrong.
// After bus-off the driver is removed and installed again on the next call, not restarted with
// twai_initiate_recovery(): in this ESP-IDF (4.4) recovery resets the driver's sent-frame count
// while a frame can still be in the controller, and its later interrupt fails an assert in
// twai.c ("tx_msg_count >= 0") and resets the board (seen on the bench, Dec 9).
// After CAN_BUS_OFF_LIMIT bus-offs in a row it stays silent for CAN_PAUSE_MS. Only the first
// bus-off of a streak and each pause are logged.
static bool readyToSend() {
    if (!driverRunning) {
        if (driverBroken) {
            return false;
        }
        if (paused) {
            if (millis() - pauseStartMs < CAN_PAUSE_MS) {
                return false;
            }
            paused = false;
            busOffStreak = 0;
        }
        // On failure try again next call; startDriver() logs why
        startDriver();
        return false;
    }

    twai_status_info_t status;
    if (twai_get_status_info(&status) != ESP_OK) {
        return false;
    }
    if (status.state == TWAI_STATE_BUS_OFF) {
        busOffStreak++;
        if (busOffStreak == 1) {
            logError("can", "bus off", ERR_CAN_BUS_OFF,
                     "sent bits not read back: check wiring, CAN Pal power, termination, bitrate",
                     "tx error counter " + String(status.tx_error_counter));
        }
        if (busOffStreak >= CAN_BUS_OFF_LIMIT) {
            paused = true;
            pauseStartMs = millis();
            logError("can", "paused 60 s", ERR_CAN_PAUSED, "bus off again and again",
                     "bus off " + String(busOffStreak) + " times in a row");
        }
        // Allowed in bus-off; frees the interrupt, so no late frame interrupt can follow
        twai_driver_uninstall();
        driverRunning = false;
        return false;
    }
    // A request still waiting means nothing acknowledged it (no car): the controller keeps
    // resending it by itself, so do not queue another behind it.
    return status.state == TWAI_STATE_RUNNING && status.msgs_to_tx == 0;
}

// Sends one service 01 request and waits for its reply. On success copies the reply's data
// bytes (A, B, ...) into `data` and returns how many there are; returns 0 on no reply.
static int requestPid(uint8_t pid, uint8_t* data, int maxBytes) {
    // Drop late replies to an earlier request, so they are not read as this one's. The transmit
    // queue is not cleared: in this ESP-IDF that has the same sent-frame count race as recovery.
    twai_clear_receive_queue();

    twai_message_t request = {};
    request.identifier = OBD_REQUEST_ID;
    request.extd = 1;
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
        // Every frame on the bus comes through, so skip all but OBD replies
        if (!reply.extd || reply.rtr ||
            (reply.identifier & OBD_REPLY_ID_MASK) != OBD_REPLY_ID_BASE ||
            reply.data_length_code < 3) {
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
        busOffStreak = 0;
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
    if (!readyToSend()) {
        return false;
    }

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

    // The 2008 Fit does not answer PID 0x10 (tested Dec 15), so MAF is sent as 0, which the
    // cloud reads as "no fuel data" (trips.py: no MPG for the trip) instead of a wrong value.
    out->mafGps = 0;
    if (requestPid(PID_MAF, data, 2) >= 2) {
        // SAE J1979: MAF = (256 A + B) / 100, g/s
        out->mafGps = ((uint16_t)data[0] << 8 | data[1]) / 100.0f;
    }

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

bool obdFuelChecked() {
    return fuelChecked;
}

bool obdFuelSupported() {
    return fuelSupported;
}
