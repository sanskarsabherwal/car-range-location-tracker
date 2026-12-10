// pins.h: every GPIO pin number the firmware uses (modem, SD, LED, screen, touch, CAN).

#pragma once

// modem pins
// From LilyGO examples/ATdebug/utilities.h (LILYGO_SIM7000G), checked against
// schematic T-SIM7000G-200415.pdf, sheets 2 and 3.
#define MODEM_RX_PIN 26      // ESP32 receives from modem TXD (GSM_TX)
#define MODEM_TX_PIN 27      // ESP32 sends to modem RXD (GSM_RX)
#define MODEM_PWRKEY_PIN 4   // drives transistor Q4, so HIGH presses the modem's PWRKEY
#define MODEM_DTR_PIN 25     // modem DTR, LOW keeps the modem awake

// Car wiring (not ESP32 pins, the firmware does not use these).
// From SparkFun CAB-10087 product page table and pinout diagram:
//   DE9 pin 3 = CAN H (OBD-II pin 6), goes to CAN Pal CANH
//   DE9 pin 5 = CAN L (OBD-II pin 14), goes to CAN Pal CANL
//   DE9 pin 1 = signal ground (OBD-II pin 5), goes to CAN Pal GND

// CAN pins
#define CAN_RX_PIN 32   
#define CAN_TX_PIN 33