// can_obd.h: reads speed, RPM, fuel and air flow from the car over CAN.

#pragma once

#include <stdint.h>

// One set of readings from the engine computer (OBD-II mode 01)
struct ObdReading {
    float spdMph;   // speed, mph (PID 0x0D)
    uint16_t rpm;   // engine RPM (PID 0x0C)
    bool hasFuel;   // false if the car doesn't support PID 0x2F
    float fuelPct;  // fuel level, % (PID 0x2F); 0 when hasFuel is false
    float mafGps;   // air flow, g/s: from PID 0x10, or estimated
};

// Where mafGps comes from
enum AirFlowSource {
    AIR_FLOW_UNKNOWN,    // not read yet
    AIR_FLOW_MAF,        // the car's MAF sensor (PID 0x10)
    AIR_FLOW_ESTIMATED,  // estimated from manifold pressure, intake temp and RPM
    AIR_FLOW_NONE,       // nothing answered, so mafGps is 0 and trips get no MPG
};

// Starts CAN at the OBD-II bitrate. False if it failed (logged).
bool canBegin();

// Reads speed, RPM, air flow and fuel. False unless the first three answered. Takes ~200 ms.
bool obdRead(ObdReading* out);

// True once the car has answered since startup
bool obdEverAnswered();

// True if no CAN frame was seen for quietMs. Blocks that long; loop() only.
bool canBusQuiet(uint32_t quietMs);

// True once we know whether the car supports fuel level
bool obdFuelChecked();

// True if the car supports fuel level (PID 0x2F). Only valid after obdFuelChecked().
bool obdFuelSupported();

// Where the latest mafGps came from
AirFlowSource obdAirFlowSource();
