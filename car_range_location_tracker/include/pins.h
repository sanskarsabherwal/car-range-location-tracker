// pins.h: every GPIO pin number the firmware uses (modem, SD, LED, screen, touch, CAN).

#pragma once

// modem pins
// From LilyGO examples/ATdebug/utilities.h (LILYGO_SIM7000G), checked against
// schematic T-SIM7000G-200415.pdf, sheets 2 and 3.
#define MODEM_RX_PIN 26      // ESP32 receives from modem TXD (GSM_TX)
#define MODEM_TX_PIN 27      // ESP32 sends to modem RXD (GSM_RX)
#define MODEM_PWRKEY_PIN 4   // drives transistor Q4, so HIGH presses the modem's PWRKEY
#define MODEM_DTR_PIN 25     // modem DTR, LOW keeps the modem awake
