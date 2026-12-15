// can_obd.h: reads OBD-II PIDs (speed, RPM, fuel, MAF) over CAN through the TWAI controller.

#pragma once

#include <stdint.h>

// One set of readings from the car's engine computer (SAE J1979 mode 01)
struct ObdReading {
    float spdMph;   // vehicle speed, mph (PID 0x0D)
    uint16_t rpm;   // engine RPM (PID 0x0C)
    bool hasFuel;   // false if the car does not support PID 0x2F (MS2 constraint 3)
    float fuelPct;  // fuel tank level, % (PID 0x2F); 0 when hasFuel is false
    float mafGps;   // air flow into the engine, g/s: PID 0x10, or estimated (see airFlow)
};

// Where mafGps comes from
enum AirFlowSource {
    AIR_FLOW_UNKNOWN,    // not read yet
    AIR_FLOW_MAF,        // the car's mass air flow sensor (PID 0x10)
    AIR_FLOW_ESTIMATED,  // from manifold pressure, intake temperature and RPM (no MAF sensor)
    AIR_FLOW_NONE,       // neither answered: mafGps is 0 and the cloud gives the trip no MPG
};

// Starts the CAN (TWAI) driver at the OBD-II bitrate. False if it failed (logged).
bool canBegin();

// Reads speed, RPM, MAF and fuel (if supported). False unless the first three answered; ~200 ms.
bool obdRead(ObdReading* out);

// True once the car has answered since startup
bool obdEverAnswered();

// True once the supported-PID list (0x20) has been read
bool obdFuelChecked();

// True if the car supports fuel level (PID 0x2F); valid after obdFuelChecked()
bool obdFuelSupported();

// Where the latest mafGps came from
AirFlowSource obdAirFlowSource();
