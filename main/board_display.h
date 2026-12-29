// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/** Bring up the CO5300 panel, cleared to black, and its strip buffers. */
esp_err_t board_display_init(int strip_rows);

/** Take a free strip buffer (DMA capable); blocks until one is available. */
uint16_t *board_display_acquire(void);

/** Queue a packed strip of byte-swapped RGB565 (even x0 and width). The buffer
 * returns to the pool when it has been sent. Safe from any task. */
void board_display_submit(uint16_t *strip, int x0, int y0, int width, int rows);

/** Bring up the CST9217 touch controller. */
esp_err_t board_touch_init(void);

/** Finger position in screen pixels; false without a finger. Call from one task only. */
bool board_touch_read(int *x, int *y);
