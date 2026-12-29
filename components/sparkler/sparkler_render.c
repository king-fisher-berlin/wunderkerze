// SPDX-License-Identifier: Apache-2.0
/* Strip renderer: ray-cast sparkler body, additive glow and streaks in a
 * linear accumulator, then ordered dithering to RGB565. */

#include <math.h>
#include <string.h>

#include "sparkler.h"
#include "sparkler_priv.h"

#define CENTER (SPARKLER_SIZE * 0.5f)
#define VOLUME_RADIUS 222.0f
#define VOLUME_HALF_WIDTH 3.0f
#define VOLUME_HALF_HEIGHT 110.0f
#define PIXEL_MAX 65000u                /* Leaves headroom for the dither offset. */
#define OPAQUE 0.01f                    /* Remaining transparency that is ignored. */

typedef enum { MATERIAL_WIRE, MATERIAL_COAT, MATERIAL_RESIDUE } material_t;

typedef struct {
    material_t material;
    float radius, z0, z1;
    float inv_r2;
} segment_t;

typedef struct {
    const sparkler_t *s;
    int y0, rows;
    uint16_t *accum;
    int16_t *lo, *hi;                   /* Touched columns per row, inclusive. */
} strip_t;

static inline void touch(const strip_t *strip, int row, int x0, int x1)
{
    if (x0 < strip->lo[row]) {
        strip->lo[row] = (int16_t)x0;
    }
    if (x1 > strip->hi[row]) {
        strip->hi[row] = (int16_t)x1;
    }
}

/* A pixel as two words: red | green << 16, blue. */
typedef uint32_t __attribute__((may_alias)) word_t;

static inline void add_pixel(uint16_t *px, uint32_t r, uint32_t g, uint32_t b)
{
    r += px[0];
    g += px[1];
    b += px[2];
    px[0] = r > PIXEL_MAX ? PIXEL_MAX : r;
    px[1] = g > PIXEL_MAX ? PIXEL_MAX : g;
    px[2] = b > PIXEL_MAX ? PIXEL_MAX : b;
}

/* ---- Body ---- */

static float grain(float a, float b, float c)
{
    uint32_t h = ((uint32_t)a * 73856093u) ^ ((uint32_t)b * 19349663u) ^ ((uint32_t)c * 83492791u);
    h = (h ^ (h >> 13)) * 1274126177u;
    return (float)((h >> 16) & 0xFF) * (1.0f / 255.0f);
}

/* Colour of a surface point p with unit normal n. */
static void shade(const sparkler_t *s, material_t material, const float p[3], const float n[3], float rgb[3])
{
    const sparkler_view_t *v = &s->view;
    const float diffuse = fmaxf(dot3(n, v->light), 0.0f);
    float spec = fmaxf(dot3(n, v->half), 0.0f);
    spec *= spec;
    spec *= spec;
    spec *= spec;                       /* ^8 */
    const float g = grain(n[0] * 6.0f + 16.0f, n[1] * 6.0f + 16.0f, p[2] * 0.45f + 256.0f);

    float base, gloss;
    switch (material) {
    case MATERIAL_WIRE:
        base = 0.42f;
        gloss = 0.55f * spec * spec;
        break;
    case MATERIAL_COAT:
        base = 0.50f + 0.16f * g;
        gloss = 0.42f * spec;
        break;
    default:
        base = 0.10f + 0.10f * g;
        gloss = 0.05f * spec;
        break;
    }
    const float grey = base * (0.22f + 0.78f * diffuse) + gloss;
    rgb[0] = grey * 0.97f;
    rgb[1] = grey * 0.99f;
    rgb[2] = grey * 1.04f;

    /* Firelight on the part below, incandescence of the part above. */
    const float below = s->head_z - p[2];
    if (v->glow > 0.0f && below >= -1.0f) {
        const float q = below * (1.0f / 38.0f);
        const float fire = v->glow * 1.3f * fast_inv(1.0f + q * q);
        rgb[0] += base * fire;
        rgb[1] += base * fire * 0.66f;
        rgb[2] += base * fire * 0.28f;
    }
    const float inv_reach = material == MATERIAL_RESIDUE ? 1.0f / 30.0f : 1.0f / 7.0f;
    const float hot = v->ember * (1.0f - fabsf(below) * inv_reach);
    if (hot > 0.0f) {
        rgb[0] += 1.25f * hot;
        rgb[1] += 0.75f * hot * hot;
        rgb[2] += 0.35f * hot * hot * hot;
    }
}

/* Front-to-back compositing: rgb collects light, clear is what still shines through. */
typedef struct {
    float rgb[3];
    float clear;
    float inside;                       /* World distance from the outline of the last hit. */
} pixel_t;

static inline void put_behind(pixel_t *px, const float color[3], float coverage)
{
    const float weight = px->clear * coverage;
    for (int i = 0; i < 3; i++) {
        px->rgb[i] += color[i] * weight;
    }
    px->clear -= weight;
}

/* Intersect the view ray cam + t * d with one capped cylinder around the z axis
 * and put it behind what px already holds. The pixel footprint at t is t / zoom world units. */
static void cast_segment(const sparkler_t *s, const segment_t *seg, const float d[3], float a, float b, float miss,
                         pixel_t *px)
{
    const float r = seg->radius;
    const float zoom = s->view.zoom;
    const float edge = 1.0f / zoom;     /* World size of a pixel, roughly. */
    if (miss > r + edge) {
        return;                         /* The ray never comes that close to the axis. */
    }
    const float *cam = s->view.cam;
    float color[3];
    const bool from_above = cam[2] > seg->z1;
    if (from_above || cam[2] < seg->z0) {
        const float end = from_above ? seg->z1 : seg->z0;
        const float drop = from_above ? cam[2] - end : end - cam[2];
        const float fall = from_above ? -d[2] : d[2];
        const float t = fall > 1e-3f ? drop * fast_inv(fall) : 0.0f;
        const float x = cam[0] + t * d[0], y = cam[1] + t * d[1];
        const float rho2 = x * x + y * y;
        if (t > 0.0f && rho2 < (r + edge) * (r + edge)) {
            const float rho = rho2 > 1e-6f ? rho2 * fast_inv_sqrt(rho2) : 0.0f;
            const float coverage = clamp01((r - rho) * zoom * fast_inv(t) + 0.5f);
            if (coverage > 0.0f) {
                /* Domed end: the normal leans outwards near the rim. */
                const float lean = 0.9f * rho * seg->inv_r2;
                const float inv = fast_inv_sqrt(1.0f + lean * lean * rho2);
                const float p[3] = { x, y, end };
                const float n[3] = { x * lean * inv, y * lean * inv, from_above ? inv : -inv };
                shade(s, seg->material, p, n, color);
                put_behind(px, color, coverage);
                px->inside = r - miss;
                if (px->clear < OPAQUE) {
                    return;
                }
            }
        }
    }
    const float cc = cam[0] * cam[0] + cam[1] * cam[1] - r * r;
    if (a <= 1e-3f || cc <= 0.0f) {
        return;
    }
    const float disc = b * b - a * cc;
    const float root = disc > 1e-3f ? disc * fast_inv_sqrt(disc) : 0.0f;
    const float t = (-b - root) * fast_inv(a);
    const float z = cam[2] + t * d[2];
    if (t <= 0.0f || z < seg->z0 - 1.5f * edge || z > seg->z1 + 1.5f * edge) {
        return;
    }
    const float coverage = clamp01((r - miss) * zoom * fast_inv(t) + 0.5f);
    if (coverage > 0.0f) {
        const float x = cam[0] + t * d[0], y = cam[1] + t * d[1];
        const float inv = fast_inv_sqrt(x * x + y * y);
        const float p[3] = { x, y, z };
        const float n[3] = { x * inv, y * inv, 0.0f };
        shade(s, seg->material, p, n, color);
        put_behind(px, color, coverage);
        px->inside = r - miss;
    }
}

static void render_body(const strip_t *strip)
{
    const sparkler_t *s = strip->s;
    const sparkler_view_t *v = &s->view;

    /* Bottom to top. */
    segment_t segments[3];
    int count = 0;
    segments[count++] = (segment_t) { MATERIAL_WIRE, WIRE_RADIUS, WIRE_BOTTOM, COAT_BOTTOM,
                                         1.0f / (WIRE_RADIUS * WIRE_RADIUS) };
    if (s->head_z > COAT_BOTTOM) {
        segments[count++] = (segment_t) { MATERIAL_COAT, COAT_RADIUS, COAT_BOTTOM, s->head_z,
                                             1.0f / (COAT_RADIUS * COAT_RADIUS) };
    }
    if (s->head_z < COAT_TOP) {
        segments[count++] = (segment_t) { MATERIAL_RESIDUE, RESIDUE_RADIUS, s->head_z, COAT_TOP,
                                             1.0f / (RESIDUE_RADIUS * RESIDUE_RADIUS) };
    }
    const bool from_above = v->out[2] >= 0.0f;
    const bool coarse = v->zoom > 1.25f;    /* Neighbours inside the body share one ray. */
    /* Coarse mode: opaque colours of the even row above, for the odd row below. */
    struct {
        uint16_t rgb[3];
        bool opaque;
    } above[SPARKLER_SIZE];

    /* Projected axis, for the touched span of each row. */
    const float bottom = WIRE_BOTTOM - v->focus_z, tip = COAT_TOP - v->focus_z;
    const float s0 = CAMERA_DISTANCE * v->zoom / (CAMERA_DISTANCE - bottom * v->out[2]);
    const float s1 = CAMERA_DISTANCE * v->zoom / (CAMERA_DISTANCE - tip * v->out[2]);
    const float edge = 1.0f / v->zoom;
    float xa = CENTER + bottom * v->right[2] * s0, ya = CENTER - bottom * v->top[2] * s0;
    float xb = CENTER + tip * v->right[2] * s1, yb = CENTER - tip * v->top[2] * s1;
    if (ya > yb) {
        float t = ya;
        ya = yb;
        yb = t;
        t = xa;
        xa = xb;
        xb = t;
    }
    const float reach = COAT_RADIUS * fmaxf(s0, s1) + 2.0f;

    if (coarse) {
        memset(above, 0, sizeof(above));
    }
    for (int row = 0; row < strip->rows; row++) {
        const bool reuse = coarse && (row & 1) != 0;
        const float y = (float)(strip->y0 + row) + 0.5f;
        if (y < ya - reach || y > yb + reach) {
            continue;
        }
        float t0 = 0.0f, t1 = 1.0f;
        if (yb - ya > 1.0f) {
            t0 = clamp01((y - reach - ya) / (yb - ya));
            t1 = clamp01((y + reach - ya) / (yb - ya));
        }
        const float xs = xa + t0 * (xb - xa), xe = xa + t1 * (xb - xa);
        int x0 = (int)fmaxf(fminf(xs, xe) - reach, 0.0f);
        int x1 = (int)fminf(fmaxf(xs, xe) + reach, SPARKLER_SIZE - 1);
        const float sy = CENTER - y;
        if (x0 <= x1) {
            touch(strip, row, x0, x1);
        }
        const float sx = (float)x0 + 0.5f - CENTER;
        const float dx[3] = { v->right[0] * edge, v->right[1] * edge, v->right[2] * edge };
        float d[3];
        for (int i = 0; i < 3; i++) {
            d[i] = (sx * v->right[i] + sy * v->top[i]) * edge - CAMERA_DISTANCE * v->out[i];
        }
        if (coarse && !reuse) {
            memset(above, 0, sizeof(above));
        }
        for (int x = x0; x <= x1; x++, d[0] += dx[0], d[1] += dx[1], d[2] += dx[2]) {
            /* Only well inside the outline, so that edges stay exact. */
            if (reuse && above[x].opaque && x >= x0 + 3 && x + 3 <= x1 && above[x - 3].opaque && above[x + 3].opaque) {
                add_pixel(&strip->accum[(row * SPARKLER_SIZE + x) * 4], above[x].rgb[0], above[x].rgb[1],
                          above[x].rgb[2]);
                continue;
            }
            const float a = d[0] * d[0] + d[1] * d[1];
            const float cross = v->cam[0] * d[1] - v->cam[1] * d[0];
            if (cross * cross > (COAT_RADIUS + edge) * (COAT_RADIUS + edge) * a) {
                continue;               /* The ray passes beside the sparkler. */
            }
            const float b = v->cam[0] * d[0] + v->cam[1] * d[1];
            const float miss = a > 1e-3f ? fabsf(cross) * fast_inv_sqrt(a) : 0.0f;
            pixel_t px = { { 0.0f, 0.0f, 0.0f }, 1.0f, 0.0f };
            for (int i = 0; i < count && px.clear >= OPAQUE; i++) {
                cast_segment(s, &segments[from_above ? count - 1 - i : i], d, a, b, miss, &px);
            }
            if (px.clear < 1.0f) {
                const uint32_t red = (uint32_t)(px.rgb[0] * UNIT), green = (uint32_t)(px.rgb[1] * UNIT);
                const uint32_t blue = (uint32_t)(px.rgb[2] * UNIT);
                uint16_t *out = &strip->accum[(row * SPARKLER_SIZE + x) * 4];
                add_pixel(out, red, green, blue);
                if (coarse && px.clear < OPAQUE && px.inside > 2.0f * edge && x < x1) {
                    if (!reuse) {
                        above[x].rgb[0] = above[x + 1].rgb[0] = (uint16_t)red;
                        above[x].rgb[1] = above[x + 1].rgb[1] = (uint16_t)green;
                        above[x].rgb[2] = above[x + 1].rgb[2] = (uint16_t)blue;
                        above[x].opaque = above[x + 1].opaque = true;
                    }
                    add_pixel(out + 4, red, green, blue);
                    x++;
                    d[0] += dx[0];
                    d[1] += dx[1];
                    d[2] += dx[2];
                }
            }
        }
    }
}

/* ---- Light ---- */

/* Halo and white-hot core. Runs first and stores instead of adding. */
static void render_glow(const strip_t *strip)
{
    static const float WIDE_TINT[3] = { 1.0f, 0.58f, 0.20f };
    static const float CORE_TINT[3] = { 1.0f, 0.90f, 0.68f };
    const sparkler_t *s = strip->s;
    const sparkler_view_t *v = &s->view;
    const float radius = GLOW_WIDE_RADIUS * v->head_scale;
    if (v->glow <= 0.004f || v->head_y + radius < (float)strip->y0
            || v->head_y - radius > (float)(strip->y0 + strip->rows)) {
        return;
    }
    uint32_t wide[3], core[3];
    for (int i = 0; i < 3; i++) {
        wide[i] = (uint32_t)(WIDE_TINT[i] * v->glow * 256.0f);
        core[i] = (uint32_t)(CORE_TINT[i] * v->glow * 256.0f);
    }
    uint32_t table[SPARKLER_GLOW_STEPS + 1][2];
    for (int n = 0; n < SPARKLER_GLOW_STEPS; n++) {
        const uint32_t a = s->glow_wide[n];
        table[n][0] = ((a * wide[0]) >> 8) | ((a * wide[1]) >> 8) << 16;
        table[n][1] = (a * wide[2]) >> 8;
    }
    table[SPARKLER_GLOW_STEPS][0] = table[SPARKLER_GLOW_STEPS][1] = 0;

    /* Squared distances in fixed point (glow steps << 16), advanced by differences. */
    const float to_step = SPARKLER_GLOW_STEPS * 65536.0f / (radius * radius);
    const float core_radius = GLOW_CORE_RADIUS * v->head_scale;
    const float to_core = SPARKLER_GLOW_STEPS / (core_radius * core_radius);
    for (int row = 0; row < strip->rows; row++) {
        const int y = strip->y0 + row;
        const float dy = (float)y + 0.5f - v->head_y;
        const float rest = radius * radius - dy * dy;
        if (rest <= 1.0f) {
            continue;
        }
        const float half = sqrtf(rest);
        /* Pixel pairs share one value; the halo is smooth. */
        const int x0 = (int)fmaxf(v->head_x - half, s->chord[y]) & ~1;
        const int x1 = (int)fminf(v->head_x + half, SPARKLER_SIZE - 1 - s->chord[y]) | 1;
        if (x0 > x1) {
            continue;
        }
        touch(strip, row, x0, x1);
        const float dx = (float)x0 + 1.0f - v->head_x;
        int32_t q = (int32_t)((dx * dx + dy * dy) * to_step);
        int32_t dq = (int32_t)((4.0f * dx + 4.0f) * to_step);
        const int32_t ddq = (int32_t)(8.0f * to_step);
        word_t *px = (word_t *)&strip->accum[(row * SPARKLER_SIZE + x0) * 4];
        for (int x = x0; x <= x1; x += 2, px += 4) {
            uint32_t step = (uint32_t)q >> 16;
            step = step < SPARKLER_GLOW_STEPS ? step : SPARKLER_GLOW_STEPS;
            const uint32_t rg = table[step][0], b = table[step][1];
            px[0] = rg;
            px[1] = b;
            px[2] = rg;
            px[3] = b;
            q += dq;
            dq += ddq;
        }
        const float core_rest = core_radius * core_radius - dy * dy;
        if (core_rest <= 1.0f) {
            continue;
        }
        const float core_half = sqrtf(core_rest);
        const int c0 = (int)fmaxf(v->head_x - core_half, (float)x0);
        const int c1 = (int)fminf(v->head_x + core_half, (float)x1);
        for (int x = c0; x <= c1; x++) {
            const float cx = (float)x + 0.5f - v->head_x;
            const int step = (int)((cx * cx + dy * dy) * to_core);
            if (step < SPARKLER_GLOW_STEPS) {
                const uint32_t a = s->glow_core[step];
                add_pixel(&strip->accum[(row * SPARKLER_SIZE + x) * 4], (a * core[0]) >> 8, (a * core[1]) >> 8,
                          (a * core[2]) >> 8);
            }
        }
    }
}

/* Streak colours are scaled by 0..STREAK_FULL / 64, so that red and green fit
 * into one 32 bit product without carrying into each other. */
#define STREAK_FULL 58

/* px holds far less than 0x8000 plus one streak unless it is long overexposed. */
static inline void plot(word_t *px, uint32_t rg, uint32_t b, uint32_t amount)
{
    const uint32_t old_rg = px[0], old_b = px[1];
    if (((old_rg | old_b) & 0x80008000u) == 0) {
        px[0] = old_rg + ((rg * amount) >> 6 & 0x03FF03FFu);
        px[1] = old_b + ((b * amount) >> 6);
    }
}

/* Streak with a triangular profile, fading towards its tail, and a bright head. */
static void render_line(const strip_t *strip, const sparkler_line_t *l)
{
    const int y_end = strip->y0 + strip->rows;
    const int first = l->top > strip->y0 ? l->top : strip->y0;
    const int last = l->bottom < y_end - 1 ? l->bottom : y_end - 1;
    for (int y = first; y <= last; y++) {
        touch(strip, y - strip->y0, l->left, l->right);
    }
    const uint32_t rg = l->rgb[0] | (uint32_t)l->rgb[1] << 16, blue = l->rgb[2];
    const float dx = l->x1 - l->x0, dy = l->y1 - l->y0;
    const bool steep = fabsf(dy) > fabsf(dx);
    const float major = steep ? dy : dx;
    if (fabsf(major) > 0.5f) {
        const float inv_major = major > 0.0f ? fast_inv(major) : -fast_inv(-major);
        const float slope = (steep ? dx : dy) * inv_major;
        const float stretch = 1.0f + slope * slope;
        const float w = l->width * stretch * fast_inv_sqrt(stretch);
        const float inv_w = fast_inv(w);
        const float m0 = steep ? l->y0 : l->x0, c0 = steep ? l->x0 : l->y0;
        const float m1 = m0 + major;
        float lo = fminf(m0, m1), hi = fmaxf(m0, m1);
        if (steep) {
            lo = fmaxf(lo, (float)strip->y0);
            hi = fminf(hi, (float)y_end);
        } else {
            lo = fmaxf(lo, 0.0f);
            hi = fminf(hi, SPARKLER_SIZE);
            if (fabsf(slope) > 0.02f) { /* Only the part crossing this strip. */
                const float inv_slope = slope > 0.0f ? fast_inv(slope) : -fast_inv(-slope);
                const float e0 = m0 + ((float)strip->y0 - w - 1.0f - c0) * inv_slope;
                const float e1 = m0 + ((float)y_end + w + 1.0f - c0) * inv_slope;
                lo = fmaxf(lo, fminf(e0, e1));
                hi = fminf(hi, fmaxf(e0, e1));
            }
        }
        /* Across the streak in fixed point: distances Q8, amounts Q16. */
        const int w_q8 = (int)(w * 256.0f);
        const int c_min = steep ? 0 : strip->y0, c_max = steep ? SPARKLER_SIZE - 1 : y_end - 1;
        const int pitch = steep ? 2 : 2 * SPARKLER_SIZE;    /* Words between neighbours across. */
        word_t *base = (word_t *)strip->accum - strip->y0 * 2 * SPARKLER_SIZE;
        for (int i = ceil_int(lo - 0.5f); (float)i + 0.5f <= hi; i++) {
            const float along = (float)i + 0.5f - m0;
            const float t = along * inv_major;
            const int c_q8 = (int)((c0 + along * slope - 0.5f) * 256.0f);
            const float level = STREAK_FULL * 65536.0f * t * (1.6f - 0.6f * t);
            const int peak = (int)level, drop = (int)(level * inv_w * (1.0f / 256.0f));
            int j = (c_q8 - w_q8 + 255) >> 8, end = (c_q8 + w_q8) >> 8;
            j = j > c_min ? j : c_min;
            end = end < c_max ? end : c_max;
            word_t *px = base + (steep ? i * 2 * SPARKLER_SIZE + j * 2 : j * 2 * SPARKLER_SIZE + i * 2);
            for (; j <= end; j++, px += pitch) {
                const int off = (j << 8) - c_q8;
                const int amount = (peak - (off < 0 ? -off : off) * drop) >> 16;
                if (amount > 0) {
                    plot(px, rg, blue, (uint32_t)amount);
                }
            }
        }
    }
    const float r = 1.6f * l->width, inv_r2 = fast_inv(r * r);
    const float hx = l->x1 - 0.5f, hy = l->y1 - 0.5f;
    for (int y = ceil_int(hy - r); (float)y <= hy + r; y++) {
        if (y < strip->y0 || y >= y_end) {
            continue;
        }
        for (int x = ceil_int(hx - r); (float)x <= hx + r; x++) {
            const float ex = (float)x - hx, ey = (float)y - hy;
            const float q = 1.0f - (ex * ex + ey * ey) * inv_r2;
            if (q > 0.0f && x >= 0 && x < SPARKLER_SIZE) {
                plot((word_t *)&strip->accum[((y - strip->y0) * SPARKLER_SIZE + x) * 4], rg, blue,
                     (uint32_t)(0.6f * STREAK_FULL * q * q));
            }
        }
    }
}

/* ---- Volume bar ---- */

/* An arc along the right edge that fills from the bottom; red when muted. */
static void render_volume(const strip_t *strip)
{
    const sparkler_t *s = strip->s;
    if (s->volume.opacity <= 0.0f) {
        return;
    }
    const float limit = VOLUME_HALF_HEIGHT - 2.0f * VOLUME_HALF_HEIGHT * s->volume.level;
    for (int row = 0; row < strip->rows; row++) {
        const float dy = (float)(strip->y0 + row) + 0.5f - CENTER;
        if (fabsf(dy) > VOLUME_HALF_HEIGHT) {
            continue;
        }
        const float level = UNIT * s->volume.opacity * (dy >= limit ? 0.85f : 0.16f);
        const uint32_t r = (uint32_t)level;
        const uint32_t gb = (uint32_t)(s->volume.muted ? level * 0.15f : level);
        const float mid = CENTER + sqrtf(VOLUME_RADIUS * VOLUME_RADIUS - dy * dy);
        const int x0 = (int)(mid - VOLUME_HALF_WIDTH), x1 = (int)(mid + VOLUME_HALF_WIDTH);
        touch(strip, row, x0, x1);
        for (int x = x0; x <= x1; x++) {
            add_pixel(&strip->accum[(row * SPARKLER_SIZE + x) * 4], r, gb, gb);
        }
    }
}

/* ---- Output ---- */

static inline uint32_t full_scale(uint32_t v)
{
    return v > 1023 ? 1023 : v;
}

void sparkler_window(const sparkler_t *s, int y0, int rows, int *x0, int *width)
{
    const int first = s->chord[y0], last = s->chord[y0 + rows - 1];
    int left = first < last ? first : last;
    if (y0 <= SPARKLER_SIZE / 2 && y0 + rows > SPARKLER_SIZE / 2) {
        left = 0;
    }
    left &= ~1;
    *x0 = left;
    *width = SPARKLER_SIZE - 2 * left;
}

/* Dither the touched, visible columns and leave the accumulator zeroed. */
static void convert(const strip_t *strip, uint16_t *out)
{
    /* Bayer thresholds below one 5 bit step (32 units); halved for the 6 bit green. */
    static const uint8_t BAYER[4][4] = { { 1, 17, 5, 21 }, { 25, 9, 29, 13 }, { 7, 23, 3, 19 }, { 31, 15, 27, 11 } };
    int left, width;
    sparkler_window(strip->s, strip->y0, strip->rows, &left, &width);
    memset(out, 0, (size_t)(strip->rows * width) * sizeof(*out));
    for (int row = 0; row < strip->rows; row++, out += width) {
        const int lo = strip->lo[row], hi = strip->hi[row];
        if (lo > hi) {
            continue;
        }
        const int y = strip->y0 + row, chord = strip->s->chord[y];
        const int x0 = lo > chord ? lo : chord;
        const int x1 = hi < SPARKLER_SIZE - 1 - chord ? hi : SPARKLER_SIZE - 1 - chord;
        uint32_t offsets[4];
        for (int i = 0; i < 4; i++) {
            const uint32_t d = BAYER[y & 3][i];
            offsets[i] = d | (d >> 1) << 16;
        }
        uint16_t *line = &strip->accum[row * SPARKLER_SIZE * 4];
        const word_t *px = (const word_t *)&line[x0 * 4];
        for (int x = x0; x <= x1; x++, px += 2) {
            uint32_t rg = px[0], b = px[1];
            if ((rg | b) == 0) {
                continue;
            }
            const uint32_t d = offsets[x & 3];
            rg += d;
            b += d & 0xFF;
            if (((rg | b) & 0xFC00FC00u) != 0) {
                rg = full_scale(rg & 0xFFFF) | full_scale(rg >> 16) << 16;
                b = full_scale(b);
            }
            const uint32_t c = (rg & 0x3E0) << 6 | (rg >> 15 & 0x7E0) | b >> 5;
            out[x - left] = (uint16_t)(c >> 8 | c << 8);
        }
        memset(&line[lo * 4], 0, (size_t)(hi - lo + 1) * 4 * sizeof(*line));
    }
}

void sparkler_render(const sparkler_t *s, int y0, int rows, uint16_t *accum, uint16_t *rgb565)
{
    int16_t lo[SPARKLER_MAX_ROWS], hi[SPARKLER_MAX_ROWS];
    for (int row = 0; row < rows; row++) {
        lo[row] = SPARKLER_SIZE;
        hi[row] = -1;
    }
    const strip_t strip = { s, y0, rows, accum, lo, hi };
    render_glow(&strip);
    render_body(&strip);
    for (int i = 0; i < s->line_count; i++) {
        const sparkler_line_t *l = &s->lines[i];
        if (l->bottom >= y0 && l->top < y0 + rows) {
            render_line(&strip, l);
        }
    }
    render_volume(&strip);
    convert(&strip, rgb565);
}
