// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

#include "esp_err.h"

/* Device orientation from the QMI8658 (accelerometer + gyroscope, no
 * magnetometer). Tilt is absolute (gravity); the azimuth zero is arbitrary
 * and drifts slowly, which a rotationally symmetric sparkler hides. A sensor task
 * owns the IMU; the getter copies a mutex-protected snapshot. */

/** Device axes in a horizon frame (east', north', up) with arbitrary azimuth zero. */
typedef struct {
    float x[3];                         /**< Screen right. */
    float y[3];                         /**< Screen top. */
    float z[3];                         /**< Out of the screen. */
} board_imu_orientation_t;

/** Probe and configure the QMI8658 on the shared I2C bus and start the fusion task. */
esp_err_t board_imu_start(void);

/** Latest orientation; false until the filter has settled. Safe from any task. */
bool board_imu_orientation(board_imu_orientation_t *out);
