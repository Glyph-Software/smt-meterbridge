/*
 * Tiny mDNS responder: makes the board reachable as http://<MDNS_HOSTNAME>.local/
 * (A record only). Built on lwIP sockets + IGMP, no extra components.
 */
#pragma once

#include <stdint.h>

/* Starts the responder task (idle until an IP is set). */
void mdns_lite_start(const char *hostname);

/* Call with the station's IPv4 address (network byte order) whenever it changes; 0 = none. */
void mdns_lite_set_ip(uint32_t ip_be);
