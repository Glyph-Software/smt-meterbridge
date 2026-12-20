#include "smt_client.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "nvs.h"

#include "app_config.h"
#include "matter_meter.h"
#include "net.h"
#include "smt_parse.h"

/* Login from the git-ignored main/config/smt_secrets.h. CMake defines HAVE_SMT_SECRETS only when
 * the file exists, so the project also builds without it (the display then asks for it). */
#ifdef HAVE_SMT_SECRETS
#include "smt_secrets.h"
#endif
#ifndef SMT_USERNAME
#define SMT_USERNAME ""
#endif
#ifndef SMT_PASSWORD
#define SMT_PASSWORD ""
#endif
#ifndef SMT_ESIID
#define SMT_ESIID ""
#endif

static const char *TAG = "smt";

#define BASE "https://www.smartmetertexas.com"

static SemaphoreHandle_t s_lock;
static smt_status_t s_st;           /* shared state, guarded by s_lock */
static char s_token[1536];          /* bearer token (JWT), task-local */
static char s_esiid[32], s_meter[32];

bool smt_client_configured(void)
{
    return strlen(SMT_USERNAME) > 0 && strcmp(SMT_USERNAME, "your-smt-username") != 0 && strlen(SMT_PASSWORD) > 0;
}

void smt_client_get(smt_status_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_st;
    xSemaphoreGive(s_lock);
}

static void set_phase(smt_phase_t p)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.phase = p;
    xSemaphoreGive(s_lock);
}

static void set_error(const char *msg)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    snprintf(s_st.last_error, sizeof(s_st.last_error), "%s", msg ? msg : "");
    xSemaphoreGive(s_lock);
}

/* ---------------- persistence (survives reboots, so a reboot doesn't trigger extra reads) ---------------- */

#define NVS_NS "smt"

static void persist(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    smt_meter_t m = s_st.meter;
    int64_t last_attempt = s_st.last_attempt, slow_until = s_st.sched.slow_until;
    xSemaphoreGive(s_lock);
    nvs_set_blob(h, "meter", &m, sizeof(m));
    nvs_set_i64(h, "last_try", last_attempt);
    nvs_set_i64(h, "slow_until", slow_until);
    nvs_commit(h);
    nvs_close(h);
}

static void restore(time_t now)
{
    nvs_handle_t h;
    smt_sched_init(&s_st.sched, now);
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    smt_meter_t m;
    size_t len = sizeof(m);
    if (nvs_get_blob(h, "meter", &m, &len) == ESP_OK && len == sizeof(m)) s_st.meter = m;
    int64_t v;
    if (nvs_get_i64(h, "last_try", &v) == ESP_OK && v > 0 && v <= now) {
        s_st.last_attempt = (time_t)v;
        /* never request reads faster than the normal cadence because of a reboot */
        time_t earliest = (time_t)v + SMT_READ_FAST_S;
        if (earliest > now) s_st.sched.next_read = earliest;
    }
    if (nvs_get_i64(h, "slow_until", &v) == ESP_OK) s_st.sched.slow_until = (time_t)v;
    nvs_close(h);
    if (s_st.meter.last.t) {
        s_st.last_ok = s_st.meter.last.t;
        ESP_LOGI(TAG, "restored last read: %.3f kWh, %ld min ago", s_st.meter.last.kwh, (long)(now - s_st.meter.last.t) / 60);
    }
}

/* ---------------- HTTP ---------------- */

typedef enum { API_OK, API_NET, API_AUTH, API_LOCKED, API_HTTP } api_res_t;

static api_res_t login(void)
{
    set_phase(SMT_PHASE_LOGIN);
    char *body = NULL;
    char user[160], pass[160];
    /* JSON-escape the credentials (quotes and backslashes) */
    const char *src[2] = { SMT_USERNAME, SMT_PASSWORD };
    char *dst[2] = { user, pass };
    for (int k = 0; k < 2; k++) {
        size_t o = 0;
        for (const char *p = src[k]; *p && o < sizeof(user) - 3; p++) {
            if (*p == '"' || *p == '\\') dst[k][o++] = '\\';
            dst[k][o++] = *p;
        }
        dst[k][o] = 0;
    }
    size_t n = strlen(user) + strlen(pass) + 64;
    body = malloc(n);
    if (!body) return API_NET;
    snprintf(body, n, "{\"username\":\"%s\",\"password\":\"%s\",\"rememberMe\":\"true\"}", user, pass);
    memset(user, 0, sizeof(user));
    memset(pass, 0, sizeof(pass));

    char *resp = NULL;
    int len = 0, status = 0;
    net_err_t ne = net_post_json(BASE "/commonapi/user/authenticate", body, NULL, 8192, &resp, &len, &status);
    memset(body, 0, n);
    free(body);
    if (ne != NET_OK) {
        ESP_LOGW(TAG, "login: %s", net_err_name(ne));
        set_error(net_err_name(ne));
        return API_NET;
    }
    api_res_t r = API_OK;
    char msg[80];
    if (status == 400 || status == 401) {
        ESP_LOGE(TAG, "login rejected (HTTP %d): %.120s", status, resp);
        r = API_AUTH;
    } else if (status == 403) {
        ESP_LOGE(TAG, "login refused (HTTP 403, rate limit or bot protection): %.120s", resp);
        r = API_LOCKED;
    } else if (status != 200) {
        ESP_LOGW(TAG, "login HTTP %d: %.120s", status, resp);
        r = API_HTTP;
    } else {
        smt_parse_err_t pe = smt_parse_login(resp, s_token, sizeof(s_token), msg, sizeof(msg));
        if (pe == SMT_PARSE_OK) {
            ESP_LOGI(TAG, "logged in (token %u chars)", (unsigned)strlen(s_token));
        } else if (pe == SMT_PARSE_API_ERROR && (strstr(msg, "PASSWORD") || strstr(msg, "USERNOTFOUND"))) {
            ESP_LOGE(TAG, "login rejected: %s", msg);
            r = API_AUTH;
        } else {
            ESP_LOGW(TAG, "login: unexpected response (%d %s): %.120s", pe, msg, resp);
            r = API_HTTP;
        }
    }
    free(resp);
    if (r != API_OK) {
        s_token[0] = 0;
        net_clear_cookies();
    }
    return r;
}

/* POST to an /api path with the bearer token; on 401 logs in again once and retries once. */
static api_res_t api_post(const char *path, const char *body, size_t max_body, char **resp, int *status)
{
    char url[96];
    snprintf(url, sizeof(url), BASE "%s", path);
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!s_token[0]) {
            api_res_t lr = login();
            if (lr != API_OK) return lr;
        }
        int len = 0;
        net_err_t ne = net_post_json(url, body, s_token, max_body, resp, &len, status);
        if (ne != NET_OK) {
            ESP_LOGW(TAG, "%s: %s", path, net_err_name(ne));
            set_error(net_err_name(ne));
            return API_NET;
        }
        if (*status == 401 || (*status == 200 && strstr(*resp, "\"Invalid Token\""))) {
            ESP_LOGI(TAG, "%s: token expired, logging in again", path);
            free(*resp);
            *resp = NULL;
            s_token[0] = 0;
            continue;
        }
        if (*status != 200) {
            ESP_LOGW(TAG, "%s: HTTP %d: %.160s", path, *status, *resp);
            return *status >= 500 ? API_NET : API_HTTP;
        }
        return API_OK;
    }
    return API_NET;
}

static smt_outcome_t outcome_of(api_res_t r)
{
    switch (r) {
    case API_AUTH:   return SMT_OUT_AUTH;
    case API_LOCKED: return SMT_OUT_LOCKED;
    case API_HTTP:   return SMT_OUT_REJECTED;
    default:         return SMT_OUT_NET;
    }
}

static api_res_t ensure_meter(void)
{
    if (s_esiid[0] && s_meter[0]) return API_OK;
    char *resp = NULL;
    int status;
    api_res_t r = api_post("/api/meter", "{\"esiid\":\"*\"}", 16384, &resp, &status);
    if (r != API_OK) { free(resp); return r; }
    int count = 0;
    smt_parse_err_t pe = smt_parse_meters(resp, SMT_ESIID, s_esiid, sizeof(s_esiid), s_meter, sizeof(s_meter), &count);
    if (pe != SMT_PARSE_OK) {
        ESP_LOGE(TAG, "meter list: unexpected response (%d): %.160s", pe, resp);
        free(resp);
        set_error("NO METER FOUND ON THE ACCOUNT");
        return API_HTTP;
    }
    free(resp);
    ESP_LOGI(TAG, "%d meter(s) on the account; using ESIID ...%s", count, s_esiid + (strlen(s_esiid) > 4 ? strlen(s_esiid) - 4 : 0));
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.meter_count = count;
    xSemaphoreGive(s_lock);
    return API_OK;
}

static api_res_t latest_read(smt_odr_t *o)
{
    char body[64], *resp = NULL;
    int status;
    snprintf(body, sizeof(body), "{\"ESIID\":\"%s\"}", s_esiid);
    api_res_t r = api_post("/api/usage/latestodrread", body, 4096, &resp, &status);
    if (r == API_OK && smt_parse_odr(resp, o) != SMT_PARSE_OK) {
        ESP_LOGW(TAG, "latestodrread: unexpected response: %.160s", resp);
        r = API_HTTP;
    }
    free(resp);
    return r;
}

/* ---------------- Matter + shared state updates ---------------- */

static void accept_read(const smt_odr_t *o)
{
    time_t t = o->when ? o->when : time(NULL);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool fresh = smt_meter_add(&s_st.meter, o->read_kwh, t);
    smt_meter_t m = s_st.meter;
    if (fresh) s_st.last_ok = time(NULL);
    xSemaphoreGive(s_lock);
    if (!fresh) return;
    int w = 0, span = 0;
    bool have_power = smt_meter_power_w(&m, &w, &span);
    ESP_LOGI(TAG, "meter read %s: %.3f kWh%s", o->date, o->read_kwh, have_power ? "" : " (no power value yet)");
    if (have_power) ESP_LOGI(TAG, "average power %d W over %d min", w, span / 60);
    matter_meter_set_energy_kwh(o->read_kwh);
    matter_meter_set_power_w(have_power, w);
}

/* ---------------- on-demand read ---------------- */

static smt_outcome_t do_read(void)
{
    api_res_t r = ensure_meter();
    if (r != API_OK) return outcome_of(r);

    /* The latest stored read: shown immediately and used to recognise the new one. */
    smt_odr_t prev;
    memset(&prev, 0, sizeof(prev));
    r = latest_read(&prev);
    if (r == API_AUTH || r == API_LOCKED || r == API_NET) return outcome_of(r);
    if (r == API_OK && strcmp(prev.status, "COMPLETED") == 0 && prev.has_read) accept_read(&prev);

    set_phase(SMT_PHASE_READ);
    char body[96], *resp = NULL;
    int status;
    snprintf(body, sizeof(body), "{\"ESIID\":\"%s\",\"MeterNumber\":\"%s\"}", s_esiid, s_meter);
    r = api_post("/api/ondemandread", body, 4096, &resp, &status);
    if (r != API_OK) {
        free(resp);
        if (r == API_HTTP) set_error("SMT REFUSED THE READ REQUEST");
        return outcome_of(r);
    }
    ESP_LOGI(TAG, "on-demand read requested: %.160s", resp);
    free(resp);

    for (int i = 0; i < SMT_ODR_POLLS; i++) {
        vTaskDelay(pdMS_TO_TICKS(SMT_ODR_POLL_S * 1000));
        smt_odr_t o;
        r = latest_read(&o);
        if (r == API_NET) continue;                       /* transient: keep polling */
        if (r != API_OK) return outcome_of(r);
        if (strcmp(o.status, "COMPLETED") == 0) {
            if (prev.date[0] && strcmp(o.date, prev.date) == 0) continue;   /* still the previous read */
            if (!o.has_read) continue;                                       /* SMT sometimes reports 0 first */
            accept_read(&o);
            return SMT_OUT_OK;
        }
        if (strcmp(o.status, "PENDING") == 0 || o.status[0] == 0) continue;
        ESP_LOGW(TAG, "on-demand read status %s", o.status);
        set_error("SMT COULD NOT READ THE METER");
        return SMT_OUT_REJECTED;
    }
    ESP_LOGW(TAG, "no new read after %d s (SMT busy or limiting reads)", SMT_ODR_POLLS * SMT_ODR_POLL_S);
    return SMT_OUT_IGNORED;
}

/* ---------------- 15-minute history ---------------- */

static int fetch_days(int from_ymd, int to_ymd, smt_day_t *days, int max)
{
    int y1, m1, d1, y2, m2, d2;
    smt_ymd_split(from_ymd, &y1, &m1, &d1);
    smt_ymd_split(to_ymd, &y2, &m2, &d2);
    char body[256], *resp = NULL, msg[80];
    int status, n = 0;
    snprintf(body, sizeof(body),
             "{\"startDate\":\"%02d/%02d/%04d\",\"endDate\":\"%02d/%02d/%04d\",\"reportFormat\":\"JSON\","
             "\"ESIID\":[\"%s\"],\"versionDate\":null,\"readDate\":null,\"versionNum\":null,\"dataType\":null}",
             m1, d1, y1, m2, d2, y2, s_esiid);
    api_res_t r = api_post("/api/adhoc/intervalsynch", body, SMT_BODY_MAX, &resp, &status);
    if (r != API_OK) { free(resp); return r == API_NET ? -1 : 0; }
    smt_parse_err_t pe = smt_parse_intervals(resp, days, max, &n, msg, sizeof(msg));
    if (pe != SMT_PARSE_OK && pe != SMT_PARSE_NO_DATA) ESP_LOGW(TAG, "intervals: unexpected response (%d): %.160s", pe, resp);
    if (pe == SMT_PARSE_NO_DATA) ESP_LOGI(TAG, "intervals %d..%d: no data yet (%s)", from_ymd, to_ymd, msg);
    free(resp);
    return n;
}

static void do_history(time_t now)
{
    int from, to;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool need = smt_hist_range(&s_st.hist, now, &from, &to);
    xSemaphoreGive(s_lock);
    if (!need || ensure_meter() != API_OK) return;
    set_phase(SMT_PHASE_HISTORY);
    smt_day_t *days = calloc(SMT_HIST_DAYS + 1, sizeof(smt_day_t));
    if (!days) return;
    int n = fetch_days(from, to, days, SMT_HIST_DAYS + 1);
    if (n == 0 && from != to) {
        /* the range request gave nothing: ask day by day (the HA integration requests single days) */
        for (int ymd = from; ymd <= to && n < SMT_HIST_DAYS; ymd = smt_ymd_add_days(ymd, 1)) {
            int k = fetch_days(ymd, ymd, days + n, 1);
            if (k < 0) break;
            n += k;
        }
    }
    if (n > 0) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        smt_hist_merge(&s_st.hist, days, n);
        int newest = smt_ymd(s_st.hist.day[s_st.hist.n - 1].year, s_st.hist.day[s_st.hist.n - 1].month,
                             s_st.hist.day[s_st.hist.n - 1].day);
        int count = s_st.hist.n;
        xSemaphoreGive(s_lock);
        ESP_LOGI(TAG, "history: %d new day(s), %d stored, newest %d", n, count, newest);
    }
    free(days);
}

/* ---------------- task ---------------- */

static void smt_task(void *arg)
{
    set_phase(SMT_PHASE_WAIT_NET);
    while (!net_has_ip() || !net_time_valid()) vTaskDelay(pdMS_TO_TICKS(1000));
    time_t now = time(NULL);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    restore(now);
    xSemaphoreGive(s_lock);
    /* publish restored values to Matter right away */
    if (s_st.meter.last.t) {
        int w = 0, span = 0;
        bool p = smt_meter_power_w(&s_st.meter, &w, &span) && now - s_st.meter.last.t < SMT_STALE_AFTER_S;
        matter_meter_set_energy_kwh(s_st.meter.last.kwh);
        matter_meter_set_power_w(p, w);
    }
    time_t hist_attempt = 0;

    for (;;) {
        if (!net_has_ip()) {
            set_phase(SMT_PHASE_WAIT_NET);
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        now = time(NULL);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        bool auth_blocked = s_st.auth_failed && now < s_st.sched.next_read;
        bool read_due = now >= s_st.sched.next_read;
        bool hist_due = !auth_blocked && smt_hist_due(&s_st.hist, now, hist_attempt);
        xSemaphoreGive(s_lock);

        if (read_due) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_st.last_attempt = now;
            xSemaphoreGive(s_lock);
            persist();                                   /* record the attempt before using SMT's quota */
            smt_outcome_t out = do_read();
            time_t done = time(NULL);
            xSemaphoreTake(s_lock, portMAX_DELAY);
            smt_sched_report(&s_st.sched, done, out);
            s_st.auth_failed = out == SMT_OUT_AUTH;
            if (out == SMT_OUT_OK) s_st.last_error[0] = 0;
            else if (out == SMT_OUT_IGNORED) snprintf(s_st.last_error, sizeof(s_st.last_error), "SMT LIMITING READS");
            else if (out == SMT_OUT_AUTH) snprintf(s_st.last_error, sizeof(s_st.last_error), "SMT LOGIN REJECTED");
            else if (out == SMT_OUT_LOCKED) snprintf(s_st.last_error, sizeof(s_st.last_error), "SMT LOGIN BLOCKED FOR NOW");
            else if (!s_st.last_error[0]) snprintf(s_st.last_error, sizeof(s_st.last_error), "UPDATE FAILED");
            time_t next = s_st.sched.next_read;
            xSemaphoreGive(s_lock);
            persist();
            ESP_LOGI(TAG, "read outcome %d; next read in %ld min", out, (long)(next - done) / 60);
            if (out == SMT_OUT_OK && !hist_attempt) hist_due = true;
        }
        if (hist_due && net_has_ip()) {
            hist_attempt = time(NULL);
            do_history(hist_attempt);
        }
        set_phase(SMT_PHASE_IDLE);
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

void smt_client_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    memset(&s_st, 0, sizeof(s_st));
    s_st.configured = smt_client_configured();
    if (!s_st.configured) {
        ESP_LOGW(TAG, "main/config/smt_secrets.h missing or still the template: not reading the meter");
        return;
    }
    /* TLS + JSON parsing of a 7-day interval response need a roomy stack */
    xTaskCreate(smt_task, "smt", 8192, NULL, 4, NULL);
}
