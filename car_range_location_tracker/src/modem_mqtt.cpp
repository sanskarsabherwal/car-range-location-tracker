// modem_mqtt.cpp: connects to LTE-M and sends/receives MQTT messages with Azure IoT Hub over TLS.

#include <Arduino.h>
#include "pins.h"
#include "modem_mqtt.h"

// Sends "AT" up to 10 times. Returns true if the modem replies "OK".
// Same as checkRespond() in LilyGO's ATdebug example.
static bool modemResponds() {
    for (int i = 0; i < 10; i++) {
        Serial1.print("AT\r\n");
        String reply = Serial1.readString();
        if (reply.indexOf("OK") >= 0) {
            return true;
        }
        delay(200);
    }
    return false;
}

void modemPowerOn() {
    // 115200 baud, same as LilyGO's ATdebug example
    Serial1.begin(115200, SERIAL_8N1, MODEM_RX_PIN, MODEM_TX_PIN);

    pinMode(MODEM_DTR_PIN, OUTPUT);
    digitalWrite(MODEM_DTR_PIN, LOW);

    pinMode(MODEM_PWRKEY_PIN, OUTPUT);

    if (modemResponds()) {
        Serial.println("Modem OK. Type AT commands:");
        return;
    }

    // Press the power key for 1000 ms, then wait 3000 ms for the modem to boot.
    // Timings from LilyGO's ATdebug example (MODEM_POWERON_PULSE_WIDTH_MS, MODEM_START_WAIT_MS).
    Serial.println("Turning modem on...");
    digitalWrite(MODEM_PWRKEY_PIN, LOW);
    delay(100);
    digitalWrite(MODEM_PWRKEY_PIN, HIGH);
    delay(1000);
    digitalWrite(MODEM_PWRKEY_PIN, LOW);
    delay(3000);

    if (modemResponds()) {
        Serial.println("Modem OK. Type AT commands:");
    } else {
        Serial.println("Modem not responding");
    }
}


