/*
 * Minimal password-protected web OTA (adapted from the airborne-pin weather display).
 *
 *   GET  /        upload page (current version, file picker, progress bar)
 *   POST /update  raw firmware image (build/smart_meter_display.bin) as the request body
 *
 * Both require HTTP Basic auth (user "ota", password OTA_PASSWORD from the git-ignored
 * main/config/ota_secrets.h). Without that file the server is not started.
 * The page is reachable as http://<MDNS_HOSTNAME>.local/ (main/net/mdns_lite.c).
 *
 * Safety: the image is written to the inactive OTA slot while the current firmware keeps
 * running; it must be a valid ESP32-C6 app with this project's name and this board's ID, and
 * esp_ota_end() verifies its SHA-256. After the reboot the new firmware is only kept if it
 * reaches Wi-Fi with this server running (ota_confirm_if_pending); otherwise the bootloader
 * rolls back (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    OTA_IDLE,
    OTA_RECEIVING,
    OTA_REBOOTING,
    OTA_FAILED,
} ota_phase_t;

typedef struct {
    ota_phase_t phase;
    int percent;
    char message[40];      /* failure reason (upper case, for the LCD) */
    int64_t phase_since_us;
} ota_status_t;

bool ota_configured(void);

/* Starts the HTTP server (call once; safe before the network is up). */
bool ota_server_start(void);

/* If this firmware was just installed by OTA, marks it valid (cancels rollback). */
void ota_confirm_if_pending(void);

/* If this firmware is still pending verification after `timeout_s` since boot,
 * rolls back to the previous firmware and reboots. Call periodically. */
void ota_rollback_check(int timeout_s);

void ota_get_status(ota_status_t *out);

#ifdef __cplusplus
}
#endif
