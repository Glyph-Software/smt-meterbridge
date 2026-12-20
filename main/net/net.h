/*
 * Network helpers on top of the Wi-Fi connection that the Matter stack manages:
 * IP/clock status, SNTP, and HTTPS POST of JSON with certificate verification.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NET_OK = 0,
    NET_ERR_NO_IP,      /* not connected to Wi-Fi */
    NET_ERR_TLS,        /* TLS handshake / certificate verification failed */
    NET_ERR_CONNECT,    /* DNS, TCP, timeout or connection dropped */
    NET_ERR_TOO_LARGE,  /* response larger than the limit */
    NET_ERR_NO_MEM,
} net_err_t;

/* Local time zone + SNTP. Call once after the Matter stack has started (it initialises netif). */
void net_time_init(void);
bool net_time_valid(void);
bool net_has_ip(void);
/* Station IPv4 address in network byte order, 0 when not connected. */
uint32_t net_sta_ipv4(void);

/* POSTs a JSON body over HTTPS (server certificate verified against ESP-IDF's CA bundle) with
 * browser-like headers, an optional "Authorization: Bearer <token>", and the cookies the server
 * set earlier. On NET_OK, *resp is a malloc'd NUL-terminated body (caller frees) and *status the
 * HTTP status. */
net_err_t net_post_json(const char *url, const char *body, const char *bearer, size_t max_body, char **resp,
                        int *resp_len, int *status);

/* Forget stored cookies (after a login failure). */
void net_clear_cookies(void);

const char *net_err_name(net_err_t e);

#ifdef __cplusplus
}
#endif
