// SPDX-License-Identifier: Apache-2.0
#pragma once

/* Scrollable window with credits, help, battery state and the auto power off
 * choice for the round 466x466 display. Portable C. */

#include <stdbool.h>
#include <stdint.h>

#define INFO_PANEL_SIZE 466
#define INFO_AUTO_OFF_CHOICES 5

/** Minutes per choice; 0 = never. */
extern const uint8_t INFO_AUTO_OFF_MINUTES[INFO_AUTO_OFF_CHOICES];

typedef struct {
    int scroll;                         /**< Pixels scrolled down. */
    int battery_pct;                    /**< 0..100, or -1 without battery. */
    bool external_power;
    int auto_off;                       /**< Index into INFO_AUTO_OFF_MINUTES. */
} info_panel_t;

void info_panel_scroll(info_panel_t *p, int pixels);

/** Handle a tap; true if it chose an auto power off time. */
bool info_panel_tap(info_panel_t *p, int x, int y);

/** Render the columns [x0, x0 + width) of rows [y0, y0 + rows) as packed,
 * byte-swapped RGB565. Read-only on p. */
void info_panel_render(const info_panel_t *p, int x0, int width, int y0, int rows, uint16_t *rgb565);
