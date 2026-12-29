// SPDX-License-Identifier: Apache-2.0

#include "sparkler_sound.h"

#include <math.h>
#include <string.h>

#define CRACKLES_PER_S 85.0f
#define HISS_LEVEL 0.035f
#define SILENT 0.0008f

static float noise(sparkler_sound_t *s)
{
    s->rng ^= s->rng << 13;
    s->rng ^= s->rng >> 17;
    s->rng ^= s->rng << 5;
    return (float)(int32_t)s->rng * (1.0f / 2147483648.0f);
}

static float random01(sparkler_sound_t *s)
{
    return 0.5f + 0.5f * noise(s);
}

void sparkler_sound_init(sparkler_sound_t *s, uint32_t seed)
{
    memset(s, 0, sizeof(*s));
    s->rng = seed != 0 ? seed : 1;
}

static void start_crackle(sparkler_sound_t *s)
{
    for (int i = 0; i < SPARKLER_SOUND_VOICES; i++) {
        sparkler_voice_t *v = &s->voices[i];
        if (v->level != 0.0f) {
            continue;
        }
        /* Mostly fine crackles, now and then a loud and deeper snap. */
        const float u = random01(s);
        const float loud = u * u * u * u;
        const float hz = (1700.0f + 4300.0f * random01(s)) * (1.0f - 0.45f * loud);
        const float ms = 0.5f + 1.8f * random01(s) + 5.0f * loud;
        *v = (sparkler_voice_t) {
            .level = 0.10f + 1.1f * loud,
            .decay = expf(-1000.0f / (ms * SPARKLER_SOUND_RATE)),
            .freq = 2.0f * sinf(3.14159265f * hz / SPARKLER_SOUND_RATE),
            .damp = 0.45f,
        };
        return;
    }
}

void sparkler_sound_render(sparkler_sound_t *s, float intensity, int16_t *out, size_t count)
{
    const float chance = CRACKLES_PER_S * intensity / SPARKLER_SOUND_RATE;
    s->swell += 0.25f * (random01(s) - s->swell);
    for (size_t n = 0; n < count; n++) {
        s->gain += (intensity - s->gain) * 0.002f;
        if (random01(s) < chance * (0.4f + 1.2f * s->swell)) {
            start_crackle(s);
        }
        const float white = noise(s);
        float mix = (white - s->last_noise) * HISS_LEVEL * s->gain * (0.6f + 0.8f * s->swell);
        s->last_noise = white;
        for (int i = 0; i < SPARKLER_SOUND_VOICES; i++) {
            sparkler_voice_t *v = &s->voices[i];
            if (v->level == 0.0f) {
                continue;
            }
            v->low += v->freq * v->band;
            v->band += v->freq * (noise(s) * v->level - v->low - v->damp * v->band);
            mix += v->band;
            v->level *= v->decay;
            if (v->level < SILENT) {
                v->level = 0.0f;
            }
        }
        out[n] = (int16_t)(32000.0f * mix / (1.0f + fabsf(mix)));
    }
}
