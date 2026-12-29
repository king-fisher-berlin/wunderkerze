// SPDX-License-Identifier: Apache-2.0
/* Burning, spark physics and projection. */

#include "sparkler.h"

#include <math.h>
#include <string.h>

#include "sparkler_priv.h"

#define TWO_PI 6.2831853f

#define IGNITE_S 1.3f
#define RAMP_UP_S 1.2f
#define RAMP_DOWN_S 1.6f

#define SPARKS_PER_S 620.0f
#define SPARK_SPEED_MIN 420.0f
#define SPARK_SPEED_MAX 1250.0f
#define SPARK_LIFE_MIN 0.16f
#define SPARK_LIFE_MAX 0.50f
#define SPARK_DRAG 3.6f                 /* 1/s */
#define GRAVITY 420.0f
#define SPARK_TRAIL_S 0.075f
#define BURST_CHANCE 0.42f
#define BURST_MIN 3
#define BURST_MAX 6
#define NEAR_PLANE 120.0f

/* A device lying on a table is never perfectly level: hide small tilts. */
#define LEVEL_TILT 0.052f               /* 3 degrees */
#define FREE_TILT 0.175f                /* 10 degrees */

static uint32_t next_random(sparkler_t *s)
{
    s->rng ^= s->rng << 13;
    s->rng ^= s->rng >> 17;
    s->rng ^= s->rng << 5;
    return s->rng;
}

static float random01(sparkler_t *s)
{
    return (float)(next_random(s) >> 8) * (1.0f / 16777216.0f);
}

static float random_range(sparkler_t *s, float lo, float hi)
{
    return lo + (hi - lo) * random01(s);
}

static void random_direction(sparkler_t *s, float out[3])
{
    const float z = random_range(s, -1.0f, 1.0f);
    const float a = random_range(s, 0.0f, TWO_PI);
    const float r = sqrtf(1.0f - z * z);
    out[0] = r * cosf(a);
    out[1] = r * sinf(a);
    out[2] = z;
}

static void set_phase(sparkler_t *s, sparkler_phase_t phase)
{
    s->phase = phase;
    s->phase_time = 0.0f;
}

void sparkler_zoom_by(sparkler_t *s, float factor)
{
    s->zoom = fminf(fmaxf(s->zoom * factor, SPARKLER_ZOOM_MIN), SPARKLER_ZOOM_MAX);
}

static void make_fresh(sparkler_t *s)
{
    set_phase(s, SPARKLER_FRESH);
    s->paused = false;
    s->zoom = 1.0f;
    s->head_z = COAT_TOP;
    s->spark_count = 0;
    s->line_count = 0;
    s->emit_debt = 0.0f;
    s->flicker = 1.0f;
}

void sparkler_init(sparkler_t *s, uint32_t seed)
{
    memset(s, 0, sizeof(*s));
    s->rng = seed != 0 ? seed : 1;
    for (int i = 0; i < SPARKLER_GLOW_STEPS; i++) {
        const float q = 1.0f - ((float)i + 0.5f) / SPARKLER_GLOW_STEPS;
        s->glow_wide[i] = (uint16_t)(UNIT * 0.42f * q * q * q * q);
        s->glow_core[i] = (uint16_t)(UNIT * 1.7f * q * q * q * q * q);
    }
    for (int y = 0; y < SPARKLER_SIZE; y++) {
        const float r = SPARKLER_SIZE * 0.5f, dy = (float)y + 0.5f - r;
        s->chord[y] = (int16_t)(r - sqrtf(r * r - dy * dy));
    }
    make_fresh(s);
}

void sparkler_tap(sparkler_t *s)
{
    if (s->phase == SPARKLER_FRESH) {
        set_phase(s, SPARKLER_IGNITING);
    } else if (s->phase == SPARKLER_SPENT) {
        sparkler_restart(s);
    } else {
        s->paused = !s->paused;
    }
}

void sparkler_restart(sparkler_t *s)
{
    make_fresh(s);
    set_phase(s, SPARKLER_IGNITING);
}

void sparkler_show_volume(sparkler_t *s, float level, bool muted, float opacity)
{
    s->volume.level = clamp01(level);
    s->volume.muted = muted;
    s->volume.opacity = clamp01(opacity);
}

/* Strength of the fire, 0..1. */
static float fire(const sparkler_t *s)
{
    switch (s->phase) {
    case SPARKLER_IGNITING: {
        const float t = s->phase_time / IGNITE_S;
        return 0.15f * t * t;
    }
    case SPARKLER_BURNING:
        return clamp01(0.15f + 0.85f * s->phase_time / RAMP_UP_S)
               * clamp01((SPARKLER_BURN_S - s->phase_time) / RAMP_DOWN_S);
    default:
        return 0.0f;
    }
}

float sparkler_intensity(const sparkler_t *s)
{
    return s->paused ? 0.0f : fire(s);
}

const char *sparkler_phase_name(const sparkler_t *s)
{
    static const char *const NAMES[] = { "fresh", "igniting", "burning", "spent" };
    return s->paused ? "paused" : NAMES[s->phase];
}

static void advance_phase(sparkler_t *s, float dt)
{
    s->phase_time += dt;
    if (s->phase == SPARKLER_IGNITING && s->phase_time >= IGNITE_S) {
        set_phase(s, SPARKLER_BURNING);
    } else if (s->phase == SPARKLER_BURNING) {
        const float t = clamp01(s->phase_time / SPARKLER_BURN_S);
        s->head_z = COAT_TOP + (COAT_BOTTOM - COAT_TOP) * t;
        if (t >= 1.0f) {
            set_phase(s, SPARKLER_SPENT);
        }
    }
    /* Low-passed noise around 1. */
    const float target = random_range(s, 0.55f, 1.45f);
    s->flicker += (target - s->flicker) * clamp01(dt * 25.0f);
}

static sparkler_spark_t *add_spark(sparkler_t *s)
{
    return s->spark_count < SPARKLER_MAX_SPARKS ? &s->sparks[s->spark_count++] : NULL;
}

static void emit(sparkler_t *s, float dt)
{
    s->emit_debt += SPARKS_PER_S * fire(s) * s->flicker * dt;
    for (; s->emit_debt >= 1.0f; s->emit_debt -= 1.0f) {
        sparkler_spark_t *p = add_spark(s);
        if (p == NULL) {
            s->emit_debt = 0.0f;
            return;
        }
        float dir[3];
        random_direction(s, dir);
        const float u = random01(s);
        const float speed = SPARK_SPEED_MIN + (SPARK_SPEED_MAX - SPARK_SPEED_MIN) * u * u;
        for (int i = 0; i < 3; i++) {
            p->pos[i] = dir[i] * 5.0f;
            p->vel[i] = dir[i] * speed;
        }
        p->pos[2] += s->head_z;
        p->age = random01(s) * dt;      /* Spread the births over the frame. */
        p->life = random_range(s, SPARK_LIFE_MIN, SPARK_LIFE_MAX);
        p->heat = random_range(s, 0.55f, 1.0f);
        p->child = false;
    }
}

/* The typical star-shaped fork at the end of a spark. */
static void burst(sparkler_t *s, sparkler_spark_t parent)
{
    const int count = BURST_MIN + (int)(next_random(s) % (BURST_MAX - BURST_MIN + 1));
    for (int n = 0; n < count; n++) {
        sparkler_spark_t *p = add_spark(s);
        if (p == NULL) {
            return;
        }
        float dir[3];
        random_direction(s, dir);
        const float speed = random_range(s, 140.0f, 420.0f);
        for (int i = 0; i < 3; i++) {
            p->pos[i] = parent.pos[i];
            p->vel[i] = parent.vel[i] * 0.35f + dir[i] * speed;
        }
        p->age = 0.0f;
        p->life = random_range(s, 0.06f, 0.15f);
        p->heat = 1.0f;
        p->child = true;
    }
}

static void move_sparks(sparkler_t *s, float dt)
{
    const float damp = expf(-SPARK_DRAG * dt);
    for (int i = 0; i < s->spark_count;) {
        sparkler_spark_t *p = &s->sparks[i];
        p->age += dt;
        if (p->age >= p->life) {
            const sparkler_spark_t dead = *p;
            *p = s->sparks[--s->spark_count];
            if (!dead.child && random01(s) < BURST_CHANCE) {
                burst(s, dead);
            }
            continue;
        }
        for (int k = 0; k < 3; k++) {
            p->pos[k] += p->vel[k] * dt;
            p->vel[k] *= damp;
        }
        p->vel[2] -= GRAVITY * dt;
        i++;
    }
}

/* Rotate the screen axes towards level when the tilt is tiny, fading out until FREE_TILT. */
static void set_axes(sparkler_view_t *v, const float right[3], const float top[3], const float out[3])
{
    memcpy(v->right, right, sizeof(v->right));
    memcpy(v->top, top, sizeof(v->top));
    memcpy(v->out, out, sizeof(v->out));
    const float sine = sqrtf(out[0] * out[0] + out[1] * out[1]);
    const float tilt = atan2f(sine, out[2]);
    if (sine < 1e-5f || tilt >= FREE_TILT) {
        return;
    }
    const float t = clamp01((tilt - LEVEL_TILT) / (FREE_TILT - LEVEL_TILT));
    const float angle = tilt * (1.0f - t * t * (3.0f - 2.0f * t));
    /* Rodrigues rotation about the horizontal axis out x up. */
    const float k[3] = { out[1] / sine, -out[0] / sine, 0.0f };
    const float c = cosf(angle), sn = sinf(angle);
    float *axes[3] = { v->right, v->top, v->out };
    for (int i = 0; i < 3; i++) {
        float *a = axes[i];
        const float d = dot3(k, a) * (1.0f - c);
        const float r[3] = {
            a[0] * c + (k[1] * a[2] - k[2] * a[1]) * sn + k[0] * d,
            a[1] * c + (k[2] * a[0] - k[0] * a[2]) * sn + k[1] * d,
            a[2] * c + (k[0] * a[1] - k[1] * a[0]) * sn + k[2] * d,
        };
        memcpy(a, r, sizeof(r));
    }
}

static bool project(const sparkler_view_t *v, const float p[3], float *x, float *y, float *scale)
{
    const float q[3] = { p[0], p[1], p[2] - v->focus_z };
    const float depth = CAMERA_DISTANCE - dot3(q, v->out);
    if (depth < NEAR_PLANE) {
        return false;
    }
    *scale = CAMERA_DISTANCE * v->zoom / depth;
    *x = SPARKLER_SIZE * 0.5f + dot3(q, v->right) * *scale;
    *y = SPARKLER_SIZE * 0.5f - dot3(q, v->top) * *scale;
    return true;
}

static void build_view(sparkler_t *s)
{
    sparkler_view_t *v = &s->view;
    v->zoom = s->zoom;
    /* Zooming in keeps the burning point where it is on the screen. */
    v->focus_z = s->zoom > 1.0f ? s->head_z * (1.0f - 1.0f / s->zoom) : 0.0f;
    static const float LIGHT[3] = { -0.42f, 0.22f, 0.88f };     /* Right, top, out. */
    float half_len = 0.0f;
    for (int i = 0; i < 3; i++) {
        v->cam[i] = v->out[i] * CAMERA_DISTANCE;
        v->light[i] = LIGHT[0] * v->right[i] + LIGHT[1] * v->top[i] + LIGHT[2] * v->out[i];
        v->half[i] = v->light[i] + v->out[i];
        half_len += v->half[i] * v->half[i];
    }
    v->cam[2] += v->focus_z;
    half_len = sqrtf(half_len);
    for (int i = 0; i < 3; i++) {
        v->half[i] /= half_len;
    }
    const float head[3] = { 0.0f, 0.0f, s->head_z };
    project(v, head, &v->head_x, &v->head_y, &v->head_scale);

    v->glow = 0.0f;
    v->ember = 0.0f;
    if (s->phase == SPARKLER_IGNITING) {
        const float t = clamp01(s->phase_time / IGNITE_S);
        v->ember = t;
        v->glow = 0.5f * t * t * t;
    } else if (s->phase == SPARKLER_BURNING) {
        const float i = fire(s);
        v->ember = 1.0f;
        v->glow = (0.3f + 0.7f * i) * (0.8f + 0.2f * s->flicker);
    } else if (s->phase == SPARKLER_SPENT) {
        const float q = 1.0f - clamp01(s->phase_time / SPENT_COOL_S);
        v->ember = q;
        v->glow = 0.3f * q * q * q;
    }
}

static void build_lines(sparkler_t *s)
{
    s->line_count = 0;
    for (int i = 0; i < s->spark_count; i++) {
        const sparkler_spark_t *p = &s->sparks[i];
        const float trail = p->age < SPARK_TRAIL_S ? p->age : SPARK_TRAIL_S;
        float tail[3];
        for (int k = 0; k < 3; k++) {
            tail[k] = p->pos[k] - p->vel[k] * trail;
        }
        sparkler_line_t *l = &s->lines[s->line_count];
        float scale, tail_scale;
        if (!project(&s->view, p->pos, &l->x1, &l->y1, &scale)
                || !project(&s->view, tail, &l->x0, &l->y0, &tail_scale)) {
            continue;
        }
        const float remaining = 1.0f - p->age / p->life;
        const float heat = p->heat * (0.35f + 0.65f * remaining);
        const float bright = UNIT * (remaining < 0.25f ? remaining * 4.0f : 1.0f) * (0.55f + 0.55f * p->heat);
        l->rgb[0] = (uint16_t)bright;
        l->rgb[1] = (uint16_t)(bright * (0.28f + 0.62f * heat));
        l->rgb[2] = (uint16_t)(bright * (0.03f + 0.72f * heat * heat));
        const float width = (p->child ? 0.85f : 1.15f) * scale;
        l->width = width < 0.75f ? 0.75f : width > 3.5f ? 3.5f : width;
        const float margin = 2.0f * l->width + 1.0f;
        const float lo = fminf(l->y0, l->y1) - margin, hi = fmaxf(l->y0, l->y1) + margin;
        const float left = fminf(l->x0, l->x1) - margin, right = fmaxf(l->x0, l->x1) + margin;
        if (hi < 0.0f || lo > SPARKLER_SIZE || right < 0.0f || left > SPARKLER_SIZE) {
            continue;
        }
        l->top = (int16_t)fmaxf(lo, 0.0f);
        l->bottom = (int16_t)fminf(hi, SPARKLER_SIZE - 1);
        l->left = (int16_t)fmaxf(left, 0.0f);
        l->right = (int16_t)fminf(right, SPARKLER_SIZE - 1);
        s->line_count++;
    }
}

void sparkler_update(sparkler_t *s, float dt, const float right[3], const float top[3], const float out[3])
{
    if (!s->paused) {
        advance_phase(s, dt);
        move_sparks(s, dt);
        emit(s, dt);
    }
    set_axes(&s->view, right, top, out);
    build_view(s);
    build_lines(s);
}
