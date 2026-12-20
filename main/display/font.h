/*
 * Scalable anti-aliased stroke font (original design for this project).
 * Glyphs are polylines/arcs on a grid with cap height 20 units; rendering is
 * resolution-independent, so the same font serves 9 px labels and 70 px digits.
 * Supports A-Z, 0-9, space and  ° % : . , - / _ ' ( ) ! ? + *  ('*' draws a middle dot).
 * Lower-case letters are drawn as upper case.
 */
#pragma once

#include "gfx.h"

/* Same advance as ':' but draws nothing (for a blinking clock colon). */
#define FONT_BLANK_COLON '\x01'

typedef enum { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT } text_align_t;

typedef struct {
    float size;      /* cap height in pixels */
    float weight;    /* stroke width as a fraction of size (e.g. 0.12 regular, 0.16 bold) */
    float tracking;  /* extra letter spacing as a fraction of size */
} font_style_t;

/* Advance width in pixels (excluding the stroke overhang at both ends). */
float font_text_width(const char *s, const font_style_t *st);

/* Draws text with its cap-top at y. x is the left edge, centre or right edge per `align`.
 * shadow_alpha > 0 adds a soft dark drop shadow beneath the text for legibility.
 * Returns the x of the right edge of the drawn text. */
float font_draw(canvas_t *c, float x, float y, const char *s, const font_style_t *st,
                text_align_t align, rgb_t color, int shadow_alpha);

/* True if every character of s has a glyph (used by host tests). */
int font_has_glyphs(const char *s);
