/*
 * Minimal anti-aliased 2D graphics for an RGB565 framebuffer.
 * Plain C99, integer-only per-pixel maths (the ESP32-C6 has no FPU).
 * No ESP-IDF dependencies, so tools/host_render.c builds it on a desktop too.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* A canvas may be a horizontal band of a taller screen: rows oy .. oy+h-1 of the screen are
 * stored in px. All drawing calls take SCREEN coordinates and clip to the band, so the same
 * render function can be run once per band to build a frame in a small buffer. oy = 0 and
 * h = screen height gives an ordinary full-frame canvas. */
typedef struct {
    uint16_t *px;   /* native-endian RGB565, row-major, w * h */
    int w, h;       /* band size */
    int oy;         /* screen y of the band's first row */
} canvas_t;

/* Colours are 0xRRGGBB everywhere in the API. */
typedef uint32_t rgb_t;

/* 8-bit coverage mask used to union shapes before blending, so overlapping
 * strokes or cloud puffs don't double-blend at their edges. */
typedef struct {
    uint8_t *a;             /* w*h coverage bytes, or NULL when the mask comes from the cache */
    const uint8_t *rle;     /* cached: run-length encoded coverage (see mask_acquire) */
    int x0, y0;             /* position of the mask on the canvas */
    int w, h;
    uint64_t key;           /* fresh mask to be stored in the cache on release (0 = don't) */
} mask_t;

uint16_t rgb_to_565(rgb_t c);
rgb_t    rgb_lerp(rgb_t a, rgb_t b, int t255);

void gfx_fill(canvas_t *c, rgb_t color);
/* Vertical gradient from `top` to `bottom`, ordered-dithered to hide RGB565 banding. */
void gfx_vgradient(canvas_t *c, int y0, int y1, rgb_t top, rgb_t bottom);
void gfx_blend_px(canvas_t *c, int x, int y, rgb_t color, int alpha);
void gfx_rect(canvas_t *c, int x, int y, int w, int h, rgb_t color, int alpha);
void gfx_round_rect(canvas_t *c, int x, int y, int w, int h, int r, rgb_t color, int alpha);
/* Darkens the canvas inside a soft ellipse (strength 0..255 at the centre). */
void gfx_vignette_ellipse(canvas_t *c, int cx, int cy, int rx, int ry, int strength);

/* Direct (non-masked) anti-aliased shapes. Coordinates in pixels (float). */
void gfx_line(canvas_t *c, float x0, float y0, float x1, float y1, float width, rgb_t color, int alpha);
void gfx_circle(canvas_t *c, float cx, float cy, float r, rgb_t color, int alpha);
/* Filled polygon, non-zero winding, with 4x vertical supersampling of edges. */
void gfx_polygon(canvas_t *c, const float *xy, int n, rgb_t color, int alpha);

/* Masks */
bool mask_alloc(mask_t *m, int x0, int y0, int w, int h);
void mask_free(mask_t *m);
void mask_line(mask_t *m, float x0, float y0, float x1, float y1, float radius);
void mask_circle(mask_t *m, float cx, float cy, float r);
void mask_circle_cut(mask_t *m, float cx, float cy, float r); /* subtract a circle */
void mask_blit(canvas_t *c, const mask_t *m, int dx, int dy, rgb_t color, int alpha);

/* ---- mask cache ----
 * Building a mask (rasterising glyph strokes or cloud puffs) costs far more than blending it.
 * Masks are keyed by a hash of everything that determines their contents and kept between
 * frames in a caller-provided arena, run-length encoded (they are mostly empty or solid, so
 * this is 5-15x smaller and faster to blend), so an animated frame only re-blends text and
 * clouds. Without an arena, or when it is full, masks are simply rebuilt every frame: the
 * pixels are identical either way, only the time differs. Entries not used during a frame
 * are dropped at the end of it. Single-threaded: call only from the rendering task. */
#define MHASH_INIT 1469598103934665603ULL
uint64_t mhash(uint64_t h, const void *data, unsigned n);
void mcache_init(void *arena, unsigned size);         /* NULL / 0 disables caching */
void mcache_frame_begin(void);
void mcache_frame_end(void);
unsigned mcache_used(void);                           /* bytes held after the last frame */
unsigned mcache_wanted(void);                         /* encoded bytes the last frame's masks needed */
/* Returns a w x h mask at (x0, y0) for `key`. *fresh = true means it is zeroed and the caller
 * must draw it (it is stored in the cache by mask_release); false means it already holds the
 * same drawing from an earlier frame and is read-only (blit it, don't draw into it). */
bool mask_acquire(mask_t *m, uint64_t key, int x0, int y0, int w, int h, bool *fresh);
void mask_release(mask_t *m);
