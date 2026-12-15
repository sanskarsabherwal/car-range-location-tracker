// modem_mqtt.h: connects to LTE-M and sends/receives MQTT messages with Azure IoT Hub over TLS.

#pragma once

// Plain SIM7000 driver, not the SSL one: the modem's own TLS is broken on firmware 1529B08,
// so the ESP32 does TLS itself (SSLClient in modem_mqtt.cpp).
#define TINY_GSM_MODEM_SIM7000
// 1024-byte receive buffer, same as SSLClient's TinyGSM example
#define TINY_GSM_RX_BUFFER 1024
#include <TinyGsmClient.h>

// The modem, shared with gps.cpp. commsTask only.
extern TinyGsm modem;

// Turns the modem on if it is off
void modemPowerOn();

// Joins LTE-M and gets an IP; restarts the modem once if needed. Can take minutes.
void modemConnectNetwork();

// Sets the clock to UTC from the network (E16). Call after modemConnectNetwork().
bool modemSyncClock();

// Called with each message the cloud sends the device (payload is not zero-terminated)
typedef void (*CloudMessageHandler)(const char* payload, unsigned int length);

// Sets who gets cloud messages. Call before modemConnectMQTT().
void modemSetCloudHandler(CloudMessageHandler handler);

// Logs in to Azure IoT Hub (MQTT over TLS on the ESP32) and subscribes to cloud messages
void modemConnectMQTT(const char* deviceId);

// Keeps the MQTT connection alive. Call as often as possible.
void mqttLoop();

// Signal quality from AT+CSQ: 0-31, or 99 if none/unknown. commsTask only.
int modemSignalQuality();

// Power cycles the modem and reconnects (modem watchdog, E14). Can take minutes.
void modemRestart();

// Logs in again (rejoining the network if needed) if not connected. False if still offline.
// Can take minutes.
bool mqttReconnect();

// Publishes to topic, logging in again if needed. False if it should be retried.
bool mqttPublish(const char* topic, const char* payload);
