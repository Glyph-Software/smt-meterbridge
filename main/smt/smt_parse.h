/*
 * Parsing of Smart Meter Texas (SMT) JSON responses. Pure C + cJSON, no ESP-IDF calls, so
 * tools/host_render.c tests it on a desktop.
 *
 * The API is the one the smartmetertexas.com web app uses (unofficial, undocumented). Field
 * names follow the open-source client github.com/grahamwetzler/smart-meter-texas (v0.6.0).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#define SMT_SLOTS_PER_DAY 96          /* 15-minute intervals in a normal day */

/* Result of /api/usage/latestodrread. */
typedef struct {
    char   status[16];      /* "COMPLETED", "PENDING", ... (upper case as sent) */
    char   date[24];        /* odrdate as sent, local time, e.g. "12/19/2026 14:30:12" */
    time_t when;            /* odrdate as epoch seconds (local time zone must be set), 0 if unparsable */
    double read_kwh;        /* odrread: cumulative meter register in kWh, 0 if missing */
    bool   has_read;        /* odrread present and > 0 */
} smt_odr_t;

/* One day of 15-minute consumption (RT "C"). */
typedef struct {
    int   year, month, day;             /* local calendar date (DT) */
    float slot_kwh[SMT_SLOTS_PER_DAY];  /* energy per 15 minutes by local clock time; the repeated
                                         * 1 AM hour of the DST-end day is added into 1:00-1:45 */
    float total_kwh;                    /* sum of every reported interval */
    int   n_values;                     /* intervals with a value */
} smt_day_t;

typedef enum {
    SMT_PARSE_OK = 0,
    SMT_PARSE_BAD_JSON,      /* not JSON / truncated */
    SMT_PARSE_MISSING,       /* JSON but required fields missing */
    SMT_PARSE_API_ERROR,     /* the API reported an error (message copied out) */
    SMT_PARSE_NO_DATA,       /* valid answer without data (e.g. intervals not available yet) */
} smt_parse_err_t;

/* Login: copies "token". On failure, copies errormessage/message into msg (may be ""). */
smt_parse_err_t smt_parse_login(const char *json, char *token, size_t token_len, char *msg, size_t msg_len);

/* Meter list (/api/meter): picks the meter whose esiid equals want_esiid, or the first one when
 * want_esiid is NULL/"" or not found. *count receives the number of meters on the account. */
smt_parse_err_t smt_parse_meters(const char *json, const char *want_esiid, char *esiid, size_t esiid_len,
                                 char *meter, size_t meter_len, int *count);

/* Latest on-demand read. */
smt_parse_err_t smt_parse_odr(const char *json, smt_odr_t *out);

/* Interval data (/api/adhoc/intervalsynch): fills up to max_days consumption days (one per DT,
 * in response order) and returns how many in *n_days. msg receives errorMessage if any. */
smt_parse_err_t smt_parse_intervals(const char *json, smt_day_t *days, int max_days, int *n_days,
                                    char *msg, size_t msg_len);

/* Parses SMT's "RD" string (comma-separated slots, each "value" or "value-FLAG") into *day.
 * Exposed for tests. Returns the number of values parsed. */
int smt_parse_rd(const char *rd, smt_day_t *day);

/* "MM/DD/YYYY" or "MM/DD/YYYY HH:MM[:SS]" -> fields. Returns false if malformed. */
bool smt_parse_date(const char *s, int *y, int *mo, int *d, int *h, int *mi, int *sec);

/* Local-time date/time -> epoch (uses mktime with the current TZ, DST resolved by mktime). */
time_t smt_local_epoch(int y, int mo, int d, int h, int mi, int sec);
