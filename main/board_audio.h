// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/** Bring up I2S and the ES8311 codec; the amplifier stays off. */
esp_err_t board_audio_init(int sample_rate);

/** Switch codec and amplifier on or off. */
esp_err_t board_audio_enable(bool on);

/** Volume 0 (silent) .. 100. Only while enabled. */
esp_err_t board_audio_volume(int percent);

/** Play mono samples; blocks while the DMA queue is full. */
esp_err_t board_audio_write(const int16_t *samples, size_t count);
