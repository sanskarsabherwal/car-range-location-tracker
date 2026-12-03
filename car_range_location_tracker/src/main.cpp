#include <Arduino.h>
#include <WiFi.h>
#include "modem_mqtt.h"
#include "error_log.h"
#include "storage.h"

// Milliseconds between messages (E1)
#define MESSAGE_PERIOD_MS 10000
// Milliseconds to wait before trying a failed send again (our choice)
#define SEND_RETRY_DELAY_MS 2000
// Bytes. Twice the Arduino loop's 8192, which TLS ran in before; to be tuned.
#define COMMS_STACK_BYTES 16384
// Core 1, the same core the Arduino loop uses: the idle watchdog only watches core 0, and
// waiting on the modem would trip it there.
#define COMMS_CORE 1
// Same priority as the Arduino loop, so they take turns
#define COMMS_PRIORITY 1

String raw_deviceId;
String deviceId;
String topic;
int count = 0;
unsigned long lastSendMs = 0;

// The only code that uses the modem. Sends saved messages oldest first, and moves on to the
// next one only after the current one was sent.
void commsTask(void* unused) {
    modemPowerOn();
    modemConnectNetwork();
    modemConnectMQTT(deviceId.c_str());

    String message;
    while (true) {
        // Runs every pass so Azure's replies are read right away
        mqttLoop();

        if (queuePeek(message)) {
            if (mqttPublish(topic.c_str(), message.c_str())) {
                queueMarkSent();
            } else {
                delay(SEND_RETRY_DELAY_MS);
            }
        }
        // Lets loop() run
        delay(10);
    }
}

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

    errorLogBegin();
    storageBegin();

    BaseType_t started = xTaskCreatePinnedToCore(commsTask, "comms", COMMS_STACK_BYTES, nullptr,
                                                 COMMS_PRIORITY, nullptr, COMMS_CORE);
    if (started != pdPASS) {
        logError("main", "comms task did not start", (int)started, "not enough memory", "");
    }
}

void loop() {
    // Type "l" in the monitor to print the saved error log
    if (Serial.available() && Serial.read() == 'l') {
        errorLogPrint();
    }

    // Test only: save "hello <count>" every 10 seconds, even while the modem is reconnecting
    if (millis() - lastSendMs >= MESSAGE_PERIOD_MS) {
        lastSendMs = millis();
        count++;
        String message = "hello " + String(count);
        if (queueAdd(message) && queueCount() > 1) {
            Serial.print("Holding: ");
            Serial.print(message);
            Serial.print(", waiting to send: ");
            Serial.println(queueCount());
        }
    }
    delay(10);
}
