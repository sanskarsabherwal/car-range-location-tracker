// can_obd.h: reads OBD-II PIDs (speed, RPM, fuel, MAF) over CAN through the TWAI controller.

#pragma once

#include <stdint.h>

// One set of readings from the car's engine computer (SAE J1979 mode 01)
struct ObdReading {
    float spdMph;   // vehicle speed, mph (PID 0x0D)
    uint16_t rpm;   // engine RPM (PID 0x0C)
    bool hasFuel;   // false if the car does not support PID 0x2F (MS2 constraint 3)
    float fuelPct;  // fuel tank level, % (PID 0x2F); 0 when hasFuel is false
    float mafGps;   // mass air flow, g/s (PID 0x10)
};

// Starts the TWAI controller at the OBD-II bitrate on CAN_TX_PIN / CAN_RX_PIN.
// Returns false (and logs why) if the driver could not start.
bool canBegin();

// Asks the car for speed, RPM, MAF and (if supported) fuel level, one request each.
// Returns true only if speed, RPM and MAF all answered. Blocks up to about 4 x 50 ms.
bool obdRead(ObdReading* out);

// True once the car has answered at least one request since startup
bool obdEverAnswered();

// True once the car has said whether it supports fuel level (PID 0x20 read)
bool obdFuelChecked();

// True if the car supports fuel level (PID 0x2F). Only meaningful once obdFuelChecked().
bool obdFuelSupported();
