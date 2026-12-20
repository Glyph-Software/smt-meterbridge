#include "font.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/*
 * Glyph path language (grid: cap height 20, y down, baseline y = 20):
 *   M x y              move to
 *   L x y              line to
 *   A cx cy rx ry a0 a1  elliptical arc as a new sub-path; angles in degrees,
 *                      0 = right, 90 = down, swept linearly from a0 to a1
 *   a ...              like A but joined to the current point with a line
 * A zero-length segment (M x y L x y) draws a round dot.
 */
typedef struct {
    char ch;
    uint8_t adv;      /* advance width in grid units */
    const char *path;
} glyph_t;

static const glyph_t s_glyphs[] = {
    { ' ', 6,  "" },
    { '0', 12, "A6 10 6 10 0 360" },
    { '1', 12, "M3 4 L7 0 L7 20" },
    { '2', 12, "A6 6 6 6 200 380 L0 20 L12 20" },
    { '3', 12, "A6 5.5 5.5 5.5 210 450 A6 15.5 6 4.5 270 520" },
    { '4', 12, "M9 20 L9 0 L0 14 L12 14" },
    { '5', 12, "M11 0 L2.5 0 L2 9 a6.5 14 5.5 6 225 510" },
    { '6', 12, "A12 14 12 14 250 180 A6 14 6 6 0 360" },
    { '7', 12, "M0 0 L12 0 L4 20" },
    { '8', 12, "A6 5 5 5 0 360 A6 15 6 5 0 360" },
    { '9', 12, "A6 6 6 6 0 360 A0 6 12 14 0 70" },
    { 'A', 12, "M0 20 L6 0 L12 20 M2.2 13 L9.8 13" },
    { 'B', 12, "M1 0 L1 20 M1 0 L7 0 a7 5 4.5 5 270 450 L1 10 M1 10 L7.5 10 a7.5 15 4.5 5 270 450 L1 20" },
    { 'C', 12, "A6.5 10 6.5 10 320 40" },
    { 'D', 12, "M1 0 L1 20 L5 20 a5 10 7 10 90 -90 L1 0" },
    { 'E', 11, "M11 0 L1 0 L1 20 L11 20 M1 10 L9 10" },
    { 'F', 11, "M11 0 L1 0 L1 20 M1 10 L9 10" },
    { 'G', 12, "A6.5 10 6.5 10 315 30 L12 10 L7 10" },
    { 'H', 12, "M1 0 L1 20 M11 0 L11 20 M1 10 L11 10" },
    { 'I', 6,  "M3 0 L3 20 M0 0 L6 0 M0 20 L6 20" },
    { 'J', 11, "M10 0 L10 14 a5.5 14 4.5 6 0 180" },
    { 'K', 12, "M1 0 L1 20 M11 0 L1 12 M4.5 8 L11 20" },
    { 'L', 11, "M1 0 L1 20 L11 20" },
    { 'M', 14, "M1 20 L1 0 L7 14 L13 0 L13 20" },
    { 'N', 12, "M1 20 L1 0 L11 20 L11 0" },
    { 'O', 13, "A6.5 10 6.5 10 0 360" },
    { 'P', 12, "M1 20 L1 0 L7 0 a7 5.5 4.5 5.5 270 450 L1 11" },
    { 'Q', 13, "A6.5 10 6.5 10 0 360 M8 15 L13 21" },
    { 'R', 12, "M1 20 L1 0 L7 0 a7 5.5 4.5 5.5 270 450 L1 11 M6 11 L11.5 20" },
    { 'S', 12, "A6 5.25 5 5.25 330 90 a6 15 5.5 5 270 510" },
    { 'T', 12, "M0 0 L12 0 M6 0 L6 20" },
    { 'U', 12, "M1 0 L1 14 a6 14 5 6 180 0 L11 0" },
    { 'V', 12, "M0 0 L6 20 L12 0" },
    { 'W', 16, "M0 0 L4 20 L8 6 L12 20 L16 0" },
    { 'X', 12, "M0 0 L12 20 M12 0 L0 20" },
    { 'Y', 12, "M0 0 L6 10 L12 0 M6 10 L6 20" },
    { 'Z', 12, "M0 0 L12 0 L0 20 L12 20" },
    { '\xB0', 8, "A4 4 3.5 3.5 0 360" },          /* degree sign (Latin-1 0xB0) */
    { '%', 14, "A3.5 4 3 3.5 0 360 A10.5 16 3 3.5 0 360 M12 0 L2 20" },
    { ':', 2,  "M1 7 L1 7 M1 19 L1 19" },
    { '\x01', 2, "" },                              /* FONT_BLANK_COLON: a colon's width, no ink */
    { '.', 2,  "M1 19 L1 19" },
    { ',', 3,  "M2 18.5 L0.5 22" },
    { '-', 8,  "M1 11 L7 11" },
    { '/', 10, "M10 0 L0 20" },
    { '_', 11, "M0 20 L11 20" },
    { '\'', 2, "M1 0 L1 5" },
    { '(', 6,  "A7 10 6 12 236 124" },
    { ')', 6,  "A-1 10 6 12 -56 56" },
    { '!', 2,  "M1 0 L1 13 M1 19 L1 19" },
    { '?', 11, "A5.5 5 5 5 200 400 L5.5 13 M5.5 19 L5.5 19" },
    { '+', 10, "M1 11 L9 11 M5 7 L5 15" },
    { '*', 4,  "M2 11 L2 11" },                    /* middle dot separator */
};

/* "°" in UTF-8 source strings is 0xC2 0xB0; we skip the 0xC2 lead byte. */
static const glyph_t *find_glyph(unsigned char ch)
{
    ch = (unsigned char)toupper(ch);
    for (size_t i = 0; i < sizeof(s_glyphs) / sizeof(s_glyphs[0]); i++) {
        if ((unsigned char)s_glyphs[i].ch == ch) return &s_glyphs[i];
    }
    return NULL;
}

int font_has_glyphs(const char *s)
{
    for (; *s; s++) {
        if ((unsigned char)*s == 0xC2) continue;
        if (!find_glyph((unsigned char)*s)) return 0;
    }
    return 1;
}

static float gap_px(const font_style_t *st) { return st->size * (0.16f + st->tracking) + st->size * st->weight; }

float font_text_width(const char *s, const font_style_t *st)
{
    float scale = st->size / 20.0f, w = 0;
    int n = 0;
    for (; *s; s++) {
        if ((unsigned char)*s == 0xC2) continue;
        const glyph_t *g = find_glyph((unsigned char)*s);
        w += (g ? g->adv : 6) * scale;
        n++;
    }
    return n ? w + (n - 1) * gap_px(st) : 0;
}

typedef struct {
    mask_t *m;
    float ox, oy, scale, radius;
} pen_t;

static void seg(pen_t *p, float x0, float y0, float x1, float y1)
{
    mask_line(p->m, p->ox + x0 * p->scale, p->oy + y0 * p->scale,
              p->ox + x1 * p->scale, p->oy + y1 * p->scale, p->radius);
}

static void draw_glyph(pen_t *p, const char *path)
{
    const char *s = path;
    float cx = 0, cy = 0;
    while (*s) {
        char cmd = *s++;
        char *end;
        float v[6];
        int nargs = (cmd == 'A' || cmd == 'a') ? 6 : (cmd == 'M' || cmd == 'L') ? 2 : 0;
        if (nargs == 0) continue;           /* whitespace */
        for (int i = 0; i < nargs; i++) { v[i] = strtof(s, &end); s = end; }
        if (cmd == 'M') { cx = v[0]; cy = v[1]; }
        else if (cmd == 'L') { seg(p, cx, cy, v[0], v[1]); cx = v[0]; cy = v[1]; }
        else {
            float a0 = v[4] * (float)M_PI / 180.0f, a1 = v[5] * (float)M_PI / 180.0f;
            int steps = (int)(fabsf(v[5] - v[4]) / 12.0f) + 2;
            float px = v[0] + v[2] * cosf(a0), py = v[1] + v[3] * sinf(a0);
            if (cmd == 'a') seg(p, cx, cy, px, py);
            for (int i = 1; i <= steps; i++) {
                float a = a0 + (a1 - a0) * i / steps;
                float nx = v[0] + v[2] * cosf(a), ny = v[1] + v[3] * sinf(a);
                seg(p, px, py, nx, ny);
                px = nx; py = ny;
            }
            cx = px; cy = py;
        }
    }
}

float font_draw(canvas_t *c, float x, float y, const char *s, const font_style_t *st,
                text_align_t align, rgb_t color, int shadow_alpha)
{
    float w = font_text_width(s, st);
    if (align == ALIGN_CENTER) x -= w / 2;
    else if (align == ALIGN_RIGHT) x -= w;

    float r = st->size * st->weight / 2;
    int pad = (int)(r + 3);
    mask_t m;
    uint64_t key = mhash(MHASH_INIT, "font", 4);
    key = mhash(key, s, (unsigned)strlen(s));
    key = mhash(key, st, sizeof(*st));
    key = mhash(key, &x, sizeof(x));
    key = mhash(key, &y, sizeof(y));
    bool fresh;
    if (!mask_acquire(&m, key, (int)x - pad, (int)y - pad, (int)w + 2 * pad + 1,
                      (int)(st->size * 1.12f) + 2 * pad + 1, &fresh)) {
        return x + w;
    }
    if (fresh) {
        pen_t p = { &m, x, y, st->size / 20.0f, r };
        float gap = gap_px(st);
        for (const char *q = s; *q; q++) {
            if ((unsigned char)*q == 0xC2) continue;
            const glyph_t *g = find_glyph((unsigned char)*q);
            if (g) draw_glyph(&p, g->path);
            p.ox += (g ? g->adv : 6) * p.scale + gap;
        }
    }
    if (shadow_alpha > 0) {
        int off = st->size > 30 ? 3 : (st->size > 14 ? 2 : 1);
        mask_blit(c, &m, off, off, 0x000000, shadow_alpha / 2);
        mask_blit(c, &m, off / 2 + 1, off / 2 + 1, 0x000000, shadow_alpha / 2);
    }
    mask_blit(c, &m, 0, 0, color, 255);
    mask_release(&m);
    return x + w;
}
