// SPDX-License-Identifier: Apache-2.0
#pragma once

/* A sparkler standing upright in the world, seen through the display as if it
 * were a window. Portable C: no ESP-IDF dependencies.
 *
 * World units equal screen pixels at the centre of the sparkler; world z is up. */

#include <stdbool.h>
#include <stdint.h>

#define SPARKLER_SIZE 466               /**< Square frame, visible as a circle. */
#define SPARKLER_BURN_S 30.0f           /**< From the first sparks to the end. */

#define SPARKLER_ZOOM_MIN 0.5f
#define SPARKLER_ZOOM_MAX 2.5f

#define SPARKLER_MAX_SPARKS 700
#define SPARKLER_MAX_LINES SPARKLER_MAX_SPARKS
#define SPARKLER_GLOW_STEPS 256
#define SPARKLER_MAX_ROWS 32            /**< Per sparkler_render() call. */

/** Scratch memory for sparkler_render(): 4 x 16 bit per pixel. */
#define SPARKLER_ACCUM_BYTES(rows) ((rows) * SPARKLER_SIZE * 4 * sizeof(uint16_t))

typedef enum {
    SPARKLER_FRESH,                     /**< Unlit. */
    SPARKLER_IGNITING,                  /**< Tip heats up. */
    SPARKLER_BURNING,
    SPARKLER_SPENT,                     /**< Burnt down; cools, then stays dark. */
} sparkler_phase_t;

typedef struct {
    float pos[3], vel[3];
    float age, life;                    /**< Seconds. */
    float heat;                         /**< Colour and brightness at birth, 0..1. */
    bool child;                         /**< From a burst; does not burst again. */
} sparkler_spark_t;

/** Projected spark streak, tail (0) to head (1). */
typedef struct {
    float x0, y0, x1, y1;
    float width;
    uint16_t rgb[3];                    /**< Head colour in accumulator units. */
    int16_t top, bottom, left, right;   /**< Touched rows and columns, inclusive. */
} sparkler_line_t;

/** Everything the renderer needs besides the lines; rebuilt by each update. */
typedef struct {
    float right[3], top[3], out[3];     /**< Screen axes in the world. */
    float cam[3];
    float zoom;
    float focus_z;                      /**< Height shown at the screen centre. */
    float light[3], half[3];            /**< Fixed studio light, relative to the screen. */
    float head_x, head_y, head_scale;   /**< Projected burning point. */
    float glow;                         /**< Halo strength, 0..1. */
    float ember;                        /**< Glow of the residue next to the burning point. */
} sparkler_view_t;

typedef struct {
    sparkler_phase_t phase;
    bool paused;                        /**< Time stands still; the view still turns. */
    float zoom;
    float phase_time;                   /**< Seconds in the current phase. */
    float head_z;                       /**< Height of the burning point. */
    float flicker;
    float emit_debt;                    /**< Fractional sparks still to be emitted. */
    uint32_t rng;
    int spark_count, line_count;
    sparkler_view_t view;
    struct {
        float level, opacity;
        bool muted;
    } volume;
    sparkler_spark_t sparks[SPARKLER_MAX_SPARKS];
    sparkler_line_t lines[SPARKLER_MAX_LINES];
    uint16_t glow_wide[SPARKLER_GLOW_STEPS], glow_core[SPARKLER_GLOW_STEPS];
    int16_t chord[SPARKLER_SIZE];       /**< First visible column of each row of the round glass. */
} sparkler_t;

void sparkler_init(sparkler_t *s, uint32_t seed);

/** Light a fresh sparkler, pause or resume a burning one, restart a spent one. */
void sparkler_tap(sparkler_t *s);

/** Light a new sparkler and reset the zoom. */
void sparkler_restart(sparkler_t *s);

/** Multiply the zoom, limited to SPARKLER_ZOOM_MIN..MAX. */
void sparkler_zoom_by(sparkler_t *s, float factor);

/** Advance by dt seconds. The axes are the screen's right, top and outward
 * directions in a world frame whose z component points up. */
void sparkler_update(sparkler_t *s, float dt, const float right[3], const float top[3], const float out[3]);

/** Columns of the round glass visible in rows [y0, y0 + rows); x0 and width are even. */
void sparkler_window(const sparkler_t *s, int y0, int rows, int *x0, int *width);

/** Render the window of rows [y0, y0 + rows) as packed, byte-swapped RGB565.
 * Read-only on s, so several tasks may render different rows, each with its own
 * accum. The accum must be zeroed before its first use and is left zeroed. */
void sparkler_render(const sparkler_t *s, int y0, int rows, uint16_t *accum, uint16_t *rgb565);

/** Volume bar at the right edge; level 0..1. opacity 0 hides it. */
void sparkler_show_volume(sparkler_t *s, float level, bool muted, float opacity);

/** Loudness of the crackling, 0 (silent) .. 1. */
float sparkler_intensity(const sparkler_t *s);

const char *sparkler_phase_name(const sparkler_t *s);
