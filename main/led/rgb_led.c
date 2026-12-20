/*
 * RGB LED driver for the Waveshare ESP32-C6-LCD-1.47.
 *
 * From Waveshare's documentation and demo (see README sources):
 *   - Wiki "RGB light beads": RGB_Control = GPIO8; demo RGB.h: BLINK_GPIO 8, max_leds = 1
 *   - Demo's vendored espressif/led_strip 2.5.5: default model WS2812, pixel format GRB
 *     (bytes sent G, R, B, MSB first), 10 MHz RMT, T0H/T0L 0.3/0.9 us, T1H/T1L 0.9/0.3 us,
 *     280 us reset/latch.
 *   - Colour order: R,G,B on this board (RGB_LED_ORDER_RGB in board_pins.h). The demo's GRB
 *     default swaps red and green here; its rainbow demo hides that.
 * Uses ESP-IDF's built-in RMT TX driver with a bytes encoder (no extra components).
 */
#include "rgb_led.h"

#include "freertos/FreeRTOS.h"
#include "driver/rmt_tx.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_rom_sys.h"

#include "board_pins.h"

#define RMT_RES_HZ      (10 * 1000 * 1000)      /* 1 tick = 0.1 us */
#define US_TO_TICKS(us) ((uint16_t)((us) * RMT_RES_HZ / 1000000))
#define LATCH_US        300                     /* > 280 us reset used by led_strip */

static const char *TAG = "rgb_led";

#if !BOARD_HAS_RGB_LED
/* Board without an addressable LED: everything is a no-op. */
esp_err_t rgb_led_init(void) { ESP_LOGI(TAG, "no RGB LED on this board"); return ESP_OK; }
esp_err_t rgb_led_set(uint8_t r, uint8_t g, uint8_t b) { return ESP_OK; }
esp_err_t rgb_led_off(void) { return ESP_OK; }
#else
static rmt_channel_handle_t s_chan;
static rmt_encoder_handle_t s_enc;

esp_err_t rgb_led_init(void)
{
    const rmt_tx_channel_config_t chan_cfg = {
        .gpio_num = RGB_LED_PIN,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = RMT_RES_HZ,
        .mem_block_symbols = 48,
        .trans_queue_depth = 1,
    };
    ESP_RETURN_ON_ERROR(rmt_new_tx_channel(&chan_cfg, &s_chan), TAG, "rmt channel");
    const rmt_bytes_encoder_config_t enc_cfg = {
        .bit0 = { .level0 = 1, .duration0 = US_TO_TICKS(0.3), .level1 = 0, .duration1 = US_TO_TICKS(0.9) },
        .bit1 = { .level0 = 1, .duration0 = US_TO_TICKS(0.9), .level1 = 0, .duration1 = US_TO_TICKS(0.3) },
        .flags.msb_first = 1,
    };
    ESP_RETURN_ON_ERROR(rmt_new_bytes_encoder(&enc_cfg, &s_enc), TAG, "bytes encoder");
    ESP_RETURN_ON_ERROR(rmt_enable(s_chan), TAG, "rmt enable");
    ESP_RETURN_ON_ERROR(rgb_led_off(), TAG, "off");
    ESP_LOGI(TAG, "RGB LED off (GPIO%d) until local time is known", RGB_LED_PIN);
    return ESP_OK;
}

esp_err_t rgb_led_set(uint8_t r, uint8_t g, uint8_t b)
{
    ESP_RETURN_ON_FALSE(s_chan && s_enc, ESP_ERR_INVALID_STATE, TAG, "not initialised");
#if RGB_LED_ORDER_RGB
    const uint8_t px[3] = { r, g, b };                        /* this board's LED: R, G, B */
#else
    const uint8_t px[3] = { g, r, b };                        /* standard WS2812: G, R, B */
#endif
    const rmt_transmit_config_t tx_cfg = { .loop_count = 0 }; /* line idles low = latch */
    ESP_RETURN_ON_ERROR(rmt_transmit(s_chan, s_enc, px, sizeof(px), &tx_cfg), TAG, "transmit");
    ESP_RETURN_ON_ERROR(rmt_tx_wait_all_done(s_chan, 100), TAG, "wait");
    esp_rom_delay_us(LATCH_US);
    return ESP_OK;
}

esp_err_t rgb_led_off(void)
{
    return rgb_led_set(0, 0, 0);
}
#endif /* BOARD_HAS_RGB_LED */

static volatile bool s_test_requested;

void rgb_led_request_test(void) { s_test_requested = true; }

bool rgb_led_take_test_request(void)
{
    bool t = s_test_requested;
    s_test_requested = false;
    return t;
}
