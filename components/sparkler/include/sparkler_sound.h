// SPDX-License-Identifier: Apache-2.0
#pragma once

/* Synthesized sparkler crackle: random short resonant noise bursts over a
 * faint hiss. Portable C. */

#include <stddef.h>
#include <stdint.h>

#define SPARKLER_SOUND_RATE 22050
#define SPARKLER_SOUND_VOICES 14

typedef struct {
    float level, decay;                 /**< Exponential envelope; idle when level is 0. */
    float freq, damp;                   /**< State variable filter coefficients. */
    float low, band;
} sparkler_voice_t;

typedef struct {
    sparkler_voice_t voices[SPARKLER_SOUND_VOICES];
    uint32_t rng;
    float gain;                         /**< Smoothed intensity. */
    float swell;                        /**< Slow random modulation. */
    float last_noise;
} sparkler_sound_t;

void sparkler_sound_init(sparkler_sound_t *s, uint32_t seed);

/** Render mono samples for an intensity of 0..1. */
void sparkler_sound_render(sparkler_sound_t *s, float intensity, int16_t *out, size_t count);
