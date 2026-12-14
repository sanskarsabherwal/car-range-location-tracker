// modem_mqtt.h: connects to LTE-M and sends/receives MQTT messages with Azure IoT Hub over TLS.

#pragma once

// Plain SIM7000 driver, not the SSL one: the modem's own TLS is broken on firmware 1529B08,
// so the ESP32 does TLS itself (see docs/project-plan.md, "Decision (Nov 30)").
#define TINY_GSM_MODEM_SIM7000
// 1024-byte receive buffer, same as SSLClient's TinyGSM example
#define TINY_GSM_RX_BUFFER 1024
#include <TinyGsmClient.h>

// The one modem, defined in modem_mqtt.cpp and shared with gps.cpp. Only commsTask may use it.
extern TinyGsm modem;

// Turns the modem on if it is off, then prints whether it answers "AT" with "OK".
void modemPowerOn();

// Sets LTE-M, AT&T and the APN, waits for the network, then gets an IP address. If it cannot
// join, restarts the modem and tries once more. Can take several minutes.
void modemConnectNetwork();

// Sets the ESP32 clock to UTC from the network (E16). Call after modemConnectNetwork().
// Returns true if the clock was set.
bool modemSyncClock();

// Logs in to Azure IoT Hub over MQTT with TLS done on the ESP32, using SAS_TOKEN.
void modemConnectMQTT(const char* deviceId);

// Keeps the MQTT connection alive. Call this as often as possible.
void mqttLoop();

// Returns the signal quality, same as AT+CSQ: 0-31, or 99 if there is no signal or it is
// unknown. Only the comms task may call this.
int modemSignalQuality();

// Power cycles the modem, then joins the network and logs in to Azure again (modem watchdog,
// E14). Can take several minutes.
void modemRestart();

// Sends one MQTT message to `topic`. Logs in again first if the connection dropped.
// Returns true if it was sent, false if it should be tried again.
bool mqttPublish(const char* topic, const char* payload);
