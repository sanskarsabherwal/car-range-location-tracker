// display.cpp: the 2.8" ILI9341 screen: range, fuel, trip MPG and alert icon (E6).

#include "display.h"

#include <Arduino.h>
#include <TFT_eSPI.h>

#include "pins.h"

// Landscape, 320 x 240 px (TFT_eSPI setRotation(): 1 = landscape)
#define SCREEN_ROTATION 1

// TFT_eSPI built-in font numbers (loaded in tft_setup.h)
#define FONT_SMALL 2   // 16 px
#define FONT_MEDIUM 4  // 26 px
#define FONT_DIGITS 7  // 48 px 7-segment digits; E6 asks for range digits at least 40 px

// Layout, px, for 320 x 240 landscape (our choice). Text is placed by its centre point.
#define RANGE_LABEL_Y 20
#define RANGE_VALUE_Y 75
#define LOWER_LABEL_Y 135
#define LOWER_VALUE_Y 170
#define LEFT_COLUMN_X 80    // fuel, centre of the left half
#define RIGHT_COLUMN_X 240  // trip MPG, centre of the right half
#define DEVICE_ID_Y 225
// Low range icon: a triangle in the top-right corner
#define ALERT_CENTRE_X 290
#define ALERT_CENTRE_Y 30
#define ALERT_HALF_SIZE 20

static TFT_eSPI tft;

// Draws `text` centred at (x, y), first clearing the area the widest value `widest` would
// take, so a shorter new value leaves no trace of the old one.
static void drawValue(const char* text, const char* widest, int x, int y, int font,
                      uint16_t colour) {
    tft.setTextColor(colour, TFT_BLACK);
    tft.setTextPadding(tft.textWidth(widest, font));
    tft.drawString(text, x, y, font);
    tft.setTextPadding(0);
}

// Draws or clears the low range icon (E8)
static void drawAlert(bool show) {
    int left = ALERT_CENTRE_X - ALERT_HALF_SIZE;
    int right = ALERT_CENTRE_X + ALERT_HALF_SIZE;
    int top = ALERT_CENTRE_Y - ALERT_HALF_SIZE;
    int bottom = ALERT_CENTRE_Y + ALERT_HALF_SIZE;
    if (!show) {
        tft.fillRect(left, top, right - left + 1, bottom - top + 1, TFT_BLACK);
        return;
    }
    tft.fillTriangle(ALERT_CENTRE_X, top, left, bottom, right, bottom, TFT_RED);
    tft.setTextColor(TFT_BLACK, TFT_RED);
    tft.drawString("!", ALERT_CENTRE_X, ALERT_CENTRE_Y + ALERT_HALF_SIZE / 2, FONT_SMALL);
}

void displayBegin(const char* deviceId) {
    // Chip select HIGH before any SPI use, so the screen does not listen by accident
    // (CLAUDE.md). TODO(sanskar): also set the touch CS HIGH here once touch is wired.
    pinMode(TFT_CS, OUTPUT);
    digitalWrite(TFT_CS, HIGH);

    tft.init();
    tft.setRotation(SCREEN_ROTATION);
    tft.fillScreen(TFT_BLACK);
    tft.setTextDatum(MC_DATUM);

    // Labels never change, so they are drawn once
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    tft.drawString("RANGE (mi)", tft.width() / 2, RANGE_LABEL_Y, FONT_SMALL);
    tft.drawString("FUEL", LEFT_COLUMN_X, LOWER_LABEL_Y, FONT_SMALL);
    tft.drawString("TRIP MPG", RIGHT_COLUMN_X, LOWER_LABEL_Y, FONT_SMALL);
    tft.drawString(String("Device ID: ") + deviceId, tft.width() / 2, DEVICE_ID_Y, FONT_SMALL);

    displayUpdate(DisplayData{});
    Serial.println("Screen started");
}

void displayUpdate(const DisplayData& data) {
    char text[16];

    // Range: whole miles, red when low (E6, E8)
    if (data.hasRange) {
        snprintf(text, sizeof(text), "%d", (int)(data.rangeMi + 0.5f));
    } else {
        snprintf(text, sizeof(text), "---");
    }
    uint16_t rangeColour = data.hasRange && data.lowRange ? TFT_RED : TFT_WHITE;
    drawValue(text, "8888", tft.width() / 2, RANGE_VALUE_Y, FONT_DIGITS, rangeColour);
    drawAlert(data.hasRange && data.lowRange);

    // Fuel level, whole percent
    if (data.hasFuel) {
        snprintf(text, sizeof(text), "%d%%", (int)(data.fuelPct + 0.5f));
    } else {
        snprintf(text, sizeof(text), "--");
    }
    drawValue(text, "100%", LEFT_COLUMN_X, LOWER_VALUE_Y, FONT_MEDIUM, TFT_WHITE);

    // Trip MPG, one decimal
    if (data.hasTripMpg) {
        snprintf(text, sizeof(text), "%.1f", data.tripMpg);
    } else {
        snprintf(text, sizeof(text), "--");
    }
    drawValue(text, "888.8", RIGHT_COLUMN_X, LOWER_VALUE_Y, FONT_MEDIUM, TFT_WHITE);
}
