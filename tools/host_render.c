/*
 * Desktop tests and previews for the firmware's portable code (no ESP-IDF needed):
 *   1. smt_parse: login, meter list, on-demand read and interval responses (hand-written SAMPLE
 *      responses shaped like the ones in github.com/grahamwetzler/smart-meter-texas, plus any
 *      real responses saved by tools/smt_probe.py in tools/fixtures/live/).
 *   2. smt_logic: read cadence/back-off with a fake clock, meter arithmetic (power, today's
 *      energy across midnight and DST), history merge and refresh decisions.
 *   3. pm_ui: renders every page, checks that rendering in 43-row bands (as on the device) gives
 *      exactly the same pixels as one full frame, and writes PPM frames + a contact sheet.
 * Run through tools/host_test.sh.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app_config.h"
#include "board_pins.h"
#include "font.h"
#include "gfx.h"
#include "mdns_pkt.h"
#include "pm_ui.h"
#include "smt_logic.h"
#include "smt_parse.h"
#ifdef HAVE_QRCODEGEN
#include "qrcodegen.h"
#endif

static int s_fail, s_pass;
#define CHECK(cond, ...) do { if (cond) s_pass++; else { s_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define NEAR(a, b, eps) (fabs((double)(a) - (double)(b)) <= (eps))

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc(n + 1);
    if (fread(b, 1, n, f) != (size_t)n) { free(b); fclose(f); return NULL; }
    b[n] = 0;
    fclose(f);
    return b;
}

/* Builds an RD string with n slots; value(i) < 0 leaves the slot empty. */
static void make_rd(char *out, size_t len, int n, double (*value)(int))
{
    size_t o = 0;
    for (int i = 0; i < n; i++) {
        double v = value(i);
        if (v >= 0) o += snprintf(out + o, len - o, "%.3f-A", v);
        if (i < n - 1) o += snprintf(out + o, len - o, ",");
    }
}
static double v_normal(int i) { return (i >= 8 && i <= 11) ? -1 : 0.10 + 0.01 * (i % 7); }   /* 100 slots, 8-11 blank */
static double v_dst_end(int i) { return 0.25; }                                              /* 100 slots all filled */
static double v_96(int i) { return i == 70 ? 1.2 : 0.2; }

/* ---------------- 1. parser ---------------- */

static void test_parse(void)
{
    char tok[600], msg[80], esiid[32], meter[32];
    int n;
    CHECK(smt_parse_login("{\"token\":\"eyJabc.def\"}", tok, sizeof(tok), msg, sizeof(msg)) == SMT_PARSE_OK &&
          strcmp(tok, "eyJabc.def") == 0, "login token");
    CHECK(smt_parse_login("{\"errormessage\":\"ERR-USR-INVALIDPASSWORDERROR\"}", tok, sizeof(tok), msg, sizeof(msg)) ==
          SMT_PARSE_API_ERROR && strstr(msg, "INVALIDPASSWORD"), "login error message: %s", msg);
    CHECK(smt_parse_login("{\"tok", tok, sizeof(tok), msg, sizeof(msg)) == SMT_PARSE_BAD_JSON, "login truncated");
    CHECK(smt_parse_login("<html>Access Denied</html>", tok, sizeof(tok), msg, sizeof(msg)) == SMT_PARSE_BAD_JSON, "login html");

    const char *meters = "{\"data\":[{\"esiid\":\"10443720001111111\",\"meterNumber\":\"111111LG\",\"address\":\"X\"},"
                         "{\"esiid\":\"10443720002222222\",\"meterNumber\":\"222222LG\"}]}";
    CHECK(smt_parse_meters(meters, "", esiid, sizeof(esiid), meter, sizeof(meter), &n) == SMT_PARSE_OK && n == 2 &&
          strcmp(esiid, "10443720001111111") == 0 && strcmp(meter, "111111LG") == 0, "meters first");
    CHECK(smt_parse_meters(meters, "10443720002222222", esiid, sizeof(esiid), meter, sizeof(meter), &n) == SMT_PARSE_OK &&
          strcmp(meter, "222222LG") == 0, "meters chosen");
    /* numbers are accepted too (a 17-digit ESIID would not survive a JSON number, so SMT sends strings) */
    CHECK(smt_parse_meters("{\"data\":[{\"esiid\":1044372000333,\"meterNumber\":123456}]}", NULL, esiid, sizeof(esiid),
                           meter, sizeof(meter), &n) == SMT_PARSE_OK && strcmp(esiid, "1044372000333") == 0 &&
          strcmp(meter, "123456") == 0, "meters numeric fields: %s %s", esiid, meter);
    CHECK(smt_parse_meters("{\"data\":[]}", NULL, esiid, sizeof(esiid), meter, sizeof(meter), &n) == SMT_PARSE_NO_DATA, "no meters");

    smt_odr_t o;
    CHECK(smt_parse_odr("{\"data\":{\"odrstatus\":\"COMPLETED\",\"odrdate\":\"12/19/2026 14:30:12\",\"odrread\":\"48213.457\","
                        "\"odrusage\":\"12.1\",\"responseMessage\":\"SUCCESS\"}}", &o) == SMT_PARSE_OK &&
          strcmp(o.status, "COMPLETED") == 0 && o.has_read && NEAR(o.read_kwh, 48213.457, 1e-6), "odr completed");
    struct tm lt;
    localtime_r(&o.when, &lt);
    CHECK(lt.tm_hour == 14 && lt.tm_min == 30 && lt.tm_mday == 19 && lt.tm_isdst == 0, "odr local time");
    CHECK(smt_parse_odr("{\"data\":{\"odrstatus\":\"Pending\",\"odrdate\":\"\",\"odrread\":null}}", &o) == SMT_PARSE_OK &&
          strcmp(o.status, "PENDING") == 0 && !o.has_read && o.when == 0, "odr pending");
    CHECK(smt_parse_odr("{\"data\":{\"odrstatus\":\"COMPLETED\",\"odrdate\":\"07/04/2026 09:00:00\",\"odrread\":0}}", &o) ==
          SMT_PARSE_OK && !o.has_read, "odr zero read");
    localtime_r(&o.when, &lt);
    CHECK(lt.tm_hour == 9 && lt.tm_isdst == 1, "odr CDT time");
    CHECK(smt_parse_odr("{\"message\":\"Invalid Token\"}", &o) == SMT_PARSE_MISSING, "odr invalid token body");

    /* interval data */
    static char rd[2048], json[8192];
    smt_day_t days[8];
    make_rd(rd, sizeof(rd), 100, v_normal);
    snprintf(json, sizeof(json), "{\"data\":{\"energyData\":[{\"DT\":\"12/18/2026\",\"RT\":\"C\",\"RD\":\"%s\"},"
             "{\"DT\":\"12/18/2026\",\"RT\":\"G\",\"RD\":\"0.000-A\"}],\"errorMessage\":\"\"}}", rd);
    CHECK(smt_parse_intervals(json, days, 8, &n, msg, sizeof(msg)) == SMT_PARSE_OK && n == 1, "interval 1 day");
    double want = 0;
    for (int i = 0; i < 100; i++) if (v_normal(i) >= 0) want += v_normal(i);
    CHECK(days[0].n_values == 96 && NEAR(days[0].total_kwh, want, 1e-3) && days[0].day == 18, "interval total %f vs %f",
          days[0].total_kwh, want);
    CHECK(NEAR(days[0].slot_kwh[8], v_normal(12), 1e-6) && NEAR(days[0].slot_kwh[95], v_normal(99), 1e-6),
          "slot 12 is 2:00 AM, slot 99 is 11:45 PM");
    make_rd(rd, sizeof(rd), 100, v_dst_end);
    CHECK(smt_parse_rd(rd, &days[1]) == 100 && NEAR(days[1].total_kwh, 25.0, 1e-3) && NEAR(days[1].slot_kwh[4], 0.5, 1e-6) &&
          NEAR(days[1].slot_kwh[3], 0.25, 1e-6), "DST end day: repeated 1 AM hour added in");
    make_rd(rd, sizeof(rd), 96, v_96);
    CHECK(smt_parse_rd(rd, &days[2]) == 96 && NEAR(days[2].slot_kwh[70], 1.2, 1e-6), "96-slot day");
    CHECK(smt_parse_intervals("{\"data\":{\"energyData\":null,\"errorMessage\":\"No Energy Data received from the respective TDSP\"}}",
                              days, 8, &n, msg, sizeof(msg)) == SMT_PARSE_NO_DATA && n == 0 && strstr(msg, "TDSP"), "no interval data");
    CHECK(smt_parse_intervals("{\"data\":{\"energyData\":[{\"DT\":\"12/1", days, 8, &n, msg, sizeof(msg)) == SMT_PARSE_BAD_JSON,
          "interval truncated");
}

/* Real responses saved by tools/smt_probe.py (git-ignored). Parsed and summarised if present. */
static void test_live(const char *dir)
{
    char path[512], tok[1200], msg[120], esiid[32], meter[32];
    int n;
    snprintf(path, sizeof(path), "%s/live/login.json", dir);
    char *b = read_file(path);
    if (!b) { printf("live fixtures: none (run tools/smt_probe.py to add real responses)\n"); return; }
    smt_parse_err_t r = smt_parse_login(b, tok, sizeof(tok), msg, sizeof(msg));
    CHECK(r == SMT_PARSE_OK, "live login parses (%d %s)", r, msg);
    free(b);
    snprintf(path, sizeof(path), "%s/live/meter.json", dir);
    if ((b = read_file(path))) {
        CHECK(smt_parse_meters(b, NULL, esiid, sizeof(esiid), meter, sizeof(meter), &n) == SMT_PARSE_OK, "live meter list");
        printf("live meter list: %d meter(s)\n", n);
        free(b);
    }
    snprintf(path, sizeof(path), "%s/live/latestodrread.json", dir);
    if ((b = read_file(path))) {
        smt_odr_t o;
        CHECK(smt_parse_odr(b, &o) == SMT_PARSE_OK, "live latest read");
        printf("live latest read: %s %s %.3f kWh\n", o.status, o.date, o.read_kwh);
        free(b);
    }
    const char *iv[] = { "interval_1day", "interval_7day" };
    for (int k = 0; k < 2; k++) {
        snprintf(path, sizeof(path), "%s/live/%s.json", dir, iv[k]);
        if (!(b = read_file(path))) continue;
        smt_day_t days[8];
        r = smt_parse_intervals(b, days, 8, &n, msg, sizeof(msg));
        CHECK(r == SMT_PARSE_OK || r == SMT_PARSE_NO_DATA, "live %s parses (%d)", iv[k], r);
        printf("live %s: %d day(s)%s%s\n", iv[k], n, msg[0] ? ", message: " : "", msg);
        for (int i = 0; i < n; i++)
            printf("  %04d-%02d-%02d %d values, %.3f kWh\n", days[i].year, days[i].month, days[i].day, days[i].n_values,
                   days[i].total_kwh);
        free(b);
    }
}

/* ---------------- 2. logic ---------------- */

static time_t at(int y, int mo, int d, int h, int mi) { return smt_local_epoch(y, mo, d, h, mi, 0); }

static void test_logic(void)
{
    smt_sched_t s;
    time_t t = at(2026, 12, 19, 10, 0);
    smt_sched_init(&s, t);
    CHECK(s.next_read == t, "first read immediately");
    smt_sched_report(&s, t, SMT_OUT_OK);
    CHECK(s.next_read == t + SMT_READ_FAST_S, "fast cadence after OK");
    t += SMT_READ_FAST_S;
    smt_sched_report(&s, t, SMT_OUT_IGNORED);
    CHECK(s.next_read == t + SMT_READ_SLOW_S && smt_sched_interval(&s, t) == SMT_READ_SLOW_S, "slow after ignored read");
    t += SMT_READ_SLOW_S;
    smt_sched_report(&s, t, SMT_OUT_OK);
    CHECK(s.next_read == t + SMT_READ_SLOW_S, "stays slow during the hold");
    t += SMT_SLOW_HOLD_S;
    smt_sched_report(&s, t, SMT_OUT_OK);
    CHECK(s.next_read == t + SMT_READ_FAST_S, "fast again after the hold");
    static const int bo[] = SMT_NET_BACKOFF_S;
    for (int i = 0; i < 6; i++) {
        smt_sched_report(&s, t, SMT_OUT_NET);
        int want = bo[i < 4 ? i : 3];
        CHECK(s.next_read == t + want, "net back-off step %d: %ld", i, (long)(s.next_read - t));
    }
    smt_sched_report(&s, t, SMT_OUT_OK);
    CHECK(s.net_fails == 0, "back-off reset");
    smt_sched_report(&s, t, SMT_OUT_AUTH);
    CHECK(s.next_read == t + SMT_AUTH_RETRY_S, "auth retry");
    smt_sched_report(&s, t, SMT_OUT_LOCKED);
    CHECK(s.next_read >= t + 3600, "locked waits >= 1 h");

    /* meter arithmetic */
    smt_meter_t m;
    memset(&m, 0, sizeof(m));
    int w, span;
    double kwh;
    time_t since;
    CHECK(smt_meter_add(&m, 1000.0, at(2026, 12, 19, 23, 40)), "add 1");
    CHECK(!smt_meter_power_w(&m, &w, &span), "no power from one read");
    CHECK(smt_meter_today_kwh(&m, at(2026, 12, 19, 23, 50), &kwh, &since) && kwh == 0 && since == at(2026, 12, 19, 23, 40),
          "partial day baseline");
    CHECK(smt_meter_add(&m, 1001.0, at(2026, 12, 20, 0, 20)), "add 2 (after midnight)");
    CHECK(smt_meter_power_w(&m, &w, &span) && w == 1500 && span == 2400, "1 kWh in 40 min = 1500 W (%d)", w);
    CHECK(smt_meter_today_kwh(&m, at(2026, 12, 20, 0, 30), &kwh, &since) && NEAR(kwh, 0.5, 1e-9) &&
          since == at(2026, 12, 20, 0, 0), "midnight interpolated: %.3f", kwh);
    CHECK(!smt_meter_add(&m, 1001.5, at(2026, 12, 20, 0, 20)), "duplicate ignored");
    CHECK(!smt_meter_add(&m, 1001.5, at(2026, 12, 20, 0, 10)), "older ignored");
    CHECK(smt_meter_add(&m, 1003.0, at(2026, 12, 20, 0, 50)) && smt_meter_power_w(&m, &w, &span) && w == 4000, "4 kW");
    CHECK(!smt_meter_today_kwh(&m, at(2026, 12, 21, 8, 0), &kwh, &since), "no 'today' value on a later day");
    CHECK(smt_meter_add(&m, 1010.0, at(2026, 12, 20, 9, 0)) && !smt_meter_power_w(&m, &w, &span), "gap > 3 h: no power");
    CHECK(smt_meter_add(&m, 5.0, at(2026, 12, 20, 9, 30)) && m.prev.t == 0 && m.base_kwh == 5.0, "register reset restarts");
    /* DST end (2026-11-01, 1 AM repeats): 25 h day, midnight still found */
    memset(&m, 0, sizeof(m));
    smt_meter_add(&m, 100.0, at(2026, 10, 31, 23, 30));
    smt_meter_add(&m, 101.0, at(2026, 11, 1, 0, 30));
    CHECK(smt_meter_today_kwh(&m, at(2026, 11, 1, 1, 0), &kwh, &since) && NEAR(kwh, 0.5, 1e-9), "DST end day midnight");

    /* history */
    CHECK(smt_ymd_add_days(20261231, 1) == 20270101 && smt_ymd_add_days(20260301, -1) == 20260228, "date arithmetic");
    CHECK(smt_weekday(20261219) == 6, "2026-12-19 is a Saturday");
    smt_hist_t h;
    memset(&h, 0, sizeof(h));
    time_t now = at(2026, 12, 19, 9, 0);
    int from, to;
    CHECK(smt_hist_range(&h, now, &from, &to) && from == 20261212 && to == 20261218, "initial range %d..%d", from, to);
    CHECK(smt_hist_due(&h, now, 0), "due at boot");
    smt_day_t d[9];
    memset(d, 0, sizeof(d));
    for (int i = 0; i < 9; i++) { d[i].year = 2026; d[i].month = 12; d[i].day = 9 + i; d[i].total_kwh = (float)i; }
    smt_hist_merge(&h, d, 9);                          /* 12/09..12/17: keeps the newest 7 */
    CHECK(h.n == 7 && h.day[0].day == 11 && h.day[6].day == 17, "merge keeps newest 7 (%d..%d)", h.day[0].day, h.day[6].day);
    CHECK(smt_hist_range(&h, now, &from, &to) && from == 20261218 && to == 20261218, "only yesterday missing");
    CHECK(!smt_hist_due(&h, now, now - 3600) && smt_hist_due(&h, now, now - SMT_HIST_RETRY_S), "retry spacing");
    d[0].day = 18; d[0].total_kwh = 30;
    smt_hist_merge(&h, d, 1);
    CHECK(h.n == 7 && h.day[6].day == 18 && h.day[0].day == 12, "append newest");
    CHECK(!smt_hist_due(&h, now, 0), "complete: not due");
    d[0].day = 15; d[0].total_kwh = 99;
    smt_hist_merge(&h, d, 1);
    CHECK(h.n == 7 && h.day[3].total_kwh == 99, "replace revised day");
}

/* ---------------- 3. rendering ---------------- */

#define W LCD_H_RES
#define H LCD_V_RES

static void write_ppm(const char *path, const uint16_t *px, int w, int h)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; i++) {
        uint16_t v = px[i];
        uint8_t rgb[3] = { (uint8_t)(((v >> 11) & 31) * 255 / 31), (uint8_t)(((v >> 5) & 63) * 255 / 63),
                           (uint8_t)((v & 31) * 255 / 31) };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

static uint16_t s_full[W * H], s_banded[W * H];
static uint8_t s_arena[UI_MASK_CACHE_BYTES];

static void render_full(const pm_ui_state_t *s)
{
    canvas_t c = { s_full, W, H, 0 };
    mcache_frame_begin();
    pm_ui_render(&c, s);
    mcache_frame_end();
}

static void render_banded(const pm_ui_state_t *s)
{
    static uint16_t band[W * UI_BAND_ROWS];
    mcache_frame_begin();
    for (int y = 0; y < H; y += UI_BAND_ROWS) {
        int bh = H - y < UI_BAND_ROWS ? H - y : UI_BAND_ROWS;
        canvas_t c = { band, W, bh, y };
        pm_ui_render(&c, s);
        memcpy(&s_banded[y * W], band, sizeof(uint16_t) * W * bh);
    }
    mcache_frame_end();
}

static double v_house(int i)
{
    /* plausible winter weekday: night base load, morning and evening peaks (kWh per 15 min) */
    double hr = i / 4.0;
    double v = 0.12 + 0.05 * sin(i * 1.7);
    if (hr >= 6.5 && hr < 9) v += 0.35 + 0.1 * sin(i);
    if (hr >= 17 && hr < 22) v += 0.55 + 0.25 * sin(i * 0.9);
    if (hr >= 13 && hr < 15) v += 0.15;
    return v < 0.05 ? 0.05 : v;
}

static smt_hist_t s_hist;

static void sample_hist(void)
{
    static char rd[2048];
    memset(&s_hist, 0, sizeof(s_hist));
    static const float scale[7] = { 0.85f, 1.10f, 0.95f, 1.25f, 0.80f, 1.05f, 1.15f };
    for (int k = 0; k < 7; k++) {
        smt_day_t d;
        memset(&d, 0, sizeof(d));
        make_rd(rd, sizeof(rd), 100, v_house);
        smt_parse_rd(rd, &d);
        for (int i = 0; i < SMT_SLOTS_PER_DAY; i++) d.slot_kwh[i] *= scale[k];
        d.total_kwh *= scale[k];
        d.year = 2026; d.month = 12; d.day = 12 + k;
        smt_hist_merge(&s_hist, &d, 1);
    }
}

typedef struct { const char *name; pm_ui_state_t st; } frame_t;

static void base_state(pm_ui_state_t *s)
{
    memset(s, 0, sizeof(*s));
    snprintf(s->clock, sizeof(s->clock), "10:47 PM");
    s->dot = PM_DOT_LIVE;
    s->page_count = 3;
    s->hist = &s_hist;
    s->today_ymd = 20261219;
}

/* ---------------- mDNS packets (http://meterbridge.local/) ---------------- */

static size_t mk_query(uint8_t *b, uint16_t id, const char *labels[], int nl, uint16_t qtype, uint16_t qclass)
{
    size_t o = 0;
    b[o++] = id >> 8; b[o++] = id & 255; b[o++] = 0; b[o++] = 0;       /* flags: query */
    b[o++] = 0; b[o++] = 1; memset(b + o, 0, 6); o += 6;                /* 1 question */
    for (int i = 0; i < nl; i++) { size_t l = strlen(labels[i]); b[o++] = (uint8_t)l; memcpy(b + o, labels[i], l); o += l; }
    b[o++] = 0;
    b[o++] = qtype >> 8; b[o++] = qtype & 255; b[o++] = qclass >> 8; b[o++] = qclass & 255;
    return o;
}

static void test_mdns(void)
{
    printf("[mdns]\n");
    uint8_t q[128], r[128];
    mdns_query_t res;
    const char *n1[] = { "meterbridge", "local" }, *n2[] = { "MeterBridge", "LOCAL" }, *n3[] = { "printer", "local" };
    size_t len = mk_query(q, 0, n1, 2, 1, 1);
    CHECK(mdns_parse_query(q, len, "meterbridge", 5353, &res) && res.match && !res.unicast && !res.legacy,
          "A query for meterbridge.local matches (multicast reply)");
    len = mk_query(q, 0, n2, 2, 255, 0x8001);
    CHECK(mdns_parse_query(q, len, "meterbridge", 5353, &res) && res.unicast, "ANY query, mixed case, QU bit -> unicast reply");
    len = mk_query(q, 0x1234, n1, 2, 1, 1);
    CHECK(mdns_parse_query(q, len, "meterbridge", 49152, &res) && res.legacy && res.id == 0x1234,
          "legacy one-shot query (src port != 5353) keeps its ID");
    len = mk_query(q, 0, n1, 2, 28, 1);
    CHECK(mdns_parse_query(q, len, "meterbridge", 5353, &res) && !res.want_a, "AAAA query recognised (answered with NSEC: no IPv6)");
    len = mk_query(q, 7, n1, 2, 28, 1);
    CHECK(!mdns_parse_query(q, len, "meterbridge", 40000, &res), "legacy AAAA query ignored");
    len = mk_query(q, 0, n3, 2, 1, 1);
    CHECK(!mdns_parse_query(q, len, "meterbridge", 5353, &res), "other host names ignored");
    len = mk_query(q, 0, n1, 2, 1, 1); q[2] = 0x84;
    CHECK(!mdns_parse_query(q, len, "meterbridge", 5353, &res), "responses (QR bit) ignored");
    len = mk_query(q, 0, n1, 2, 1, 1);
    int trunc_ok = 1;
    for (size_t l = 0; l < len; l++) if (mdns_parse_query(q, l, "meterbridge", 5353, &res)) trunc_ok = 0;
    CHECK(trunc_ok, "every truncation of a valid query is rejected safely");
    uint8_t loop[] = { 0,0,0,0, 0,1,0,0,0,0,0,0, 0xC0, 12, 0,1,0,1 };    /* name points at itself */
    CHECK(!mdns_parse_query(loop, sizeof(loop), "meterbridge", 5353, &res), "self-referencing compression pointer rejected");

    const uint8_t ip[4] = { 192, 168, 1, 184 };
    size_t n = mdns_build_answer(r, sizeof(r), "meterbridge", ip, false, 0);
    static const uint8_t want[] = { 0,0, 0x84,0, 0,0, 0,1, 0,0, 0,0,
        11,'m','e','t','e','r','b','r','i','d','g','e', 5,'l','o','c','a','l', 0, 0,1, 0x80,1, 0,0,0,120, 0,4, 192,168,1,184 };
    CHECK(n == sizeof(want) && memcmp(r, want, n) == 0, "mDNS answer bytes: meterbridge.local A 192.168.1.184, TTL 120, cache-flush (%zu bytes)", n);
    n = mdns_build_answer(r, sizeof(r), "meterbridge", ip, true, 0x1234);
    CHECK(n > 0 && r[0] == 0x12 && r[1] == 0x34 && r[5] == 1 && n == 51 && r[n - 4] == 192 && r[n - 7] == 10 && r[n - 13] == 1 && r[n - 16] == 0xC0,
          "legacy answer echoes ID + question, TTL 10");
    CHECK(mdns_build_answer(r, 20, "meterbridge", ip, false, 0) == 0, "too-small buffer returns 0");
    mdns_query_t qa = { .match = true, .want_a = true }, q6 = { .match = true, .want_a = false };
    n = mdns_build_reply(r, sizeof(r), "meterbridge", ip, &qa);
    static const uint8_t want_a[] = { 0,0, 0x84,0, 0,0, 0,1, 0,0, 0,1,
        11,'m','e','t','e','r','b','r','i','d','g','e', 5,'l','o','c','a','l', 0, 0,1, 0x80,1, 0,0,0,120, 0,4, 192,168,1,184,
        0xC0,12, 0,47, 0x80,1, 0,0,0,120, 0,5, 0xC0,12, 0,1,0x40 };
    CHECK(n == sizeof(want_a) && memcmp(r, want_a, n) == 0, "A reply + NSEC(A only) additional record (%zu bytes)", n);
    n = mdns_build_reply(r, sizeof(r), "meterbridge", ip, &q6);
    static const uint8_t want_6[] = { 0,0, 0x84,0, 0,0, 0,1, 0,0, 0,0,
        11,'m','e','t','e','r','b','r','i','d','g','e', 5,'l','o','c','a','l', 0, 0,47, 0x80,1, 0,0,0,120, 0,22,
        11,'m','e','t','e','r','b','r','i','d','g','e', 5,'l','o','c','a','l', 0, 0,1,0x40 };
    CHECK(n == sizeof(want_6) && memcmp(r, want_6, n) == 0, "AAAA-only query -> NSEC answer saying no AAAA (%zu bytes)", n);
    CHECK(mdns_build_reply(r, 40, "meterbridge", ip, &qa) == 0, "reply: too-small buffer returns 0");
}

int main(int argc, char **argv)
{
    const char *fixtures = argc > 1 ? argv[1] : "tools/fixtures";
    const char *out = argc > 2 ? argv[2] : "build-host";
    setenv("TZ", TIME_POSIX_TZ, 1);
    tzset();

    test_parse();
    test_live(fixtures);
    test_logic();
    test_mdns();

    /* every glyph used by the UI exists */
    const char *strings[] = { "HOME ENERGY", "USING NOW", "AVERAGE OVER THE LAST 30 MIN", "TODAY", "METER", "KWH",
                              "SINCE MIDNIGHT", "AFTER THE FIRST READ", "NO READ YET", "READ 10:32 PM", "YESTERDAY, DEC 18",
                              "PEAK 4.1 KW", "AT 6:15 PM", "KWH USED", "DAILY USE", "KWH / DAY AVG", "ADD TO APPLE HOME",
                              "SCAN WITH IPHONE", "2. TAP +, ADD ACCESSORY", "SETUP CODE", "3497-011-2332",
                              "UNCERTIFIED DIY DEVICE", "SAMPLE", "48,213", "12/18", "NEXT READ 11:17 PM",
                              "UPDATE FAILED - NETWORK ERROR", "STALE - LAST READ 3 H AGO", "SMART METER TEXAS LOGIN NEEDED",
                              "MAIN/CONFIG/SMT_SECRETS.H", "REQUESTING A METER READ", "SIGNING IN", "WAITING FOR WI-FI",
                              "UPDATING FIRMWARE", "47%", "100%", "DO NOT UNPLUG", "REBOOTING - DO NOT UNPLUG", "UPDATE INSTALLED", "REBOOTING",
                              "FIRMWARE UPDATE FAILED", "THE CURRENT FIRMWARE KEEPS RUNNING", "WRONG BOARD",
                              "INVALID FIRMWARE FILE", "ANOTHER UPLOAD RUNNING", "FILE TOO LARGE" };
    for (unsigned i = 0; i < sizeof(strings) / sizeof(strings[0]); i++)
        CHECK(font_has_glyphs(strings[i]), "missing glyph in \"%s\"", strings[i]);

    char num[16];
    const char *unit;
    pm_fmt_power(842, num, sizeof(num), &unit);
    CHECK(!strcmp(num, "842") && !strcmp(unit, "W"), "842 W");
    pm_fmt_power(1846, num, sizeof(num), &unit);
    CHECK(!strcmp(num, "1.85") && !strcmp(unit, "KW"), "1.85 kW (%s)", num);
    pm_fmt_power(1999, num, sizeof(num), &unit);
    CHECK(!strcmp(num, "1.99") || !strcmp(num, "2.00"), "1999 W rounding (%s)", num);
    pm_fmt_power(12960, num, sizeof(num), &unit);
    CHECK(!strcmp(num, "12.9") || !strcmp(num, "13.0"), "12.96 kW (%s)", num);
    pm_fmt_kwh(48213.46, num, sizeof(num));
    CHECK(!strcmp(num, "48,213"), "48,213 (%s)", num);
    pm_fmt_clock(0, 5, num, sizeof(num));
    CHECK(!strcmp(num, "12:05 AM"), "12:05 AM");

    /* frames */
    sample_hist();
    static uint8_t qr_mod[177 * 177];
    int qr_size = 0;
#ifdef HAVE_QRCODEGEN
    {
        uint8_t q[qrcodegen_BUFFER_LEN_MAX], tmp[qrcodegen_BUFFER_LEN_MAX];
        /* CHIP's documented test payload (passcode 20202021, discriminator 3840) */
        if (qrcodegen_encodeText("MT:Y.K9042C00KA0648G00", tmp, q, qrcodegen_Ecc_LOW, 1, 40, qrcodegen_Mask_AUTO, true)) {
            qr_size = qrcodegen_getSize(q);
            for (int y = 0; y < qr_size; y++)
                for (int x = 0; x < qr_size; x++) qr_mod[y * qr_size + x] = qrcodegen_getModule(q, x, y);
        }
        CHECK(qr_size >= 21 && qr_size <= 29, "Matter payload fits QR version 1-3 (size %d)", qr_size);
    }
#else
    printf("QR: qrcodegen not found (run idf.py reconfigure once to download managed components)\n");
#endif

    static frame_t fr[16];
    int nf = 0;
    pm_ui_state_t *s;

    s = &fr[nf].st; fr[nf++].name = "now_evening"; base_state(s);
    s->have_power = true; s->power_w = 1846; s->power_span_min = 30;
    s->have_today = true; s->today_kwh = 23.4f;
    s->have_meter = true; s->meter_kwh = 48213.46; snprintf(s->read_time, sizeof(s->read_time), "10:32 PM");
    snprintf(s->status, sizeof(s->status), "NEXT READ 11:02 PM");

    s = &fr[nf].st; fr[nf++].name = "now_low"; base_state(s);
    s->have_power = true; s->power_w = 412; s->power_span_min = 60;
    s->have_today = true; s->today_kwh = 6.84f; snprintf(s->today_since, sizeof(s->today_since), "9:30 AM");
    s->have_meter = true; s->meter_kwh = 48195.2; snprintf(s->read_time, sizeof(s->read_time), "3:30 PM");
    snprintf(s->status, sizeof(s->status), "SMT LIMITS READS - NEXT 4:30 PM");

    s = &fr[nf].st; fr[nf++].name = "now_heavy_stale"; base_state(s);
    s->dot = PM_DOT_STALE; s->have_power = true; s->power_w = 5320; s->power_span_min = 30;
    s->have_today = true; s->today_kwh = 41.2f;
    s->have_meter = true; s->meter_kwh = 48250.0; snprintf(s->read_time, sizeof(s->read_time), "7:15 PM");
    snprintf(s->status, sizeof(s->status), "STALE - LAST READ 3 H AGO"); s->status_warn = true;

    s = &fr[nf].st; fr[nf++].name = "now_first_read"; base_state(s);
    s->dot = PM_DOT_BUSY; s->page_count = 1;
    snprintf(s->hero_msg, sizeof(s->hero_msg), "REQUESTING A METER READ");
    snprintf(s->hero_sub, sizeof(s->hero_sub), "SMART METER TEXAS TAKES UP TO 5 MIN");

    s = &fr[nf].st; fr[nf++].name = "now_one_read"; base_state(s);
    s->dot = PM_DOT_LIVE; s->page_count = 1;
    s->have_meter = true; s->meter_kwh = 48213.46; snprintf(s->read_time, sizeof(s->read_time), "10:32 PM");
    s->have_today = true; s->today_kwh = 0; snprintf(s->today_since, sizeof(s->today_since), "10:32 PM");
    snprintf(s->hero_msg, sizeof(s->hero_msg), "WAITING FOR A SECOND READ");
    snprintf(s->hero_sub, sizeof(s->hero_sub), "POWER IS THE CHANGE BETWEEN TWO READS");
    snprintf(s->status, sizeof(s->status), "NEXT READ 11:02 PM");

    s = &fr[nf].st; fr[nf++].name = "now_failed"; base_state(s);
    s->dot = PM_DOT_FAILED; s->have_power = true; s->power_w = 960; s->power_span_min = 30;
    s->have_today = true; s->today_kwh = 18.0f; s->have_meter = true; s->meter_kwh = 48201.9;
    snprintf(s->read_time, sizeof(s->read_time), "9:47 PM");
    snprintf(s->status, sizeof(s->status), "UPDATE FAILED - NETWORK ERROR"); s->status_warn = true;

    s = &fr[nf].st; fr[nf++].name = "day"; base_state(s); s->page = PM_PAGE_DAY; s->page_index = 1;
    s = &fr[nf].st; fr[nf++].name = "week"; base_state(s); s->page = PM_PAGE_WEEK; s->page_index = 2;

    s = &fr[nf].st; fr[nf++].name = "pair"; base_state(s); s->page = PM_PAGE_PAIR; s->dot = PM_DOT_NONE;
    s->page_count = 1; s->qr = qr_mod; s->qr_size = qr_size;
    snprintf(s->manual_code, sizeof(s->manual_code), "3497-011-2332");

    s = &fr[nf].st; fr[nf++].name = "setup"; base_state(s); s->page = PM_PAGE_MESSAGE; s->dot = PM_DOT_NONE;
    s->page_count = 0; s->msg_error = true;
    snprintf(s->msg_title, sizeof(s->msg_title), "SMT LOGIN NEEDED");
    snprintf(s->msg_line1, sizeof(s->msg_line1), "ADD MAIN/CONFIG/SMT_SECRETS.H");
    snprintf(s->msg_line2, sizeof(s->msg_line2), "WITH YOUR SMARTMETERTEXAS.COM LOGIN");

    s = &fr[nf].st; fr[nf++].name = "auth_failed"; base_state(s); s->page = PM_PAGE_MESSAGE; s->dot = PM_DOT_FAILED;
    s->page_count = 0; s->msg_error = true;
    snprintf(s->msg_title, sizeof(s->msg_title), "SMT LOGIN REJECTED");
    snprintf(s->msg_line1, sizeof(s->msg_line1), "CHECK USERNAME AND PASSWORD IN SMT_SECRETS.H");
    snprintf(s->msg_line2, sizeof(s->msg_line2), "NEXT TRY 4:47 AM");

    s = &fr[nf].st; fr[nf++].name = "ota_progress"; base_state(s); s->page = PM_PAGE_MESSAGE;
    s->dot = PM_DOT_NONE; s->page_count = 0; s->show_progress = true; s->progress = 47;
    snprintf(s->msg_title, sizeof(s->msg_title), "UPDATING FIRMWARE");
    snprintf(s->msg_line2, sizeof(s->msg_line2), "DO NOT UNPLUG");

    s = &fr[nf].st; fr[nf++].name = "ota_done"; *s = fr[nf - 2].st; s->progress = 100;
    snprintf(s->msg_title, sizeof(s->msg_title), "UPDATE INSTALLED");
    snprintf(s->msg_line2, sizeof(s->msg_line2), "REBOOTING - DO NOT UNPLUG");

    s = &fr[nf].st; fr[nf++].name = "demo"; *s = fr[0].st; s->demo = true;

    char path[512];
    snprintf(path, sizeof(path), "mkdir -p %s/frames", out);
    if (system(path) != 0) return 1;

    mcache_init(s_arena, sizeof(s_arena));
    const int cols = 3, rows = (nf + cols - 1) / cols, gap = 6;
    const int SW = cols * W + (cols + 1) * gap, SH = rows * H + (rows + 1) * gap;
    uint16_t *sheet = calloc((size_t)SW * SH, sizeof(uint16_t));
    for (int i = 0; i < SW * SH; i++) sheet[i] = 0x4208;
    for (int f = 0; f < nf; f++) {
        render_full(&fr[f].st);
        render_banded(&fr[f].st);
        int diff = 0;
        for (int i = 0; i < W * H; i++) diff += s_full[i] != s_banded[i];
        CHECK(diff == 0, "%s: banded render differs in %d pixels", fr[f].name, diff);
        snprintf(path, sizeof(path), "%s/frames/%s.ppm", out, fr[f].name);
        write_ppm(path, s_banded, W, H);
        int ox = gap + (f % cols) * (W + gap), oy = gap + (f / cols) * (H + gap);
        for (int y = 0; y < H; y++) memcpy(&sheet[(oy + y) * SW + ox], &s_banded[y * W], W * sizeof(uint16_t));
    }
    printf("mask cache: %u bytes used, %u wanted (arena %u)\n", mcache_used(), mcache_wanted(), (unsigned)sizeof(s_arena));
    snprintf(path, sizeof(path), "%s/contact_sheet.ppm", out);
    write_ppm(path, sheet, SW, SH);
    free(sheet);

    /* render cost: wall time of one banded frame (desktop, indicative only) */
    clock_t c0 = clock();
    for (int k = 0; k < 20; k++) render_banded(&fr[0].st);
    printf("banded render: %.2f ms per frame on this machine\n", (double)(clock() - c0) * 1000.0 / CLOCKS_PER_SEC / 20);

    printf("%d checks passed, %d failed\n", s_pass, s_fail);
    return s_fail ? 1 : 0;
}
