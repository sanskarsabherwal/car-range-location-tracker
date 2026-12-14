#include <Arduino.h>
#include <WiFi.h>
#include <time.h>
#include "modem_mqtt.h"
#include "error_log.h"
#include "storage.h"
#include "gps.h"
#include "messages.h"
#include "can_obd.h"
#include "watchdog.h"
#include "debug_menu.h"
#include "config.h"

// Milliseconds between messages (E1)
#define MESSAGE_PERIOD_MS 10000
// Milliseconds to wait before trying a failed send again (our choice)
#define SEND_RETRY_DELAY_MS 2000
// Milliseconds between OBD-II reads; tel sends the average of the last 10 (E1, E3)
#define OBD_PERIOD_MS 1000
// Milliseconds between GPS reads (E1)
#define GPS_PERIOD_MS 10000
// Milliseconds between clock sync attempts while the clock is not set yet (our choice)
#define CLOCK_RETRY_MS 30000
// Fuel tank of the 2008 Fit, gallons. Source: cloud/sql/seed_vehicles.sql
#define TANK_GAL 10.8f
// Predicted MPG: EPA 27/34 blend that range_model.py gives before any trips.
// TODO(sanskar): use mpg and tank from the latest cfg message (E5).
#define PREDICTED_MPG 29.8f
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
unsigned long lastObdMs = 0;

// OBD-II readings since the last tel message. Only loop() uses them.
static float spdSum = 0;
static float mafSum = 0;
static int obdSamples = 0;
static ObdReading lastObd = {};
bool waitingForClockShown = false;

// Last good GPS position. The comms task writes it and loop() reads it, so only one may use it
// at a time.
static SemaphoreHandle_t fixLock = nullptr;
static bool haveFix = false;
static float fixLat = 0;
static float fixLon = 0;
// millis() when the position was read
static unsigned long fixMs = 0;

// millis() of the last message Azure accepted. Written by the comms task, read by the debug
// menu; a 32-bit write is atomic on the ESP32, so no lock.
static volatile bool everSent = false;
static volatile unsigned long lastSentMs = 0;
// millis() when the comms task last finished a pass of its loop. The loop task restarts the
// board if this gets older than COMMS_HANG_RESTART_MS (a modem call that never returns, E14).
static volatile unsigned long commsAliveMs = 0;

// True once the ESP32 clock holds real UTC time (E16)
static bool clockIsSet() {
    return time(nullptr) >= (time_t)MIN_VALID_UTC;
}

// Fills the debug menu's status ("s" command) from this file's state
static void fillDebugStatus(DebugStatus& status) {
    status.clockSet = clockIsSet();
    status.everSent = everSent;
    // Shared value first, then millis(), so the difference cannot wrap
    unsigned long sentMs = lastSentMs;
    status.lastSentAgeS = (millis() - sentMs) / 1000;
    if (fixLock == nullptr) {
        return;
    }
    xSemaphoreTake(fixLock, portMAX_DELAY);
    status.gpsFix = haveFix;
    status.gpsFixAgeS = (millis() - fixMs) / 1000;
    xSemaphoreGive(fixLock);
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

    // Watched only from here: the start-up above can take minutes (joining the network)
    watchdogWatchThisTask();

    String message;
    unsigned long lastGpsMs = 0;
    unsigned long lastClockTryMs = millis();
    // Last successful publish or modem restart, for the modem watchdog
    unsigned long lastModemOkMs = millis();
    while (true) {
        watchdogFeed();
        commsAliveMs = millis();

        // Runs every pass so Azure's replies are read right away
        mqttLoop();

        // Messages wait for real time (see loop()), so keep trying until the clock is set
        if (!clockIsSet() && millis() - lastClockTryMs >= CLOCK_RETRY_MS) {
            lastClockTryMs = millis();
            // Can wait up to 20 s to connect plus 10 s for the reply (modem_mqtt.cpp)
            watchdogPause();
            modemSyncClock();
            watchdogResume();
        }

        if (queuePeek(message)) {
            // A publish can rejoin the network first, which can take minutes. If it never
            // returns, loop() restarts the board (COMMS_HANG_RESTART_MS).
            watchdogPause();
            bool sent = mqttPublish(topic.c_str(), message.c_str());
            watchdogResume();
            if (sent) {
                queueMarkSent();
                lastSentMs = millis();
                everSent = true;
                lastModemOkMs = millis();
            } else {
                delay(SEND_RETRY_DELAY_MS);
            }
        }

        // Modem watchdog (E14): messages are waiting, nothing went out for MODEM_WATCHDOG_MS,
        // yet the modem reports signal, so the modem itself is likely stuck. With no signal a
        // restart would not help, so it only checks again later.
        if (queueCount() > 0 && millis() - lastModemOkMs >= MODEM_WATCHDOG_MS) {
            lastModemOkMs = millis();
            int signal = modemSignalQuality();
            // 99 = no signal or unknown, 0 = weakest (AT+CSQ)
            if (signal > 0 && signal != 99) {
                logError("main", "modem watchdog: power cycling modem", signal,
                         "no publish for 5 min with signal", "");
                watchdogPause();
                modemRestart();
                watchdogResume();
                lastModemOkMs = millis();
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

// Reads the car once and adds the reading to this 10 s window's averages
static void readObd() {
    ObdReading reading;
    if (!obdRead(&reading)) {
        return;
    }
    spdSum += reading.spdMph;
    mafSum += reading.mafGps;
    obdSamples++;
    lastObd = reading;
}

// Fills the car data of `data` from this window's OBD-II readings. Returns false if there is
// nothing to send: the car did not answer in this window (not plugged in, ignition off), or
// the engine is off (tel only while RPM > 0, E1).
static bool fillCarData(TelData& data) {
    if (obdSamples > 0) {
        // spd and maf are 10 s averages, rpm and fuel the latest reading (MS2 §9.5)
        data.spd = spdSum / obdSamples;
        data.maf = mafSum / obdSamples;
        data.rpm = lastObd.rpm;
        data.hasFuel = lastObd.hasFuel;
        data.fuel = lastObd.fuelPct;
        spdSum = 0;
        mafSum = 0;
        obdSamples = 0;
        return data.rpm > 0;
    }
    return false;
}

// Builds the next tel message and saves it to the flash queue.
static void saveNextTel() {
    TelData data;
    if (!fillCarData(data)) {
        return;
    }
    // Only numbers sent messages, so the cloud sees no gaps while the car is off
    data.seq = telSeq++;
    data.ts = (uint32_t)time(nullptr);
    // If the fix is lost later, the last one is sent and fa shows how old it is.
    xSemaphoreTake(fixLock, portMAX_DELAY);
    data.hasFix = haveFix;
    data.lat = fixLat;
    data.lon = fixLon;
    data.fa = haveFix ? (millis() - fixMs) / 1000 : 0;
    xSemaphoreGive(fixLock);
    // Without a fix the message has no position, which the cloud accepts
    data.rng = data.fuel / 100.0f * TANK_GAL * PREDICTED_MPG;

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
    // After errorLogBegin(), so a watchdog or crash restart can be saved (E14)
    watchdogRecordResetReason();
    watchdogBegin();
    storageBegin();
    // On failure the board still runs, without car data (logged by canBegin())
    canBegin();

    // Must exist before the comms task starts, because both tasks use it
    fixLock = xSemaphoreCreateMutex();
    if (fixLock == nullptr) {
        logError("main", "GPS lock not created", 0, "not enough memory", "");
        return;
    }

    // Start-up counts as a pass, so the hang check gives it the full COMMS_HANG_RESTART_MS
    commsAliveMs = millis();
    BaseType_t started = xTaskCreatePinnedToCore(commsTask, "comms", COMMS_STACK_BYTES, nullptr,
                                                 COMMS_PRIORITY, nullptr, COMMS_CORE);
    if (started != pdPASS) {
        logError("main", "comms task did not start", (int)started, "not enough memory", "");
    }
    // setup() and loop() run in the Arduino loop task. Watched from here, not earlier, because
    // mounting flash the first time can take longer than WATCHDOG_TIMEOUT_S.
    watchdogWatchThisTask();
}

void loop() {
    watchdogFeed();

    // Type "h" in the monitor for the list of commands
    debugMenuCheck(fillDebugStatus);

    if (fixLock == nullptr) {
        // setup() stopped early, so there is nothing to send
        delay(10);
        return;
    }

    // The comms task pauses the task watchdog during modem calls that may take minutes; this
    // catches one that never returns (E14). A restart also restarts the modem start-up.
    // Read the shared value before millis(): the other way round, a write in between would
    // make the difference wrap to a huge number and restart the board for nothing
    unsigned long aliveMs = commsAliveMs;
    if (millis() - aliveMs >= COMMS_HANG_RESTART_MS) {
        logError("main", "comms task stuck, restarting", 0, "modem call never returned", "");
        Serial.flush();
        esp_restart();
    }

    // Read the car every second (E3)
    if (millis() - lastObdMs >= OBD_PERIOD_MS) {
        lastObdMs = millis();
        readObd();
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
