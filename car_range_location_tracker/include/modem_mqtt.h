// modem_mqtt.h: connects over LTE-M and talks to Azure IoT Hub with MQTT over TLS.

#pragma once

// Plain SIM7000 driver: the modem's own TLS is broken on our firmware, so the ESP32 does TLS
#define TINY_GSM_MODEM_SIM7000
// Receive buffer, bytes, same as SSLClient's TinyGSM example
#define TINY_GSM_RX_BUFFER 1024
#include <TinyGsmClient.h>

// The modem, shared with gps.cpp. commsTask only.
extern TinyGsm modem;

// Turns the modem on if it's off
void modemPowerOn();

// Joins LTE-M and gets an IP, restarting the modem once if needed. Can take minutes.
void modemConnectNetwork();

// Sets the clock to UTC from the network (E16). Call after modemConnectNetwork().
bool modemSyncClock();

// Gets each message the cloud sends (payload isn't zero-terminated)
typedef void (*CloudMessageHandler)(const char* payload, unsigned int length);

// Sets who gets cloud messages. Call before modemConnectMQTT().
void modemSetCloudHandler(CloudMessageHandler handler);

// Logs in to Azure IoT Hub and subscribes to cloud messages
void modemConnectMQTT(const char* deviceId);

// Keeps the MQTT connection alive. Call as often as possible.
void mqttLoop();

// Signal from AT+CSQ: 0-31, or 99 if none or unknown. commsTask only.
int modemSignalQuality();

// Power cycles the modem and reconnects (E14). Can take minutes.
void modemRestart();

// Closes the connection and turns the modem off before deep sleep (E12)
void modemPowerOff();

// Logs back in if disconnected, rejoining the network if needed. False if still offline.
bool mqttReconnect();

// True once this month's estimated data use reaches DATA_CAP_BYTES (E13). Any task.
bool modemDataCapReached();

// Publishes to topic, logging back in if needed. False if it should be retried.
bool mqttPublish(const char* topic, const char* payload);
