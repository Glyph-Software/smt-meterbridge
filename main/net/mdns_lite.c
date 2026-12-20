#include "mdns_lite.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

#include "mdns_pkt.h"

static const char *TAG = "mdns";
static char s_host[64];
static volatile uint32_t s_ip;           /* network order; 0 = no address */

void mdns_lite_set_ip(uint32_t ip_be) { s_ip = ip_be; }

static int open_socket(uint32_t ip)
{
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) return -1;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    /* Bound to the mDNS group address, not INADDR_ANY: Matter's own mDNS also listens on port
     * 5353 and asks for unicast replies (sent to <our ip>:5353). lwIP copies multicast packets to
     * every socket on the port but gives a unicast packet to only one, so a socket bound to ANY
     * could take Matter's replies. Bound to 224.0.0.251 we receive only multicast queries, and
     * lwIP still sends from the interface address. */
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(MDNS_PORT), .sin_addr.s_addr = inet_addr("224.0.0.251") };
    struct ip_mreq mreq = { .imr_multiaddr.s_addr = inet_addr("224.0.0.251"), .imr_interface.s_addr = ip };
    struct in_addr ifaddr = { .s_addr = ip };
    uint8_t ttl = 255;
    struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) < 0 ||
        setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) < 0 ||
        setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, &ifaddr, sizeof(ifaddr)) < 0 ||
        setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl)) < 0 ||
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0) {
        ESP_LOGW(TAG, "socket setup failed (errno %d)", errno);
        close(s);
        return -1;
    }
    return s;
}

static void send_to(int s, const uint8_t *buf, size_t len, uint32_t addr_be, uint16_t port)
{
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = addr_be };
    sendto(s, buf, len, 0, (struct sockaddr *)&to, sizeof(to));
}

static void announce(int s, uint32_t ip)
{
    uint8_t out[128];
    size_t n = mdns_build_answer(out, sizeof(out), s_host, (const uint8_t *)&ip, false, 0);
    if (n) send_to(s, out, n, inet_addr("224.0.0.251"), MDNS_PORT);
}

static void mdns_task(void *arg)
{
    int s = -1;
    uint32_t bound_ip = 0;
    int announce_left = 0;
    uint8_t in[512], out[128];
    for (;;) {
        uint32_t ip = s_ip;
        if (ip != bound_ip) {                  /* new / changed address: (re)join the group */
            if (s >= 0) { close(s); s = -1; }
            bound_ip = ip;
            if (ip) {
                s = open_socket(ip);
                if (s >= 0) {
                    char a[16];
                    inet_ntoa_r(*(struct in_addr *)&ip, a, sizeof(a));
                    ESP_LOGI(TAG, "answering %s.local -> %s", s_host, a);
                    announce_left = 2;         /* RFC 6762 8.3: announce at least twice */
                } else {
                    bound_ip = 0;              /* retry next loop */
                }
            }
        }
        if (s < 0) { vTaskDelay(pdMS_TO_TICKS(1000)); continue; }
        if (announce_left > 0) { announce(s, ip); announce_left--; }

        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        int n = recvfrom(s, in, sizeof(in), 0, (struct sockaddr *)&from, &fl);
        if (n <= 0) continue;                  /* timeout: loop to re-check the IP */
        mdns_query_t q;
        if (!mdns_parse_query(in, (size_t)n, s_host, ntohs(from.sin_port), &q)) continue;
        size_t len = q.legacy ? mdns_build_answer(out, sizeof(out), s_host, (const uint8_t *)&ip, true, q.id)
                              : mdns_build_reply(out, sizeof(out), s_host, (const uint8_t *)&ip, &q);
        if (!len) continue;
        if (q.legacy)       send_to(s, out, len, from.sin_addr.s_addr, ntohs(from.sin_port));
        else if (q.unicast) send_to(s, out, len, from.sin_addr.s_addr, MDNS_PORT);
        else                send_to(s, out, len, inet_addr("224.0.0.251"), MDNS_PORT);
    }
}

void mdns_lite_start(const char *hostname)
{
    strncpy(s_host, hostname, sizeof(s_host) - 1);
    xTaskCreate(mdns_task, "mdns", 4096, NULL, 3, NULL);
}
