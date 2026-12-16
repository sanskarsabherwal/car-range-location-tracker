// power.h: deep sleep while parked, waking on a timer for hb or on CAN traffic (E12).

#pragma once

// Why the board started
enum WakeReason {
    WAKE_POWER_ON,  // plugged in, reset or crash: not a sleep wake
    WAKE_TIMER,     // heartbeat timer ran out (E12)
    WAKE_CAN,       // CAN traffic: the car was unlocked, started or moved
};

// Why the board started. Call in setup().
WakeReason powerWakeReason();

// Deep sleeps until the heartbeat timer or CAN traffic. Turn the modem off first. Doesn't
// return; the board restarts from setup() on wake.
void powerSleep();
