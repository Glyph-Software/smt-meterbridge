#include "smt_parse.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

static void copy_str(char *dst, size_t len, const char *src)
{
    if (!len) return;
    snprintf(dst, len, "%s", src ? src : "");
}

/* Copies a string field, or a number formatted without exponent. Returns false if absent/null. */
static bool get_text(const cJSON *obj, const char *key, char *dst, size_t len)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(it) && it->valuestring) {
        copy_str(dst, len, it->valuestring);
        return true;
    }
    if (cJSON_IsNumber(it)) {
        double v = it->valuedouble;
        if (v == (double)(long long)v) snprintf(dst, len, "%lld", (long long)v);
        else                           snprintf(dst, len, "%.6f", v);
        return true;
    }
    if (len) dst[0] = 0;
    return false;
}

/* Number given as a JSON number or a numeric string ("12345.678"). */
static bool get_number(const cJSON *obj, const char *key, double *out)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsNumber(it)) { *out = it->valuedouble; return true; }
    if (cJSON_IsString(it) && it->valuestring) {
        const char *s = it->valuestring;
        while (*s == ' ') s++;
        char *end;
        double v = strtod(s, &end);
        if (end != s) { *out = v; return true; }
    }
    return false;
}

static void api_message(const cJSON *root, char *msg, size_t msg_len)
{
    if (!msg_len) return;
    msg[0] = 0;
    if (!cJSON_IsObject(root)) return;
    if (get_text(root, "errormessage", msg, msg_len) && msg[0]) return;
    if (get_text(root, "errorMessage", msg, msg_len) && msg[0]) return;
    get_text(root, "message", msg, msg_len);
}

smt_parse_err_t smt_parse_login(const char *json, char *token, size_t token_len, char *msg, size_t msg_len)
{
    if (token_len) token[0] = 0;
    if (msg_len) msg[0] = 0;
    cJSON *root = cJSON_Parse(json);
    if (!root) return SMT_PARSE_BAD_JSON;
    smt_parse_err_t r = SMT_PARSE_OK;
    const cJSON *t = cJSON_GetObjectItemCaseSensitive(root, "token");
    if (cJSON_IsString(t) && t->valuestring && t->valuestring[0]) {
        if (strlen(t->valuestring) >= token_len) r = SMT_PARSE_MISSING;   /* would be truncated */
        else copy_str(token, token_len, t->valuestring);
    } else {
        api_message(root, msg, msg_len);
        r = msg_len && msg[0] ? SMT_PARSE_API_ERROR : SMT_PARSE_MISSING;
    }
    cJSON_Delete(root);
    return r;
}

smt_parse_err_t smt_parse_meters(const char *json, const char *want_esiid, char *esiid, size_t esiid_len,
                                 char *meter, size_t meter_len, int *count)
{
    if (esiid_len) esiid[0] = 0;
    if (meter_len) meter[0] = 0;
    *count = 0;
    cJSON *root = cJSON_Parse(json);
    if (!root) return SMT_PARSE_BAD_JSON;
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    smt_parse_err_t r = SMT_PARSE_MISSING;
    if (cJSON_IsArray(data)) {
        const cJSON *pick = NULL, *it;
        cJSON_ArrayForEach(it, data) {
            char e[32];
            if (!cJSON_IsObject(it) || !get_text(it, "esiid", e, sizeof(e)) || !e[0]) continue;
            (*count)++;
            if (!pick) pick = it;
            if (want_esiid && want_esiid[0] && strcmp(e, want_esiid) == 0) pick = it;
        }
        if (pick) {
            get_text(pick, "esiid", esiid, esiid_len);
            get_text(pick, "meterNumber", meter, meter_len);
            r = meter_len && meter[0] ? SMT_PARSE_OK : SMT_PARSE_MISSING;
        } else {
            r = SMT_PARSE_NO_DATA;
        }
    }
    cJSON_Delete(root);
    return r;
}

bool smt_parse_date(const char *s, int *y, int *mo, int *d, int *h, int *mi, int *sec)
{
    int Y = 0, M = 0, D = 0, H = 0, m = 0, S = 0;
    if (!s) return false;
    int n = sscanf(s, "%d/%d/%d %d:%d:%d", &M, &D, &Y, &H, &m, &S);
    if (n != 3 && n != 5 && n != 6) return false;
    if (Y < 2000 || Y > 2200 || M < 1 || M > 12 || D < 1 || D > 31 || H < 0 || H > 23 || m < 0 || m > 59 ||
        S < 0 || S > 60) return false;
    *y = Y; *mo = M; *d = D;
    if (h) *h = H;
    if (mi) *mi = m;
    if (sec) *sec = S;
    return true;
}

time_t smt_local_epoch(int y, int mo, int d, int h, int mi, int sec)
{
    struct tm t = { 0 };
    t.tm_year = y - 1900; t.tm_mon = mo - 1; t.tm_mday = d;
    t.tm_hour = h; t.tm_min = mi; t.tm_sec = sec;
    t.tm_isdst = -1;
    return mktime(&t);
}

smt_parse_err_t smt_parse_odr(const char *json, smt_odr_t *out)
{
    memset(out, 0, sizeof(*out));
    cJSON *root = cJSON_Parse(json);
    if (!root) return SMT_PARSE_BAD_JSON;
    smt_parse_err_t r = SMT_PARSE_MISSING;
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (cJSON_IsObject(data) && get_text(data, "odrstatus", out->status, sizeof(out->status))) {
        for (char *p = out->status; *p; p++) *p = (char)toupper((unsigned char)*p);
        get_text(data, "odrdate", out->date, sizeof(out->date));
        int y, mo, d, h = 0, mi = 0, s = 0;
        if (smt_parse_date(out->date, &y, &mo, &d, &h, &mi, &s)) out->when = smt_local_epoch(y, mo, d, h, mi, s);
        double v;
        if (get_number(data, "odrread", &v) && v > 0) { out->read_kwh = v; out->has_read = true; }
        r = SMT_PARSE_OK;
    }
    cJSON_Delete(root);
    return r;
}

int smt_parse_rd(const char *rd, smt_day_t *day)
{
    memset(day->slot_kwh, 0, sizeof(day->slot_kwh));
    day->total_kwh = 0;
    day->n_values = 0;
    if (!rd) return 0;
    int n_slots = 1;
    for (const char *p = rd; *p; p++) n_slots += (*p == ',');
    int slot = 0;
    const char *p = rd;
    while (1) {
        const char *end = strchr(p, ',');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        /* value is the part before '-' (the rest is a quality flag such as "A" or "E") */
        char buf[24];
        size_t k = 0;
        while (k < len && k < sizeof(buf) - 1 && p[k] != '-') { buf[k] = p[k]; k++; }
        buf[k] = 0;
        char *s = buf;
        while (*s == ' ') s++;
        if (*s) {
            char *e;
            double v = strtod(s, &e);
            if (e != s && v >= 0 && v < 1000) {
                /* SMT sends 100 slots: 8-11 hold the repeated 1 AM hour on the day DST ends and
                 * are empty otherwise, so slot 12 is 2:00. With 96 slots the index is the time. */
                int q = (n_slots == 100 && slot >= 8) ? slot - 4 : slot;
                if (q >= 0 && q < SMT_SLOTS_PER_DAY) day->slot_kwh[q] += (float)v;
                day->total_kwh += (float)v;
                day->n_values++;
            }
        }
        if (!end) break;
        p = end + 1;
        slot++;
    }
    return day->n_values;
}

smt_parse_err_t smt_parse_intervals(const char *json, smt_day_t *days, int max_days, int *n_days,
                                    char *msg, size_t msg_len)
{
    *n_days = 0;
    if (msg_len) msg[0] = 0;
    cJSON *root = cJSON_Parse(json);
    if (!root) return SMT_PARSE_BAD_JSON;
    smt_parse_err_t r = SMT_PARSE_MISSING;
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (cJSON_IsObject(data)) {
        get_text(data, "errorMessage", msg, msg_len);
        const cJSON *energy = cJSON_GetObjectItemCaseSensitive(data, "energyData");
        if (cJSON_IsArray(energy)) {
            const cJSON *it;
            cJSON_ArrayForEach(it, energy) {
                if (*n_days >= max_days) break;
                char rt[4], dt[24];
                const cJSON *rd = cJSON_GetObjectItemCaseSensitive(it, "RD");
                if (!get_text(it, "RT", rt, sizeof(rt)) || strcmp(rt, "C") != 0) continue;   /* "G" = generation */
                if (!get_text(it, "DT", dt, sizeof(dt)) || !cJSON_IsString(rd)) continue;
                smt_day_t *day = &days[*n_days];
                memset(day, 0, sizeof(*day));
                if (!smt_parse_date(dt, &day->year, &day->month, &day->day, NULL, NULL, NULL)) continue;
                if (smt_parse_rd(rd->valuestring, day) > 0) (*n_days)++;
            }
            r = *n_days > 0 ? SMT_PARSE_OK : SMT_PARSE_NO_DATA;
        } else if (msg_len && msg[0]) {
            r = SMT_PARSE_NO_DATA;
        }
    } else {
        api_message(root, msg, msg_len);
        if (msg_len && msg[0]) r = SMT_PARSE_API_ERROR;
    }
    cJSON_Delete(root);
    return r;
}
