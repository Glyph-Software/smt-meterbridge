/*
 * Smart Meter Texas MeterBridge: smart meter display + Matter electrical sensor (Waveshare ESP32-C6-LCD-1.47).
 *
 * Tasks: the Matter stack (Wi-Fi, BLE pairing, attribute reporting), the SMT client
 * (main/smt/smt_client.c), and this UI loop, which builds the page state from the client's
 * snapshot and redraws the LCD in bands whenever something visible changes.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "qrcode.h"

extern "C" {
#include "app_config.h"
#include "board_pins.h"
#include "gfx.h"
#include "lcd.h"
#include "mdns_lite.h"
#include "net.h"
#include "ota.h"
#include "pm_ui.h"
#include "rgb_led.h"
#include "smt_client.h"
}
#include "matter_meter.h"

static const char *TAG = "app";

static uint16_t *s_band;
static pm_ui_state_t s_ui;
static smt_status_t s_st;           /* snapshot of the SMT client (large: kept off the stack) */

/* ---------------- BOOT button ---------------- */

static volatile bool s_btn_pressed;
static volatile int64_t s_btn_last_us;

static void IRAM_ATTR btn_isr(void *)
{
    int64_t t = esp_timer_get_time();
    if (t - s_btn_last_us > 300000) s_btn_pressed = true;      /* 300 ms debounce */
    s_btn_last_us = t;
}

static void button_init(void)
{
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << BOOT_BUTTON_GPIO;
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    io.intr_type = GPIO_INTR_NEGEDGE;
    esp_err_t e = gpio_config(&io);
    if (e == ESP_OK) {
        e = gpio_install_isr_service(0);
        if (e == ESP_ERR_INVALID_STATE) e = ESP_OK;            /* already installed elsewhere */
    }
    if (e == ESP_OK) e = gpio_isr_handler_add((gpio_num_t)BOOT_BUTTON_GPIO, btn_isr, nullptr);
    if (e != ESP_OK) ESP_LOGW(TAG, "BOOT button unavailable: %s", esp_err_to_name(e));
}

/* ---------------- QR code ---------------- */

static uint8_t s_qr[45 * 45];      /* up to QR version 7 */
static int s_qr_size;

static void qr_capture(esp_qrcode_handle_t q)
{
    int n = esp_qrcode_get_size(q);
    if (n <= 0 || n > 45) return;
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) s_qr[y * n + x] = esp_qrcode_get_module(q, x, y) ? 1 : 0;
    s_qr_size = n;
}

/* ---------------- drawing ---------------- */

static void present(const pm_ui_state_t *s)
{
    int64_t t0 = esp_timer_get_time();
    mcache_frame_begin();
    for (int y = 0; y < LCD_V_RES; y += UI_BAND_ROWS) {
        int h = LCD_V_RES - y < UI_BAND_ROWS ? LCD_V_RES - y : UI_BAND_ROWS;
        canvas_t c = { s_band, LCD_H_RES, h, y };
        pm_ui_render(&c, s);
        lcd_present_band(y, h, s_band);
    }
    mcache_frame_end();
    static bool first = true;
    if (first) {
        lcd_backlight(true);
        first = false;
    }
    ESP_LOGD(TAG, "frame %d ms", (int)((esp_timer_get_time() - t0) / 1000));
}

/* Firmware update in progress (or just failed): replaces the normal pages. */
static bool build_ota(pm_ui_state_t *u)
{
    ota_status_t ota;
    ota_get_status(&ota);
    bool recent_fail = ota.phase == OTA_FAILED &&
                       esp_timer_get_time() - ota.phase_since_us < (int64_t)OTA_FAIL_SHOW_S * 1000000;
    if (ota.phase != OTA_RECEIVING && ota.phase != OTA_REBOOTING && !recent_fail) return false;
    u->page = PM_PAGE_MESSAGE;
    u->page_index = 0;
    u->page_count = 0;
    u->dot = PM_DOT_NONE;
    u->msg_error = false;
    u->msg_line1[0] = 0;
    if (ota.phase == OTA_RECEIVING) {
        u->show_progress = true;
        u->progress = ota.percent;
        snprintf(u->msg_title, sizeof(u->msg_title), "UPDATING FIRMWARE");
        snprintf(u->msg_line2, sizeof(u->msg_line2), "DO NOT UNPLUG");
    } else if (ota.phase == OTA_REBOOTING) {
        u->show_progress = true;
        u->progress = 100;
        snprintf(u->msg_title, sizeof(u->msg_title), "UPDATE INSTALLED");
        snprintf(u->msg_line2, sizeof(u->msg_line2), "REBOOTING - DO NOT UNPLUG");
    } else {
        snprintf(u->msg_title, sizeof(u->msg_title), "FIRMWARE UPDATE FAILED");
        snprintf(u->msg_line1, sizeof(u->msg_line1), "%s", ota.message);
        snprintf(u->msg_line2, sizeof(u->msg_line2), "THE CURRENT FIRMWARE KEEPS RUNNING");
        u->msg_error = true;
    }
    return true;
}

static void fmt_time(time_t t, char *buf, int len)
{
    struct tm lt;
    localtime_r(&t, &lt);
    pm_fmt_clock(lt.tm_hour, lt.tm_min, buf, len);
}

static void show_message(const char *title, const char *l1, const char *l2, bool error)
{
    memset(&s_ui, 0, sizeof(s_ui));
    s_ui.page = PM_PAGE_MESSAGE;
    snprintf(s_ui.msg_title, sizeof(s_ui.msg_title), "%s", title);
    snprintf(s_ui.msg_line1, sizeof(s_ui.msg_line1), "%s", l1 ? l1 : "");
    snprintf(s_ui.msg_line2, sizeof(s_ui.msg_line2), "%s", l2 ? l2 : "");
    s_ui.msg_error = error;
    present(&s_ui);
}

/* ---------------- page state ---------------- */

typedef struct {
    pm_page_t page;
    int seconds;
} page_slot_t;

static void build_now(pm_ui_state_t *u, const smt_status_t *st, time_t now)
{
    const smt_meter_t *m = &st->meter;
    if (m->last.t) {
        u->have_meter = true;
        u->meter_kwh = m->last.kwh;
        fmt_time(m->last.t, u->read_time, sizeof(u->read_time));
    }
    int w, span;
    if (smt_meter_power_w(m, &w, &span)) {
        u->have_power = true;
        u->power_w = w;
        u->power_span_min = (span + 30) / 60;
    }
    double kwh;
    time_t since;
    if (smt_meter_today_kwh(m, now, &kwh, &since)) {
        u->have_today = true;
        u->today_kwh = (float)kwh;
        struct tm a, b;
        localtime_r(&since, &a);
        localtime_r(&now, &b);
        if (a.tm_hour || a.tm_min) pm_fmt_clock(a.tm_hour, a.tm_min, u->today_since, sizeof(u->today_since));
    }

    char next[12] = "";
    if (st->sched.next_read > now) fmt_time(st->sched.next_read, next, sizeof(next));
    bool stale = m->last.t && now - m->last.t > SMT_STALE_AFTER_S;

    /* hero message while there is no power value */
    if (!u->have_power) {
        if (!net_has_ip()) snprintf(u->hero_msg, sizeof(u->hero_msg), "WAITING FOR WI-FI");
        else if (!net_time_valid()) snprintf(u->hero_msg, sizeof(u->hero_msg), "SETTING THE CLOCK");
        else if (st->phase == SMT_PHASE_LOGIN) snprintf(u->hero_msg, sizeof(u->hero_msg), "SIGNING IN TO SMT");
        else if (st->phase == SMT_PHASE_READ) {
            snprintf(u->hero_msg, sizeof(u->hero_msg), "REQUESTING A METER READ");
            snprintf(u->hero_sub, sizeof(u->hero_sub), "SMART METER TEXAS TAKES UP TO 5 MIN");
        } else if (m->last.t) {
            snprintf(u->hero_msg, sizeof(u->hero_msg), "WAITING FOR A SECOND READ");
            snprintf(u->hero_sub, sizeof(u->hero_sub), "POWER IS THE CHANGE BETWEEN TWO READS");
        } else if (st->last_error[0]) {
            snprintf(u->hero_msg, sizeof(u->hero_msg), "%.31s", st->last_error);
        } else {
            snprintf(u->hero_msg, sizeof(u->hero_msg), "CONNECTING");
        }
    }

    /* status line */
    if (st->phase == SMT_PHASE_READ) {
        snprintf(u->status, sizeof(u->status), "READING THE METER...");
    } else if (stale) {
        long h = (long)(now - m->last.t) / 3600;
        snprintf(u->status, sizeof(u->status), "STALE - LAST READ %ld H AGO", h);
        u->status_warn = true;
    } else if (st->last_error[0] && st->sched.last != SMT_OUT_OK) {
        if (next[0]) snprintf(u->status, sizeof(u->status), "%.26s - NEXT %.8s", st->last_error, next);
        else snprintf(u->status, sizeof(u->status), "%s", st->last_error);
        u->status_warn = st->sched.last != SMT_OUT_IGNORED;
    } else if (next[0]) {
        snprintf(u->status, sizeof(u->status), "NEXT READ %s", next);
    }

    if (st->phase == SMT_PHASE_LOGIN || st->phase == SMT_PHASE_READ || st->phase == SMT_PHASE_HISTORY) u->dot = PM_DOT_BUSY;
    else if (stale) u->dot = PM_DOT_STALE;
    else if (st->last_attempt && st->sched.last != SMT_OUT_OK && st->sched.last != SMT_OUT_IGNORED) u->dot = PM_DOT_FAILED;
    else if (m->last.t) u->dot = PM_DOT_LIVE;
}

extern "C" void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS partition incompatible (left by previous firmware); erasing it");
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    ESP_LOGI(TAG, "Smart Meter Texas MeterBridge %s", esp_app_get_description()->version);

    rgb_led_init();                                       /* LED off (it may hold a colour from old firmware) */
    ESP_ERROR_CHECK(lcd_init());
    s_band = (uint16_t *)heap_caps_malloc(LCD_H_RES * UI_BAND_ROWS * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    void *arena = heap_caps_malloc(UI_MASK_CACHE_BYTES, MALLOC_CAP_INTERNAL);
    if (!s_band) { ESP_LOGE(TAG, "no memory for the display band"); return; }
    mcache_init(arena, arena ? UI_MASK_CACHE_BYTES : 0);
    show_message("STARTING", "", "", false);

    if (!matter_meter_start()) {
        show_message("MATTER FAILED TO START", "SEE THE SERIAL LOG", "", true);
        return;
    }
    net_time_init();
    smt_client_start();
    button_init();
    /* Web OTA at http://meterbridge.local/ : the mDNS responder runs beside Matter's own mDNS
     * (both share UDP 5353 via SO_REUSEADDR) and only answers for MDNS_HOSTNAME.local. */
    mdns_lite_start(MDNS_HOSTNAME);
    const bool ota_ready = ota_server_start();
    bool ota_confirmed = false;
    uint32_t last_ip = 0;
    ESP_LOGI(TAG, "free heap after start: %u bytes (min %u)", (unsigned)esp_get_free_heap_size(),
             (unsigned)esp_get_minimum_free_heap_size());

    char qr_text[128] = "";
    uint64_t last_hash = 0;
    int page_pos = 0;
    int64_t page_since = esp_timer_get_time();
    int64_t heap_log = 0;
    int64_t qr_until = 0;                 /* BOOT button: show the QR code until this time (us) */
    page_pos = 0;

    for (;;) {
        time_t now = time(NULL);

        uint32_t ip = net_sta_ipv4();
        if (ip != last_ip) {
            last_ip = ip;
            mdns_lite_set_ip(ip);
            if (ip && ota_ready) {
                const uint8_t *b = (const uint8_t *)&ip;
                ESP_LOGI(TAG, "firmware update page: http://" MDNS_HOSTNAME ".local/ (or http://%u.%u.%u.%u/)",
                         b[0], b[1], b[2], b[3]);
            }
        }
        if (ip && ota_ready && !ota_confirmed) {
            ota_confirm_if_pending();          /* new firmware reached Wi-Fi with OTA running: keep it */
            ota_confirmed = true;
        }
        ota_rollback_check(OTA_CONFIRM_TIMEOUT_S);   /* unconfirmed new firmware -> previous one */

        bool commissioned = matter_meter_commissioned();
        smt_client_get(&s_st);

        if (s_btn_pressed) {
            s_btn_pressed = false;
            if (qr_until) {                                   /* second press: back to the normal pages */
                qr_until = 0;
                matter_meter_close_pairing();
                ESP_LOGI(TAG, "BOOT button: QR code hidden");
            } else {
                qr_until = esp_timer_get_time() + (int64_t)UI_QR_BUTTON_S * 1000000;
                matter_meter_open_pairing(UI_QR_BUTTON_S);
                ESP_LOGI(TAG, "BOOT button: showing the QR code for %d s", UI_QR_BUTTON_S);
            }
        }
        if (qr_until && esp_timer_get_time() >= qr_until) qr_until = 0;
        bool show_qr = !commissioned || qr_until;

        if (show_qr && !qr_text[0]) {
            char manual[16];
            if (matter_meter_onboarding(qr_text, sizeof(qr_text), manual, sizeof(manual))) {
                esp_qrcode_config_t qcfg = {};
                qcfg.display_func = qr_capture;
                qcfg.max_qrcode_version = 7;
                qcfg.qrcode_ecc_level = ESP_QRCODE_ECC_MED;
                esp_qrcode_generate(&qcfg, qr_text);
                snprintf(s_ui.manual_code, sizeof(s_ui.manual_code), "%s", manual);
                ESP_LOGI(TAG, "pairing code %s, QR %s", manual, qr_text);
            }
        }

        /* which pages rotate */
        page_slot_t pages[5];
        int n = 0;
        if (show_qr) {
            /* not in a home, or the BOOT button was pressed: the pairing QR code is the only page */
            pages[n++] = { PM_PAGE_PAIR, UI_PAGE_PAIR_S };
        } else {
            if (!s_st.configured || s_st.auth_failed) pages[n++] = { PM_PAGE_MESSAGE, UI_PAGE_NOW_S };
            else {
                pages[n++] = { PM_PAGE_NOW, UI_PAGE_NOW_S };
                if (s_st.hist.n > 0) {
                    pages[n++] = { PM_PAGE_DAY, UI_PAGE_DAY_S };
                    pages[n++] = { PM_PAGE_WEEK, UI_PAGE_WEEK_S };
                }
            }
        }
        if (page_pos >= n) page_pos = 0;
        if (esp_timer_get_time() - page_since >= (int64_t)pages[page_pos].seconds * 1000000) {
            page_pos = (page_pos + 1) % n;
            page_since = esp_timer_get_time();
        }

        /* build the state (zeroed so the hash below only sees meaningful bytes) */
        char manual_keep[16];
        memcpy(manual_keep, s_ui.manual_code, sizeof(manual_keep));
        memset(&s_ui, 0, sizeof(s_ui));
        memcpy(s_ui.manual_code, manual_keep, sizeof(manual_keep));
        s_ui.page = pages[page_pos].page;
        s_ui.page_index = page_pos;
        s_ui.page_count = n;
        if (net_time_valid()) {
            matter_meter_clock_ready();               /* no-op after the first call */
            struct tm lt;
            localtime_r(&now, &lt);
            pm_fmt_clock(lt.tm_hour, lt.tm_min, s_ui.clock, sizeof(s_ui.clock));
            s_ui.today_ymd = smt_ymd(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
        }
        s_ui.hist = &s_st.hist;
        s_ui.qr = s_qr;
        s_ui.qr_size = s_qr_size;
        if (s_st.configured) build_now(&s_ui, &s_st, now);
        if (s_ui.page == PM_PAGE_MESSAGE) {
            s_ui.msg_error = true;
            if (!s_st.configured) {
                snprintf(s_ui.msg_title, sizeof(s_ui.msg_title), "SMT LOGIN NEEDED");
                snprintf(s_ui.msg_line1, sizeof(s_ui.msg_line1), "ADD MAIN/CONFIG/SMT_SECRETS.H");
                snprintf(s_ui.msg_line2, sizeof(s_ui.msg_line2), "WITH YOUR SMARTMETERTEXAS.COM LOGIN");
            } else {
                char next[12];
                fmt_time(s_st.sched.next_read, next, sizeof(next));
                snprintf(s_ui.msg_title, sizeof(s_ui.msg_title), "SMT LOGIN REJECTED");
                snprintf(s_ui.msg_line1, sizeof(s_ui.msg_line1), "CHECK USERNAME AND PASSWORD IN SMT_SECRETS.H");
                snprintf(s_ui.msg_line2, sizeof(s_ui.msg_line2), "NEXT TRY %s", next);
            }
        }
        if (s_ui.page == PM_PAGE_PAIR) s_ui.dot = PM_DOT_NONE;
        build_ota(&s_ui);

        /* redraw only when something visible changed */
        uint64_t h = mhash(MHASH_INIT, &s_ui, sizeof(s_ui));
        h = mhash(h, &s_st.hist, sizeof(s_st.hist));
        h = mhash(h, &s_qr_size, sizeof(s_qr_size));
        if (h != last_hash) {
            present(&s_ui);
            last_hash = h;
        }

        if (esp_timer_get_time() - heap_log > 10LL * 60 * 1000000) {
            heap_log = esp_timer_get_time();
            ESP_LOGI(TAG, "free heap %u bytes (min %u), largest block %u", (unsigned)esp_get_free_heap_size(),
                     (unsigned)esp_get_minimum_free_heap_size(),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}
