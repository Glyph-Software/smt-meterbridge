#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/* Initialises SPI + the ST7789 panel in landscape (320 x 172). Backlight stays off. */
esp_err_t lcd_init(void);

/* Sends rows y .. y+h-1 of the screen (native-endian RGB565, LCD_H_RES x h) and waits until
 * the transfer has finished. The buffer is byte-swapped IN PLACE for the panel, so it must be
 * re-rendered before it is sent again. */
esp_err_t lcd_present_band(int y, int h, uint16_t *buf);

/* Backlight on/off (off at boot until the first complete frame). */
void lcd_backlight(bool on);
