/*
 * Application settings (no secrets here: the SMT login goes in main/config/smt_secrets.h).
 */
#pragma once

/* ---------------- Smart Meter Texas ---------------- */

/* On-demand meter reads ("adaptive" cadence). SMT throttles these per meter (community reports:
 * about 1-2 per hour). Reads are requested every SMT_READ_FAST_S; when SMT ignores or refuses a
 * request, the pace drops to SMT_READ_SLOW_S for SMT_SLOW_HOLD_S, then tries the fast pace again. */
#define SMT_READ_FAST_S         (30 * 60)
#define SMT_READ_SLOW_S         (60 * 60)
#define SMT_SLOW_HOLD_S         (6 * 3600)

/* After a request, poll for the result every 15 s, up to 20 times (5 min), as the SMT web app
 * and the Home Assistant integration do. */
#define SMT_ODR_POLL_S          15
#define SMT_ODR_POLLS           20

/* Back-off after network/server failures: 1, 5, 15, then every 60 min. */
#define SMT_NET_BACKOFF_S       { 60, 5 * 60, 15 * 60, 60 * 60 }
/* Wrong username/password: try again only after this long (avoids locking the account). */
#define SMT_AUTH_RETRY_S        (6 * 3600)
/* Login answered 403 (SMT rate limit / brute-force protection). */
#define SMT_LOCKED_RETRY_S      (60 * 60)

/* 15-minute interval history: re-ask every 3 h until yesterday's data is available
 * (every 30 min while there is no history at all). */
#define SMT_HIST_RETRY_S        (3 * 3600)
#define SMT_HIST_RETRY_EMPTY_S  (30 * 60)

/* Data age shown as "stale" (amber dot) on the display. */
#define SMT_STALE_AFTER_S       (2 * 3600)

#define SMT_HTTP_TIMEOUT_MS     20000
#define SMT_BODY_MAX            (32 * 1024)  /* largest accepted response (7 days of intervals ~10 KB) */

/* ---------------- Display ---------------- */

/* Seconds each page stays on screen while rotating (pages without data are skipped). */
#define UI_PAGE_NOW_S           12
#define UI_PAGE_DAY_S           9
#define UI_PAGE_WEEK_S          9
#define UI_PAGE_PAIR_S          15
#define UI_QR_BUTTON_S          120   /* BOOT button: show the QR code (and open pairing) this long */
#define BOOT_BUTTON_GPIO        9     /* BOOT button on the Waveshare ESP32-C6-LCD boards, active low */

/* Load scale for the power bar and colours (kW at the full bar). */
#define UI_POWER_FULL_SCALE_W   6000

/* The frame is rendered in horizontal bands of this many rows (4 bands for 172 rows), so the
 * renderer needs a 320 x 43 buffer (27.5 KB) instead of a full 110 KB frame: Matter, Wi-Fi,
 * BLE and TLS need the rest of the ESP32-C6's RAM. */
#define UI_BAND_ROWS            43
/* Cache for rasterised text, reused by every band and by frames that only change a clock digit. */
#define UI_MASK_CACHE_BYTES     (16 * 1024)

/* ---------------- Clock ---------------- */

#define TIME_NTP_SERVER         "pool.ntp.org"
/* America/Chicago (Oncor's service area): CST = UTC-6, CDT from the 2nd Sunday of March to the
 * 1st Sunday of November. SMT reports times in this zone. */
#define TIME_POSIX_TZ           "CST6CDT,M3.2.0,M11.1.0"

/* ---------------- Matter: Electrical Energy Tariff ----------------
 * All-in price per kWh (retail energy charge + Oncor TDSP delivery charge), published by the
 * Electrical Energy Tariff endpoint (Commodity Price cluster) in US dollars with
 * TARIFF_DECIMALS decimal places. 0 = unknown (CurrentPrice is reported as null).
 * Smart Meter Texas doesn't provide prices: these come from the bill / Electricity Facts Label.
 *   energy charge   6.70   cents/kWh
 *   TDSP delivery   6.8673 cents/kWh
 *   total          13.5673 cents/kWh = $0.135673  ->  135673 with 6 decimals
 * The fixed TDSP charge ($4.06 per billing cycle) is not per kWh, so it isn't included:
 * Matter's CurrentPrice has no field for a fixed monthly charge. */
#define TARIFF_PRICE_PER_KWH      135673
#define TARIFF_DECIMALS           6
#define TARIFF_CURRENCY_ISO4217   840     /* USD */

/* ---------------- Matter: test value ----------------
 * > 0: ActivePower is always reported as this many watts (real readings are ignored for
 * Matter; the display still shows the real data). For checking what Apple Home shows.
 * 0 = normal operation. */
#define MATTER_TEST_POWER_W       0
#define MATTER_NODE_LABEL         "MeterBridge"   /* Basic Information NodeLabel (max 32 chars) */

/* ---------------- Web OTA + network name ----------------
 * Firmware update page: http://<MDNS_HOSTNAME>.local/ (user "ota", password in the git-ignored
 * main/config/ota_secrets.h). The name is answered by a small mDNS responder that runs next to
 * Matter's own mDNS (which advertises the device under a MAC-based name). Letters, digits, '-'. */
#define MDNS_HOSTNAME             "meterbridge"
/* A firmware installed by OTA must reach Wi-Fi (with the update server running) within this
 * long after booting, otherwise the bootloader goes back to the previous firmware. */
#define OTA_CONFIRM_TIMEOUT_S     300
#define OTA_CONFIRM_TIMEOUT_TEXT  "5 minutes"
/* How long an OTA failure message stays on the display. */
#define OTA_FAIL_SHOW_S           20
