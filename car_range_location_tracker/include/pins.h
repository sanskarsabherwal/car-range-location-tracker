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
// SparkFun CAB-10087's table lists DE9 3 = CAN H, 5 = CAN L, 1 = signal ground, but on our
// DE9 breakout (BOB-29195) labels 1 and 5 are the other way round (found in the car, Dec 15:
// the bus only worked with these two wires swapped). Wired by breakout label:
//   label 3 = CAN H (OBD-II pin 6), goes to CAN Pal H
//   label 1 = CAN L (OBD-II pin 14), goes to CAN Pal L
//   label 5 = signal ground (OBD-II pin 5), goes to CAN Pal GND

// CAN pins
#define CAN_RX_PIN 32
#define CAN_TX_PIN 33

// Screen pins: 2.8" ILI9341, SparkFun COM-28379. Names are the ones TFT_eSPI expects;
// include/tft_setup.h passes them to the library (TFT_eSPI.h V2.5.43, line 59).
// SPI pins 18/19/23 as labeled on the LilyGO PCB and in TFT_eSPI User_Setup.h's ESP32
// example (V2.5.43, lines 212-214); CS and D/C on free GPIOs (PJRC: "Alternate Pins").
// 21/22 are labeled SDA/SCL on the PCB; free because the project uses no I2C.
#define TFT_SCLK 18  // ESP32 SPI clock -> screen SCK
#define TFT_MOSI 23  // ESP32 SPI out -> screen SDI
#define TFT_MISO 19  // screen SDO -> ESP32 SPI in
#define TFT_CS 21    // screen chip select, LOW = screen listens
#define TFT_DC 22    // screen D/C: LOW = command byte, HIGH = pixel data
#define TFT_RST -1   // screen RESET wired to 3.3 V, not a GPIO (PJRC: "connect to 3.3V")
// Power (PJRC guide, pjrc.com/store/display_ili9341_touch.html): VCC is rated 3.6-5.5 V and
// LED needs a 100 ohm resistor. On the bench both run from the 3.3 V rail (below rating).
// TODO(sanskar): in the car, power VCC and LED (through 100 ohm) from the BabyBuck's 5 V.
// TODO(sanskar): touch (T_CLK/T_DIN/T_DO share\]