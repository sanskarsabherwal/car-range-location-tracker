// can_obd.cpp: reads speed, RPM, fuel and air flow from the car over CAN.

#include "can_obd.h"

#include <Arduino.h>
#include <driver/twai.h>

#include "error_log.h"
#include "pins.h"

// The Fit uses 29-bit IDs at 500 kbit/s (FitFreak forum, confirmed in our car Dec 15).
// 250 kbit/s went bus off and 11-bit requests got no answer.
#define OBD_TIMING TWAI_TIMING_CONFIG_500KBITS()

// 29-bit broadcast request ID from tester address 0xF1 (ISO 15765-4)
#define OBD_REQUEST_ID 0x18DB33F1
// Replies come from 0x18DAF1xx, where xx is the answering computer (0x0E on the Fit)
#define OBD_REPLY_ID_BASE 0x18DAF100
#define OBD_REPLY_ID_MASK 0xFFFFFF00

// Service 01 is "show current data" (SAE J1979); replies use 0x41
#define OBD_SERVICE_CURRENT 0x01
#define OBD_REPLY_OFFSET 0x40

// SAE J1979 service 01 PIDs
#define PID_SUPPORTED_21_40 0x20
#define PID_MAP 0x0B
#define PID_RPM 0x0C
#define PID_SPEED 0x0D
#define PID_INTAKE_TEMP 0x0F
#define PID_MAF 0x10
#define PID_FUEL 0x2F

// ms to wait for a reply (ISO 15765-4 P2 max)
#define OBD_REPLY_TIMEOUT_MS 50
// Padding for unused request bytes (ISO 15765-4 suggests 0x55 or 0xAA)
#define OBD_PAD_BYTE 0x55
// CAN driver queue sizes, frames
#define CAN_TX_QUEUE_LEN 5
#define CAN_RX_QUEUE_LEN 10
#define KMH_TO_MPH 0.621371f
// Missed MAF replies in a row before we decide the car has no MAF sensor and stop asking
#define MAF_MISS_LIMIT 3

// The Fit has a MAP sensor instead of a MAF, so air flow is estimated (speed-density):
// g/s = 1000 x MAP(kPa) x displacement(L) x VE x RPM / (120 x R_air x T(K))
#define ENGINE_DISPLACEMENT_L 1.497f  // L, the Fit's L15A is 1497 cc (Honda 2008 Fit specs)
// Volumetric efficiency, 0-1. Our guess for a small 16-valve engine; trip MPG scales with it.
#define VOLUMETRIC_EFFICIENCY 0.85f
// Gas constant of dry air, J/(kg K)
#define R_AIR 287.05f
#define KELVIN_OFFSET 273.15f
// A 4-stroke engine takes in air once every 2 revolutions, so RPM / 120 per second
#define RPM_TO_INTAKE_CYCLES_PER_S (1.0f / 120.0f)
// PID 0x0F: intake temp = A - 40, deg C
#define INTAKE_TEMP_OFFSET_C 40

// Bus offs in a row before CAN pauses
#define CAN_BUS_OFF_LIMIT 3
// ms CAN stays quiet after that, so a wiring fault doesn't keep spamming the car's bus
#define CAN_PAUSE_MS 60000

static bool driverRunning = false;
// Driver couldn't be installed at all, so CAN is never tried again
static bool driverBroken = false;
static bool everAnswered = false;
// Whether PID 0x20 has been read, and whether it says fuel level is supported
static bool fuelChecked = false;
static bool fuelSupported = false;
// MAF misses in a row, and whether we've decided there's no MAF sensor
static int mafMisses = 0;
static bool mafAbsent = false;
static AirFlowSource airFlowSource = AIR_FLOW_UNKNOWN;
// Bus offs since the last good reply, and when the current pause started
static int busOffStreak = 0;
static bool paused = false;
static unsigned long pauseStartMs = 0;

// Installs and starts the CAN driver. False on failure (logged).
static bool startDriver() {
    twai_general_config_t general =
        TWAI_GENERAL_CONFIG_DEFAULT((gpio_num_t)CAN_TX_PIN, (gpio_num_t)CAN_RX_PIN,
                                    TWAI_MODE_NORMAL);
    general.tx_queue_len = CAN_TX_QUEUE_LEN;
    general.rx_queue_len = CAN_RX_QUEUE_LEN;
    twai_timing_config_t timing = OBD_TIMING;
    // Accept everything and pick out the replies in requestPid(), which is how it was tested
    // in the car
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

// True if we can send now. After a bus off the driver is reinstalled instead of recovered,
// since recovery crashed the board in this ESP-IDF version (bench, Dec 9).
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
        // If this fails, try again next call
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
        // Uninstalling also frees the interrupt, so no late frame can crash it
        twai_driver_uninstall();
        driverRunning = false;
        return false;
    }
    // A request still waiting means nothing acked it (no car). The controller keeps resending
    // it on its own, so don't queue another.
    return status.state == TWAI_STATE_RUNNING && status.msgs_to_tx == 0;
}

// Asks for one PID and waits for the reply. Copies the data bytes into `data` and returns how
// many there are, or 0 if no reply.
static int requestPid(uint8_t pid, uint8_t* data, int maxBytes) {
    // Drop late replies to an earlier request. The transmit queue is left alone since clearing
    // it has the same crash as recovery.
    twai_clear_receive_queue();

    twai_message_t request = {};
    request.identifier = OBD_REQUEST_ID;
    request.extd = 1;
    request.data_length_code = 8;
    // Single frame: byte 0 is how many bytes follow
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
        // Every frame on the bus comes through, so skip anything that isn't an OBD reply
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

// Reads PID 0x20 once to find out if the car reports fuel level (PID 0x2F)
static void checkFuelSupport() {
    uint8_t data[4];
    if (requestPid(PID_SUPPORTED_21_40, data, 4) < 4) {
        // Try again next time
        return;
    }
    fuelChecked = true;
    // The top bit of A is PID 0x21, so PID p is bit (p - 0x21) counting from there
    int index = PID_FUEL - 0x21;
    fuelSupported = (data[index / 8] >> (7 - index % 8)) & 1;
    Serial.print("CAN: fuel level (PID 0x2F) is ");
    Serial.println(fuelSupported ? "supported" : "not supported");
}

// Estimates air flow from manifold pressure, intake temp and RPM. False if either PID
// didn't answer.
static bool estimateAirFlow(uint16_t rpm, float* gps) {
    uint8_t data[1];
    if (requestPid(PID_MAP, data, 1) < 1) {
        return false;
    }
    // PID 0x0B: manifold pressure = A, kPa
    float mapKpa = data[0];
    if (requestPid(PID_INTAKE_TEMP, data, 1) < 1) {
        return false;
    }
    float intakeK = (float)data[0] - INTAKE_TEMP_OFFSET_C + KELVIN_OFFSET;
    *gps = 1000.0f * mapKpa * ENGINE_DISPLACEMENT_L * VOLUMETRIC_EFFICIENCY * rpm *
           RPM_TO_INTAKE_CYCLES_PER_S / (R_AIR * intakeK);
    return true;
}

// Reads air flow from the MAF sensor, or estimates it if there isn't one. 0 if neither works.
static void readAirFlow(uint16_t rpm, float* gps) {
    *gps = 0;
    uint8_t data[2];
    if (!mafAbsent) {
        if (requestPid(PID_MAF, data, 2) >= 2) {
            // MAF = (256 A + B) / 100, g/s
            *gps = ((uint16_t)data[0] << 8 | data[1]) / 100.0f;
            mafMisses = 0;
            airFlowSource = AIR_FLOW_MAF;
            return;
        }
        if (++mafMisses >= MAF_MISS_LIMIT) {
            mafAbsent = true;
            Serial.println("CAN: no MAF sensor (PID 0x10), estimating air flow from MAP");
        }
    }
    airFlowSource = estimateAirFlow(rpm, gps) ? AIR_FLOW_ESTIMATED : AIR_FLOW_NONE;
}

bool obdRead(ObdReading* out) {
    // Has to run even when the driver is stopped, since it's what reinstalls it after a bus off
    if (!readyToSend()) {
        return false;
    }

    uint8_t data[2];
    // RPM first, so with no car or the ignition off we only waste one wait
    if (requestPid(PID_RPM, data, 2) < 2) {
        return false;
    }
    // RPM = (256 A + B) / 4
    out->rpm = (uint16_t)(((uint16_t)data[0] << 8 | data[1]) / 4);

    if (requestPid(PID_SPEED, data, 1) < 1) {
        return false;
    }
    // Speed = A, km/h
    out->spdMph = data[0] * KMH_TO_MPH;

    // 0 if this fails too, which the cloud treats as no MPG for the trip rather than a wrong one
    readAirFlow(out->rpm, &out->mafGps);

    if (!fuelChecked) {
        checkFuelSupport();
    }
    out->hasFuel = false;
    out->fuelPct = 0;
    if (fuelSupported && requestPid(PID_FUEL, data, 1) >= 1) {
        // Fuel level = 100 A / 255, %
        out->hasFuel = true;
        out->fuelPct = data[0] * 100.0f / 255.0f;
    }
    return true;
}

bool canBusQuiet(uint32_t quietMs) {
    // Watches the pin itself: the TJA1051 drives RXD LOW for every dominant bit (datasheet
    // Table 4), and the CAN driver only counts frames it accepted
    unsigned long startMs = millis();
    while (millis() - startMs < quietMs) {
        if (digitalRead(CAN_RX_PIN) == LOW) {
            return false;
        }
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

AirFlowSource obdAirFlowSource() {
    return airFlowSource;
}
