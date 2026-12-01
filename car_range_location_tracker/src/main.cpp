#include <Arduino.h>
#include <WiFi.h>
#include "modem_mqtt.h"


String raw_deviceId;
String deviceId;

void setup() {
    Serial.begin(115200);
    delay(3000);

    raw_deviceId = WiFi.macAddress();
    raw_deviceId.replace(":", "");
    deviceId = raw_deviceId;
    Serial.print("Device ID: ");
    Serial.println(deviceId);

    modemPowerOn();
}

void loop() {
    // Test only: pass bytes between the serial monitor and the modem
    if (Serial1.available()) {
        Serial.write(Serial1.read());
    }
    if (Serial.available()) {
        Serial1.write(Serial.read());
    }
}
