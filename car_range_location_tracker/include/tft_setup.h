// tft_setup.h: TFT_eSPI settings for our screen. TFT_eSPI loads this file by name instead of
// its own User_Setup.h (TFT_eSPI.h V2.5.43, line 59), so the setup lives in our repo.

#pragma once

// Pin numbers (TFT_SCLK, TFT_MOSI, TFT_MISO, TFT_CS, TFT_DC, TFT_RST)
#include "pins.h"

// Screen controller chip: ILI9341 (SparkFun COM-28379, "ILI9341 Controller")
#define ILI9341_DRIVER

// Fonts, as described in TFT_eSPI User_Setup.h (V2.5.43)
#define LOAD_GLCD   // font 1: 8 px
#define LOAD_FONT2  // font 2: 16 px
#define LOAD_FONT4  // font 4: 26 px
#define LOAD_FONT7  // font 7: 48 px 7-segment digits, for range (E6: at least 40 px)

// Touch is not used: E6 only asks that touch input be ignored while moving, and the firmware
// never reads it. TOUCH_CS is left undefined on purpose, so this turns off TFT_eSPI's
// "TOUCH_CS pin not defined" warning (TFT_eSPI.h V2.5.43, line 972), keeping zero warnings.
#define DISABLE_ALL_LIBRARY_WARNINGS

// SPI speeds, Hz: TFT_eSPI User_Setup.h defaults (V2.5.43, lines 363, 369, 372)
#define SPI_FREQUENCY 27000000
#define SPI_READ_FREQUENCY 20000000
#define SPI_TOUCH_FREQUENCY 2500000
