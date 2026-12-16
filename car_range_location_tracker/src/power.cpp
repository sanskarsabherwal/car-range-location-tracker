// power.cpp: deep sleep while parked, waking on a timer for hb or on CAN traffic (E12).

#include "power.h"

#include <Arduino.h>
#include <driver/rtc_io.h>
#include <esp_sleep.h>

#include "config.h"
#include "error_log.h"
#include "pins.h"

// esp_sleep_enable_ext0_wakeup() level: wake while the pin is LOW
#define WAKE_LEVEL_LOW 0
// esp_sleep_enable_timer_wakeup() takes microseconds
#define US_PER_MS 1000ULL

WakeReason powerWakeReason() {
    switch (esp_sleep_get_wakeup_cause()) {
        case ESP_SLEEP_WAKEUP_TIMER:
            return WAKE_TIMER;
        case ESP_SLEEP_WAKEUP_EXT0:
            return WAKE_CAN;
        default:
            return WAKE_POWER_ON;
    }
}

void powerSleep() {
    // The next hb is due one period from now (E12)
    esp_err_t err = esp_sleep_enable_timer_wakeup(HEARTBEAT_PERIOD_MS * US_PER_MS);
    if (err != ESP_OK) {
        logError("power", "heartbeat wake not set", ERR_SLEEP_SETUP, esp_err_to_name(err), "");
    }

    // The TJA1051 drives RXD LOW for a dominant bit and HIGH while the bus is idle (datasheet
    // Table 4), so any CAN frame pulls CAN RX LOW. GPIO 32 is RTC_GPIO9, which ext0 can watch.
    err = esp_sleep_enable_ext0_wakeup((gpio_num_t)CAN_RX_PIN, WAKE_LEVEL_LOW);
    if (err != ESP_OK) {
        logError("power", "CAN wake not set", ERR_SLEEP_SETUP, esp_err_to_name(err), "");
    }
    // Holds the pin HIGH if the CAN Pal is unplugged, so a floating pin can't wake the board.
    // The transceiver drives RXD both ways, so the weak pull-up doesn't change bus readings.
    rtc_gpio_pullup_en((gpio_num_t)CAN_RX_PIN);
    rtc_gpio_pulldown_dis((gpio_num_t)CAN_RX_PIN);

    // CAN TX floats during sleep. The TJA1051's TXD has an internal pull-up (datasheet, TXD
    // IIL), so the car's bus stays recessive.
    Serial.println("Sleeping until the next heartbeat or CAN traffic");
    Serial.flush();
    esp_deep_sleep_start();
}
