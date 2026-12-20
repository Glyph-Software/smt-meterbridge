#include "ota.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "mbedtls/base64.h"
#include "app_config.h"
#include "board_pins.h"

/* The OTA password comes from the git-ignored main/config/ota_secrets.h (CMake defines
 * HAVE_OTA_SECRETS only when it exists). It is never logged. */
#ifdef HAVE_OTA_SECRETS
#include "ota_secrets.h"
#endif
#ifndef OTA_PASSWORD
#define OTA_PASSWORD ""
#endif
#define OTA_USER "ota"

static const char *TAG = "ota";

/* Board marker compiled into every image. The upload handler searches the incoming file for it
 * and refuses firmware built for a different board (e.g. a 1.47" image on the 1.83" board).
 * The two magic words make it unique; the scanner reads them from this object at run time
 * (volatile), so the byte pattern exists only once in the binary. */
typedef struct { uint32_t magic[2]; char id[24]; } board_mark_t;
_Static_assert(sizeof(BOARD_ID) <= 24, "BOARD_ID too long");
static const volatile board_mark_t s_board_mark = { { 0xA1B0A2D7u, 0x5C3E9F14u }, BOARD_ID };

typedef struct {
    uint8_t carry[31];      /* tail of the previous chunk, for markers split across chunks */
    size_t carry_len;
    bool found;
    char id[24];
} mark_scan_t;

static void mark_pattern(uint8_t pat[8])
{
    uint32_t m[2] = { s_board_mark.magic[0], s_board_mark.magic[1] };
    memcpy(pat, m, 8);
}

static void mark_search(mark_scan_t *ms, const uint8_t *p, size_t n, const uint8_t pat[8])
{
    for (size_t i = 0; !ms->found && i + sizeof(board_mark_t) <= n; i++) {
        if (p[i] == pat[0] && memcmp(p + i, pat, 8) == 0) {
            memcpy(ms->id, p + i + 8, sizeof(ms->id));
            ms->id[sizeof(ms->id) - 1] = 0;
            ms->found = true;
        }
    }
}

static void mark_feed(mark_scan_t *ms, const uint8_t *p, size_t n)
{
    if (ms->found || n == 0) return;
    uint8_t pat[8];
    mark_pattern(pat);
    uint8_t joint[31 + 31];                   /* carry + start of this chunk */
    size_t head = n < 31 ? n : 31;
    memcpy(joint, ms->carry, ms->carry_len);
    memcpy(joint + ms->carry_len, p, head);
    mark_search(ms, joint, ms->carry_len + head, pat);
    mark_search(ms, p, n, pat);
    if (n >= 31) {
        memcpy(ms->carry, p + n - 31, 31);
        ms->carry_len = 31;
    } else {                                  /* short chunk: keep the last 31 bytes overall */
        size_t keep = ms->carry_len + n > 31 ? 31 : ms->carry_len + n;
        memmove(joint, joint + (ms->carry_len + n - keep), keep);
        memcpy(ms->carry, joint, keep);
        ms->carry_len = keep;
    }
}

static SemaphoreHandle_t s_lock;
static ota_status_t s_status;
static char s_expected_auth[128];     /* "Basic <base64(user:pass)>" */
static bool s_upload_busy;

bool ota_configured(void)
{
    return strlen(OTA_PASSWORD) >= 8;
}

static void set_status(ota_phase_t phase, int percent, const char *msg)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_status.phase != phase) s_status.phase_since_us = esp_timer_get_time();
    s_status.phase = phase;
    s_status.percent = percent;
    snprintf(s_status.message, sizeof(s_status.message), "%s", msg ? msg : "");
    xSemaphoreGive(s_lock);
}

void ota_get_status(ota_status_t *out)
{
    if (!s_lock) { memset(out, 0, sizeof(*out)); return; }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_lock);
}

/* ---------- auth ---------- */

static bool ct_equal(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    unsigned char diff = (unsigned char)(la != lb);
    for (size_t i = 0; i < la && i < lb; i++) diff |= (unsigned char)(a[i] ^ b[i]);
    return diff == 0;
}

static bool check_auth(httpd_req_t *req)
{
    char hdr[160] = { 0 };
    size_t len = httpd_req_get_hdr_value_len(req, "Authorization");
    bool ok = len > 0 && len < sizeof(hdr) &&
              httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) == ESP_OK &&
              ct_equal(hdr, s_expected_auth);
    if (!ok) {
        if (len > 0) {
            ESP_LOGW(TAG, "rejected request with wrong credentials");
            vTaskDelay(pdMS_TO_TICKS(1000));   /* slow down password guessing */
        }
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"MeterBridge OTA\", charset=\"UTF-8\"");
        httpd_resp_set_type(req, "text/plain");
        httpd_resp_sendstr(req, "Authentication required\n");
    }
    return ok;
}

/* ---------- upload page ---------- */

static const char PAGE_HEAD[] =
    "<!doctype html><html><head><meta charset=utf-8><meta name=viewport content='width=device-width'>"
    "<title>Smart Meter Texas MeterBridge - update</title><style>"
    "body{font:15px system-ui,sans-serif;max-width:34em;margin:2em auto;padding:0 1em;color:#1c2430}"
    "code{background:#eef1f5;padding:1px 4px;border-radius:4px}"
    "progress{width:100%;height:1.2em}button{font:inherit;padding:.4em 1.2em}"
    "#msg{margin-top:1em;white-space:pre-wrap}</style></head><body>"
    "<h2>Smart Meter Texas MeterBridge &ndash; firmware update</h2>";

static const char PAGE_TAIL[] =
    "<p>Choose <code>build/smart_meter_display.bin</code> from <code>idf.py build</code>.</p>"
    "<input type=file id=f accept='.bin'> <button onclick='up()'>Upload &amp; install</button>"
    "<p><progress id=p value=0 max=100></progress></p><div id=msg></div>";

static const char PAGE_SCRIPT[] =
    "<script>"
    "function up(){var f=document.getElementById('f').files[0],m=document.getElementById('msg'),"
    "p=document.getElementById('p');if(!f){m.textContent='Pick a .bin file first.';return;}"
    "var x=new XMLHttpRequest();x.open('POST','/update');"
    "x.setRequestHeader('Content-Type','application/octet-stream');"
    "x.upload.onprogress=function(e){if(e.lengthComputable)p.value=100*e.loaded/e.total;};"
    "x.onload=function(){m.textContent=x.responseText;if(x.status==200){"
    "setTimeout(function(){location.reload();},30000);}};"
    "x.onerror=function(){m.textContent='Upload failed (connection error).';};"
    "m.textContent='Uploading '+f.name+' ('+f.size+' bytes)...';x.send(f);}"
        "</script></body></html>";

static esp_err_t page_get(httpd_req_t *req)
{
    if (!check_auth(req)) return ESP_OK;
    const esp_app_desc_t *d = esp_app_get_description();
    const esp_partition_t *run = esp_ota_get_running_partition();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    char info[640];
    snprintf(info, sizeof(info),
             "<p>Board <b>" BOARD_NAME "</b> (<code>" BOARD_ID "</code>)<br>"
             "Running <b>%s</b> version <b>%s</b>, built %s %s, ESP-IDF %s<br>"
             "Slot <code>%s</code>; updates go to <code>%s</code> (%u KB max).<br>"
             "Only firmware built for this board is accepted.<br>"
             "Address: <code>http://" MDNS_HOSTNAME ".local/</code></p>",
             d->project_name, d->version, d->date, d->time, d->idf_ver,
             run ? run->label : "?", next ? next->label : "?", next ? (unsigned)(next->size / 1024) : 0);
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr_chunk(req, PAGE_HEAD);
    httpd_resp_sendstr_chunk(req, info);
    httpd_resp_sendstr_chunk(req, PAGE_TAIL);
    httpd_resp_sendstr_chunk(req, PAGE_SCRIPT);
    return httpd_resp_sendstr_chunk(req, NULL);
}

/* ---------- upload ---------- */

static void reboot_cb(void *arg) { esp_restart(); }

static esp_err_t fail(httpd_req_t *req, const char *http_status, const char *lcd_msg, const char *detail)
{
    ESP_LOGW(TAG, "update rejected: %s", detail);
    set_status(OTA_FAILED, 0, lcd_msg);
    httpd_resp_set_status(req, http_status);
    httpd_resp_set_type(req, "text/plain");
    char body[160];
    snprintf(body, sizeof(body), "Update failed: %s\nThe current firmware is still running.\n", detail);
    httpd_resp_sendstr(req, body);
    return ESP_OK;
}

/* Checks the image header and app descriptor at the start of an upload. */
static const char *validate_header(const uint8_t *buf, size_t len)
{
    const size_t need = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);
    if (len < need) return "file too small to be firmware";
    const esp_image_header_t *h = (const esp_image_header_t *)buf;
    if (h->magic != ESP_IMAGE_HEADER_MAGIC) return "not an ESP firmware image (bad magic byte)";
    if (h->chip_id != ESP_CHIP_ID_ESP32C6) return "image is not built for ESP32-C6";
    const esp_app_desc_t *d = (const esp_app_desc_t *)(buf + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t));
    if (d->magic_word != ESP_APP_DESC_MAGIC_WORD) return "not an application image (is this the bootloader?)";
    if (strncmp(d->project_name, esp_app_get_description()->project_name, sizeof(d->project_name)) != 0) {
        return "image is from a different project";
    }
    ESP_LOGI(TAG, "incoming image: %.32s version %.32s built %.16s %.16s",
             d->project_name, d->version, d->date, d->time);
    return NULL;
}

static esp_err_t update_post(httpd_req_t *req)
{
    if (!check_auth(req)) return ESP_OK;
    if (s_upload_busy) return fail(req, "409 Conflict", "ANOTHER UPLOAD RUNNING", "another upload is in progress");

    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    const size_t total = req->content_len;
    if (!part) return fail(req, "500 Internal Server Error", "NO OTA SLOT", "no OTA partition available");
    if (total == 0) return fail(req, "411 Length Required", "EMPTY UPLOAD", "empty upload or missing Content-Length");
    if (total > part->size) return fail(req, "413 Payload Too Large", "FILE TOO LARGE", "image is larger than the OTA slot");

    const size_t BUF = 4096;
    uint8_t *buf = malloc(BUF);
    if (!buf) return fail(req, "500 Internal Server Error", "OUT OF MEMORY", "out of memory");
    s_upload_busy = true;
    set_status(OTA_RECEIVING, 0, NULL);
    ESP_LOGI(TAG, "receiving %u bytes into %s", (unsigned)total, part->label);

    esp_ota_handle_t h = 0;
    bool begun = false;
    size_t got = 0, head = 0;      /* `head` bytes buffered before the header check */
    const char *err = NULL;
    const char *lcd = "UPLOAD FAILED";
    int64_t t0 = esp_timer_get_time();
    static mark_scan_t ms;          /* only one upload at a time (s_upload_busy) */
    static char board_err[112];
    memset(&ms, 0, sizeof(ms));

    while (got < total && !err) {
        size_t want = total - got;
        if (!begun) want = want < BUF - head ? want : BUF - head;
        else        want = want < BUF ? want : BUF;
        int r = httpd_req_recv(req, (char *)buf + (begun ? 0 : head), want);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) { err = "connection lost during upload"; break; }
        mark_feed(&ms, buf + (begun ? 0 : head), (size_t)r);
        if (ms.found && strcmp(ms.id, BOARD_ID) != 0) {
            snprintf(board_err, sizeof(board_err), "firmware is for board \"%.23s\", this board is \"%s\"",
                     ms.id, BOARD_ID);
            err = board_err; lcd = "WRONG BOARD";
            break;
        }
        got += r;
        if (!begun) {
            head += r;
            if (head < 512 && got < total) continue;   /* wait for enough bytes to check the header */
            if ((err = validate_header(buf, head)) != NULL) { lcd = "INVALID FIRMWARE FILE"; break; }
            if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &h) != ESP_OK) { err = "could not start OTA"; break; }
            begun = true;
            if (esp_ota_write(h, buf, head) != ESP_OK) { err = "flash write failed"; break; }
        } else if (esp_ota_write(h, buf, r) != ESP_OK) {
            err = "flash write failed";
            break;
        }
        set_status(OTA_RECEIVING, (int)(got * 100 / total), NULL);
        vTaskDelay(1);   /* let IDLE (task watchdog) and the UI run between flash writes */
    }
    free(buf);

    if (!err && !ms.found) {
        err = "no board ID in the image (built for another board, or by firmware without web OTA)";
        lcd = "WRONG BOARD";
    }
    if (!err && begun) {
        esp_err_t e = esp_ota_end(h);       /* verifies the image (segments + SHA-256) */
        begun = false;
        if (e == ESP_ERR_OTA_VALIDATE_FAILED) { err = "image verification failed (corrupt or truncated)"; lcd = "INVALID FIRMWARE FILE"; }
        else if (e != ESP_OK) err = "could not finalise the update";
        else if (esp_ota_set_boot_partition(part) != ESP_OK) err = "could not select the new firmware";
    }
    if (begun) esp_ota_abort(h);
    s_upload_busy = false;
    if (err) return fail(req, "400 Bad Request", lcd, err);

    ESP_LOGI(TAG, "update written to %s and verified (%u bytes, %lld ms); rebooting",
             part->label, (unsigned)total, (esp_timer_get_time() - t0) / 1000);
    set_status(OTA_REBOOTING, 100, NULL);
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_sendstr(req, "Update verified and installed. Rebooting into the new firmware...\n"
                            "If it can't reach Wi-Fi within " OTA_CONFIRM_TIMEOUT_TEXT " it rolls back automatically.\n");
    const esp_timer_create_args_t ta = { .callback = reboot_cb, .name = "ota_reboot" };
    esp_timer_handle_t t;
    if (esp_timer_create(&ta, &t) == ESP_OK) esp_timer_start_once(t, 1500 * 1000);
    else esp_restart();
    return ESP_OK;
}

/* ---------- lifecycle ---------- */

bool ota_server_start(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (!ota_configured()) {
        ESP_LOGW(TAG, "main/config/ota_secrets.h missing or OTA_PASSWORD shorter than 8 chars: web OTA disabled");
        return false;
    }
    char userpass[96];
    snprintf(userpass, sizeof(userpass), "%s:%s", OTA_USER, OTA_PASSWORD);
    size_t olen = 0;
    strcpy(s_expected_auth, "Basic ");
    if (mbedtls_base64_encode((unsigned char *)s_expected_auth + 6, sizeof(s_expected_auth) - 6, &olen,
                              (const unsigned char *)userpass, strlen(userpass)) != 0) {
        memset(userpass, 0, sizeof(userpass));
        return false;
    }
    memset(userpass, 0, sizeof(userpass));

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    /* Small footprint: Matter, BLE, TLS and the display share the C6's RAM, and lwIP has only
     * CONFIG_LWIP_MAX_SOCKETS (10) sockets for this server, the SMT client and mDNS. */
    cfg.stack_size = 6144;
    cfg.max_open_sockets = 3;
    cfg.max_uri_handlers = 4;
    cfg.recv_wait_timeout = 10;
    cfg.lru_purge_enable = true;
    httpd_handle_t srv = NULL;
    if (httpd_start(&srv, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "HTTP server failed to start");
        return false;
    }
    const httpd_uri_t page = { .uri = "/", .method = HTTP_GET, .handler = page_get };
    const httpd_uri_t upd = { .uri = "/update", .method = HTTP_POST, .handler = update_post };
    httpd_register_uri_handler(srv, &page);
    httpd_register_uri_handler(srv, &upd);
    ESP_LOGI(TAG, "web OTA ready on port %d (user \"%s\", password not logged)", cfg.server_port, OTA_USER);
    return true;
}

static bool pending_verify(void)
{
    esp_ota_img_states_t st;
    const esp_partition_t *run = esp_ota_get_running_partition();
    return run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
}

void ota_confirm_if_pending(void)
{
    if (pending_verify()) {
        esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "new firmware confirmed (Wi-Fi + OTA server OK); rollback cancelled");
    }
}

void ota_rollback_check(int timeout_s)
{
    static bool done;
    if (done || esp_timer_get_time() < (int64_t)timeout_s * 1000000) return;
    done = true;
    if (pending_verify()) {
        ESP_LOGE(TAG, "new firmware not confirmed within %d s: rolling back", timeout_s);
        esp_ota_mark_app_invalid_rollback_and_reboot();
    }
}
