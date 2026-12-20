/*
 * Smart Meter Texas client task: logs in, finds the meter, requests on-demand reads on the
 * adaptive schedule (smt_logic.h), fetches 15-minute history, persists the last reads in NVS,
 * and pushes new values to the Matter endpoint.
 */
#pragma once

#include <stdbool.h>
#include <time.h>

#include "smt_logic.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SMT_PHASE_IDLE,         /* waiting for the next read */
    SMT_PHASE_WAIT_NET,     /* no Wi-Fi / clock yet */
    SMT_PHASE_LOGIN,
    SMT_PHASE_READ,         /* on-demand read requested, polling for the result */
    SMT_PHASE_HISTORY,      /* fetching 15-minute data */
} smt_phase_t;

typedef struct {
    bool          configured;       /* smt_secrets.h present */
    smt_phase_t   phase;
    smt_meter_t   meter;
    smt_hist_t    hist;
    smt_sched_t   sched;
    time_t        last_attempt;     /* last on-demand read attempt (any outcome) */
    time_t        last_ok;          /* last accepted read (device clock) */
    char          last_error[44];   /* upper case, for the display; "" after success */
    bool          auth_failed;      /* login rejected: needs new credentials */
    int           meter_count;
} smt_status_t;

bool smt_client_configured(void);

/* Starts the task (call once, after NVS and the Matter stack are up). */
void smt_client_start(void);

/* Thread-safe snapshot of the current state. */
void smt_client_get(smt_status_t *out);

#ifdef __cplusplus
}
#endif
