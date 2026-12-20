#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/*
 * Onboard addressable RGB LED (WS2812-type, 1 pixel, GPIO 8).
 *
 * rgb_led_init() creates the RMT channel and immediately sends an all-zero pixel: an
 * addressable LED keeps its last colour through an ESP32 reset or reflash while powered,
 * so a colour left by earlier firmware would otherwise stay lit.
 */
esp_err_t rgb_led_init(void);
esp_err_t rgb_led_set(uint8_t r, uint8_t g, uint8_t b);
esp_err_t rgb_led_off(void);

/* Colour-order check, requested from the web page and run by the UI task (which owns the LED):
 * pure red, green, blue for 1 s each, then the normal colour again. */
void rgb_led_request_test(void);
bool rgb_led_take_test_request(void);
