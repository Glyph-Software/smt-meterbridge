#include "net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_random.h"

#include "app_config.h"

static const char *TAG = "net";

static volatile bool s_time_valid;
static char s_user_agent[160];

/* Cookies set by the server (SMT's CDN sets bot-management cookies; browsers send them back). */
#define COOKIE_JAR_MAX 2048
static char s_cookies[COOKIE_JAR_MAX];
static SemaphoreHandle_t s_cookie_lock;

static void on_time_sync(struct timeval *tv)
{
    time_t now = tv->tv_sec;
    struct tm lt;
    localtime_r(&now, &lt);
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S %Z", &lt);
    ESP_LOGI(TAG, "clock synchronised via SNTP: %s", buf);
    s_time_valid = lt.tm_year + 1900 >= 2025;
}

void net_time_init(void)
{
    setenv("TZ", TIME_POSIX_TZ, 1);
    tzset();
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG(TIME_NTP_SERVER);
    cfg.sync_cb = on_time_sync;
    cfg.wait_for_sync = false;
    esp_err_t err = esp_netif_sntp_init(&cfg);
    if (err != ESP_OK) ESP_LOGE(TAG, "SNTP init: %s", esp_err_to_name(err));
    /* A desktop Chrome user agent, as the SMT web app sees; build/revision randomised per boot
     * like the Home Assistant integration does. */
    snprintf(s_user_agent, sizeof(s_user_agent),
             "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) "
             "Chrome/131.0.%u.%u Safari/537.36", (unsigned)(1001 + esp_random() % 8998), (unsigned)(12 + esp_random() % 987));
    s_cookie_lock = xSemaphoreCreateMutex();
}

bool net_time_valid(void)
{
    return s_time_valid;
}

uint32_t net_sta_ipv4(void)
{
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip;
    return sta && esp_netif_get_ip_info(sta, &ip) == ESP_OK ? ip.ip.addr : 0;
}

bool net_has_ip(void)
{
    return net_sta_ipv4() != 0;
}

const char *net_err_name(net_err_t e)
{
    switch (e) {
    case NET_OK:            return "OK";
    case NET_ERR_NO_IP:     return "NO WI-FI";
    case NET_ERR_TLS:       return "TLS / CERTIFICATE ERROR";
    case NET_ERR_CONNECT:   return "NETWORK ERROR";
    case NET_ERR_TOO_LARGE: return "RESPONSE TOO LARGE";
    case NET_ERR_NO_MEM:    return "OUT OF MEMORY";
    }
    return "?";
}

void net_clear_cookies(void)
{
    if (!s_cookie_lock) return;
    xSemaphoreTake(s_cookie_lock, portMAX_DELAY);
    s_cookies[0] = 0;
    xSemaphoreGive(s_cookie_lock);
}

/* Stores "name=value" from a Set-Cookie header, replacing an earlier cookie of the same name. */
static void cookie_store(const char *set_cookie)
{
    const char *semi = strchr(set_cookie, ';');
    size_t len = semi ? (size_t)(semi - set_cookie) : strlen(set_cookie);
    const char *eq = memchr(set_cookie, '=', len);
    if (!eq || eq == set_cookie || len > 1024) return;
    size_t name_len = (size_t)(eq - set_cookie);
    xSemaphoreTake(s_cookie_lock, portMAX_DELAY);
    /* remove an existing cookie with this name */
    char *p = s_cookies;
    while (*p) {
        char *end = strstr(p, "; ");
        size_t seg = end ? (size_t)(end - p) : strlen(p);
        if (seg > name_len && p[name_len] == '=' && strncmp(p, set_cookie, name_len) == 0) {
            if (end) { memmove(p, end + 2, strlen(end + 2) + 1); continue; }
            if (p > s_cookies) p[-2] = 0;   /* it was the last one: cut it with its "; " */
            else p[0] = 0;
            break;
        }
        if (!end) break;
        p = end + 2;
    }
    size_t used = strlen(s_cookies);
    if (used + len + 3 < COOKIE_JAR_MAX) {
        if (used) { memcpy(s_cookies + used, "; ", 2); used += 2; }
        memcpy(s_cookies + used, set_cookie, len);
        s_cookies[used + len] = 0;
    } else {
        ESP_LOGW(TAG, "cookie jar full, cookie dropped");
    }
    xSemaphoreGive(s_cookie_lock);
}

static esp_err_t on_http_event(esp_http_client_event_t *e)
{
    if (e->event_id == HTTP_EVENT_ON_HEADER && e->header_key && e->header_value &&
        strcasecmp(e->header_key, "Set-Cookie") == 0) {
        cookie_store(e->header_value);
    }
    return ESP_OK;
}

net_err_t net_post_json(const char *url, const char *body, const char *bearer, size_t max_body, char **resp,
                        int *resp_len, int *status)
{
    *resp = NULL;
    *resp_len = 0;
    *status = 0;
    if (!net_has_ip()) return NET_ERR_NO_IP;

    const esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = SMT_HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,   /* verify the server certificate */
        .user_agent = s_user_agent,
        .buffer_size = 2048,                          /* response headers (CDN cookies are long) */
        .buffer_size_tx = 3072,                       /* request headers incl. bearer token + cookies */
        .keep_alive_enable = false,
        .event_handler = on_http_event,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return NET_ERR_NO_MEM;

    char *cookie_copy = NULL;
    char *auth = NULL;
    esp_http_client_set_header(client, "Accept", "application/json, text/plain, */*");
    esp_http_client_set_header(client, "Accept-Language", "en-US,en;q=0.9");
    esp_http_client_set_header(client, "Cache-Control", "no-cache");
    esp_http_client_set_header(client, "Pragma", "no-cache");
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "Origin", "https://www.smartmetertexas.com");
    esp_http_client_set_header(client, "Referer", "https://www.smartmetertexas.com/home");
    if (bearer && bearer[0]) {
        size_t n = strlen(bearer) + 8;
        auth = malloc(n);
        if (auth) {
            snprintf(auth, n, "Bearer %s", bearer);
            esp_http_client_set_header(client, "Authorization", auth);
        }
    }
    xSemaphoreTake(s_cookie_lock, portMAX_DELAY);
    if (s_cookies[0]) cookie_copy = strdup(s_cookies);
    xSemaphoreGive(s_cookie_lock);
    if (cookie_copy) esp_http_client_set_header(client, "Cookie", cookie_copy);

    net_err_t res = NET_OK;
    char *buf = NULL;
    int len = 0;
    int body_len = (int)strlen(body);
    esp_err_t err = esp_http_client_open(client, body_len);
    if (err != ESP_OK) {
        int tls_code = 0, tls_flags = 0;
        esp_http_client_get_and_clear_last_tls_error(client, &tls_code, &tls_flags);
        ESP_LOGW(TAG, "HTTPS connect failed: %s (tls error 0x%x, cert verify flags 0x%x)", esp_err_to_name(err),
                 tls_code, tls_flags);
        res = (tls_code || tls_flags) ? NET_ERR_TLS : NET_ERR_CONNECT;
        goto done;
    }
    if (esp_http_client_write(client, body, body_len) != body_len) { res = NET_ERR_CONNECT; goto done; }
    if (esp_http_client_fetch_headers(client) < 0) { res = NET_ERR_CONNECT; goto done; }
    *status = esp_http_client_get_status_code(client);
    buf = malloc(max_body + 1);
    if (!buf) { res = NET_ERR_NO_MEM; goto done; }
    for (;;) {
        int r = esp_http_client_read(client, buf + len, (int)max_body - len);
        if (r < 0) { res = NET_ERR_CONNECT; goto done; }
        if (r == 0) break;
        len += r;
        if (len >= (int)max_body) { res = NET_ERR_TOO_LARGE; goto done; }
    }
    buf[len] = 0;
done:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    free(cookie_copy);
    free(auth);
    if (res == NET_OK) {
        *resp = buf;
        *resp_len = len;
    } else {
        free(buf);
    }
    return res;
}
