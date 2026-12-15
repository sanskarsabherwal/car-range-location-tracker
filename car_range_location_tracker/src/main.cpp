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
#include "display.h"
#include "drive_state.h"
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
// Milliseconds between login attempts while offline with nothing to send (our choice)
#define RECONNECT_PERIOD_MS 30000
// Used until the first cfg message arrives (E5). Fuel tank of the 2008 Fit, gallons. Source:
// cloud/sql/seed_vehicles.sql
#define TANK_GAL 10.8f
// Predicted MPG: EPA 27/34 blend that range_model.py gives before any trips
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
// Next err sequence number. Counted apart from telSeq so tel numbers keep having no gaps.
uint32_t errSeq = 0;
// Next park, theft or hb sequence number, also apart from telSeq
static uint32_t eventSeq = 0;
unsigned long lastObdMs = 0;

// OBD-II readings since the last tel message. Only loop() uses them.
static float spdSum = 0;
static float mafSum = 0;
static int obdSamples = 0;
static ObdReading lastObd = {};
bool waitingForClockShown = false;

// Screen state. Only loop() uses these.
// millis() of the last OBD-II answer; haveObd is false until the first one
static bool haveObd = false;
static unsigned long lastObdOkMs = 0;
// Since the car last parked, or since startup
static double tripMiles = 0;
static double tripGallons = 0;
// Seconds per hour, for mph x seconds = miles
#define SECONDS_PER_HOUR 3600.0f

// Whether the car is driving or parked, and what was reported. Only loop() uses it.
static DriveState drive = {};

// A theft alert waiting to be sent. Kept apart from the flash queue, which goes out oldest
// first: after an outage the alert would wait behind hours of tel (E7 allows 10 s). loop()
// fills it and the comms task empties it, so both go through urgentMux.
static char urgentMessage[MSG_MAX_BYTES + 1] = "";
static bool urgentWaiting = false;
static portMUX_TYPE urgentMux = portMUX_INITIALIZER_UNLOCKED;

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

// Makes `message` the next one sent. Returns false if an earlier one is still waiting.
static bool urgentAdd(const String& message) {
    taskENTER_CRITICAL(&urgentMux);
    bool added = !urgentWaiting;
    if (added) {
        // Fits: the message builders limit messages to MSG_MAX_BYTES
        strlcpy(urgentMessage, message.c_str(), sizeof(urgentMessage));
        urgentWaiting = true;
    }
    taskEXIT_CRITICAL(&urgentMux);
    return added;
}

// Copies the waiting urgent message. Returns false if there is none.
static bool urgentPeek(String& message) {
    char copy[MSG_MAX_BYTES + 1];
    taskENTER_CRITICAL(&urgentMux);
    bool waiting = urgentWaiting;
    if (waiting) {
        memcpy(copy, urgentMessage, sizeof(copy));
    }
    taskEXIT_CRITICAL(&urgentMux);
    // Outside the critical section: a String can allocate memory
    if (waiting) {
        message = copy;
    }
    return waiting;
}

// Removes the message urgentPeek() returned, once it was sent
static void urgentMarkSent() {
    taskENTER_CRITICAL(&urgentMux);
    urgentWaiting = false;
    taskEXIT_CRITICAL(&urgentMux);
}

// Defined further down, with the other cfg code
static void onCloudMessage(const char* payload, unsigned int length);

// The only code that uses the modem. Sends a waiting theft alert first, then saved messages
// oldest first, and moves on to the next one only after the current one was sent.
void commsTask(void* unused) {
    modemPowerOn();
    // Before joining the network, so it can look for satellites meanwhile
    gpsOn();
    modemConnectNetwork();
    modemSyncClock();
    modemSetCloudHandler(onCloudMessage);
    modemConnectMQTT(deviceId.c_str());

    // Watched only from here: the start-up above can take minutes (joining the network)
    watchdogWatchThisTask();

    String message;
    unsigned long lastGpsMs = 0;
    unsigned long lastClockTryMs = millis();
    unsigned long lastReconnectMs = millis();
    // Last successful publish or modem restart, for the modem watchdog
    unsigned long lastModemOkMs = millis();
    while (true) {
        watchdogFeed();
        commsAliveMs = millis();

        // Runs every pass so Azure's replies are read right away. Not watched: it sends the
        // keepalive ping, and when that fails on a dropped connection, closing TLS waits on
        // the modem longer than WATCHDOG_TIMEOUT_S (task watchdog restart in the car, Dec 15).
        // A call that never returns is still caught by COMMS_HANG_RESTART_MS.
        watchdogPause();
        mqttLoop();
        watchdogResume();

        // Messages wait for real time (see loop()), so keep trying until the clock is set
        if (!clockIsSet() && millis() - lastClockTryMs >= CLOCK_RETRY_MS) {
            lastClockTryMs = millis();
            // Can wait up to 20 s to connect plus 10 s for the reply (modem_mqtt.cpp)
            watchdogPause();
            modemSyncClock();
            watchdogResume();
        }

        bool urgent = urgentPeek(message);
        if (urgent || queuePeek(message)) {
            // A publish can rejoin the network first, which can take minutes. If it never
            // returns, loop() restarts the board (COMMS_HANG_RESTART_MS).
            watchdogPause();
            bool sent = mqttPublish(topic.c_str(), message.c_str());
            watchdogResume();
            if (sent) {
                if (urgent) {
                    urgentMarkSent();
                } else {
                    queueMarkSent();
                }
                lastSentMs = millis();
                everSent = true;
                lastModemOkMs = millis();
            } else {
                delay(SEND_RETRY_DELAY_MS);
            }
        } else if (millis() - lastReconnectMs >= RECONNECT_PERIOD_MS) {
            // With nothing queued, mqttPublish() never runs, so log in here: otherwise cmd and
            // cfg wait in IoT Hub until the next tel (bench, Dec 15: 2 messages stuck)
            lastReconnectMs = millis();
            watchdogPause();
            mqttReconnect();
            watchdogResume();
        }

        // Nothing waiting counts as healthy, so the 5 min below only counts time stuck with
        // messages to send (bench, Dec 15: it power cycled the modem 40 s after a drop that
        // followed 14 quiet minutes)
        if (queueCount() == 0) {
            lastModemOkMs = millis();
        }

        // Modem watchdog (E14): messages are waiting, nothing went out for MODEM_WATCHDOG_MS,
        // yet the modem reports signal, so the modem itself is likely stuck. With no signal a
        // restart would not help, so it only checks again later.
        if ((urgent || queueCount() > 0) && millis() - lastModemOkMs >= MODEM_WATCHDOG_MS) {
            lastModemOkMs = millis();
            int signal = modemSignalQuality();
            // 99 = no signal or unknown, 0 = weakest (AT+CSQ)
            if (signal > 0 && signal != 99) {
                logError("main", "modem watchdog: power cycling modem", ERR_MODEM_WATCHDOG,
                         "no publish for 5 min with signal", "signal " + String(signal));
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

// Predicted MPG and tank size from the latest cfg (E5), and the owner settings from cmd (E7,
// E8). The comms task writes them when a message arrives and loop() reads them, so all go
// through cfgMux.
static CfgData vehicle = {PREDICTED_MPG, TANK_GAL};
static OwnerSettings owner = {false, LOW_RANGE_DEFAULT_MI};
static portMUX_TYPE cfgMux = portMUX_INITIALIZER_UNLOCKED;

// Returns the current owner settings
static OwnerSettings ownerNow() {
    taskENTER_CRITICAL(&cfgMux);
    OwnerSettings now = owner;
    taskEXIT_CRITICAL(&cfgMux);
    return now;
}

// Makes the device use `settings` and prints them
static void useOwner(const OwnerSettings& settings, const char* from) {
    taskENTER_CRITICAL(&cfgMux);
    owner = settings;
    taskEXIT_CRITICAL(&cfgMux);
    Serial.printf("Theft alerts %s, low range below %.0f mi (%s)\n",
                  settings.armed ? "armed" : "disarmed", settings.lowRangeMi, from);
}

// Applies one cmd and saves the result (E7, E8, E9)
static void applyCmd(const CmdData& cmd) {
    OwnerSettings settings = ownerNow();
    if (cmd.type == CMD_ARM) {
        settings.armed = true;
    } else if (cmd.type == CMD_DISARM) {
        settings.armed = false;
    } else {
        settings.lowRangeMi = (float)cmd.val;
    }
    useOwner(settings, "from cloud");
    if (!ownerSave(settings)) {
        logError("main", "cmd not saved", ERR_CMD_SAVE, "flash write failed", "");
    }
}

// Miles left for a fuel level: gallons left x predicted MPG (E5)
// fuelPct: fuel tank level, %
static float rangeMiles(float fuelPct) {
    taskENTER_CRITICAL(&cfgMux);
    CfgData now = vehicle;
    taskEXIT_CRITICAL(&cfgMux);
    return fuelPct / 100.0f * now.tank * now.mpg;
}

// Makes range use `cfg` and prints it
static void useCfg(const CfgData& cfg, const char* from) {
    taskENTER_CRITICAL(&cfgMux);
    vehicle = cfg;
    taskEXIT_CRITICAL(&cfgMux);
    Serial.printf("Range now uses %.1f MPG, %.1f gal tank (%s)\n", cfg.mpg, cfg.tank, from);
}

// Handles a message from the cloud (cfg or cmd). Runs in the comms task. Only messages on the
// device's own authenticated IoT Hub connection reach here (E9).
static void onCloudMessage(const char* payload, unsigned int length) {
    // +1 for the terminating zero; the payload has none
    char text[MSG_MAX_BYTES + 1];
    snprintf(text, sizeof(text), "%.*s", (int)length, payload);
    Serial.print("From cloud: ");
    Serial.println(text);

    CfgData cfg;
    CfgResult cfgResult = parseCfg(payload, length, cfg);
    if (cfgResult == CFG_OK) {
        useCfg(cfg, "from cloud");
        if (!cfgSave(cfg)) {
            logError("main", "cfg not saved", ERR_CFG_SAVE, "flash write failed", "");
        }
        return;
    }
    if (cfgResult == CFG_INVALID) {
        logError("main", "cfg not used", ERR_CFG_INVALID, "missing field or value out of range",
                 text);
        return;
    }

    CmdData cmd;
    CmdResult cmdResult = parseCmd(payload, length, cmd);
    if (cmdResult == CMD_OK) {
        applyCmd(cmd);
    } else if (cmdResult == CMD_INVALID) {
        logError("main", "cmd not used", ERR_CMD_INVALID, "unknown command or bad threshold",
                 text);
    }
}

// Reads the car once, adds the reading to this 10 s window's averages and to the trip totals
static void readObd() {
    ObdReading reading;
    if (!obdRead(&reading)) {
        return;
    }
    unsigned long now = millis();
    if (haveObd) {
        float stepS = (now - lastObdOkMs) / 1000.0f;
        // A long gap means the car was off, which is not driving
        if (stepS <= TRIP_MAX_STEP_S) {
            tripMiles += reading.spdMph * stepS / SECONDS_PER_HOUR;
            // MAF is grams of air per second; fuel is that divided by the air-fuel ratio
            tripGallons += reading.mafGps * stepS / AIR_FUEL_RATIO / GASOLINE_G_PER_GAL;
        }
    }
    haveObd = true;
    lastObdOkMs = now;
    driveReading(drive, now, reading.rpm, reading.spdMph);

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

// Redraws the screen from the latest car reading and the trip totals (E5, E6, E8)
static void updateScreen() {
    DisplayData screen = {};
    bool carFresh = haveObd && millis() - lastObdOkMs < CAR_DATA_STALE_MS;
    // TODO(sanskar): range for cars without the fuel PID, from logged fill-ups (E5)
    if (carFresh && lastObd.hasFuel) {
        screen.hasFuel = true;
        screen.fuelPct = lastObd.fuelPct;
        screen.hasRange = true;
        screen.rangeMi = rangeMiles(lastObd.fuelPct);
        screen.lowRange = screen.rangeMi < ownerNow().lowRangeMi;
    }
    if (tripGallons >= TRIP_MPG_MIN_GAL) {
        screen.hasTripMpg = true;
        screen.tripMpg = tripMiles / tripGallons;
    }
    displayUpdate(screen);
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
    data.rng = rangeMiles(data.fuel);

    String message;
    if (!buildTel(deviceId.c_str(), data, message)) {
        logError("main", "tel message too long", ERR_TEL_TOO_LONG, "over MSG_MAX_BYTES",
                 "seq " + String(data.seq));
        return;
    }
    if (queueAdd(message) && queueCount() > 1) {
        Serial.print("Holding: ");
        Serial.print(message);
        Serial.print(", waiting to send: ");
        Serial.println(queueCount());
    }
}

// Fills the fields park, theft and hb share: number, time and last GPS position
static void fillEvent(EventData& data) {
    data.seq = eventSeq++;
    data.ts = (uint32_t)time(nullptr);
    xSemaphoreTake(fixLock, portMAX_DELAY);
    data.hasFix = haveFix;
    data.lat = fixLat;
    data.lon = fixLon;
    data.fa = haveFix ? (millis() - fixMs) / 1000 : 0;
    xSemaphoreGive(fixLock);
}

// True if the last GPS position is at most PARK_FIX_FRESH_S old
static bool fixIsFresh() {
    xSemaphoreTake(fixLock, portMAX_DELAY);
    bool fresh = haveFix && (millis() - fixMs) / 1000 <= PARK_FIX_FRESH_S;
    xSemaphoreGive(fixLock);
    return fresh;
}

// Sends theft, park and hb when they are due (E2, E7, E12). Call once per second, after
// readObd(), and only once the clock is set (the cloud needs a real time).
static void sendDriveEvents() {
    unsigned long now = millis();
    String message;

    if (driveTheftDue(drive, now, ownerNow().armed)) {
        EventData data = {};
        fillEvent(data);
        data.spd = lastObd.spdMph;
        data.rpm = lastObd.rpm;
        // The build cannot fail: every field has a fixed maximum length, under MSG_MAX_BYTES.
        // If an earlier alert is still waiting (no signal), this one goes in the queue.
        if (buildTheft(deviceId.c_str(), data, message) &&
            (urgentAdd(message) || queueAdd(message))) {
            driveTheftSent(drive);
            Serial.println("Started or moved while armed: sending a theft alert");
        }
    }

    if (driveParkDue(drive, now, fixIsFresh())) {
        EventData data = {};
        fillEvent(data);
        data.hasFuel = lastObd.hasFuel;
        data.fuel = lastObd.fuelPct;
        if (buildPark(deviceId.c_str(), data, message)) {
            queueAdd(message);
        }
        // Even if it was not saved (logged by queueAdd()): the cloud also ends a trip after
        // 5 minutes without tel
        driveParkSent(drive, now);
        tripMiles = 0;
        tripGallons = 0;
        Serial.println("Parked");
    }

    if (driveHeartbeatDue(drive, now)) {
        EventData data = {};
        fillEvent(data);
        if (buildHb(deviceId.c_str(), data, message)) {
            queueAdd(message);
        }
        driveHeartbeatSent(drive, now);
    }
}

// Moves faults waiting in the error log into the flash queue as err messages (E15). Call only
// once the clock is set: the fault time is now minus its age.
static void saveErrors() {
    ErrorUpload fault;
    while (errorLogNextUpload(fault)) {
        String message;
        uint32_t ts = (uint32_t)time(nullptr) - fault.ageS;
        // Cannot fail: every field has a fixed maximum length, well under MSG_MAX_BYTES
        if (buildErr(deviceId.c_str(), errSeq++, ts, fault.module, (int)fault.code, message)) {
            queueAdd(message);
        }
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
    // Shows the device ID so the owner can register it (E11)
    displayBegin(deviceId.c_str());

    // Azure IoT Hub device-to-cloud topic
    topic = "devices/" + deviceId + "/messages/events/";

    errorLogBegin();
    // After errorLogBegin(), so a watchdog or crash restart can be saved (E14)
    watchdogRecordResetReason();
    watchdogBegin();
    storageBegin();
    // The last cfg from before the restart, so range is right with no connection (E5)
    CfgData saved;
    if (cfgLoad(saved)) {
        useCfg(saved, "saved");
    }
    OwnerSettings savedOwner;
    if (ownerLoad(savedOwner)) {
        useOwner(savedOwner, "saved");
    }
    // On failure the board still runs, without car data (logged by canBegin())
    canBegin();

    // Must exist before the comms task starts, because both tasks use it
    fixLock = xSemaphoreCreateMutex();
    if (fixLock == nullptr) {
        logError("main", "GPS lock not created", ERR_NO_MEMORY, "not enough memory", "");
        return;
    }

    // Start-up counts as a pass, so the hang check gives it the full COMMS_HANG_RESTART_MS
    commsAliveMs = millis();
    BaseType_t started = xTaskCreatePinnedToCore(commsTask, "comms", COMMS_STACK_BYTES, nullptr,
                                                 COMMS_PRIORITY, nullptr, COMMS_CORE);
    if (started != pdPASS) {
        logError("main", "comms task did not start", ERR_NO_MEMORY, "not enough memory",
                 "xTaskCreate returned " + String((int)started));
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
        logError("main", "comms task stuck, restarting", ERR_COMMS_HUNG,
                 "modem call never returned", "");
        Serial.flush();
        esp_restart();
    }

    // Read the car and refresh the screen every second (E3, E6)
    if (millis() - lastObdMs >= OBD_PERIOD_MS) {
        lastObdMs = millis();
        readObd();
        if (clockIsSet()) {
            sendDriveEvents();
        }
        updateScreen();
    }

    // One tel every 10 s, saved even while the modem is reconnecting (E1, E10)
    if (millis() - lastSendMs >= MESSAGE_PERIOD_MS) {
        lastSendMs = millis();
        // The cloud drops messages without a real timestamp, so saving starts once the clock
        // is set from the network; after that it keeps working through connection drops.
        if (clockIsSet()) {
            saveErrors();
            saveNextTel();
        } else if (!waitingForClockShown) {
            Serial.println("Waiting for the clock to be set before saving messages");
            waitingForClockShown = true;
        }
    }
    delay(10);
}
