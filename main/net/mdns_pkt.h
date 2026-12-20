/*
 * Minimal mDNS (RFC 6762) packet handling: recognise queries for "<host>.local" (A / ANY)
 * and build the A-record answer. Plain C, host-testable (tools/host_render.c).
 * Deliberately small: one A record, no probing/conflict resolution, no services.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MDNS_PORT 5353

typedef struct {
    bool     match;        /* a question asks for <host>.local (A, AAAA or ANY) */
    bool     want_a;       /* A or ANY asked: include the A record */
    bool     unicast;      /* QU bit set: reply unicast to the asker (port 5353) */
    bool     legacy;       /* source port != 5353: one-shot resolver, unicast + echo question */
    uint16_t id;           /* query ID (echoed for legacy queries) */
} mdns_query_t;

/* Parses a received packet. Returns false for responses, malformed packets or other names. */
bool mdns_parse_query(const uint8_t *pkt, size_t len, const char *host, uint16_t src_port, mdns_query_t *out);

/* Builds an authoritative answer "<host>.local A ip" (ip = 4 bytes, network order).
 * For legacy queries pass legacy=true: echoes the ID and question, TTL 10 s, no cache-flush.
 * Returns the packet length, or 0 if `cap` is too small. */
size_t mdns_build_answer(uint8_t *buf, size_t cap, const char *host, const uint8_t ip[4],
                         bool legacy, uint16_t id);

/* Builds the reply to a parsed (non-legacy) query: the A record if asked for, plus an NSEC
 * record stating that A is the only address type (so IPv6/AAAA lookups end immediately
 * instead of timing out, RFC 6762 6.1). Returns the length, or 0 if `cap` is too small. */
size_t mdns_build_reply(uint8_t *buf, size_t cap, const char *host, const uint8_t ip[4], const mdns_query_t *q);
