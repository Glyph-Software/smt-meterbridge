/*
 * Decisions and arithmetic around Smart Meter Texas data, kept free of I/O so they can be
 * tested on a desktop with a fake clock (tools/host_render.c):
 *   - when to request the next on-demand meter read (adaptive cadence + back-off),
 *   - average power and today's energy from successive meter register reads,
 *   - the 7-day store of 15-minute interval data and when to refresh it.
 * All times are epoch seconds; calendar logic uses the local time zone (TZ must be set).
 */
#pragma once

#include <stdbool.h>
#include <time.h>

#include "smt_parse.h"

/* ---------------- read scheduling ---------------- */

typedef enum {
    SMT_OUT_OK,         /* a new meter read was accepted */
    SMT_OUT_IGNORED,    /* SMT accepted the request but no new read arrived (throttled / busy) */
    SMT_OUT_REJECTED,   /* SMT answered the read request with an error status */
    SMT_OUT_NET,        /* Wi-Fi, DNS, TLS, timeout or HTTP 5xx */
    SMT_OUT_AUTH,       /* username/password not accepted */
    SMT_OUT_LOCKED,     /* login refused with 403 (rate limit / brute-force protection) */
} smt_outcome_t;

typedef struct {
    time_t next_read;   /* earliest time for the next on-demand read request */
    time_t slow_until;  /* until then reads are spaced SMT_READ_SLOW_S apart */
    int    net_fails;   /* consecutive network failures (for back-off) */
    smt_outcome_t last; /* outcome of the most recent attempt */
} smt_sched_t;

void smt_sched_init(smt_sched_t *s, time_t now);
void smt_sched_report(smt_sched_t *s, time_t now, smt_outcome_t outcome);
/* Current spacing between successful reads (fast or slow). */
int  smt_sched_interval(const smt_sched_t *s, time_t now);

/* ---------------- meter register arithmetic ---------------- */

typedef struct {
    double kwh;
    time_t t;           /* 0 = none */
} smt_reading_t;

typedef struct {
    smt_reading_t last, prev;   /* the two most recent accepted reads */
    int    base_ymd;            /* local date (yyyymmdd) the baseline belongs to, 0 = none */
    double base_kwh;            /* register value at local midnight, or at the first read of the day */
    time_t base_t;              /* time base_kwh refers to */
    bool   base_partial;        /* true: no read near midnight, so "today" starts at base_t */
} smt_meter_t;

/* Adds an accepted read. Older or duplicate reads are ignored; a register that went backwards
 * (meter exchange) restarts the series. Returns true if the read was new. */
bool smt_meter_add(smt_meter_t *m, double kwh, time_t t);

/* Average power between the last two reads, if they are 5 min .. 3 h apart. */
bool smt_meter_power_w(const smt_meter_t *m, int *watts, int *span_s);

/* Energy used today (local calendar day of `now`). *since = time "today" starts from
 * (midnight, or the first read of the day if the device wasn't reading at midnight). */
bool smt_meter_today_kwh(const smt_meter_t *m, time_t now, double *kwh, time_t *since);

/* ---------------- 15-minute history ---------------- */

#define SMT_HIST_DAYS 7

typedef struct {
    smt_day_t day[SMT_HIST_DAYS];   /* ascending by date; the last entry is the newest */
    int n;
} smt_hist_t;

int  smt_ymd(int y, int m, int d);
int  smt_ymd_of(time_t t);                       /* local date of t */
int  smt_ymd_add_days(int ymd, int days);        /* calendar arithmetic */
void smt_ymd_split(int ymd, int *y, int *m, int *d);
int  smt_weekday(int ymd);                       /* 0 = Sunday */

/* Inserts or replaces days by date, keeps the newest SMT_HIST_DAYS. */
void smt_hist_merge(smt_hist_t *h, const smt_day_t *days, int n);

/* Whether to (re)fetch interval data now. Data for a day shows up on SMT the next day or later,
 * so this asks again every few hours until yesterday is present. */
bool smt_hist_due(const smt_hist_t *h, time_t now, time_t last_attempt);

/* Date range to request: from the day after the newest stored day (at most 7 days back) to
 * yesterday. Returns false if nothing is missing. */
bool smt_hist_range(const smt_hist_t *h, time_t now, int *from_ymd, int *to_ymd);
