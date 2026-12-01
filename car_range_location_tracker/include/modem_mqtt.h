// modem_mqtt.h: connects to LTE-M and sends/receives MQTT messages with Azure IoT Hub over TLS.

#pragma once

// Turns the modem on if it is off, then prints whether it answers "AT" with "OK".
void modemPowerOn();

// Sets LTE-M, T-Mobile and the APN, waits for the network, then gets an IP address.
void modemConnectNetwork();

// Logs in to Azure IoT Hub over MQTT with TLS done on the ESP32, using SAS_TOKEN.
void modemConnectMQTT(const char* deviceId);

// Keeps the MQTT connection alive. Call this as often as possible from loop().
void mqttLoop();

// Sends one MQTT message to `topic`. Logs in again first if the connection dropped.
void mqttPublish(const char* topic, const char* payload);
