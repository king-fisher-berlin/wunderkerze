// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdint.h>

/** 4-bit alpha rows, two pixels per byte (high nibble first), rows byte-padded. */
typedef struct {
    uint16_t codepoint;
    uint32_t offset;                    /**< Into the font bitmap. */
    uint8_t width, height;
    int8_t x, y;                        /**< From pen position and line top. */
    uint8_t advance;
} info_glyph_t;

typedef struct {
    const info_glyph_t *glyphs;         /**< Sorted by codepoint. */
    uint16_t count;
    const uint8_t *bitmap;
    uint8_t line_height;
} info_font_t;

extern const info_font_t info_font_text, info_font_bold, info_font_title;

#define INFO_QR_SIZE 25
extern const uint32_t info_qr[INFO_QR_SIZE];
