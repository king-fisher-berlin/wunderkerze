// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

#include "esp_err.h"

/* AXP2101 power management. Call everything from one task only. Holding the
 * upper button (PWR) for 6 s switches off in hardware, without this code. */

/** Probe the chip, enable the fuel gauge and short press events of PWR. */
esp_err_t board_power_init(void);

/** Battery charge 0..100 (-1 without battery) and whether USB power is present. */
esp_err_t board_power_read(int *battery_pct, bool *external);

/** True once after each short press of the upper button. */
bool board_power_button_clicked(void);

/** Switch the device off; it starts again with the upper button. */
void board_power_off(void);
