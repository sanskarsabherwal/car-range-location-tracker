// pins.h: every GPIO pin number the firmware uses (modem, SD, LED, screen, touch, CAN).

#pragma once

// modem pins
// From LilyGO examples/ATdebug/utilities.h (LILYGO_SIM7000G), checked against
// schematic T-SIM7000G-200415.pdf, sheets 2 and 3.
#define MODEM_RX_PIN 26      // ESP32 receives from modem TXD (GSM_TX)
#define MODEM_TX_PIN 27      // ESP32 sends to modem RXD (GSM_RX)
#define MODEM_PWRKEY_PIN 4   // drives transistor Q4, so HIGH presses the modem's PWRKEY
#define MODEM_DTR_PIN 25     // modem DTR, LOW keeps the modem awake

// CAN pins (Adafruit CAN Pal). Our choice: free GPIOs brought out on the T-SIM7000G header and
// not used above (SD card 2/13/14/15, LED 12 and battery ADC 35 are taken by the board).
// Wiring to the CAN Pal checked by Evan on 2026-12-09.
#define CAN_TX_PIN 32  // ESP32 TWAI TX -> CAN Pal TX input
#define CAN_RX_PIN 33  // CAN Pal RX output -> ESP32 TWAI RX
