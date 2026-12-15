// drive_state.h: decides when to send theft, park and hb from the car's RPM and speed (E2, E7, E12).
// No Arduino or hardware calls: the caller passes the time, so it can be tested on a laptop
// (test/host/test_drive_state.cpp).

#pragma once

#include <stdint.h>

// What is known about the car. Zero-initialize it: that means parked since startup.
struct DriveState {
    bool driving;          // engine has run since the last park
    uint32_t lastRunMs;    // last reading with the engine running
    bool lastStopped;      // latest reading: engine off, or standing still
    bool active;           // latest reading: engine running or car moving (E7)
    uint32_t activeMs;     // last reading with active true
    bool theftReported;    // this start was already reported
    uint32_t lastQuietMs;  // last park or hb sent
};

// Takes one OBD-II reading. All times are millis().
void driveReading(DriveState& state, uint32_t nowMs, uint16_t rpm, float spdMph);

// True if a theft alert must go out now: armed, and the engine runs or the car moves (E7).
// Stays true until driveTheftSent(), then false until the car was off or was disarmed.
bool driveTheftDue(DriveState& state, uint32_t nowMs, bool armed);
void driveTheftSent(DriveState& state);

// True if the park message must go out now (E2). fixFresh: the GPS position is recent.
bool driveParkDue(const DriveState& state, uint32_t nowMs, bool fixFresh);
void driveParkSent(DriveState& state, uint32_t nowMs);

// True if a heartbeat must go out now (E12)
bool driveHeartbeatDue(const DriveState& state, uint32_t nowMs);
void driveHeartbeatSent(DriveState& state, uint32_t nowMs);
