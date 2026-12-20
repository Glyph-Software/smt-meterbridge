/*
 * Waveshare ESP32-C6-LCD-1.47 — board definitions.
 *
 * Every value below was checked against Waveshare's own material
 * (see README.md "Sources" for URLs):
 *   - Wiki pin table "LCD Pin / ESP32C6": MOSI 6, SCLK 7, CS 14, DC 15, RST 21, BL 22
 *   - Wiki TF-card table: MISO 5, MOSI 6, SCLK 7, CS 4 (shares the SPI bus with the LCD)
 *   - Demo source ST7789.h / Display_ST7789.h: 172 x 320, Offset_X 34, Offset_Y 0,
 *     LCD_HOST SPI2_HOST, EXAMPLE_LCD_BK_LIGHT_ON_LEVEL 1
 *   - Demo source ST7789.c / Vernon_ST7789T.c / Display_ST7789.cpp: RGB565,
 *     display inversion on (0x21 INVON). Orientation and colour order: see below.
 */
#pragma once

#define BOARD_ID            "ws-c6-lcd-1.47"      /* checked by web OTA before installing */
#define BOARD_NAME          "Waveshare ESP32-C6-LCD-1.47"
/* Network name: MDNS_HOSTNAME in app_config.h (http://meterbridge.local/) */

/* SPI bus (shared with the TF card slot) */
#define LCD_SPI_HOST        SPI2_HOST
#define LCD_PIN_MOSI        6
#define LCD_PIN_SCLK        7
#define LCD_PIN_MISO        (-1)   /* LCD is write-only; GPIO5 is the TF card's MISO */

/* LCD control lines */
#define LCD_PIN_CS          14
#define LCD_PIN_DC          15
#define LCD_PIN_RST         21
#define LCD_PIN_BL          22
#define LCD_BL_ON_LEVEL     1

/* TF card chip-select: held high so the card stays off the shared bus */
#define SD_PIN_CS           4

/* Onboard addressable RGB LED: wiki "RGB_Control = GPIO8"; demo RGB.h BLINK_GPIO 8,
 * RGB.c led_strip .max_leds = 1. This firmware keeps it off. */
#define BOARD_HAS_RGB_LED   1
#define RGB_LED_PIN         8
#define RGB_LED_COUNT       1
/* Colour byte order on the wire. Standard WS2812 is G,R,B (0), but the LED fitted to this
 * board takes R,G,B (1). Evidence: with G,R,B the warm time-of-day colours showed as green on
 * the tested unit, and a third-party project for this board reports red/green swapped. The same
 * applies to Waveshare's ESP32-S3-Zero LED. Check with the "Test LED" button on the update page:
 * it should show red, then green, then blue. If red and green come out swapped, set this to 0. */
#define RGB_LED_ORDER_RGB   1

/*
 * Panel: ST7789 (Waveshare README says ST7789T), 240 x 320 RAM, 172 x 320 visible,
 * visible columns start at RAM column 34 (Waveshare Offset_X 34).
 *
 * This firmware uses LANDSCAPE 320 x 172. Orientation was derived from hardware
 * evidence plus Waveshare's Arduino driver (the factory firmware on the tested board):
 *   - Portrait MADCTL 0x00 (no MV/MX/MY) displayed correctly (non-mirrored) on the board.
 *   - Waveshare's Arduino LCD_Init() writes MADCTL 0x70 for its landscape mode, i.e.
 *     MV (row/column exchange) + MX (column flip) + ML (refresh order only).
 *   - MV plus exactly ONE of MX/MY is a 90-degree rotation of the correct portrait image;
 *     MV alone, or MV+MX+MY, would be mirrored. tools/host_render.c checks this.
 * With MV set, the 34-pixel offset moves to the row (y) axis.
 */
#define LCD_PANEL_W         172    /* native portrait width */
#define LCD_PANEL_H         320
#define LCD_PANEL_COL_OFS   34     /* first visible RAM column in portrait */
#define LCD_PANEL_ROW_OFS   0      /* first visible RAM row in portrait */
#define LCD_H_RES           320    /* logical landscape framebuffer */
#define LCD_V_RES           172
#define LCD_SWAP_XY         1      /* MADCTL.MV */
/* Set LCD_LANDSCAPE_FLIP to 1 to rotate the picture 180 degrees (uses MY instead of MX).
 * Both settings are non-mirrored; they differ in which long edge is "up". */
#define LCD_LANDSCAPE_FLIP  0
#define LCD_X_GAP           0      /* all 320 RAM rows visible, so no offset either way */
#define LCD_Y_GAP           34     /* 34 + 172 + 34 = 240: same both ways */
#define LCD_MIRROR_X        (!LCD_LANDSCAPE_FLIP)   /* MADCTL.MX, as in Waveshare's 0x70 */
#define LCD_MIRROR_Y        (LCD_LANDSCAPE_FLIP)    /* MADCTL.MY */

/* Waveshare's ESP-IDF demo uses 12 MHz and their Arduino demo uses 80 MHz. */
#define LCD_PIXEL_CLOCK_HZ  (40 * 1000 * 1000)

/* Colour settings. */
#define LCD_INVERT_COLORS   1      /* both Waveshare demos send INVON (0x21) */
/* RGB element order: Waveshare's Arduino driver (factory firmware on the tested board)
 * leaves MADCTL.BGR clear (RGB). Their ESP-IDF demo sets BGR, but its other MADCTL
 * choice (MX in portrait) was proven wrong on this hardware, so the Arduino driver wins.
 * If sky backgrounds look orange instead of blue, set this to 1. */
#define LCD_USE_BGR         0

/* Rectangular glass: UI keeps its original 320 x 172 layout. */
#define UI_CORNER_RADIUS    0
