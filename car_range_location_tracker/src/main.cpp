#include <Arduino.h>
#include <WiFi.h>
#include "modem_mqtt.h"


String raw_deviceId;
String deviceId;
String topic;
int count = 0;
unsigned long lastSendMs = 0;

void setup() {
    Serial.begin(115200);
    delay(3000);

    raw_deviceId = WiFi.macAddress();
    raw_deviceId.replace(":", "");
    deviceId = raw_deviceId;
    Serial.print("Device ID: ");
    Serial.println(deviceId);

    // Azure IoT Hub device-to-cloud topic
    topic = "devices/" + deviceId + "/messages/events/";

    modemPowerOn();
    modemConnectNetwork();
    modemConnectMQTT(deviceId.c_str());
}

void loop() {
    // Runs every pass so Azure's replies are read right away
    mqttLoop();

    // Test only: send "hello <count>" every 10 seconds, timed with the clock instead of delay()
    if (millis() - lastSendMs >= 10000) {
        lastSendMs = millis();
        count++;
        String message = "hello " + String(count);
        mqttPublish(topic.c_str(), message.c_str());
    }
}
