// SPDX-License-Identifier: Apache-2.0
/* Writes PPM stills of the info window and checks scrolling and the choice.
 * Usage: info_panel_demo <output directory> */

#include <stdio.h>

#include "info_panel.h"

#define ROWS 16
#define SIZE INFO_PANEL_SIZE

static int failures;

static void check(int ok, const char *what)
{
    printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}

static void shot(const info_panel_t *p, const char *dir, const char *name)
{
    static uint16_t frame[SIZE * SIZE];
    for (int y = 0; y < SIZE; y += ROWS) {
        info_panel_render(p, 0, SIZE, y, y + ROWS > SIZE ? SIZE - y : ROWS, &frame[y * SIZE]);
    }
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.ppm", dir, name);
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        perror(path);
        failures++;
        return;
    }
    fprintf(f, "P6 %d %d 255\n", SIZE, SIZE);
    for (int i = 0; i < SIZE * SIZE; i++) {
        const unsigned c = (uint16_t)(frame[i] >> 8 | frame[i] << 8);
        const int x = i % SIZE - SIZE / 2, y = i / SIZE - SIZE / 2;
        const int in = x * x + y * y < SIZE * SIZE / 4;
        fputc(in ? (int)(c >> 11) * 255 / 31 : 60, f);
        fputc(in ? (int)(c >> 5 & 63) * 255 / 63 : 60, f);
        fputc(in ? (int)(c & 31) * 255 / 31 : 60, f);
    }
    fclose(f);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";
    info_panel_t p = { .battery_pct = 87, .external_power = true, .auto_off = 2 };
    shot(&p, dir, "1_top");
    info_panel_scroll(&p, -50);
    check(p.scroll == 0, "stops at the top");
    p.battery_pct = 35;
    p.external_power = false;
    info_panel_scroll(&p, 180);
    shot(&p, dir, "2_help");
    info_panel_scroll(&p, 180);
    check(!info_panel_tap(&p, 233, 60) && p.auto_off == 2, "tap beside the choices is ignored");
    check(info_panel_tap(&p, 233 + 80, 588 - p.scroll) && p.auto_off == 3, "tap chooses 15 minutes");
    shot(&p, dir, "3_auto_off");
    info_panel_scroll(&p, 5000);
    shot(&p, dir, "4_end");
    info_panel_scroll(&p, -5000);
    p.battery_pct = 9;
    shot(&p, dir, "5_low");
    p.battery_pct = 35;
    shot(&p, dir, "6_medium");
    return failures != 0;
}
