#include "pm_ui.h"

#include <stdio.h>
#include <string.h>

#include "app_config.h"
#include "board_pins.h"
#include "font.h"

/* ---------------- palette ---------------- */
#define C_BG_TOP     0x111B2E
#define C_BG_BOTTOM  0x060A12
#define C_TEXT       0xF2F6FA
#define C_TEXT_2     0x93A3B8     /* secondary labels */
#define C_TEXT_3     0x5D6B80     /* axis labels */
#define C_TILE       0xFFFFFF     /* drawn at low alpha */
#define C_LOW        0x2EE6A8     /* teal: light load */
#define C_MID        0xFFB547     /* amber */
#define C_HIGH       0xFF5D73     /* coral: heavy load */
#define C_LIVE       0x3DDC84
#define C_BUSY       0x4FA3FF
#define C_FAILED     0x8A94A3
#define C_STALE      0xFFB547
#define C_DEMO       0xB38CFF

static const font_style_t ST_BAR    = { 10.0f, 0.15f, 0.05f };
static const font_style_t ST_LABEL  = { 8.0f,  0.16f, 0.08f };
static const font_style_t ST_TINY   = { 7.0f,  0.16f, 0.06f };
static const font_style_t ST_BODY   = { 10.0f, 0.15f, 0.03f };
static const font_style_t ST_HERO   = { 50.0f, 0.13f, 0.02f };
static const font_style_t ST_UNIT   = { 15.0f, 0.15f, 0.02f };
static const font_style_t ST_TILEV  = { 23.0f, 0.14f, 0.02f };
static const font_style_t ST_HEAD   = { 24.0f, 0.14f, 0.02f };
static const font_style_t ST_SMALLU = { 9.0f,  0.16f, 0.05f };
static const font_style_t ST_TITLE  = { 15.0f, 0.15f, 0.04f };
static const font_style_t ST_CODE   = { 15.0f, 0.15f, 0.06f };

static font_style_t sized(font_style_t st, float size) { st.size = size; return st; }

/* Draws text shrunk (if needed) to fit max_w pixels. */
static float draw_fit(canvas_t *c, float x, float y, const char *s, const font_style_t *st, text_align_t al,
                      rgb_t col, float max_w)
{
    float w = font_text_width(s, st);
    if (w <= max_w || w <= 0) return font_draw(c, x, y, s, st, al, col, 0);
    font_style_t f = sized(*st, st->size * max_w / w);
    return font_draw(c, x, y + (st->size - f.size) / 2, s, &f, al, col, 0);
}

/* Load colour: teal -> amber -> coral as t goes 0 -> 255. */
static rgb_t ramp(int t)
{
    if (t < 0) t = 0;
    if (t > 255) t = 255;
    return t < 128 ? rgb_lerp(C_LOW, C_MID, t * 2) : rgb_lerp(C_MID, C_HIGH, (t - 128) * 2);
}

/* ---------------- formatting ---------------- */

void pm_fmt_power(int watts, char *num, int num_len, const char **unit)
{
    if (watts < 0) watts = 0;
    if (watts < 1000) { snprintf(num, num_len, "%d", watts); *unit = "W"; return; }
    if (watts < 10000) snprintf(num, num_len, "%d.%02d", watts / 1000, (watts % 1000 + 5) / 10 >= 100 ? 99 : (watts % 1000 + 5) / 10);
    else               snprintf(num, num_len, "%d.%d", watts / 1000, (watts % 1000 + 50) / 100 >= 10 ? 9 : (watts % 1000 + 50) / 100);
    *unit = "KW";
}

static void fmt_thousands(long v, char *buf, int len)
{
    if (v < 1000) { snprintf(buf, len, "%ld", v); return; }
    if (v < 1000000) { snprintf(buf, len, "%ld,%03ld", v / 1000, v % 1000); return; }
    snprintf(buf, len, "%ld,%03ld,%03ld", v / 1000000, v / 1000 % 1000, v % 1000);
}

void pm_fmt_kwh(double kwh, char *buf, int len)
{
    if (kwh < 0) kwh = 0;
    if (kwh < 10)        snprintf(buf, len, "%.2f", kwh);
    else if (kwh < 1000) snprintf(buf, len, "%.1f", kwh);
    else                 fmt_thousands((long)(kwh + 0.5), buf, len);
}

void pm_fmt_clock(int h, int m, char *buf, int len)
{
    int h12 = h % 12 == 0 ? 12 : h % 12;
    snprintf(buf, len, "%d:%02d %s", h12, m, h < 12 ? "AM" : "PM");
}

static const char *const s_wday[7] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
static const char *const s_mon[12] = { "JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                       "JUL", "AUG", "SEP", "OCT", "NOV", "DEC" };

static void fmt_day_title(int ymd, int today_ymd, char *buf, int len)
{
    int y, m, d;
    smt_ymd_split(ymd, &y, &m, &d);
    if (today_ymd && ymd == smt_ymd_add_days(today_ymd, -1)) snprintf(buf, len, "YESTERDAY, %s %d", s_mon[(m + 11) % 12], d);
    else snprintf(buf, len, "%s %s %d", s_wday[smt_weekday(ymd)], s_mon[(m + 11) % 12], d);
}

/* ---------------- shared chrome ---------------- */

static void draw_background(canvas_t *c)
{
    gfx_vgradient(c, 0, LCD_V_RES, C_BG_TOP, C_BG_BOTTOM);
}

static void draw_top_bar(canvas_t *c, const pm_ui_state_t *s, const char *title)
{
    draw_fit(c, 10, 6, title, &ST_BAR, ALIGN_LEFT, C_TEXT, 150);
    float xr = (float)c->w - 10;
    float xl = xr;
    if (s->clock[0]) {
        font_draw(c, xr, 6, s->clock, &ST_BAR, ALIGN_RIGHT, C_TEXT, 0);
        xl = xr - font_text_width(s->clock, &ST_BAR) - 2;
    }
    rgb_t dot = 0;
    switch (s->dot) {
    case PM_DOT_LIVE:   dot = C_LIVE; break;
    case PM_DOT_BUSY:   dot = C_BUSY; break;
    case PM_DOT_FAILED: dot = C_FAILED; break;
    case PM_DOT_STALE:  dot = C_STALE; break;
    default: break;
    }
    if (dot) {
        gfx_circle(c, xl - 8, 11, 5.5f, dot, 50);
        gfx_circle(c, xl - 8, 11, 3.2f, dot, 255);
    }
    float xd = dot ? xl - 18 : xl - 4;               /* right end of what goes left of the dot */
    if (s->demo) {
        float w = font_text_width("SAMPLE", &ST_TINY) + 10;
        xd -= w;
        gfx_round_rect(c, (int)xd, 4, (int)w, 13, 6, C_DEMO, 220);
        font_draw(c, xd + 5, 7, "SAMPLE", &ST_TINY, ALIGN_LEFT, 0x1A1030, 0);
        xd -= 8;
    }
    if (s->page_count > 1) {                         /* rotation dots */
        float x0 = xd - 3 - (s->page_count - 1) * 8.0f;
        for (int i = 0; i < s->page_count; i++) {
            bool on = i == s->page_index;
            gfx_circle(c, x0 + i * 8, 11, on ? 2.4f : 2.0f, on ? C_TEXT : C_TEXT_3, 255);
        }
    }
    gfx_rect(c, 10, 22, c->w - 20, 1, C_TILE, 18);
}

/* ---------------- NOW ---------------- */

static void draw_power_bar(canvas_t *c, int x, int y, int w, int watts)
{
    const int h = 8;
    gfx_round_rect(c, x, y, w, h, 4, C_TILE, 26);
    int fill = (int)((long)w * (watts < 0 ? 0 : watts) / UI_POWER_FULL_SCALE_W);
    if (fill > w) fill = w;
    if (watts > 0 && fill < 6) fill = 6;
    for (int i = 0; i < fill; i++) {
        int edge = i < fill - 1 - i ? i : fill - 1 - i;                 /* distance to the nearer end */
        int inset = edge == 0 ? 2 : (edge == 1 ? 1 : 0);                 /* rounded ends */
        gfx_rect(c, x + i, y + inset, 1, h - 2 * inset, ramp(i * 255 / (w - 1)), 255);
    }
    /* scale ticks: every kW */
    for (int kw = 1000; kw < UI_POWER_FULL_SCALE_W; kw += 1000) {
        int tx = x + (int)((long)w * kw / UI_POWER_FULL_SCALE_W);
        gfx_rect(c, tx, y + h + 2, 1, 3, C_TEXT_3, 255);
    }
}

static void draw_tile(canvas_t *c, int x, int y, int w, int h, const char *label, const char *value, const char *unit,
                      const char *sub, rgb_t accent)
{
    gfx_round_rect(c, x, y, w, h, 9, C_TILE, 14);
    gfx_round_rect(c, x, y + 8, 3, h - 16, 1, accent, 230);
    font_draw(c, x + 11, y + 8, label, &ST_LABEL, ALIGN_LEFT, C_TEXT_2, 0);
    font_draw(c, x + w - 8, y + 8, unit, &ST_LABEL, ALIGN_RIGHT, C_TEXT_3, 0);
    draw_fit(c, x + 11, y + 20, value, &ST_TILEV, ALIGN_LEFT, C_TEXT, w - 19);
    if (sub && sub[0]) draw_fit(c, x + 11, y + h - 14, sub, &ST_TINY, ALIGN_LEFT, C_TEXT_3, w - 16);
}

static void render_now(canvas_t *c, const pm_ui_state_t *s)
{
    draw_top_bar(c, s, "HOME ENERGY");
    const int lx = 12, lw = 186;

    if (s->have_power) {
        int t = (int)((long)s->power_w * 255 / UI_POWER_FULL_SCALE_W);
        rgb_t col = ramp(t);
        gfx_circle(c, 70, 72, 62, col, 14);                         /* soft glow in the load colour */
        font_draw(c, lx, 31, "USING NOW", &ST_LABEL, ALIGN_LEFT, C_TEXT_2, 0);
        char num[12];
        const char *unit;
        pm_fmt_power(s->power_w, num, sizeof(num), &unit);
        float xr = draw_fit(c, lx - 2, 46, num, &ST_HERO, ALIGN_LEFT, C_TEXT, lw - 40);
        font_draw(c, xr + 6, 46 + ST_HERO.size - ST_UNIT.size, unit, &ST_UNIT, ALIGN_LEFT, col, 0);
        draw_power_bar(c, lx, 108, lw, s->power_w);
        char span[40];
        snprintf(span, sizeof(span), "AVERAGE OVER THE LAST %d MIN", s->power_span_min);
        draw_fit(c, lx, 125, span, &ST_TINY, ALIGN_LEFT, C_TEXT_3, lw);
    } else {
        font_draw(c, lx, 31, "USING NOW", &ST_LABEL, ALIGN_LEFT, C_TEXT_2, 0);
        font_draw(c, lx - 2, 46, "--", &ST_HERO, ALIGN_LEFT, C_TEXT_3, 0);
        if (s->hero_msg[0]) draw_fit(c, lx, 104, s->hero_msg, &ST_BODY, ALIGN_LEFT, C_TEXT, lw);
        if (s->hero_sub[0]) draw_fit(c, lx, 120, s->hero_sub, &ST_TINY, ALIGN_LEFT, C_TEXT_2, lw);
    }
    if (s->status[0]) draw_fit(c, lx, 152, s->status, &ST_TINY, ALIGN_LEFT, s->status_warn ? C_STALE : C_TEXT_2, lw);

    /* right column: today + meter */
    const int tx = 206, tw = c->w - tx - 8;
    char v[20], sub[24];
    if (s->have_today) {
        pm_fmt_kwh(s->today_kwh, v, sizeof(v));
        if (s->today_since[0]) snprintf(sub, sizeof(sub), "SINCE %s", s->today_since);
        else snprintf(sub, sizeof(sub), "SINCE MIDNIGHT");
    } else {
        snprintf(v, sizeof(v), "--");
        snprintf(sub, sizeof(sub), "AFTER THE FIRST READ");
    }
    draw_tile(c, tx, 30, tw, 60, "TODAY", v, "KWH", sub, C_LOW);
    if (s->have_meter) {
        pm_fmt_kwh(s->meter_kwh, v, sizeof(v));
        snprintf(sub, sizeof(sub), "READ %s", s->read_time);
    } else {
        snprintf(v, sizeof(v), "--");
        snprintf(sub, sizeof(sub), "NO READ YET");
    }
    draw_tile(c, tx, 98, tw, 60, "METER", v, "KWH", sub, C_BUSY);
}

/* ---------------- DAY (15-minute bars) ---------------- */

static float nice_ceil(float v)
{
    static const float steps[] = { 0.5f, 1, 1.5f, 2, 3, 4, 5, 6, 8, 10, 12, 15, 20, 25, 30, 40, 50 };
    for (unsigned i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) if (v <= steps[i]) return steps[i];
    return v;
}

static void fmt_axis(float v, char *buf, int len)
{
    if (v == (float)(int)v) snprintf(buf, len, "%d", (int)v);
    else snprintf(buf, len, "%.1f", v);
}

static void render_day(canvas_t *c, const pm_ui_state_t *s)
{
    const smt_day_t *d = &s->hist->day[s->hist->n - 1];
    int ymd = smt_ymd(d->year, d->month, d->day);
    char title[28];
    fmt_day_title(ymd, s->today_ymd, title, sizeof(title));
    draw_top_bar(c, s, title);

    char v[20];
    pm_fmt_kwh(d->total_kwh, v, sizeof(v));
    float xr = font_draw(c, 12, 30, v, &ST_HEAD, ALIGN_LEFT, C_TEXT, 0);
    font_draw(c, xr + 5, 30 + ST_HEAD.size - ST_SMALLU.size, "KWH USED", &ST_SMALLU, ALIGN_LEFT, C_TEXT_2, 0);

    /* demand per 15 min, in kW (kWh x 4) */
    int peak = 0;
    for (int i = 1; i < SMT_SLOTS_PER_DAY; i++) if (d->slot_kwh[i] > d->slot_kwh[peak]) peak = i;
    float peak_kw = d->slot_kwh[peak] * 4.0f;
    char buf[40], t[12];
    pm_fmt_clock(peak / 4, peak % 4 * 15, t, sizeof(t));
    snprintf(buf, sizeof(buf), "PEAK %.1f KW", peak_kw);
    font_draw(c, c->w - 10, 31, buf, &ST_LABEL, ALIGN_RIGHT, C_TEXT_2, 0);
    snprintf(buf, sizeof(buf), "AT %s", t);
    font_draw(c, c->w - 10, 44, buf, &ST_LABEL, ALIGN_RIGHT, C_TEXT_3, 0);

    const int x0 = 26, pitch = 3, bw = 2, top = 66, bottom = 146, ch = bottom - top;
    float max = nice_ceil(peak_kw > 0.1f ? peak_kw : 0.5f);
    char ax[8];
    for (int g = 0; g <= 2; g++) {                       /* gridlines at 0, half, max */
        float val = max * g / 2;
        int gy = bottom - (int)(ch * g / 2);
        gfx_rect(c, x0, gy, SMT_SLOTS_PER_DAY * pitch - 1, 1, C_TILE, g ? 16 : 40);
        fmt_axis(val, ax, sizeof(ax));
        font_draw(c, x0 - 5, gy - 3, ax, &ST_TINY, ALIGN_RIGHT, C_TEXT_3, 0);
    }
    font_draw(c, x0 - 5, top - 14, "KW", &ST_TINY, ALIGN_RIGHT, C_TEXT_3, 0);
    for (int i = 0; i < SMT_SLOTS_PER_DAY; i++) {
        float kw = d->slot_kwh[i] * 4.0f;
        int h = (int)(kw / max * ch + 0.5f);
        if (kw > 0 && h < 1) h = 1;
        if (h > ch) h = ch;
        int t8 = (int)(kw / max * 255);
        gfx_rect(c, x0 + i * pitch, bottom - h, bw, h, ramp(t8), i == peak ? 255 : 225);
    }
    static const char *const lab[] = { "12A", "6A", "12P", "6P", "12A" };
    for (int k = 0; k < 5; k++) {
        int lx = x0 + k * 24 * pitch - (k == 4 ? 1 : 0);
        gfx_rect(c, lx, bottom + 1, 1, 3, C_TEXT_3, 255);
        font_draw(c, lx, bottom + 7, lab[k], &ST_TINY, k == 0 ? ALIGN_LEFT : (k == 4 ? ALIGN_RIGHT : ALIGN_CENTER), C_TEXT_3, 0);
    }
}

/* ---------------- WEEK (daily totals) ---------------- */

static void render_week(canvas_t *c, const pm_ui_state_t *s)
{
    draw_top_bar(c, s, "DAILY USE");
    const smt_hist_t *h = s->hist;
    float sum = 0, max = 0;
    for (int i = 0; i < h->n; i++) {
        sum += h->day[i].total_kwh;
        if (h->day[i].total_kwh > max) max = h->day[i].total_kwh;
    }
    float avg = h->n ? sum / h->n : 0;
    char v[20], buf[40];
    pm_fmt_kwh(avg, v, sizeof(v));
    float xr = font_draw(c, 12, 30, v, &ST_HEAD, ALIGN_LEFT, C_TEXT, 0);
    font_draw(c, xr + 5, 30 + ST_HEAD.size - ST_SMALLU.size, "KWH / DAY AVG", &ST_SMALLU, ALIGN_LEFT, C_TEXT_2, 0);
    pm_fmt_kwh(sum, v, sizeof(v));
    snprintf(buf, sizeof(buf), "%d DAYS", h->n);
    font_draw(c, c->w - 10, 31, buf, &ST_LABEL, ALIGN_RIGHT, C_TEXT_2, 0);
    snprintf(buf, sizeof(buf), "%s KWH", v);
    font_draw(c, c->w - 10, 44, buf, &ST_LABEL, ALIGN_RIGHT, C_TEXT_3, 0);

    const int x0 = 12, x1 = c->w - 12, top = 76, bottom = 140, ch = bottom - top;
    float scale = max > 0 ? max : 1;
    const float pitch = (float)(x1 - x0) / SMT_HIST_DAYS;
    const int bw = 26;
    /* bars are right-aligned so the newest day is always at the right edge */
    int first_slot = SMT_HIST_DAYS - h->n;
    gfx_rect(c, x0, bottom, x1 - x0, 1, C_TILE, 40);
    for (int i = 0; i < h->n; i++) {
        const smt_day_t *d = &h->day[i];
        float cx = x0 + pitch * (first_slot + i) + pitch / 2;
        int bh = (int)(d->total_kwh / scale * ch + 0.5f);
        if (bh < 3) bh = 3;
        int t8 = avg > 0 ? (int)(128 + (d->total_kwh - avg) / avg * 255) : 128;
        rgb_t col = ramp(t8);
        if (i != h->n - 1) col = rgb_lerp(col, C_BG_BOTTOM, 50);       /* newest day brightest */
        int bx = (int)(cx - bw / 2);
        gfx_round_rect(c, bx, bottom - bh, bw, bh < 10 ? bh : 10, 5, col, 255);   /* rounded top */
        if (bh > 5) gfx_rect(c, bx, bottom - bh + 5, bw, bh - 5, col, 255);       /* square base */
        char val[12];
        if (d->total_kwh < 100) snprintf(val, sizeof(val), "%.1f", d->total_kwh);
        else snprintf(val, sizeof(val), "%d", (int)(d->total_kwh + 0.5f));
        font_draw(c, cx, bottom - bh - 11, val, &ST_TINY, ALIGN_CENTER, C_TEXT, 0);
        int ymd = smt_ymd(d->year, d->month, d->day);
        font_draw(c, cx, bottom + 6, s_wday[smt_weekday(ymd)], &ST_LABEL, ALIGN_CENTER, C_TEXT_2, 0);
        snprintf(val, sizeof(val), "%d/%d", d->month, d->day);
        font_draw(c, cx, bottom + 18, val, &ST_TINY, ALIGN_CENTER, C_TEXT_3, 0);
    }
    /* dashed average line */
    if (avg > 0) {
        int ay = bottom - (int)(avg / scale * ch + 0.5f);
        for (int x = x0; x < x1; x += 6) gfx_rect(c, x, ay, 3, 1, C_TEXT, 120);
    }
}

/* ---------------- PAIR ---------------- */

static void render_pair(canvas_t *c, const pm_ui_state_t *s)
{
    draw_top_bar(c, s, "ADD TO APPLE HOME");
    const int qx = 12, qy = 30, avail = 132;
    if (s->qr && s->qr_size > 0) {
        int scale = avail / (s->qr_size + 4);
        if (scale < 1) scale = 1;
        int side = (s->qr_size + 4) * scale;
        gfx_round_rect(c, qx, qy, side, side, 6, 0xFFFFFF, 255);
        int ox = qx + 2 * scale, oy = qy + 2 * scale;
        for (int y = 0; y < s->qr_size; y++) {
            int run = -1;                                   /* draw horizontal runs of dark modules */
            for (int x = 0; x <= s->qr_size; x++) {
                bool dark = x < s->qr_size && s->qr[y * s->qr_size + x];
                if (dark && run < 0) run = x;
                if (!dark && run >= 0) {
                    gfx_rect(c, ox + run * scale, oy + y * scale, (x - run) * scale, scale, 0x000000, 255);
                    run = -1;
                }
            }
        }
    }
    const float tx = 160, tw = (float)c->w - tx - 8;
    draw_fit(c, tx, 34, "SCAN WITH IPHONE", &ST_BODY, ALIGN_LEFT, C_TEXT, tw);
    draw_fit(c, tx, 54, "1. OPEN THE HOME APP", &ST_TINY, ALIGN_LEFT, C_TEXT_2, tw);
    draw_fit(c, tx, 66, "2. TAP +, ADD ACCESSORY", &ST_TINY, ALIGN_LEFT, C_TEXT_2, tw);
    draw_fit(c, tx, 78, "3. SCAN THIS CODE", &ST_TINY, ALIGN_LEFT, C_TEXT_2, tw);
    font_draw(c, tx, 104, "SETUP CODE", &ST_LABEL, ALIGN_LEFT, C_TEXT_3, 0);
    if (s->manual_code[0]) draw_fit(c, tx, 117, s->manual_code, &ST_CODE, ALIGN_LEFT, C_TEXT, tw);
    draw_fit(c, tx, 146, "UNCERTIFIED DIY DEVICE", &ST_TINY, ALIGN_LEFT, C_TEXT_3, tw);
}

/* ---------------- MESSAGE ---------------- */

/* Firmware update: title, large percentage, progress bar, note. */
static void render_progress(canvas_t *c, const pm_ui_state_t *s)
{
    draw_top_bar(c, s, "HOME ENERGY");
    const float cx = c->w / 2.0f;
    int p = s->progress < 0 ? 0 : s->progress > 100 ? 100 : s->progress;
    rgb_t col = p >= 100 ? C_LIVE : C_BUSY;
    draw_fit(c, cx, 30, s->msg_title, &ST_TITLE, ALIGN_CENTER, C_TEXT, c->w - 24);

    char pct[8];
    snprintf(pct, sizeof(pct), "%d%%", p);
    const font_style_t big = sized(ST_HEAD, 36.0f);
    font_draw(c, cx, 54, pct, &big, ALIGN_CENTER, C_TEXT, 0);

    const int bx = 24, bw = c->w - 48, by = 103, bh = 14, r = bh / 2;
    gfx_round_rect(c, bx, by, bw, bh, r, C_TILE, 28);                    /* track */
    int fw = bw * p / 100;
    if (fw > 0) gfx_round_rect(c, bx, by, fw < bh ? bh : fw, bh, r, col, 255);

    if (s->msg_line2[0]) draw_fit(c, cx, 132, s->msg_line2, &ST_BODY, ALIGN_CENTER, C_TEXT_2, c->w - 24);
}

static void render_message(canvas_t *c, const pm_ui_state_t *s)
{
    if (s->show_progress) { render_progress(c, s); return; }
    draw_top_bar(c, s, "HOME ENERGY");
    float cx = c->w / 2.0f;
    rgb_t col = s->msg_error ? C_HIGH : C_BUSY;
    gfx_circle(c, cx, 58, 13, col, 40);
    gfx_circle(c, cx, 58, 6, col, 255);
    draw_fit(c, cx, 84, s->msg_title, &ST_TITLE, ALIGN_CENTER, C_TEXT, c->w - 24);
    if (s->msg_line1[0]) draw_fit(c, cx, 112, s->msg_line1, &ST_TINY, ALIGN_CENTER, C_TEXT_2, c->w - 24);
    if (s->msg_line2[0]) draw_fit(c, cx, 126, s->msg_line2, &ST_TINY, ALIGN_CENTER, C_TEXT_2, c->w - 24);
}

void pm_ui_render(canvas_t *c, const pm_ui_state_t *s)
{
    draw_background(c);
    switch (s->page) {
    case PM_PAGE_DAY:
        if (s->hist && s->hist->n > 0) { render_day(c, s); return; }
        break;
    case PM_PAGE_WEEK:
        if (s->hist && s->hist->n > 0) { render_week(c, s); return; }
        break;
    case PM_PAGE_PAIR:    render_pair(c, s); return;
    case PM_PAGE_MESSAGE: render_message(c, s); return;
    default: break;
    }
    render_now(c, s);
}
