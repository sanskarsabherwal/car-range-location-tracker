// modem_mqtt.h: connects to LTE-M and sends/receives MQTT messages with Azure IoT Hub over TLS.

#pragma once

// Turns the modem on if it is off, then prints whether it answers "AT" with "OK".
void modemPowerOn();
