// main.cpp: starts every module and runs two tasks. loop() reads the car and saves messages;
// commsTask is the only one that touches the modem.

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
#include "power.h"
#include "config.h"

// ms between tel messages (E1)
#define MESSAGE_PERIOD_MS 10000
// ms to wait before retrying a failed send
#define SEND_RETRY_DELAY_MS 2000
// ms between OBD-II reads; tel sends the average of the last 10 (E1, E3)
#define OBD_PERIOD_MS 1000
// ms between GPS reads (E1)
#define GPS_PERIOD_MS 10000
// ms between clock sync tries while the clock isn't set
#define CLOCK_RETRY_MS 30000
// ms between login tries while offline with nothing to send
#define RECONNECT_PERIOD_MS 30000
// 2008 Fit tank size, gallons (cloud/sql/seed_vehicles.sql), used until the first cfg (E5)
#define TANK_GAL 10.8f
// MPG used until the first cfg: the EPA 27/34 blend range_model.py gives with no trips
#define PREDICTED_MPG 29.8f
// Comms task stack, bytes. Twice the Arduino loop's, since TLS used to run there.
#define COMMS_STACK_BYTES 16384
// Same core as the Arduino loop. The idle watchdog watches core 0, and modem waits would trip it.
#define COMMS_CORE 1
// Same priority as the Arduino loop, so they take turns
#define COMMS_PRIORITY 1

String raw_deviceId;
String deviceId;
String topic;
unsigned long lastSendMs = 0;

// Next tel sequence number (E10). Kept in RTC memory so it keeps counting through deep sleep;
// restarts at 0 when plugged in. The cloud uses seq plus ts for repeats.
RTC_DATA_ATTR uint32_t telSeq = 0;
// Next err sequence number, kept separate so tel numbers have no gaps
RTC_DATA_ATTR uint32_t errSeq = 0;
// Next park, theft or hb sequence number, also separate
static RTC_DATA_ATTR uint32_t eventSeq = 0;
unsigned long lastObdMs = 0;

// A no-reply while moving was already logged, so it's logged once per loss (E15). loop() only.
static bool canSilenceLogged = false;

// OBD-II readings since the last tel. loop() only.
static float spdSum = 0;
static float mafSum = 0;
static int obdSamples = 0;
static ObdReading lastObd = {};
bool waitingForClockShown = false;

// Screen and trip state, loop() only. lastObdOkMs is when the car last answered.
static bool haveObd = false;
static unsigned long lastObdOkMs = 0;
// Since the car last parked, or since startup
static double tripMiles = 0;
static double tripGallons = 0;
// For mph x seconds = miles
#define SECONDS_PER_HOUR 3600.0f

// Driving or parked, and what's been reported. loop() only.
static DriveState drive = {};

// The car has answered over CAN since it was plugged in. Kept through deep sleep. The board
// only sleeps once this is true, so it stays awake on the bench.
static RTC_DATA_ATTR bool carSeen = false;
// Woke from deep sleep, so the armed setting may be out of date: the next start sends one
// theft message whatever the setting, and the cloud's own armed flag decides whether the
// owner is told (ingest in function_app.py). loop() only.
static bool reportNextStart = false;
// When the car last parked, or startup. For SLEEP_AWAKE_MAX_MS. loop() only.
static unsigned long parkedSinceMs = 0;
// loop() sets it once parked and done; the comms task then turns the modem off and sleeps
static volatile bool sleepWanted = false;
// When the comms task finished logging in at startup, so loop() knows when listening started
static volatile bool commsReady = false;
static volatile unsigned long commsReadyMs = 0;

// A theft alert waiting to go out ahead of the flash queue, so it isn't stuck behind hours of
// tel (E7 allows 10 s). loop() fills it and the comms task sends it.
static char urgentMessage[MSG_MAX_BYTES + 1] = "";
static bool urgentWaiting = false;
static portMUX_TYPE urgentMux = portMUX_INITIALIZER_UNLOCKED;

// Last good GPS fix. The comms task writes it and loop() reads it, so it's behind a lock.
static SemaphoreHandle_t fixLock = nullptr;
static bool haveFix = false;
static float fixLat = 0;
static float fixLon = 0;
// millis() when the fix was read
static unsigned long fixMs = 0;

// When Azure last accepted a message. 32-bit writes are atomic on the ESP32, so no lock.
static volatile bool everSent = false;
static volatile unsigned long lastSentMs = 0;
// When the comms task last finished a loop pass. loop() restarts the board if it gets too old.
static volatile unsigned long commsAliveMs = 0;

// True once the clock has real UTC time (E16)
static bool clockIsSet() {
    return time(nullptr) >= (time_t)MIN_VALID_UTC;
}

// Fills the debug menu's "s" status
static void fillDebugStatus(DebugStatus& status) {
    status.clockSet = clockIsSet();
    status.everSent = everSent;
    // Read the shared value before millis() so the difference can't wrap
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

// Makes `message` the next one sent. False if an earlier one is still waiting.
static bool urgentAdd(const String& message) {
    taskENTER_CRITICAL(&urgentMux);
    bool added = !urgentWaiting;
    if (added) {
        // Always fits, since the builders cap messages at MSG_MAX_BYTES
        strlcpy(urgentMessage, message.c_str(), sizeof(urgentMessage));
        urgentWaiting = true;
    }
    taskEXIT_CRITICAL(&urgentMux);
    return added;
}

// Copies the waiting urgent message. False if there isn't one.
static bool urgentPeek(String& message) {
    char copy[MSG_MAX_BYTES + 1];
    taskENTER_CRITICAL(&urgentMux);
    bool waiting = urgentWaiting;
    if (waiting) {
        memcpy(copy, urgentMessage, sizeof(copy));
    }
    taskEXIT_CRITICAL(&urgentMux);
    // Outside the critical section, since a String can allocate memory
    if (waiting) {
        message = copy;
    }
    return waiting;
}

// True if a theft alert is waiting to go out
static bool urgentIsWaiting() {
    taskENTER_CRITICAL(&urgentMux);
    bool waiting = urgentWaiting;
    taskEXIT_CRITICAL(&urgentMux);
    return waiting;
}

// Clears the message urgentPeek() returned, once it's sent
static void urgentMarkSent() {
    taskENTER_CRITICAL(&urgentMux);
    urgentWaiting = false;
    taskEXIT_CRITICAL(&urgentMux);
}

// Defined further down with the other cfg code
static void onCloudMessage(const char* payload, unsigned int length);

// The only task that uses the modem. Sends a waiting theft alert first, then the flash queue
// oldest first, one message at a time.
void commsTask(void* unused) {
    modemPowerOn();
    // Before joining the network, so GPS can look for satellites meanwhile
    gpsOn();
    modemConnectNetwork();
    modemSyncClock();
    modemSetCloudHandler(onCloudMessage);
    modemConnectMQTT(deviceId.c_str());
    commsReadyMs = millis();
    commsReady = true;

    // Only watched from here on, since joining the network above can take minutes
    watchdogWatchThisTask();

    String message;
    unsigned long lastGpsMs = 0;
    // For the no-fix fault (E15), logged once per loss of fix
    unsigned long lastFixOrStartMs = millis();
    bool noFixLogged = false;
    unsigned long lastClockTryMs = millis();
    unsigned long lastReconnectMs = millis();
    // Last good publish or modem restart, for the modem watchdog
    unsigned long lastModemOkMs = millis();
    while (true) {
        watchdogFeed();
        commsAliveMs = millis();

        // Parked and done (E12). The modem is turned off here since this task owns it.
        if (sleepWanted) {
            watchdogPause();
            modemPowerOff();
            powerSleep();
        }

        // Not watched: on a dropped connection, closing TLS can outlast the watchdog (car test,
        // Dec 15). A call that never returns is still caught by COMMS_HANG_RESTART_MS.
        watchdogPause();
        mqttLoop();
        watchdogResume();

        // Messages need real time (see loop()), so keep trying until the clock is set
        if (!clockIsSet() && millis() - lastClockTryMs >= CLOCK_RETRY_MS) {
            lastClockTryMs = millis();
            // Can take up to 30 s (modem_mqtt.cpp)
            watchdogPause();
            modemSyncClock();
            watchdogResume();
        }

        bool urgent = urgentPeek(message);
        if (urgent || queuePeek(message)) {
            // Can rejoin the network first, which takes minutes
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
            // Nothing to send means mqttPublish() never logs back in, so cmd and cfg would sit
            // in IoT Hub (bench, Dec 15)
            lastReconnectMs = millis();
            watchdogPause();
            mqttReconnect();
            watchdogResume();
        }

        // An empty queue counts as healthy, so the watchdog only counts time stuck with
        // messages to send (bench, Dec 15)
        if (queueCount() == 0) {
            lastModemOkMs = millis();
        }

        // Modem watchdog (E14): messages waiting, nothing sent for 5 min, but there's signal,
        // so the modem is probably stuck. Without signal a restart wouldn't help.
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
                lastFixOrStartMs = millis();
                noFixLogged = false;
                // A float holds about 7 digits, good to a few meters
                Serial.print("GPS: ");
                Serial.print(lat, 6);
                Serial.print(", ");
                Serial.println(lon, 6);
            } else {
                String raw = gpsRaw();
                Serial.print("GPS: no fix, raw: ");
                Serial.println(raw.length() > 0 ? raw : String("(modem did not answer)"));
                if (!noFixLogged && millis() - lastFixOrStartMs >= GPS_NO_FIX_LOG_MS) {
                    logError("gps", "no GPS fix for 10 min", ERR_GPS_NO_FIX, "no fix", raw);
                    noFixLogged = true;
                }
            }
        }
        // Lets loop() run
        delay(10);
    }
}

// Predicted MPG and tank size (cfg, E5) and owner settings (cmd, E7, E8). The comms task
// writes them and loop() reads them, so they're behind cfgMux.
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

// Switches to `settings` and prints them
static void useOwner(const OwnerSettings& settings, const char* from) {
    taskENTER_CRITICAL(&cfgMux);
    owner = settings;
    taskEXIT_CRITICAL(&cfgMux);
    Serial.printf("Theft alerts %s, low range below %.0f mi (%s)\n",
                  settings.armed ? "armed" : "disarmed", settings.lowRangeMi, from);
}

// Applies a cmd and saves the result (E7, E8, E9)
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

// Miles left = gallons left x predicted MPG (E5). fuelPct is the tank level in %.
static float rangeMiles(float fuelPct) {
    taskENTER_CRITICAL(&cfgMux);
    CfgData now = vehicle;
    taskEXIT_CRITICAL(&cfgMux);
    return fuelPct / 100.0f * now.tank * now.mpg;
}

// Switches range to `cfg` and prints it
static void useCfg(const CfgData& cfg, const char* from) {
    taskENTER_CRITICAL(&cfgMux);
    vehicle = cfg;
    taskEXIT_CRITICAL(&cfgMux);
    Serial.printf("Range now uses %.1f MPG, %.1f gal tank (%s)\n", cfg.mpg, cfg.tank, from);
}

// Handles a cfg or cmd from the cloud. Runs in the comms task, and only messages from our own
// authenticated IoT Hub connection get here (E9).
static void onCloudMessage(const char* payload, unsigned int length) {
    // +1 for the zero at the end, which the payload doesn't have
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

// Reads the car once and adds it to the 10 s averages and the trip totals
static void readObd() {
    ObdReading reading;
    if (!obdRead(&reading)) {
        // Silence after stopping is the ignition going off; silence while moving is a CAN
        // fault (E15)
        bool moving = haveObd && lastObd.spdMph > THEFT_MIN_SPEED_MPH;
        if (moving && !canSilenceLogged && millis() - lastObdOkMs >= CAR_DATA_STALE_MS) {
            logError("can", "car stopped answering while moving", ERR_CAN_NO_REPLY,
                     "no OBD-II reply", "last speed " + String(lastObd.spdMph, 0) + " mph");
            canSilenceLogged = true;
        }
        return;
    }
    canSilenceLogged = false;
    unsigned long now = millis();
    if (haveObd) {
        float stepS = (now - lastObdOkMs) / 1000.0f;
        // A long gap means the car was off, not driving
        if (stepS <= TRIP_MAX_STEP_S) {
            tripMiles += reading.spdMph * stepS / SECONDS_PER_HOUR;
            // Grams of air per second / air-fuel ratio = grams of fuel per second
            tripGallons += reading.mafGps * stepS / AIR_FUEL_RATIO / GASOLINE_G_PER_GAL;
        }
    }
    haveObd = true;
    carSeen = true;
    lastObdOkMs = now;
    driveReading(drive, now, reading.rpm, reading.spdMph);

    spdSum += reading.spdMph;
    mafSum += reading.mafGps;
    obdSamples++;
    lastObd = reading;
}

// Fills the car fields of a tel from this window's readings. False if the car didn't answer
// or the engine is off (tel only goes out while RPM > 0, E1).
static bool fillCarData(TelData& data) {
    if (obdSamples > 0) {
        // spd and maf are 10 s averages; rpm and fuel are the latest reading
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

// Redraws the screen from the latest reading and trip totals (E5, E6, E8)
static void updateScreen() {
    DisplayData screen = {};
    bool carFresh = haveObd && millis() - lastObdOkMs < CAR_DATA_STALE_MS;
    // Cars without the fuel PID get no range. The Fit has it, so fill-up based range isn't built.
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

// Builds the next tel and saves it to the flash queue
static void saveNextTel() {
    TelData data;
    if (!fillCarData(data)) {
        return;
    }
    // Past the monthly cap only tel stops; park, theft, hb and err still go out (E13)
    if (modemDataCapReached()) {
        return;
    }
    // Only numbered when sent, so the cloud sees no gaps while the car is off
    data.seq = telSeq++;
    data.ts = (uint32_t)time(nullptr);
    // If the fix is lost, the last one goes out and fa shows its age
    xSemaphoreTake(fixLock, portMAX_DELAY);
    data.hasFix = haveFix;
    data.lat = fixLat;
    data.lon = fixLon;
    data.fa = haveFix ? (millis() - fixMs) / 1000 : 0;
    xSemaphoreGive(fixLock);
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

// Fills what park, theft and hb share: number, time and last GPS fix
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

// True if the last GPS fix is at most PARK_FIX_FRESH_S old
static bool fixIsFresh() {
    xSemaphoreTake(fixLock, portMAX_DELAY);
    bool fresh = haveFix && (millis() - fixMs) / 1000 <= PARK_FIX_FRESH_S;
    xSemaphoreGive(fixLock);
    return fresh;
}

// Sends theft, park and hb when due (E2, E7, E12). Call once a second after readObd(), and
// only once the clock is set.
static void sendDriveEvents() {
    unsigned long now = millis();
    String message;

    if (driveTheftDue(drive, now, ownerNow().armed || reportNextStart)) {
        EventData data = {};
        fillEvent(data);
        data.spd = lastObd.spdMph;
        data.rpm = lastObd.rpm;
        // Can't fail on length. If an earlier alert is still waiting, this one goes in the queue.
        if (buildTheft(deviceId.c_str(), data, message) &&
            (urgentAdd(message) || queueAdd(message))) {
            driveTheftSent(drive);
            reportNextStart = false;
            Serial.println("Started or moved while armed or after sleep: sending a theft alert");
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
        // Even if it wasn't saved: the cloud also ends a trip after 5 min without tel
        driveParkSent(drive, now);
        reportNextStart = false;
        parkedSinceMs = now;
        tripMiles = 0;
        tripGallons = 0;
        Serial.println("Parked");
    }

    // After a sleep wake GPS starts cold, so wait for a fix like park does (E2)
    if (driveHeartbeatDue(drive, now) && (fixIsFresh() || now >= PARK_FIX_WAIT_MS)) {
        EventData data = {};
        fillEvent(data);
        if (buildHb(deviceId.c_str(), data, message)) {
            queueAdd(message);
        }
        driveHeartbeatSent(drive, now);
    }
}

// Moves logged faults into the flash queue as err messages (E15). Only once the clock is set,
// since the fault time is now minus its age.
static void saveErrors() {
    ErrorUpload fault;
    while (errorLogNextUpload(fault)) {
        String message;
        uint32_t ts = (uint32_t)time(nullptr) - fault.ageS;
        // Can't fail, every field has a short fixed max length
        if (buildErr(deviceId.c_str(), errSeq++, ts, fault.module, (int)fault.code, message)) {
            queueAdd(message);
        }
    }
}

// True once parked, everything is sent and the cloud had time to send cmd and cfg (E12).
// Checks the CAN bus last, which takes SLEEP_CAN_QUIET_MS.
static bool readyToSleep() {
    unsigned long now = millis();
    if (!carSeen || drive.driving || now < SLEEP_AWAKE_MIN_MS) {
        return false;
    }
    // The car still answering means the ignition is on
    if (haveObd && now - lastObdOkMs < CAR_DATA_STALE_MS) {
        return false;
    }
    bool sent = queueCount() == 0 && !urgentIsWaiting() && !driveHeartbeatDue(drive, now);
    // Read the shared values before millis() so the difference can't wrap
    unsigned long listenFromMs = everSent ? lastSentMs : commsReadyMs;
    bool listened = commsReady && millis() - listenFromMs >= SLEEP_LISTEN_MS;
    // No signal: give up, the queue waits in flash for the next wake
    bool gaveUp = now - parkedSinceMs >= SLEEP_AWAKE_MAX_MS;
    if (!(sent && listened) && !gaveUp) {
        return false;
    }
    return canBusQuiet(SLEEP_CAN_QUIET_MS);
}

// Arduino calls this once at power-up: starts every module and the comms task.
void setup() {
    Serial.begin(115200);
    delay(3000);

    WakeReason wake = powerWakeReason();
    if (wake == WAKE_TIMER) {
        // Makes the hb due now (E12)
        drive.lastQuietMs = millis() - HEARTBEAT_PERIOD_MS;
        Serial.println("Woke for a heartbeat");
    } else if (wake == WAKE_CAN) {
        Serial.println("Woke on CAN traffic");
    }
    reportNextStart = wake != WAKE_POWER_ON;

    raw_deviceId = WiFi.macAddress();
    raw_deviceId.replace(":", "");
    deviceId = raw_deviceId;
    Serial.print("Device ID: ");
    Serial.println(deviceId);
    // Shows the device ID so the owner can register it (E11)
    displayBegin(deviceId.c_str());

    // IoT Hub device-to-cloud topic
    topic = "devices/" + deviceId + "/messages/events/";

    errorLogBegin();
    // After errorLogBegin() so a watchdog or crash restart gets saved (E14)
    watchdogRecordResetReason();
    watchdogBegin();
    storageBegin();
    // Last saved cfg, so range is right even with no connection (E5)
    CfgData saved;
    if (cfgLoad(saved)) {
        useCfg(saved, "saved");
    }
    OwnerSettings savedOwner;
    if (ownerLoad(savedOwner)) {
        useOwner(savedOwner, "saved");
    }
    // If this fails the board still runs, just without car data
    canBegin();

    // Has to exist before the comms task starts, since both use it
    fixLock = xSemaphoreCreateMutex();
    if (fixLock == nullptr) {
        logError("main", "GPS lock not created", ERR_NO_MEMORY, "not enough memory", "");
        return;
    }

    // Count startup as a pass so the hang check gives it the full time
    commsAliveMs = millis();
    BaseType_t started = xTaskCreatePinnedToCore(commsTask, "comms", COMMS_STACK_BYTES, nullptr,
                                                 COMMS_PRIORITY, nullptr, COMMS_CORE);
    if (started != pdPASS) {
        logError("main", "comms task did not start", ERR_NO_MEMORY, "not enough memory",
                 "xTaskCreate returned " + String((int)started));
    }
    // Watched from here, since mounting flash the first time can outlast the watchdog
    watchdogWatchThisTask();
}

// Arduino calls this over and over: one pass reads the car and saves messages.
void loop() {
    watchdogFeed();

    // Type "h" in the serial monitor for the command list
    debugMenuCheck(fillDebugStatus);

    if (fixLock == nullptr) {
        // setup() stopped early, so there's nothing to send
        delay(10);
        return;
    }

    // Catches a modem call that never returns (E14). Read the shared value before millis() so
    // a write in between can't wrap the difference and restart the board for nothing.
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
        if (!sleepWanted && readyToSleep()) {
            Serial.println("Parked and everything sent: turning the modem off to sleep");
            sleepWanted = true;
        }
    }

    // One tel every 10 s, saved even while offline (E1, E10). The cloud drops messages
    // without a real timestamp, so nothing is saved until the clock is set.
    if (millis() - lastSendMs >= MESSAGE_PERIOD_MS) {
        lastSendMs = millis();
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
