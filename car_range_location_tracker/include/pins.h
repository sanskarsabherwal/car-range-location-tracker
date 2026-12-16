// pins.h: every GPIO the firmware uses (modem, CAN, screen).

#pragma once

// Modem pins, from LilyGO's ATdebug example (utilities.h), checked against the board schematic
#define MODEM_RX_PIN 26      // ESP32 receives from modem TXD
#define MODEM_TX_PIN 27      // ESP32 sends to modem RXD
#define MODEM_PWRKEY_PIN 4   // HIGH presses the modem's power key (through transistor Q4)
#define MODEM_DTR_PIN 25     // LOW keeps the modem awake

// DE9 breakout wiring (not GPIOs). Labels 1 and 5 are swapped vs SparkFun's table (car, Dec 15):
// label 3 = CAN H (OBD 6), label 1 = CAN L (OBD 14), label 5 = ground (OBD 5)

// CAN pins, free GPIOs that avoid the strapping and flash pins
#define CAN_RX_PIN 32
#define CAN_TX_PIN 33

// Screen pins (2.8" ILI9341), in the names TFT_eSPI expects. SPI uses the board's 18/19/23;
// 22 is free since we use no I2C. CS is on 5, the ESP32's default SPI chip select, to match
// the board's wiring. 5 is a strapping pin, but the screen's CS is an input and doesn't drive
// it at boot.
#define TFT_SCLK 18  // SPI clock -> screen SCK
#define TFT_MOSI 23  // SPI out -> screen SDI
#define TFT_MISO 19  // screen SDO -> SPI in
#define TFT_CS 5     // screen chip select, LOW = listening
#define TFT_DC 22    // LOW = command, HIGH = pixel data
#define TFT_RST -1   // RESET is tied to 3.3 V, not a GPIO (PJRC guide)
// TODO(sanskar): power screen VCC and LED (through 100 ohm) from the BabyBuck's 5 V in the car.
// TODO(sanskar): touch (T_CLK/T_DIN/T_DO share SCK/MOSI/MISO; T_CS needs a free GPIO).
