#include <Arduino.h>
#include <WiFi.h>
#include <time.h>
#include "modem_mqtt.h"
#include "error_log.h"
#include "storage.h"
#include "gps.h"
#include "messages.h"
#include "fake_drive.h"

// Milliseconds between messages (E1)
#define MESSAGE_PERIOD_MS 10000
// Milliseconds to wait before trying a failed send again (our choice)
#define SEND_RETRY_DELAY_MS 2000
// Milliseconds between GPS reads (E1)
#define GPS_PERIOD_MS 10000
// Milliseconds between clock sync attempts while the clock is not set yet (our choice)
#define CLOCK_RETRY_MS 30000
// Fuel tank of the 2008 Fit, gallons. Source: cloud/sql/seed_vehicles.sql
#define TANK_GAL 10.8f
// Predicted MPG: EPA 27/34 blend that range_model.py gives before any trips.
// TODO(sanskar): use mpg and tank from the latest cfg message (E5).
#define PREDICTED_MPG 29.8f
// Position sent, marked simulated, until GPS has a fix: Kiewit Hall, where the demo is, degrees.
// Source: OpenStreetMap
#define SIMULATED_LAT 40.82120
#define SIMULATED_LON -96.69646
// Bytes. Twice the Arduino loop's 8192, which TLS ran in before; to be tuned.
#define COMMS_STACK_BYTES 16384
// Core 1, the same core the Arduino loop uses: the idle watchdog only watches core 0, and
// waiting on the modem would trip it there.
#define COMMS_CORE 1
// Same priority as the Arduino loop, so they take turns
#define COMMS_PRIORITY 1

String raw_deviceId;
String deviceId;
String topic;
unsigned long lastSendMs = 0;

// Next tel sequence number (E10). Starts at 0 after each restart; the cloud tells repeats
// apart by sequence number and timestamp together.
uint32_t telSeq = 0;
// Next row of the made-up drive. TODO(sanskar): replace with real OBD-II readings once CAN
// works (E3).
size_t driveRow = 0;
bool waitingForClockShown = false;

// Last good GPS position. The comms task writes it and loop() reads it, so only one may use it
// at a time.
static SemaphoreHandle_t fixLock = nullptr;
static bool haveFix = false;
static float fixLat = 0;
static float fixLon = 0;
// millis() when the position was read
static unsigned long fixMs = 0;

// True once the ESP32 clock holds real UTC time (E16)
static bool clockIsSet() {
    return time(nullptr) >= (time_t)MIN_VALID_UTC;
}

// The only code that uses the modem. Sends saved messages oldest first, and moves on to the
// next one only after the current one was sent.
void commsTask(void* unused) {
    modemPowerOn();
    // Before joining the network, so it can look for satellites meanwhile
    gpsOn();
    modemConnectNetwork();
    modemSyncClock();
    modemConnectMQTT(deviceId.c_str());

    String message;
    unsigned long lastGpsMs = 0;
    unsigned long lastClockTryMs = millis();
    while (true) {
        // Runs every pass so Azure's replies are read right away
        mqttLoop();

        // Messages wait for real time (see loop()), so keep trying until the clock is set
        if (!clockIsSet() && millis() - lastClockTryMs >= CLOCK_RETRY_MS) {
            lastClockTryMs = millis();
            modemSyncClock();
        }

        if (queuePeek(message)) {
            if (mqttPublish(topic.c_str(), message.c_str())) {
                queueMarkSent();
            } else {
                delay(SEND_RETRY_DELAY_MS);
            }
        }
        if (millis() - lastGpsMs >= GPS_PERIOD_MS) {
            lastGpsMs = millis();
            float lat = 0;
            float lon = 0;
            if (gpsRead(&lat, &lon)) {
                xSemaphoreTake(fixLock, portMAX_DELAY);
                haveFix = true;
                fixLat = lat;
                fixLon = lon;
                fixMs = millis();
                xSemaphoreGive(fixLock);
                // A float only holds about 7 digits, so this is good to several meters
                Serial.print("GPS: ");
                Serial.print(lat, 6);
                Serial.print(", ");
                Serial.println(lon, 6);
            } else {
                String raw = gpsRaw();
                Serial.print("GPS: no fix, raw: ");
                Serial.println(raw.length() > 0 ? raw : String("(modem did not answer)"));
            }
        }
        // Lets loop() run
        delay(10);
    }
}

// Builds the next tel message from the made-up drive and saves it to the flash queue.
static void saveNextTel() {
    const FakeDriveRow& row = FAKE_DRIVE[driveRow];
    // Plays the drive in order, then starts over (fuel jumps back up at the restart)
    driveRow = (driveRow + 1) % FAKE_DRIVE_ROWS;

    TelData data;
    data.seq = telSeq++;
    data.ts = (uint32_t)time(nullptr);
    // If the fix is lost later, the last one is sent and fa shows how old it is.
    xSemaphoreTake(fixLock, portMAX_DELAY);
    data.hasFix = haveFix;
    data.lat = fixLat;
    data.lon = fixLon;
    data.fa = haveFix ? (millis() - fixMs) / 1000 : 0;
    xSemaphoreGive(fixLock);
    data.simulated = !data.hasFix;
    if (data.simulated) {
        data.lat = SIMULATED_LAT;
        data.lon = SIMULATED_LON;
        data.hasFix = true;
    }
    data.spd = row.spd;
    data.rpm = row.rpm;
    data.fuel = row.fuel;
    data.maf = row.maf;
    data.rng = row.fuel / 100.0f * TANK_GAL * PREDICTED_MPG;

    String message;
    if (!buildTel(deviceId.c_str(), data, message)) {
        logError("main", "tel message too long", (int)data.seq, "over MSG_MAX_BYTES", "");
        return;
    }
    if (queueAdd(message) && queueCount() > 1) {
        Serial.print("Holding: ");
        Serial.print(message);
        Serial.print(", waiting to send: ");
        Serial.println(queueCount());
    }
}

void setup() {
    Serial.begin(115200);
    delay(3000);

    raw_deviceId = WiFi.macAddress();
    raw_deviceId.replace(":", "");
    deviceId = raw_deviceId;
    Serial.print("Device ID: ");
    Serial.println(deviceId);

    // Azure IoT Hub device-to-cloud topic
    topic = "devices/" + deviceId + "/messages/events/";

    errorLogBegin();
    storageBegin();

    // Must exist before the comms task starts, because both tasks use it
    fixLock = xSemaphoreCreateMutex();
    if (fixLock == nullptr) {
        logError("main", "GPS lock not created", 0, "not enough memory", "");
        return;
    }

    BaseType_t started = xTaskCreatePinnedToCore(commsTask, "comms", COMMS_STACK_BYTES, nullptr,
                                                 COMMS_PRIORITY, nullptr, COMMS_CORE);
    if (started != pdPASS) {
        logError("main", "comms task did not start", (int)started, "not enough memory", "");
    }
}

void loop() {
    // Type "l" in the monitor to print the saved error log, "c" to clear it
    if (Serial.available()) {
        char key = Serial.read();
        if (key == 'l') {
            errorLogPrint();
        } else if (key == 'c') {
            errorLogClear();
        }
    }

    if (fixLock == nullptr) {
        // setup() stopped early, so there is nothing to send
        delay(10);
        return;
    }

    // One tel every 10 s, saved even while the modem is reconnecting (E1, E10)
    if (millis() - lastSendMs >= MESSAGE_PERIOD_MS) {
        lastSendMs = millis();
        // The cloud drops messages without a real timestamp, so saving starts once the clock
        // is set from the network; after that it keeps working through connection drops.
        if (clockIsSet()) {
            saveNextTel();
        } else if (!waitingForClockShown) {
            Serial.println("Waiting for the clock to be set before saving messages");
            waitingForClockShown = true;
        }
    }
    delay(10);
}
