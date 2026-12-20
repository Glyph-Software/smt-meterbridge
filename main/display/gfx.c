#include "gfx.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define SUB      16          /* fixed-point subpixels per pixel */
#define HALF     (SUB / 2)

static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
static inline int fx(float v) { return (int)(v * SUB + (v >= 0 ? 0.5f : -0.5f)); }

static uint32_t isqrt32(uint32_t n)
{
    uint32_t res = 0, bit = 1UL << 30;
    while (bit > n) bit >>= 2;
    while (bit) {
        if (n >= res + bit) { n -= res + bit; res = (res >> 1) + bit; }
        else                { res >>= 1; }
        bit >>= 2;
    }
    return res;
}

/* Coverage (0..255) of a pixel whose centre is sqrt(d2) subpixels from a shape
 * edge of radius r (subpixels), with a 1-pixel anti-aliasing ramp. */
static inline int coverage(uint32_t d2, int r)
{
    int ro = r + HALF;
    if (d2 >= (uint32_t)(ro * ro)) return 0;
    int ri = r - HALF;
    if (ri > 0 && d2 <= (uint32_t)(ri * ri)) return 255;
    int d = (int)isqrt32(d2);
    return clampi((ro - d) * (256 / SUB), 0, 255);
}

uint16_t rgb_to_565(rgb_t c)
{
    return (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F));
}

rgb_t rgb_lerp(rgb_t a, rgb_t b, int t)
{
    t = clampi(t, 0, 255);
    int ar = (a >> 16) & 255, ag = (a >> 8) & 255, ab = a & 255;
    int br = (b >> 16) & 255, bg = (b >> 8) & 255, bb = b & 255;
    int r = ar + ((br - ar) * t) / 255;
    int g = ag + ((bg - ag) * t) / 255;
    int bl = ab + ((bb - ab) * t) / 255;
    return ((rgb_t)r << 16) | ((rgb_t)g << 8) | (rgb_t)bl;
}

void gfx_fill(canvas_t *c, rgb_t color)
{
    uint16_t v = rgb_to_565(color);
    for (int i = 0; i < c->w * c->h; i++) c->px[i] = v;
}

static const uint8_t s_bayer[4][4] = {
    { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 },
};

void gfx_vgradient(canvas_t *c, int y0, int y1, rgb_t top, rgb_t bottom)
{
    int span = y1 - y0 > 1 ? y1 - y0 - 1 : 1;
    int tr = (top >> 16) & 255, tg = (top >> 8) & 255, tb = top & 255;
    int br = (bottom >> 16) & 255, bg = (bottom >> 8) & 255, bb = bottom & 255;
    for (int y = clampi(y0, c->oy, c->oy + c->h); y < clampi(y1, c->oy, c->oy + c->h); y++) {
        int k = y - y0;
        /* components with 4 fractional bits (x16) */
        int r16 = tr * 16 + (br - tr) * 16 * k / span;
        int g16 = tg * 16 + (bg - tg) * 16 * k / span;
        int b16 = tb * 16 + (bb - tb) * 16 * k / span;
        uint16_t v[4];                         /* the row repeats every 4 pixels (dither) */
        for (int i = 0; i < 4; i++) {
            int d = s_bayer[y & 3][i];
            int r5 = clampi((r16 + d * 8) >> 7, 0, 31);
            int g6 = clampi((g16 + d * 4) >> 6, 0, 63);
            int b5 = clampi((b16 + d * 8) >> 7, 0, 31);
            v[i] = (uint16_t)((r5 << 11) | (g6 << 5) | b5);
        }
        uint16_t *row = &c->px[(y - c->oy) * c->w];
        for (int x = 0; x < c->w; x++) row[x] = v[x & 3];
    }
}

/* Blends source channels (8-bit) into one RGB565 pixel; alpha 0..255. */
static inline void blend565(uint16_t *p, int sr, int sg, int sb, int alpha)
{
    if (alpha <= 0) return;
    if (alpha >= 255) { *p = (uint16_t)(((sr & 0xF8) << 8) | ((sg & 0xFC) << 3) | (sb >> 3)); return; }
    int a = alpha + (alpha >> 7);            /* 0..256 */
    int d = *p;
    int dr = (d >> 11) & 31, dg = (d >> 5) & 63, db = d & 31;
    dr = (dr << 3) | (dr >> 2); dg = (dg << 2) | (dg >> 4); db = (db << 3) | (db >> 2);
    int r = dr + (((sr - dr) * a) >> 8);
    int g = dg + (((sg - dg) * a) >> 8);
    int b = db + (((sb - db) * a) >> 8);
    *p = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

/* Darkens one RGB565 pixel: channels scaled by k/256 (k = 256 - alpha). */
static inline void darken565(uint16_t *p, int k)
{
    int d = *p;
    int r = (((d >> 11) & 31) * k) >> 8, g = (((d >> 5) & 63) * k) >> 8, b = ((d & 31) * k) >> 8;
    *p = (uint16_t)((r << 11) | (g << 5) | b);
}

#define SPLIT(color) int sr = ((color) >> 16) & 255, sg = ((color) >> 8) & 255, sb = (color) & 255

/* y is relative to the band (already shifted by oy). */
static inline void blend_px_local(canvas_t *c, int x, int y, rgb_t color, int alpha)
{
    if ((unsigned)x >= (unsigned)c->w || (unsigned)y >= (unsigned)c->h || alpha <= 0) return;
    SPLIT(color);
    blend565(&c->px[y * c->w + x], sr, sg, sb, alpha);
}

void gfx_blend_px(canvas_t *c, int x, int y, rgb_t color, int alpha)
{
    blend_px_local(c, x, y - c->oy, color, alpha);
}

void gfx_rect(canvas_t *c, int x, int y, int w, int h, rgb_t color, int alpha)
{
    SPLIT(color);
    y -= c->oy;
    int xa = clampi(x, 0, c->w), xb = clampi(x + w, 0, c->w);
    int k = 256 - (alpha + (alpha >> 7));
    for (int yy = clampi(y, 0, c->h); yy < clampi(y + h, 0, c->h); yy++) {
        uint16_t *row = &c->px[yy * c->w];
        if (color == 0 && alpha > 0 && alpha < 255) for (int xx = xa; xx < xb; xx++) darken565(&row[xx], k);
        else                                         for (int xx = xa; xx < xb; xx++) blend565(&row[xx], sr, sg, sb, alpha);
    }
}

void gfx_round_rect(canvas_t *c, int x, int y, int w, int h, int r, rgb_t color, int alpha)
{
    int rs = r * SUB;
    for (int yy = clampi(y, c->oy, c->oy + c->h); yy < clampi(y + h, c->oy, c->oy + c->h); yy++) {
        for (int xx = clampi(x, 0, c->w); xx < clampi(x + w, 0, c->w); xx++) {
            int cov = 255;
            int ccx = xx < x + r ? x + r : (xx >= x + w - r ? x + w - r : -1);
            int ccy = yy < y + r ? y + r : (yy >= y + h - r ? y + h - r : -1);
            if (ccx >= 0 && ccy >= 0) {
                int dx = xx * SUB + HALF - ccx * SUB, dy = yy * SUB + HALF - ccy * SUB;
                cov = coverage((uint32_t)(dx * dx + dy * dy), rs);
            }
            gfx_blend_px(c, xx, yy, color, alpha * cov / 255);
        }
    }
}

void gfx_vignette_ellipse(canvas_t *c, int cx, int cy, int rx, int ry, int strength)
{
    int nxx[512];                                      /* nx^2 per column, computed once */
    cy -= c->oy;
    int xa = clampi(cx - rx, 0, c->w), xb = clampi(cx + rx, 0, c->w);
    if (xb - xa > 512) return;
    for (int x = xa; x < xb; x++) { int nx = (x - cx) * 256 / rx; nxx[x - xa] = nx * nx; }
    uint16_t lut[256];                                 /* brightness kept (k/256) by distance */
    for (int q = 0; q < 256; q++) {
        int f = 256 - q, a = strength * f * f / 65536;
        lut[q] = (uint16_t)(256 - (a + (a >> 7)));
    }
    for (int y = clampi(cy - ry, 0, c->h); y < clampi(cy + ry, 0, c->h); y++) {
        int ny = (y - cy) * 256 / ry;
        uint16_t *row = &c->px[y * c->w];
        for (int x = xa; x < xb; x++) {
            int q = (nxx[x - xa] + ny * ny) >> 8;     /* 256 at the ellipse edge */
            if (q < 256 && lut[q] < 256) darken565(&row[x], lut[q]);
        }
    }
}

/* Shared capsule rasteriser. `put` receives (x, y, coverage). */
typedef void (*cov_fn)(void *ctx, int x, int y, int cov);

static void raster_capsule(int ax, int ay, int bx, int by, int r, int w, int h, cov_fn put, void *ctx)
{
    int minx = (ax < bx ? ax : bx) - r - SUB, maxx = (ax > bx ? ax : bx) + r + SUB;
    int miny = (ay < by ? ay : by) - r - SUB, maxy = (ay > by ? ay : by) + r + SUB;
    int px0 = clampi(minx / SUB - 1, 0, w), px1 = clampi(maxx / SUB + 1, 0, w);
    int py0 = clampi(miny / SUB - 1, 0, h), py1 = clampi(maxy / SUB + 1, 0, h);
    int dx = bx - ax, dy = by - ay;
    int32_t len2 = dx * dx + dy * dy;
    /* Between the end caps the distance to the segment is |cross| / len. 1/len is computed
     * once (2^40 / (256 * len)) so pixels need a multiply instead of a 64-bit division. */
    uint64_t inv = 0;
    if (len2 > 0) {
        uint32_t s8 = isqrt32((uint32_t)len2 < (1u << 15) ? (uint32_t)len2 << 16 : (uint32_t)len2);
        uint32_t len256 = (uint32_t)len2 < (1u << 15) ? s8 : s8 << 8;   /* len * 256 */
        inv = (1ULL << 40) / (len256 ? len256 : 1);
    }
    const int ro = r + HALF;
    for (int y = py0; y < py1; y++) {
        int cy = y * SUB + HALF;
        for (int x = px0; x < px1; x++) {
            int cx = x * SUB + HALF;
            int qx = cx - ax, qy = cy - ay;
            int32_t dot = qx * dx + qy * dy;
            int cov;
            if (len2 == 0 || dot <= 0) {
                cov = coverage((uint32_t)(qx * qx + qy * qy), r);
            } else if (dot >= len2) {
                int ex = cx - bx, ey = cy - by;
                cov = coverage((uint32_t)(ex * ex + ey * ey), r);
            } else {
                int32_t cross = qx * dy - qy * dx;
                uint32_t ac = (uint32_t)(cross < 0 ? -cross : cross);
                int d = (int)(((uint64_t)ac * inv) >> 32);              /* subpixels */
                cov = d >= ro ? 0 : clampi((ro - d) * (256 / SUB), 0, 255);
            }
            if (cov) put(ctx, x, y, cov);
        }
    }
}

static void raster_disc(int ccx, int ccy, int r, int w, int h, cov_fn put, void *ctx)
{
    raster_capsule(ccx, ccy, ccx, ccy, r, w, h, put, ctx);
}

typedef struct { canvas_t *c; rgb_t color; int alpha; } direct_ctx_t;
static void put_direct(void *p, int x, int y, int cov)
{
    direct_ctx_t *d = p;
    blend_px_local(d->c, x, y, d->color, d->alpha * cov / 255);
}

void gfx_line(canvas_t *c, float x0, float y0, float x1, float y1, float width, rgb_t color, int alpha)
{
    direct_ctx_t d = { c, color, alpha };
    raster_capsule(fx(x0), fx(y0 - c->oy), fx(x1), fx(y1 - c->oy), fx(width / 2), c->w, c->h, put_direct, &d);
}

void gfx_circle(canvas_t *c, float cx, float cy, float r, rgb_t color, int alpha)
{
    direct_ctx_t d = { c, color, alpha };
    raster_disc(fx(cx), fx(cy - c->oy), fx(r), c->w, c->h, put_direct, &d);
}

void gfx_polygon(canvas_t *c, const float *xy, int n, rgb_t color, int alpha)
{
    /* Fixed point: vertices in 1/256 px, edge slopes in 16.16 (no FPU on the C6). */
    int32_t X[16], Y[16], slope[16];
    uint16_t acc[512];
    if (c->w > 512 || n > 16 || n < 3) return;
    int32_t miny = INT32_MAX, maxy = INT32_MIN;
    for (int i = 0; i < n; i++) {
        X[i] = (int32_t)(xy[2 * i] * 256.0f + (xy[2 * i] >= 0 ? 0.5f : -0.5f));
        float yv = xy[2 * i + 1] - (float)c->oy;
        Y[i] = (int32_t)(yv * 256.0f + (yv >= 0 ? 0.5f : -0.5f));
        if (Y[i] < miny) miny = Y[i];
        if (Y[i] > maxy) maxy = Y[i];
    }
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n;
        int32_t ey = Y[j] - Y[i];
        slope[i] = ey ? (int32_t)(((int64_t)(X[j] - X[i]) << 16) / ey) : 0;
    }
    memset(acc, 0, sizeof(uint16_t) * c->w);
    SPLIT(color);
    for (int y = clampi(miny >> 8, 0, c->h); y <= clampi((maxy >> 8) + 1, 0, c->h - 1); y++) {
        int lo = c->w, hi = 0;                    /* span touched on this row */
        for (int s = 0; s < 4; s++) {
            int32_t sy = y * 256 + s * 64 + 32;   /* 4 sub-scanlines */
            int32_t xs[16];
            int nx = 0;
            for (int i = 0; i < n; i++) {
                int32_t y0 = Y[i], y1 = Y[(i + 1) % n];
                if ((y0 <= sy && y1 > sy) || (y1 <= sy && y0 > sy)) {
                    xs[nx++] = X[i] + (int32_t)(((int64_t)(sy - y0) * slope[i]) >> 16);
                }
            }
            for (int i = 1; i < nx; i++) {            /* insertion sort */
                int32_t v = xs[i]; int j = i - 1;
                while (j >= 0 && xs[j] > v) { xs[j + 1] = xs[j]; j--; }
                xs[j + 1] = v;
            }
            for (int i = 0; i + 1 < nx; i += 2) {
                int xa = clampi((xs[i] + 128) >> 8, 0, c->w);
                int xb = clampi((xs[i + 1] + 128) >> 8, 0, c->w);
                if (xa < lo) lo = xa;
                if (xb > hi) hi = xb;
                for (int x = xa; x < xb; x++) acc[x] += 64;
            }
        }
        uint16_t *row = &c->px[y * c->w];
        for (int x = lo; x < hi; x++) {
            if (acc[x]) blend565(&row[x], sr, sg, sb, alpha * (acc[x] > 255 ? 255 : acc[x]) / 255);
            acc[x] = 0;
        }
    }
}

/* ---- masks ---- */

bool mask_alloc(mask_t *m, int x0, int y0, int w, int h)
{
    m->x0 = x0; m->y0 = y0; m->w = w; m->h = h;
    m->rle = NULL;
    m->key = 0;
    m->a = (w > 0 && h > 0) ? calloc((size_t)w * h, 1) : NULL;
    return m->a != NULL;
}

void mask_free(mask_t *m)
{
    free(m->a);
    m->a = NULL;
    m->rle = NULL;
}

static void put_mask_max(void *p, int x, int y, int cov)
{
    mask_t *m = p;
    uint8_t *v = &m->a[y * m->w + x];
    if (cov > *v) *v = (uint8_t)cov;
}

static void put_mask_cut(void *p, int x, int y, int cov)
{
    mask_t *m = p;
    uint8_t *v = &m->a[y * m->w + x];
    *v = (uint8_t)(*v * (255 - cov) / 255);
}

void mask_line(mask_t *m, float x0, float y0, float x1, float y1, float radius)
{
    if (!m->a) return;
    raster_capsule(fx(x0 - m->x0), fx(y0 - m->y0), fx(x1 - m->x0), fx(y1 - m->y0),
                   fx(radius), m->w, m->h, put_mask_max, m);
}

void mask_circle(mask_t *m, float cx, float cy, float r)
{
    if (!m->a) return;
    raster_disc(fx(cx - m->x0), fx(cy - m->y0), fx(r), m->w, m->h, put_mask_max, m);
}

void mask_circle_cut(mask_t *m, float cx, float cy, float r)
{
    if (!m->a) return;
    raster_disc(fx(cx - m->x0), fx(cy - m->y0), fx(r), m->w, m->h, put_mask_cut, m);
}

/* Run-length encoding, row by row (runs never cross rows):
 *   0x00-0x7F  n+1 zero bytes (1..128)
 *   0x80-0xBF  n+1 bytes of 255 (1..64)
 *   0xC0-0xFF  n+1 literal bytes follow (1..64) */
static unsigned rle_encode(const uint8_t *a, int w, int h, uint8_t *out, unsigned cap)
{
    unsigned o = 0;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = a + (size_t)y * w;
        int x = 0;
        while (x < w) {
            int v = row[x], n = 1;
            if (v == 0 || v == 255) {
                int max = v == 0 ? 128 : 64;
                while (x + n < w && n < max && row[x + n] == v) n++;
                if (o + 1 > cap) return 0;
                out[o++] = (uint8_t)((v == 0 ? 0x00 : 0x80) | (n - 1));
            } else {
                while (x + n < w && n < 64 && row[x + n] != 0 && row[x + n] != 255) n++;
                if (o + 1 + (unsigned)n > cap) return 0;
                out[o++] = (uint8_t)(0xC0 | (n - 1));
                memcpy(out + o, row + x, (size_t)n);
                o += (unsigned)n;
            }
            x += n;
        }
    }
    return o;
}

void mask_blit(canvas_t *c, const mask_t *m, int dx, int dy, rgb_t color, int alpha)
{
    SPLIT(color);
    const int ox = m->x0 + dx;                       /* canvas x of mask column 0 */
    dy -= c->oy;                                     /* band-relative rows */
    const int xa = clampi(-ox, 0, m->w), xb = clampi(c->w - ox, 0, m->w);   /* visible columns */
    if (m->a) {
        for (int y = 0; y < m->h; y++) {
            int cy = m->y0 + y + dy;
            if ((unsigned)cy >= (unsigned)c->h) continue;
            const uint8_t *src = &m->a[y * m->w];
            uint16_t *row = &c->px[cy * c->w];
            for (int x = xa; x < xb; x++) {
                int a = src[x];
                if (a) blend565(&row[ox + x], sr, sg, sb, alpha * a / 255);
            }
        }
        return;
    }
    if (!m->rle) return;
    const uint8_t *p = m->rle;
    for (int y = 0; y < m->h; y++) {
        int cy = m->y0 + y + dy;
        bool vis = (unsigned)cy < (unsigned)c->h;
        uint16_t *row = vis ? &c->px[cy * c->w] : NULL;
        int x = 0;
        while (x < m->w) {
            int t = *p++, n = (t & (t < 0x80 ? 0x7F : 0x3F)) + 1;
            if (t >= 0x80 && vis) {
                int i0 = x < xa ? xa - x : 0, i1 = x + n > xb ? xb - x : n;
                uint16_t *q = &row[ox + x];
                if (t < 0xC0) for (int i = i0; i < i1; i++) blend565(&q[i], sr, sg, sb, alpha);
                else          for (int i = i0; i < i1; i++) blend565(&q[i], sr, sg, sb, alpha * p[i] / 255);
            }
            if (t >= 0xC0) p += n;
            x += n;
        }
    }
}

/* ---- mask cache ---- */

#define MC_MAX 64
typedef struct {
    uint64_t key;
    unsigned off, size;
    int x0, y0, w, h;
    bool used;
} mc_entry_t;

static uint8_t   *s_arena;
static unsigned   s_arena_size, s_top, s_wanted;
static mc_entry_t s_mc[MC_MAX];   /* ordered by offset (bump allocation) */
static int        s_mc_n;
static bool       s_mc_dirty;     /* an entry went unused or a mask did not fit */

uint64_t mhash(uint64_t h, const void *data, unsigned n)
{
    const uint8_t *p = data;
    for (unsigned i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ULL; }
    return h | 1;                  /* never 0: 0 means "don't cache" */
}

void mcache_init(void *arena, unsigned size)
{
    s_arena = arena;
    s_arena_size = arena ? size : 0;
    s_top = 0;
    s_mc_n = 0;
}

void mcache_frame_begin(void)
{
    for (int i = 0; i < s_mc_n; i++) s_mc[i].used = false;
    s_mc_dirty = false;
    s_wanted = 0;
}

void mcache_frame_end(void)
{
    bool unused = false;
    for (int i = 0; i < s_mc_n; i++) unused |= !s_mc[i].used;
    if (!unused && !s_mc_dirty) return;
    /* Drop entries this frame did not use and slide the rest down. */
    int k = 0;
    unsigned top = 0;
    for (int i = 0; i < s_mc_n; i++) {
        if (!s_mc[i].used) continue;
        if (s_mc[i].off != top) memmove(s_arena + top, s_arena + s_mc[i].off, s_mc[i].size);
        s_mc[k] = s_mc[i];
        s_mc[k].off = top;
        top += s_mc[k].size;
        k++;
    }
    s_mc_n = k;
    s_top = top;
}

unsigned mcache_used(void) { return s_top; }
unsigned mcache_wanted(void) { return s_wanted; }

bool mask_acquire(mask_t *m, uint64_t key, int x0, int y0, int w, int h, bool *fresh)
{
    *fresh = true;
    for (int i = 0; s_arena && i < s_mc_n; i++) {
        mc_entry_t *e = &s_mc[i];
        if (e->key == key && e->x0 == x0 && e->y0 == y0 && e->w == w && e->h == h) {
            e->used = true;
            s_wanted += e->size;
            m->a = NULL; m->rle = s_arena + e->off;
            m->x0 = x0; m->y0 = y0; m->w = w; m->h = h; m->key = 0;
            *fresh = false;
            return true;
        }
    }
    if (!mask_alloc(m, x0, y0, w, h)) return false;
    m->key = s_arena ? key : 0;
    return true;
}

void mask_release(mask_t *m)
{
    if (m->a && m->key) {
        unsigned room = s_mc_n < MC_MAX ? s_arena_size - s_top : 0;
        unsigned n = room ? rle_encode(m->a, m->w, m->h, s_arena + s_top, room) : 0;
        if (n) {
            n = (n + 3u) & ~3u;
            s_mc[s_mc_n++] = (mc_entry_t){ m->key, s_top, n, m->x0, m->y0, m->w, m->h, true };
            s_top += n;
            s_wanted += n;
        } else {
            /* No room: count the raw size (an upper bound) and compact at the end of the frame. */
            s_wanted += (unsigned)(m->w * m->h);
            s_mc_dirty = true;
        }
    }
    mask_free(m);
}
