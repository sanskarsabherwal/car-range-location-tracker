// modem_mqtt.h: connects to LTE-M and sends/receives MQTT messages with Azure IoT Hub over TLS.

#pragma once

// Turns the modem on if it is off, then prints whether it answers "AT" with "OK".
void modemPowerOn();

// Sets LTE-M, AT&T and the APN, waits for the network, then gets an IP address.
void modemConnectNetwork();

// Sets the ESP32 clock to UTC from the network (E16). Call after modemConnectNetwork().
// Returns true if the clock was set.
bool modemSyncClock();

// Logs in to Azure IoT Hub over MQTT with TLS done on the ESP32, using SAS_TOKEN.
void modemConnectMQTT(const char* deviceId);

// Keeps the MQTT connection alive. Call this as often as possible.
void mqttLoop();

// Sends one MQTT message to `topic`. Logs in again first if the connection dropped.
// Returns true if it was sent, false if it should be tried again.
bool mqttPublish(const char* topic, const char* payload);
