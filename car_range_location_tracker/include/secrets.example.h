// secrets.example.h: copy to secrets.h (gitignored) and fill in the device's Azure credentials.

#pragma once

// Device SAS token, used as the MQTT password.
// Make one with: az iot hub generate-sas-token -n <hub> -d <deviceId> --du <seconds>
#define SAS_TOKEN ""
// Device primary key from IoT Hub (Devices > <deviceId>)
#define PRIMARY_KEY ""
