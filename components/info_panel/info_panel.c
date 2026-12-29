// SPDX-License-Identifier: Apache-2.0

#include "info_panel.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "info_assets.h"

#define RGB(r, g, b) ((uint16_t)(((r) >> 3) << 11 | ((g) >> 2) << 5 | (b) >> 3))
#define BLACK RGB(0, 0, 0)
#define WHITE RGB(255, 255, 255)
#define GREY RGB(170, 170, 175)
#define DARK RGB(48, 48, 54)
#define AMBER RGB(255, 176, 64)
#define LINK RGB(120, 180, 255)
#define GREEN RGB(60, 210, 90)
#define YELLOW RGB(255, 210, 40)
#define RED RGB(255, 70, 60)

#define CENTER (INFO_PANEL_SIZE / 2)
#define BATTERY_LOW 20                  /* Red below, yellow up to BATTERY_GOOD. */
#define BATTERY_GOOD 50

/* Vertical layout in content pixels. */
#define Y_BATTERY 34
#define Y_TITLE 68
#define Y_CREDIT 124
#define Y_LINK 160
#define Y_HELP 232
#define HELP_STEP 34
#define Y_AUTO_OFF 526
#define Y_CHIPS (Y_AUTO_OFF + 38)
#define Y_NOTE (Y_CHIPS + 60)
#define Y_QR 692
#define QR_SCALE 6
#define CONTENT_HEIGHT (Y_QR + (INFO_QR_SIZE + 8) * QR_SCALE + 80)

#define CHIP_WIDTH 72
#define CHIP_HEIGHT 48
#define CHIP_GAP 8
#define CHIPS_LEFT (CENTER - (INFO_AUTO_OFF_CHOICES * (CHIP_WIDTH + CHIP_GAP) - CHIP_GAP) / 2)

const uint8_t INFO_AUTO_OFF_MINUTES[INFO_AUTO_OFF_CHOICES] = { 0, 1, 5, 15, 30 };

typedef enum { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT } align_t;

/* Pixels in native byte order while drawing; coordinates are content pixels. */
typedef struct {
    uint16_t *px;
    int x0, y0, width, rows;
} canvas_t;

static bool visible(const canvas_t *c, int y, int height)
{
    return y < c->y0 + c->rows && y + height > c->y0;
}

static inline void blend(const canvas_t *c, int x, int y, uint16_t color, int alpha)
{
    x -= c->x0;
    y -= c->y0;
    if (x < 0 || x >= c->width || y < 0 || y >= c->rows || alpha == 0) {
        return;
    }
    uint16_t *px = &c->px[y * c->width + x];
    if (alpha >= 15) {
        *px = color;
        return;
    }
    const int r = *px >> 11, g = *px >> 5 & 63, b = *px & 31;
    *px = (uint16_t)((r + ((color >> 11) - r) * alpha / 15) << 11 | (g + ((color >> 5 & 63) - g) * alpha / 15) << 5
                     | (b + ((color & 31) - b) * alpha / 15));
}

static void fill(const canvas_t *c, int x, int y, int w, int h, int radius, uint16_t color)
{
    for (int row = y > c->y0 ? y : c->y0; row < y + h && row < c->y0 + c->rows; row++) {
        const int edge = row - y < y + h - 1 - row ? row - y : y + h - 1 - row;
        int inset = 0;
        if (edge < radius) {
            const int d = radius - edge;
            while ((radius - inset) * (radius - inset) + d * d > radius * radius + radius && inset < radius) {
                inset++;
            }
        }
        for (int col = x + inset; col < x + w - inset; col++) {
            blend(c, col, row, color, 15);
        }
    }
}

static uint32_t next_codepoint(const char **p)
{
    const uint8_t *s = (const uint8_t *)*p;
    uint32_t cp = s[0];
    int extra = cp >= 0xE0 ? 2 : cp >= 0xC0 ? 1 : 0;
    if (cp == 0) {
        return 0;
    }
    cp &= extra == 2 ? 0x0F : extra == 1 ? 0x1F : 0x7F;
    s++;
    for (; extra > 0 && (*s & 0xC0) == 0x80; extra--) {
        cp = cp << 6 | (*s++ & 0x3F);
    }
    *p = (const char *)s;
    return cp;
}

static const info_glyph_t *find_glyph(const info_font_t *font, uint32_t cp)
{
    int lo = 0, hi = font->count - 1;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        if (font->glyphs[mid].codepoint == cp) {
            return &font->glyphs[mid];
        }
        if (font->glyphs[mid].codepoint < cp) {
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return cp == '?' ? NULL : find_glyph(font, '?');
}

static int text_width(const info_font_t *font, const char *s)
{
    int width = 0;
    for (uint32_t cp; (cp = next_codepoint(&s)) != 0;) {
        width += find_glyph(font, cp)->advance;
    }
    return width;
}

static void text(const canvas_t *c, const info_font_t *font, int x, int y, align_t align, uint16_t color,
                 const char *s)
{
    if (!visible(c, y, font->line_height)) {
        return;
    }
    if (align != ALIGN_LEFT) {
        const int width = text_width(font, s);
        x -= align == ALIGN_CENTER ? width / 2 : width;
    }
    for (uint32_t cp; (cp = next_codepoint(&s)) != 0;) {
        const info_glyph_t *g = find_glyph(font, cp);
        const uint8_t *bits = &font->bitmap[g->offset];
        const int pitch = (g->width + 1) / 2;
        for (int row = 0; row < g->height; row++) {
            for (int col = 0; col < g->width; col++) {
                const uint8_t pair = bits[row * pitch + col / 2];
                blend(c, x + g->x + col, y + g->y + row, color, col % 2 ? pair & 15 : pair >> 4);
            }
        }
        x += g->advance;
    }
}

static void draw_battery(const canvas_t *c, const info_panel_t *p)
{
    if (!visible(c, Y_BATTERY, 30)) {
        return;
    }
    char label[16] = "kein Akku";
    if (p->battery_pct >= 0) {
        snprintf(label, sizeof(label), "%d %%", p->battery_pct);
    }
    const uint16_t color = p->battery_pct < BATTERY_LOW ? RED : p->battery_pct <= BATTERY_GOOD ? YELLOW : GREEN;
    enum { W = 46, H = 22, GAP = 10 };
    const int bolt = p->external_power ? text_width(&info_font_text, "⚡") + 4 : 0;
    const int width = text_width(&info_font_bold, label) + bolt + W + 4 + GAP;
    int x = CENTER - width / 2;
    fill(c, x, Y_BATTERY + 2, W, H, 5, GREY);
    fill(c, x + 2, Y_BATTERY + 4, W - 4, H - 4, 3, BLACK);
    fill(c, x + W, Y_BATTERY + 9, 4, 8, 1, GREY);
    if (p->battery_pct > 0) {
        const int level = (W - 8) * p->battery_pct / 100;
        fill(c, x + 4, Y_BATTERY + 6, level > 2 ? level : 2, H - 8, 1, color);
    }
    x += W + 4 + GAP;
    text(c, &info_font_bold, x, Y_BATTERY, ALIGN_LEFT, p->battery_pct < 0 ? GREY : color, label);
    if (p->external_power) {
        text(c, &info_font_text, x + text_width(&info_font_bold, label) + 4, Y_BATTERY, ALIGN_LEFT, YELLOW, "⚡");
    }
}

static void draw_help(const canvas_t *c)
{
    static const char *const HELP[][2] = {
        { "Tippen", "an, Pause, weiter" },
        { "Doppeltippen", "Neustart" },
        { "Wischen ↑ ↓", "Lautstärke" },
        { "Wischen ← →", "Zoom" },
        { "BOOT (unten)", "Ton aus/an" },
        { "PWR (oben)", "dieses Fenster" },
        { "PWR 6 s halten", "ausschalten" },
    };
    text(c, &info_font_bold, CENTER, Y_HELP, ALIGN_CENTER, AMBER, "Bedienung");
    for (size_t i = 0; i < sizeof(HELP) / sizeof(HELP[0]); i++) {
        const int y = Y_HELP + HELP_STEP * (int)(i + 1);
        text(c, &info_font_text, CENTER - 14, y, ALIGN_RIGHT, WHITE, HELP[i][0]);
        text(c, &info_font_text, CENTER + 6, y, ALIGN_LEFT, GREY, HELP[i][1]);
    }
}

static void draw_auto_off(const canvas_t *c, const info_panel_t *p)
{
    text(c, &info_font_bold, CENTER, Y_AUTO_OFF, ALIGN_CENTER, AMBER, "Automatisch ausschalten");
    if (visible(c, Y_CHIPS, CHIP_HEIGHT)) {
        for (int i = 0; i < INFO_AUTO_OFF_CHOICES; i++) {
            const int x = CHIPS_LEFT + i * (CHIP_WIDTH + CHIP_GAP);
            const bool chosen = i == p->auto_off;
            char label[8] = "nie";
            if (INFO_AUTO_OFF_MINUTES[i] != 0) {
                snprintf(label, sizeof(label), "%d", INFO_AUTO_OFF_MINUTES[i]);
            }
            fill(c, x, Y_CHIPS, CHIP_WIDTH, CHIP_HEIGHT, 14, chosen ? AMBER : DARK);
            text(c, chosen ? &info_font_bold : &info_font_text, x + CHIP_WIDTH / 2, Y_CHIPS + 11, ALIGN_CENTER,
                 chosen ? BLACK : WHITE, label);
        }
    }
    text(c, &info_font_text, CENTER, Y_NOTE, ALIGN_CENTER, GREY, "Minuten ohne Benutzung,");
    text(c, &info_font_text, CENTER, Y_NOTE + 28, ALIGN_CENTER, GREY, "nur im Akkubetrieb");
}

static void draw_qr(const canvas_t *c)
{
    const int side = (INFO_QR_SIZE + 8) * QR_SCALE;     /* With the 4 module quiet zone. */
    const int left = CENTER - side / 2;
    if (!visible(c, Y_QR, side)) {
        return;
    }
    fill(c, left, Y_QR, side, side, 10, WHITE);
    for (int row = 0; row < INFO_QR_SIZE; row++) {
        for (int col = 0; col < INFO_QR_SIZE; col++) {
            if (info_qr[row] >> (INFO_QR_SIZE - 1 - col) & 1) {
                fill(c, left + (col + 4) * QR_SCALE, Y_QR + (row + 4) * QR_SCALE, QR_SCALE, QR_SCALE, 0, BLACK);
            }
        }
    }
}

void info_panel_scroll(info_panel_t *p, int pixels)
{
    const int max = CONTENT_HEIGHT - INFO_PANEL_SIZE;
    const int scroll = p->scroll + pixels;
    p->scroll = scroll < 0 ? 0 : scroll > max ? max : scroll;
}

bool info_panel_tap(info_panel_t *p, int x, int y)
{
    y += p->scroll;
    const int slot = x - CHIPS_LEFT + CHIP_GAP / 2;
    const int choice = slot / (CHIP_WIDTH + CHIP_GAP);
    if (y < Y_CHIPS - 8 || y >= Y_CHIPS + CHIP_HEIGHT + 8 || slot < 0 || choice >= INFO_AUTO_OFF_CHOICES) {
        return false;
    }
    p->auto_off = choice;
    return true;
}

void info_panel_render(const info_panel_t *p, int x0, int width, int y0, int rows, uint16_t *rgb565)
{
    const canvas_t c = { rgb565, x0, y0 + p->scroll, width, rows };
    memset(rgb565, 0, (size_t)(width * rows) * sizeof(*rgb565));
    draw_battery(&c, p);
    text(&c, &info_font_title, CENTER, Y_TITLE, ALIGN_CENTER, WHITE, "Wunderkerze");
    text(&c, &info_font_text, CENTER, Y_CREDIT, ALIGN_CENTER, GREY, "Vibe-coded by Michael Bartos, 2026");
    text(&c, &info_font_text, CENTER, Y_LINK, ALIGN_CENTER, LINK, "github.com/king-fisher-berlin");
    text(&c, &info_font_text, CENTER, Y_LINK + 27, ALIGN_CENTER, LINK, "/wunderkerze");
    draw_help(&c);
    draw_auto_off(&c, p);
    draw_qr(&c);
    for (int i = 0; i < width * rows; i++) {
        rgb565[i] = (uint16_t)(rgb565[i] >> 8 | rgb565[i] << 8);
    }
}
