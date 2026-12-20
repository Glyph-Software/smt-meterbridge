#include "smt_logic.h"

#include <string.h>

#include "app_config.h"

/* ---------------- read scheduling ---------------- */

static const int s_backoff_s[] = SMT_NET_BACKOFF_S;
#define N_BACKOFF ((int)(sizeof(s_backoff_s) / sizeof(s_backoff_s[0])))

void smt_sched_init(smt_sched_t *s, time_t now)
{
    memset(s, 0, sizeof(*s));
    s->next_read = now;
    s->last = SMT_OUT_OK;
}

int smt_sched_interval(const smt_sched_t *s, time_t now)
{
    return now < s->slow_until ? SMT_READ_SLOW_S : SMT_READ_FAST_S;
}

void smt_sched_report(smt_sched_t *s, time_t now, smt_outcome_t outcome)
{
    s->last = outcome;
    switch (outcome) {
    case SMT_OUT_OK:
        s->net_fails = 0;
        s->next_read = now + smt_sched_interval(s, now);
        break;
    case SMT_OUT_IGNORED:
    case SMT_OUT_REJECTED:
        /* SMT is throttling on-demand reads: slow down for a while, then try the fast pace again. */
        s->net_fails = 0;
        s->slow_until = now + SMT_SLOW_HOLD_S;
        s->next_read = now + SMT_READ_SLOW_S;
        break;
    case SMT_OUT_NET: {
        int i = s->net_fails < N_BACKOFF ? s->net_fails : N_BACKOFF - 1;
        s->net_fails++;
        s->next_read = now + s_backoff_s[i];
        break;
    }
    case SMT_OUT_AUTH:
        /* Wrong password: retrying soon would only risk locking the account. */
        s->next_read = now + SMT_AUTH_RETRY_S;
        break;
    case SMT_OUT_LOCKED:
        s->next_read = now + SMT_LOCKED_RETRY_S;
        break;
    }
}

/* ---------------- calendar helpers ---------------- */

int smt_ymd(int y, int m, int d) { return y * 10000 + m * 100 + d; }

void smt_ymd_split(int ymd, int *y, int *m, int *d)
{
    *y = ymd / 10000; *m = ymd / 100 % 100; *d = ymd % 100;
}

int smt_ymd_of(time_t t)
{
    struct tm lt;
    localtime_r(&t, &lt);
    return smt_ymd(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
}

int smt_ymd_add_days(int ymd, int days)
{
    int y, m, d;
    smt_ymd_split(ymd, &y, &m, &d);
    struct tm t = { 0 };
    t.tm_year = y - 1900; t.tm_mon = m - 1; t.tm_mday = d + days; t.tm_hour = 12; t.tm_isdst = -1;
    mktime(&t);
    return smt_ymd(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
}

int smt_weekday(int ymd)
{
    int y, m, d;
    smt_ymd_split(ymd, &y, &m, &d);
    struct tm t = { 0 };
    t.tm_year = y - 1900; t.tm_mon = m - 1; t.tm_mday = d; t.tm_hour = 12; t.tm_isdst = -1;
    mktime(&t);
    return t.tm_wday;
}

static time_t midnight_of(time_t t)
{
    struct tm lt;
    localtime_r(&t, &lt);
    lt.tm_hour = 0; lt.tm_min = 0; lt.tm_sec = 0; lt.tm_isdst = -1;
    return mktime(&lt);
}

/* ---------------- meter register arithmetic ---------------- */

#define MAX_INTERP_GAP_S (3 * 3600)

bool smt_meter_add(smt_meter_t *m, double kwh, time_t t)
{
    if (t <= 0 || kwh <= 0) return false;
    if (m->last.t && t <= m->last.t) return false;                 /* stale or duplicate */
    if (m->last.t && kwh < m->last.kwh - 0.0005) {                  /* register went backwards */
        memset(m, 0, sizeof(*m));
    }
    int ymd = smt_ymd_of(t);
    if (m->base_ymd != ymd) {
        time_t mid = midnight_of(t);
        if (m->last.t && m->last.t < mid && t - m->last.t <= MAX_INTERP_GAP_S) {
            /* reads on both sides of midnight: interpolate the register at 00:00 */
            double f = (double)(mid - m->last.t) / (double)(t - m->last.t);
            m->base_kwh = m->last.kwh + (kwh - m->last.kwh) * f;
            m->base_t = mid;
            m->base_partial = false;
        } else {
            m->base_kwh = kwh;
            m->base_t = t;
            m->base_partial = t - mid > 15 * 60;
            if (!m->base_partial) m->base_t = mid;
        }
        m->base_ymd = ymd;
    }
    m->prev = m->last;
    m->last.kwh = kwh;
    m->last.t = t;
    return true;
}

bool smt_meter_power_w(const smt_meter_t *m, int *watts, int *span_s)
{
    if (!m->prev.t || !m->last.t) return false;
    long span = (long)(m->last.t - m->prev.t);
    if (span < 5 * 60 || span > MAX_INTERP_GAP_S) return false;
    double dk = m->last.kwh - m->prev.kwh;
    if (dk < 0) return false;
    *watts = (int)(dk * 3600.0 * 1000.0 / (double)span + 0.5);
    *span_s = (int)span;
    return true;
}

bool smt_meter_today_kwh(const smt_meter_t *m, time_t now, double *kwh, time_t *since)
{
    if (!m->last.t || m->base_ymd != smt_ymd_of(now) || smt_ymd_of(m->last.t) != m->base_ymd) return false;
    double v = m->last.kwh - m->base_kwh;
    *kwh = v < 0 ? 0 : v;
    *since = m->base_t;
    return true;
}

/* ---------------- 15-minute history ---------------- */

static int day_ymd(const smt_day_t *d) { return smt_ymd(d->year, d->month, d->day); }

void smt_hist_merge(smt_hist_t *h, const smt_day_t *days, int n)
{
    for (int i = 0; i < n; i++) {
        int ymd = day_ymd(&days[i]);
        int j;
        for (j = 0; j < h->n && day_ymd(&h->day[j]) != ymd; j++) {}
        if (j < h->n) {                                   /* replace (SMT may revise a day) */
            h->day[j] = days[i];
            continue;
        }
        if (h->n == SMT_HIST_DAYS) {                      /* full: drop the oldest if this is newer */
            if (ymd < day_ymd(&h->day[0])) continue;
            memmove(&h->day[0], &h->day[1], sizeof(smt_day_t) * (SMT_HIST_DAYS - 1));
            h->n--;
        }
        int k = h->n;                                     /* insertion keeps ascending order */
        while (k > 0 && day_ymd(&h->day[k - 1]) > ymd) { h->day[k] = h->day[k - 1]; k--; }
        h->day[k] = days[i];
        h->n++;
    }
}

bool smt_hist_range(const smt_hist_t *h, time_t now, int *from_ymd, int *to_ymd)
{
    int today = smt_ymd_of(now);
    int yesterday = smt_ymd_add_days(today, -1);
    int oldest = smt_ymd_add_days(today, -SMT_HIST_DAYS);
    int from = oldest;
    if (h->n > 0) {
        int next = smt_ymd_add_days(day_ymd(&h->day[h->n - 1]), 1);
        if (next > from) from = next;
    }
    if (from > yesterday) return false;
    *from_ymd = from;
    *to_ymd = yesterday;
    return true;
}

bool smt_hist_due(const smt_hist_t *h, time_t now, time_t last_attempt)
{
    int from, to;
    if (!smt_hist_range(h, now, &from, &to)) return false;
    long since = last_attempt ? (long)(now - last_attempt) : 1L << 30;
    return since >= (h->n == 0 ? SMT_HIST_RETRY_EMPTY_S : SMT_HIST_RETRY_S);
}
