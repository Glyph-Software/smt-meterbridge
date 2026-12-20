/*
 * Board selection. Pick the board in `idf.py menuconfig` -> "Airborne board", or build with the
 * board's defaults file (see README "Boards"). Host tests define the CONFIG_ symbol directly.
 */
#pragma once

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#if defined(CONFIG_AIRBORNE_BOARD_WS_C6_TOUCH_LCD_183)
#include "boards/ws_c6_touch_lcd_183.h"
#else
#include "boards/ws_c6_lcd_147.h"
#endif
