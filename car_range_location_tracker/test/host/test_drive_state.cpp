// test_drive_state.cpp: plays made-up drives through drive_state.cpp second by second and
// checks when theft, park and hb go out. Runs on a laptop, no board needed. Also prints one
// message of each type, which test_host.py gives to the cloud's parser.

#include "config.h"
#include "drive_state.h"
#include "messages.h"

static int failures = 0;

#define CHECK(what, condition)                        \
    do {                                              \
        if (!(condition)) {                           \
            printf("FAIL line %d: %s\n", __LINE__, what); \
            failures++;                               \
        }                                             \
    } while (0)

// The car and board at one moment, and when each message last went out (s; -1 = never)
struct Sim {
    DriveState state;
    uint32_t startMs;  // millis() at second 0
    int second;
    bool armed;
    bool fixFresh;
    int thefts, parks, beats;
    int theftAt, parkAt, beatAt;
};

static Sim newSim(bool armed, uint32_t startMs = 5000) {
    Sim sim = {};
    sim.startMs = startMs;
    sim.state.lastQuietMs = startMs;
    sim.armed = armed;
    sim.fixFresh = true;
    sim.theftAt = sim.parkAt = sim.beatAt = -1;
    return sim;
}

// Runs `seconds` s. answers: the car replies to OBD-II requests. Same order as main.cpp.
static void run(Sim& sim, int seconds, bool answers, uint16_t rpm = 0, float mph = 0) {
    for (int i = 0; i < seconds; i++) {
        uint32_t now = sim.startMs + (uint32_t)sim.second * 1000;
        if (answers) {
            driveReading(sim.state, now, rpm, mph);
        }
        if (driveTheftDue(sim.state, now, sim.armed)) {
            driveTheftSent(sim.state);
            sim.thefts++;
            sim.theftAt = sim.second;
        }
        if (driveParkDue(sim.state, now, sim.fixFresh)) {
            driveParkSent(sim.state, now);
            sim.parks++;
            sim.parkAt = sim.second;
        }
        if (driveHeartbeatDue(sim.state, now)) {
            driveHeartbeatSent(sim.state, now);
            sim.beats++;
            sim.beatAt = sim.second;
        }
        sim.second++;
    }
}

static void testNormalDrive() {
    Sim sim = newSim(false);
    run(sim, 600, true, 1800, 30);
    run(sim, 30, true, 800, 0);
    run(sim, 3000, false);
    CHECK("no theft while disarmed", sim.thefts == 0);
    CHECK("one park", sim.parks == 1);
    CHECK("park 60 s after the engine's last second", sim.parkAt == 629 + 60);
    CHECK("heartbeats every 15 min after the park", sim.beats == 3 && sim.beatAt == 689 + 2700);
}

static void testIgnitionStaysOn() {
    // Engine off but the car still answers with RPM 0
    Sim sim = newSim(false);
    run(sim, 100, true, 1800, 30);
    run(sim, 300, true, 0, 0);
    CHECK("one park with the ignition on", sim.parks == 1 && sim.parkAt == 99 + 60);
}

static void testRedLightAndStall() {
    Sim sim = newSim(true);
    run(sim, 100, true, 1800, 30);
    run(sim, 180, true, 750, 0);  // long red light, engine idling
    run(sim, 20, true, 0, 0);     // stall
    run(sim, 100, true, 1800, 30);
    CHECK("no park while idling or after a short stall", sim.parks == 0);
    CHECK("one theft alert per drive, not one per stall", sim.thefts == 1);
}

static void testTheft() {
    Sim sim = newSim(true);
    run(sim, 100, false);
    run(sim, 5, true, 0, 0);  // ignition on, engine not started
    CHECK("no alert for ignition alone", sim.thefts == 0);
    run(sim, 200, true, 900, 0);
    CHECK("alert within 1 s of the engine starting", sim.thefts == 1 && sim.theftAt == 105);
    run(sim, 200, false);
    run(sim, 50, true, 900, 0);
    CHECK("a new alert for the next start after a park", sim.thefts == 2 && sim.parks == 1);
}

static void testRolling() {
    Sim sim = newSim(true);
    run(sim, 10, true, 0, 2.5f);
    CHECK("no alert at 2.5 mph with the engine off", sim.thefts == 0);
    run(sim, 10, true, 0, 5);
    CHECK("alert above 3 mph with the engine off", sim.thefts == 1);
    CHECK("engine never ran, so no park", sim.parks == 0);
}

static void testArming() {
    Sim sim = newSim(false);
    run(sim, 50, true, 1800, 30);
    sim.armed = true;
    run(sim, 50, true, 1800, 30);
    CHECK("armed while driving: alert", sim.thefts == 1);
    sim.armed = false;
    run(sim, 10, true, 1800, 30);
    sim.armed = true;
    run(sim, 10, true, 1800, 30);
    CHECK("disarm and arm again: a new alert", sim.thefts == 2);

    // Arming just after switching off must not report the drive that just ended
    Sim off = newSim(false);
    run(off, 50, true, 900, 0);
    run(off, 10, false);
    off.armed = true;
    run(off, 1000, false);
    CHECK("no alert when armed after switching off", off.thefts == 0 && off.parks == 1);
}

static void testCanFault() {
    // CAN goes quiet for 90 s at 45 mph: not parked, no second alert
    Sim sim = newSim(true);
    run(sim, 100, true, 2500, 45);
    run(sim, 90, false);
    run(sim, 100, true, 2500, 45);
    CHECK("a CAN fault while moving is not parking", sim.parks == 0 && sim.thefts == 1);
    run(sim, 400, false);
    CHECK("parked after 5 min of silence anyway", sim.parks == 1 && sim.parkAt == 289 + 300);
}

static void testNoGps() {
    Sim sim = newSim(false);
    run(sim, 100, true, 900, 0);
    sim.fixFresh = false;
    run(sim, 300, false);
    CHECK("no fresh GPS: park sent 2 min after engine off", sim.parkAt == 99 + 120);
}

static void testMillisWrap() {
    // millis() wraps to 0 after 49.7 days; here it does so 50 s into the drive
    Sim sim = newSim(true, 0xFFFFFFFFu - 50000);
    run(sim, 100, true, 1800, 30);
    run(sim, 10, true, 800, 0);
    run(sim, 200, false);
    CHECK("works when millis() wraps", sim.thefts == 1 && sim.parks == 1 && sim.parkAt == 169);
}

static void printMessages(bool hasFix, bool hasFuel) {
    // The longest values each field can have, so the size limit is tested too
    EventData data = {4294967295u % 2147483647u, 1797300000, hasFix, -40.82120, -179.69646,
                      2591999, hasFuel, 100.0f, 158.4f, 16383};
    String text;
    CHECK("park fits", buildPark("C82E18ACA46C", data, text));
    printf("MSG %s\n", text.c_str());
    CHECK("theft fits", buildTheft("C82E18ACA46C", data, text));
    printf("MSG %s\n", text.c_str());
    CHECK("hb fits", buildHb("C82E18ACA46C", data, text));
    printf("MSG %s\n", text.c_str());
}

int main() {
    testNormalDrive();
    testIgnitionStaysOn();
    testRedLightAndStall();
    testTheft();
    testRolling();
    testArming();
    testCanFault();
    testNoGps();
    testMillisWrap();
    printMessages(true, true);
    printMessages(false, false);
    printf("%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
