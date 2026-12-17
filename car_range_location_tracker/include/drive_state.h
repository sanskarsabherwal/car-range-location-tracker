// drive_state.h: decides when to send theft, park and hb (E2, E7, E12). No hardware calls,
// so it can be tested on a laptop (test/host/test_drive_state.cpp).

#pragma once

#include <stdint.h>

// What we know about the car. Start it zeroed, which means parked since startup.
struct DriveState {
    bool driving;          // engine has run since the last park
    uint32_t lastRunMs;    // last reading with the engine running
    bool lastStopped;      // latest reading: engine off or standing still
    bool active;           // latest reading: engine running or car moving (E7)
    uint32_t activeMs;     // last reading where active was true
    bool theftReported;    // this start was already reported
    uint32_t lastQuietMs;  // when the last park or hb was sent
};

// Takes one OBD-II reading. All times are millis().
void driveReading(DriveState& state, uint32_t nowMs, uint16_t rpm, float spdMph);

// True if a theft alert should go out: armed and the engine runs or the car moves (E7).
// Only once per start; resets after the car was off or disarmed.
bool driveTheftDue(DriveState& state, uint32_t nowMs, bool armed);

// Records that the theft alert went out, so this start isn't reported again
void driveTheftSent(DriveState& state);

// True if the park message should go out (E2). fixFresh: the GPS fix is recent.
bool driveParkDue(const DriveState& state, uint32_t nowMs, bool fixFresh);

// Records that the park message went out and ends the drive
void driveParkSent(DriveState& state, uint32_t nowMs);

// True if a heartbeat should go out (E12)
bool driveHeartbeatDue(const DriveState& state, uint32_t nowMs);

// Records that a heartbeat went out, so the next one waits a full period
void driveHeartbeatSent(DriveState& state, uint32_t nowMs);
