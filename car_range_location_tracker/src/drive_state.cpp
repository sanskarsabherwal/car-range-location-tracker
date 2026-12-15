// drive_state.cpp: decides when to send theft, park and hb from the car's RPM and speed.

#include "drive_state.h"
#include "config.h"

void driveReading(DriveState& state, uint32_t nowMs, uint16_t rpm, float spdMph) {
    state.active = rpm > 0 || spdMph > THEFT_MIN_SPEED_MPH;
    if (state.active) {
        state.activeMs = nowMs;
    }
    state.lastStopped = rpm == 0 || spdMph <= THEFT_MIN_SPEED_MPH;
    if (rpm > 0) {
        state.driving = true;
        state.lastRunMs = nowMs;
    }
}

bool driveTheftDue(DriveState& state, uint32_t nowMs, bool armed) {
    // Disarming, or the car being off for a while, makes the next start a new alert.
    // driveParkSent() does the same after a normal park.
    if (!armed || nowMs - state.activeMs >= PARK_NO_DATA_MS) {
        state.theftReported = false;
    }
    // An old reading says nothing about now (car off, or arming long after a drive)
    bool fresh = nowMs - state.activeMs < CAR_DATA_STALE_MS;
    return armed && state.active && fresh && !state.theftReported;
}

void driveTheftSent(DriveState& state) {
    state.theftReported = true;
}

bool driveParkDue(const DriveState& state, uint32_t nowMs, bool fixFresh) {
    if (!state.driving) {
        return false;
    }
    uint32_t offMs = nowMs - state.lastRunMs;
    if (offMs < PARK_DELAY_MS) {
        return false;
    }
    // With the ignition off the car stops answering, so silence after standing still is
    // parking. Silence while moving is a CAN fault (it pauses for 60 s, can_obd.cpp), so wait.
    if (!state.lastStopped && offMs < PARK_NO_DATA_MS) {
        return false;
    }
    return fixFresh || offMs >= PARK_FIX_WAIT_MS;
}

void driveParkSent(DriveState& state, uint32_t nowMs) {
    state.driving = false;
    state.theftReported = false;
    state.lastQuietMs = nowMs;
}

bool driveHeartbeatDue(const DriveState& state, uint32_t nowMs) {
    return !state.driving && nowMs - state.lastQuietMs >= HEARTBEAT_PERIOD_MS;
}

void driveHeartbeatSent(DriveState& state, uint32_t nowMs) {
    state.lastQuietMs = nowMs;
}
