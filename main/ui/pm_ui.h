/*
 * Power-meter screens for the 320 x 172 landscape LCD. Pure rendering: no I/O and no ESP-IDF
 * calls, so tools/host_render.c draws the same frames on a desktop. The canvas may be a band
 * of the screen (see gfx.h); the render function is then called once per band.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "gfx.h"
#include "smt_logic.h"

typedef enum {
    PM_PAGE_NOW,        /* current power, today's energy, meter register */
    PM_PAGE_DAY,        /* 15-minute bars for the newest full day */
    PM_PAGE_WEEK,       /* daily totals, last 7 days */
    PM_PAGE_PAIR,       /* Matter QR code + setup code */
    PM_PAGE_MESSAGE,    /* full-screen message (setup needed, fatal error) */
} pm_page_t;

typedef enum {
    PM_DOT_NONE,
    PM_DOT_LIVE,        /* green: latest read OK and recent */
    PM_DOT_BUSY,        /* blue: talking to Smart Meter Texas */
    PM_DOT_FAILED,      /* grey: latest attempt failed, data still recent */
    PM_DOT_STALE,       /* amber: data older than SMT_STALE_AFTER_S */
} pm_dot_t;

typedef struct {
    pm_page_t page;
    int  page_index, page_count;    /* rotation indicator in the top bar (count < 2 = hidden) */
    char clock[12];                 /* "11:07 PM", "" before the clock is set */
    pm_dot_t dot;
    bool demo;                      /* sample data: labelled as such */

    /* PM_PAGE_NOW */
    bool   have_power;
    int    power_w;                 /* average over power_span_min */
    int    power_span_min;
    bool   have_today;
    float  today_kwh;
    char   today_since[12];         /* "" = since midnight, else e.g. "9:30 AM" */
    bool   have_meter;
    double meter_kwh;               /* register value */
    char   read_time[12];           /* local time of that read, e.g. "10:32 PM" */
    char   hero_msg[32];            /* replaces the big number while there is no power value */
    char   hero_sub[44];
    char   status[44];              /* bottom line, e.g. "NEXT READ 11:02 PM" */
    bool   status_warn;             /* amber status line */

    /* PM_PAGE_DAY / PM_PAGE_WEEK */
    const smt_hist_t *hist;
    int    today_ymd;               /* for "YESTERDAY" and weekday labels */

    /* PM_PAGE_PAIR */
    const uint8_t *qr;              /* qr_size * qr_size modules, non-zero = dark */
    int    qr_size;
    char   manual_code[16];         /* e.g. "3497-011-2332" */

    /* PM_PAGE_MESSAGE */
    char   msg_title[32];
    char   msg_line1[48];
    char   msg_line2[48];
    bool   msg_error;
    /* Firmware update: progress layout (title, large percentage, bar, msg_line2) instead of
     * the icon + two lines. */
    bool   show_progress;
    int    progress;                /* 0..100 */
} pm_ui_state_t;

/* Renders the page into c (a full frame or a band of it). Call mcache_frame_begin() before
 * the first band and mcache_frame_end() after the last one. */
void pm_ui_render(canvas_t *c, const pm_ui_state_t *s);

/* Helpers shared with the firmware (and tested on the host). */
void pm_fmt_power(int watts, char *num, int num_len, const char **unit);   /* "842" W / "1.84" kW */
void pm_fmt_kwh(double kwh, char *buf, int len);                          /* "8.42", "23.4", "1,284" */
void pm_fmt_clock(int hour24, int minute, char *buf, int len);            /* "9:30 AM" */
