// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "sparkler.h"

/* Geometry along the world z axis; the origin is the centre of the screen. */
#define WIRE_BOTTOM (-205.0f)
#define COAT_BOTTOM (-80.0f)
#define COAT_TOP 130.0f
#define WIRE_RADIUS 2.4f
#define COAT_RADIUS 9.0f
#define RESIDUE_RADIUS 4.2f

#define CAMERA_DISTANCE 900.0f

/* Accumulator units per full display brightness: 31 steps of 5 bit colour << 5. */
#define UNIT 992.0f

#define GLOW_WIDE_RADIUS 165.0f
#define GLOW_CORE_RADIUS 32.0f

#define SPENT_COOL_S 3.5f

static inline float dot3(const float a[3], const float b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static inline float clamp01(float v)
{
    return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
}

/* Division and square roots are library calls on the ESP32-S3; these inline
 * approximations (positive finite arguments, relative error < 1e-5) are not.
 * The union matters: ESP-IDF turns a memcpy bit cast into a real call. */
typedef union {
    float f;
    uint32_t bits;
} float_bits_t;

static inline float fast_inv(float v)
{
    float_bits_t y = { .f = v };
    y.bits = 0x7EF311C3u - y.bits;
    y.f *= 2.0f - v * y.f;
    y.f *= 2.0f - v * y.f;
    return y.f * (2.0f - v * y.f);
}

static inline float fast_inv_sqrt(float v)
{
    float_bits_t y = { .f = v };
    y.bits = 0x5F375A86u - (y.bits >> 1);
    const float half = 0.5f * v;
    y.f *= 1.5f - half * y.f * y.f;
    y.f *= 1.5f - half * y.f * y.f;
    return y.f * (1.5f - half * y.f * y.f);
}

static inline int ceil_int(float v)
{
    const int i = (int)v;
    return i + ((float)i < v);
}
