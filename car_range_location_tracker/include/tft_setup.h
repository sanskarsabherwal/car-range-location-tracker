// tft_setup.h: TFT_eSPI settings for our screen. The library loads this instead of its own
// User_Setup.h, so the setup lives in our repo.

#pragma once

// Pin numbers
#include "pins.h"

// Screen controller chip (SparkFun COM-28379)
#define ILI9341_DRIVER

// Fonts, as listed in TFT_eSPI's User_Setup.h
#define LOAD_GLCD   // font 1: 8 px
#define LOAD_FONT2  // font 2: 16 px
#define LOAD_FONT4  // font 4: 26 px
#define LOAD_FONT7  // font 7: 48 px digits, for range (E6 wants at least 40 px)

// Touch isn't wired, so TOUCH_CS is left out on purpose. This silences the library's
// "TOUCH_CS pin not defined" warning so the build stays at zero warnings.
#define DISABLE_ALL_LIBRARY_WARNINGS

// SPI speeds, Hz (TFT_eSPI defaults)
#define SPI_FREQUENCY 27000000
#define SPI_READ_FREQUENCY 20000000
#define SPI_TOUCH_FREQUENCY 2500000
