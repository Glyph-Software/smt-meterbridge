#include "mdns_pkt.h"

#include <ctype.h>
#include <string.h>

#define TYPE_A    1
#define TYPE_AAAA 28
#define TYPE_NSEC 47
#define TYPE_ANY  255
#define CLASS_IN  1

static uint16_t rd16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint8_t *wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; return p + 2; }

/* Reads a (possibly compressed) DNS name at *off into dotted form. Advances *off past the
 * name in the original position. Returns false on malformed / looping names. */
static bool read_name(const uint8_t *pkt, size_t len, size_t *off, char *out, size_t cap)
{
    size_t pos = *off, o = 0;
    bool jumped = false;
    int hops = 0;
    for (;;) {
        if (pos >= len) return false;
        uint8_t l = pkt[pos];
        if ((l & 0xC0) == 0xC0) {                       /* compression pointer */
            if (pos + 1 >= len || ++hops > 8) return false;
            size_t target = (size_t)((l & 0x3F) << 8) | pkt[pos + 1];
            if (!jumped) *off = pos + 2;
            jumped = true;
            pos = target;
            continue;
        }
        if (l & 0xC0) return false;                     /* reserved label types */
        pos++;
        if (l == 0) break;
        if (pos + l > len || o + l + 2 > cap) return false;
        if (o) out[o++] = '.';
        memcpy(out + o, pkt + pos, l);
        o += l;
        pos += l;
    }
    out[o] = '\0';
    if (!jumped) *off = pos;
    return true;
}

static bool name_is_host(const char *name, const char *host)
{
    size_t hl = strlen(host);
    if (strlen(name) != hl + 6) return false;            /* "<host>.local" */
    for (size_t i = 0; i < hl; i++) {
        if (tolower((unsigned char)name[i]) != tolower((unsigned char)host[i])) return false;
    }
    const char *sfx = name + hl;
    const char *want = ".local";
    for (int i = 0; i < 6; i++) {
        if (tolower((unsigned char)sfx[i]) != want[i]) return false;
    }
    return true;
}

bool mdns_parse_query(const uint8_t *pkt, size_t len, const char *host, uint16_t src_port, mdns_query_t *out)
{
    memset(out, 0, sizeof(*out));
    if (len < 12) return false;
    uint16_t flags = rd16(pkt + 2);
    if (flags & 0x8000) return false;                   /* a response, not a query */
    if ((flags >> 11) & 0xF) return false;              /* opcode must be QUERY */
    uint16_t qd = rd16(pkt + 4);
    size_t off = 12;
    char name[256];
    for (int i = 0; i < qd && i < 32; i++) {
        if (!read_name(pkt, len, &off, name, sizeof(name)) || off + 4 > len) return false;
        uint16_t qtype = rd16(pkt + off), qclass = rd16(pkt + off + 2);
        off += 4;
        if ((qtype == TYPE_A || qtype == TYPE_AAAA || qtype == TYPE_ANY) &&
            ((qclass & 0x7FFF) == CLASS_IN || (qclass & 0x7FFF) == TYPE_ANY) && name_is_host(name, host)) {
            out->match = true;
            if (qtype != TYPE_AAAA) out->want_a = true;
            if (qclass & 0x8000) out->unicast = true;
        }
    }
    if (!out->match) return false;
    out->legacy = src_port != MDNS_PORT;
    if (out->legacy && !out->want_a) { out->match = false; return false; }   /* legacy AAAA: stay silent */
    out->id = rd16(pkt);
    return true;
}

static uint8_t *write_name(uint8_t *p, const char *host)
{
    size_t hl = strlen(host);
    *p++ = (uint8_t)hl;
    memcpy(p, host, hl);
    p += hl;
    *p++ = 5;
    memcpy(p, "local", 5);
    p += 5;
    *p++ = 0;
    return p;
}

size_t mdns_build_answer(uint8_t *buf, size_t cap, const char *host, const uint8_t ip[4],
                         bool legacy, uint16_t id)
{
    size_t hl = strlen(host);
    size_t name_len = hl + 1 + 6 + 1;
    size_t need = 12 + (legacy ? name_len + 4 : 0) + (legacy ? 2 : name_len) + 10 + 4;
    if (hl == 0 || hl > 63 || need > cap) return 0;

    uint8_t *p = buf;
    p = wr16(p, legacy ? id : 0);
    p = wr16(p, 0x8400);                                /* response, authoritative */
    p = wr16(p, legacy ? 1 : 0);                        /* questions */
    p = wr16(p, 1);                                     /* answers */
    p = wr16(p, 0);
    p = wr16(p, 0);
    if (legacy) {                                       /* echo the question (RFC 6762 6.7) */
        p = write_name(p, host);
        p = wr16(p, TYPE_A);
        p = wr16(p, CLASS_IN);
        p = wr16(p, 0xC00C);                            /* answer name -> question name */
    } else {
        p = write_name(p, host);
    }
    p = wr16(p, TYPE_A);
    p = wr16(p, legacy ? CLASS_IN : (0x8000 | CLASS_IN));   /* cache-flush bit only for mDNS */
    uint32_t ttl = legacy ? 10 : 120;
    p = wr16(p, (uint16_t)(ttl >> 16));
    p = wr16(p, (uint16_t)ttl);
    p = wr16(p, 4);
    memcpy(p, ip, 4);
    p += 4;
    return (size_t)(p - buf);
}

size_t mdns_build_reply(uint8_t *buf, size_t cap, const char *host, const uint8_t ip[4], const mdns_query_t *q)
{
    size_t hl = strlen(host);
    size_t name_len = hl + 1 + 6 + 1;
    size_t a_len = name_len + 10 + 4;                 /* A record */
    size_t nsec_len = 2 + 10 + 2 + 3;                 /* ptr name, fixed, next-name ptr, bitmap */
    size_t need = 12 + (q->want_a ? a_len : name_len + 10 + name_len) + (q->want_a ? nsec_len : 3);
    if (hl == 0 || hl > 63 || need > cap) return 0;

    uint8_t *p = buf;
    p = wr16(p, 0);
    p = wr16(p, 0x8400);
    p = wr16(p, 0);                                   /* no questions */
    p = wr16(p, 1);                                   /* 1 answer: A, or NSEC for AAAA-only */
    p = wr16(p, 0);
    p = wr16(p, q->want_a ? 1 : 0);                   /* NSEC as additional record with A */
    if (q->want_a) {
        p = write_name(p, host);                      /* name at offset 12 */
        p = wr16(p, TYPE_A);
        p = wr16(p, 0x8000 | CLASS_IN);
        p = wr16(p, 0); p = wr16(p, 120);
        p = wr16(p, 4);
        memcpy(p, ip, 4); p += 4;
        p = wr16(p, 0xC00C);                          /* NSEC owner -> name above */
    } else {
        p = write_name(p, host);
    }
    p = wr16(p, TYPE_NSEC);
    p = wr16(p, 0x8000 | CLASS_IN);
    p = wr16(p, 0); p = wr16(p, 120);
    if (q->want_a) {
        p = wr16(p, 2 + 3);
        p = wr16(p, 0xC00C);                          /* next domain name = own name */
    } else {
        p = wr16(p, (uint16_t)(name_len + 3));
        p = write_name(p, host);
    }
    *p++ = 0;                                         /* window block 0 */
    *p++ = 1;                                         /* bitmap length */
    *p++ = 0x40;                                      /* bit for type 1 (A) only */
    return (size_t)(p - buf);
}
