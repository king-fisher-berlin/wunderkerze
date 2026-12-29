// SPDX-License-Identifier: Apache-2.0
/* Checks the burn-down on the host and writes PPM stills and a WAV file.
 * Usage: sparkler_demo <output directory> */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sparkler.h"
#include "sparkler_priv.h"
#include "sparkler_sound.h"

#define ROWS 16
#define DT (1.0f / 45.0f)

static sparkler_t s;
static uint16_t accum[SPARKLER_SIZE * ROWS * 4];
static uint16_t frame[SPARKLER_SIZE * SPARKLER_SIZE];
static int failures;

static void check(int ok, const char *what)
{
    printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}

/* Device pitched up by tilt degrees, then turned in the screen plane by roll. */
static void step(float dt, float tilt, float roll)
{
    const float a = tilt * 0.01745329f, b = roll * 0.01745329f;
    const float r[3] = { 1, 0, 0 }, t[3] = { 0, cosf(a), sinf(a) }, o[3] = { 0, -sinf(a), cosf(a) };
    float right[3], top[3];
    for (int i = 0; i < 3; i++) {
        right[i] = r[i] * cosf(b) + t[i] * sinf(b);
        top[i] = t[i] * cosf(b) - r[i] * sinf(b);
    }
    sparkler_update(&s, dt, right, top, o);
}

static void shot(const char *dir, const char *name)
{
    char path[512];
    for (int y = 0; y < SPARKLER_SIZE; y += ROWS) {
        const int rows = y + ROWS > SPARKLER_SIZE ? SPARKLER_SIZE - y : ROWS;
        static uint16_t strip[SPARKLER_SIZE * ROWS];
        int x0, width;
        sparkler_window(&s, y, rows, &x0, &width);
        sparkler_render(&s, y, rows, accum, strip);
        for (int row = 0; row < rows; row++) {
            memcpy(&frame[(y + row) * SPARKLER_SIZE + x0], &strip[row * width], (size_t)width * 2);
        }
    }
    snprintf(path, sizeof(path), "%s/%s.ppm", dir, name);
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        perror(path);
        exit(1);
    }
    fprintf(f, "P6 %d %d 255\n", SPARKLER_SIZE, SPARKLER_SIZE);
    for (int i = 0; i < SPARKLER_SIZE * SPARKLER_SIZE; i++) {
        const unsigned c = (uint16_t)((frame[i] >> 8) | (frame[i] << 8));
        const int x = i % SPARKLER_SIZE - 233, y = i / SPARKLER_SIZE - 233;
        const int visible = x * x + y * y < 233 * 233;
        fputc(visible ? (int)(c >> 11) * 255 / 31 : 60, f);
        fputc(visible ? (int)((c >> 5) & 63) * 255 / 63 : 60, f);
        fputc(visible ? (int)(c & 31) * 255 / 31 : 60, f);
    }
    fclose(f);
}

static void run(float seconds, float tilt, float roll)
{
    for (float t = 0; t < seconds; t += DT) {
        step(DT, tilt, roll);
    }
}

static void write_wav(const char *dir)
{
    enum { SECONDS = 6, COUNT = SECONDS * SPARKLER_SOUND_RATE };
    static int16_t pcm[COUNT];
    static sparkler_sound_t sound;
    sparkler_sound_init(&sound, 7);
    for (int n = 0; n < COUNT; n += 256) {
        const float t = (float)n / SPARKLER_SOUND_RATE;
        const float level = t < 1 ? t : t > 4.5f ? fmaxf(0, 5.5f - t) : 1;
        sparkler_sound_render(&sound, level, &pcm[n], COUNT - n < 256 ? COUNT - n : 256);
    }
    int peak = 0;
    double sum = 0;
    for (int n = 0; n < COUNT; n++) {
        peak = abs(pcm[n]) > peak ? abs(pcm[n]) : peak;
        sum += (double)pcm[n] * pcm[n];
    }
    printf("sound: peak %d, rms %.0f\n", peak, sqrt(sum / COUNT));
    check(peak > 8000 && peak < 32001, "sound level");
    check(pcm[COUNT - 1] == 0 || abs(pcm[COUNT - 1]) < 40, "sound ends quietly");
    char path[512];
    snprintf(path, sizeof(path), "%s/crackle.wav", dir);
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        return;
    }
    const uint32_t bytes = sizeof(pcm), riff = 36 + bytes, fmt = 16, rate = SPARKLER_SOUND_RATE, bps = rate * 2;
    const uint16_t kind[2] = { 1, 1 }, align[2] = { 2, 16 };
    fwrite("RIFF", 1, 4, f), fwrite(&riff, 4, 1, f), fwrite("WAVEfmt ", 1, 8, f), fwrite(&fmt, 4, 1, f);
    fwrite(kind, 2, 2, f), fwrite(&rate, 4, 1, f), fwrite(&bps, 4, 1, f), fwrite(align, 2, 2, f);
    fwrite("data", 1, 4, f), fwrite(&bytes, 4, 1, f), fwrite(pcm, 1, bytes, f);
    fclose(f);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";
    sparkler_init(&s, 1234);
    step(DT, 2, 0);
    shot(dir, "01_fresh_flat");
    check(fabsf(s.view.out[2] - 1.0f) < 1e-4f, "small tilt is levelled");
    step(DT, 40, 0);
    shot(dir, "02_fresh_40");
    step(DT, 90, 0);
    shot(dir, "03_fresh_90");
    check(s.view.head_y < 233 && fabsf(s.view.head_x - 233) < 0.1f, "tip points up when upright");

    sparkler_tap(&s);
    run(1.0f, 0, 0);
    shot(dir, "04_igniting_flat");
    run(4.0f, 0, 0);
    shot(dir, "05_burning_flat");
    sparkler_tap(&s);
    const float held = s.phase_time;
    run(2.0f, 60, 0);
    check(s.paused && s.phase_time == held && sparkler_intensity(&s) == 0, "tap pauses silently");
    sparkler_show_volume(&s, 0.7f, false, 1);
    shot(dir, "12_paused_volume");
    sparkler_show_volume(&s, 0.7f, true, 1);
    shot(dir, "13_paused_muted");
    sparkler_show_volume(&s, 0, false, 0);
    sparkler_tap(&s);
    step(0, 60, 0);
    check(!s.paused && s.phase_time == held && sparkler_intensity(&s) > 0, "next tap resumes at the same point");
    const float before = s.view.head_y;
    sparkler_zoom_by(&s, 2.0f);
    step(0, 90, 0);
    const float zoomed = s.view.head_y;
    shot(dir, "14_zoom_in_90");
    sparkler_zoom_by(&s, 100.0f);
    check(s.zoom == SPARKLER_ZOOM_MAX, "zoom in is limited");
    step(0, 45, 0);
    shot(dir, "15_zoom_max_45");
    step(0, 0, 0);
    shot(dir, "16_zoom_max_flat");
    sparkler_zoom_by(&s, 0.0001f);
    check(s.zoom == SPARKLER_ZOOM_MIN, "zoom out is limited");
    step(0, 90, 0);
    shot(dir, "17_zoom_min_90");
    check(zoomed > 0 && zoomed < 233 && before > 0, "burning point stays visible when zoomed");
    sparkler_restart(&s);
    check(s.phase == SPARKLER_IGNITING && s.head_z == COAT_TOP && s.zoom == 1.0f, "restart resets the zoom");
    run(5.0f, 0, 0);
    run(3.0f, 45, 0);
    shot(dir, "06_burning_45");
    run(5.0f, 90, 0);
    shot(dir, "07_burning_90");
    run(2.0f, 90, 35);
    shot(dir, "08_burning_90_rolled");
    run(4.0f, 135, 0);
    shot(dir, "09_burning_135");

    float t = 0;
    int peak = 0;
    for (; s.phase == SPARKLER_BURNING && t < 60; t += DT) {
        step(DT, 90, 0);
        peak = s.spark_count > peak ? s.spark_count : peak;
    }
    printf("max sparks %d of %d\n", peak, SPARKLER_MAX_SPARKS);
    check(peak < SPARKLER_MAX_SPARKS, "spark pool large enough");
    run(0.8f, 90, 0);
    shot(dir, "10_cooling_90");
    run(5.0f, 90, 0);
    shot(dir, "11_spent_90");
    check(s.phase == SPARKLER_SPENT && s.spark_count == 0 && sparkler_intensity(&s) == 0, "burnt out");
    sparkler_zoom_by(&s, 1.5f);
    sparkler_tap(&s);
    check(s.phase == SPARKLER_IGNITING && s.head_z == COAT_TOP && s.zoom == 1.0f, "tap restarts a spent sparkler");
    for (t = 0; s.phase != SPARKLER_SPENT && t < 60; t += DT) {
        step(DT, 0, 0);
    }
    printf("tap to burnt out: %.1f s\n", t);
    check(t > 29 && t < 33, "burns for about 30 s");
    write_wav(dir);
    return failures != 0;
}
