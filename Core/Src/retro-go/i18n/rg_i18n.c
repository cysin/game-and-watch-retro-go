#pragma GCC diagnostic ignored "-Wdiscarded-qualifiers"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "rg_i18n.h"
#include "rg_i18n_lang.h"
#include "gw_lcd.h"
#include "main.h"
#include "odroid_system.h"
#include "odroid_overlay.h"

#define FONT_DATA

#include "fonts/font_cp1252_Sans_serif.h"
#include "fonts/font_cp1252_Sans_serif_Bold.h"

const char *gui_fonts[FONT_COUNT] = {
    font_cp1252_Sans_serif,
    font_cp1252_Sans_serif_Bold,
};

#include "rg_i18n_en_us.c"

uint8_t curr_font = 0;
const int gui_font_count = FONT_COUNT;

const lang_t *gui_lang[1] = {
    &lang_en_us,
};

lang_t *curr_lang = (lang_t *)&lang_en_us;
const int gui_lang_count = 1;

static inline const uint8_t *active_font_ptr(void)
{
    uint8_t idx = (curr_font < FONT_COUNT) ? curr_font : 0;
    return (const uint8_t *)gui_fonts[idx];
}

int i18n_get_text_height(void)
{
    return 12;
}

int i18n_get_text_width(const char *text, const lang_t *lang)
{
    (void)lang;
    if (text == NULL || text[0] == 0)
        return 0;
    const uint8_t *font = active_font_ptr();
    int ret = 0;
    for (const uint8_t *p = (const uint8_t *)text; *p; p++)
        ret += font[*p];
    return ret;
}

int i18n_get_text_lines(const char *text, const int fix_width, const lang_t *lang)
{
    (void)lang;
    if (text == NULL || text[0] == 0)
        return 0;
    const uint8_t *font = active_font_ptr();
    int w = 0;
    int lines = 1;
    for (const uint8_t *p = (const uint8_t *)text; *p; p++) {
        uint8_t c = *p;
        if (c == '\r') {
            lines++;
        } else if (c == '\n') {
            w = 0;
            lines++;
        } else {
            int cw = font[c];
            if ((fix_width - w) < cw) {
                w = 0;
                lines++;
            }
            w += cw;
        }
    }
    return lines;
}

int i18n_draw_text_line(uint16_t x_pos, uint16_t y_pos, uint16_t width, const char *text,
                        uint16_t color, uint16_t color_bg, char transparent, const lang_t *lang)
{
    (void)lang;
    if (text == NULL || text[0] == 0 || width == 0)
        return 0;
    if (x_pos >= GW_LCD_WIDTH || y_pos >= GW_LCD_HEIGHT)
        return 0;

    const int font_height = 12;
    if (x_pos + width > GW_LCD_WIDTH)
        width = GW_LCD_WIDTH - x_pos;

    uint16_t *fb = lcd_get_active_buffer();
    const uint8_t *font = active_font_ptr();

    /* Direct-to-LTDC background fill (zero DTCM scratch buffer) */
    if (!transparent) {
        int max_y = (y_pos + font_height <= GW_LCD_HEIGHT) ? font_height : (GW_LCD_HEIGHT - y_pos);
        for (int y = 0; y < max_y; y++) {
            uint16_t *row = &fb[(y_pos + y) * GW_LCD_WIDTH + x_pos];
            for (int x = 0; x < width; x++)
                row[x] = color_bg;
        }
    }

    int total_w = i18n_get_text_width(text, NULL);
    bool truncated = (total_w > width);
    int limit_w = truncated ? (width > 7 ? width - 7 : 0) : width;

    int x_offset = 0;
    for (const uint8_t *p = (const uint8_t *)text; *p; p++) {
        uint8_t c1 = *p;
        int cw = font[c1];
        if ((x_offset + cw) > limit_w)
            break;
        if (cw > 0) {
            int d_pos = (int)font[c1 * 2 + 0x100] + ((int)font[c1 * 2 + 0x101] << 8);
            int line_bytes = (cw + 7) >> 3;
            const uint8_t *glyph = &font[0x300 + d_pos];
            for (int y = 0; y < font_height; y++) {
                int dy = y_pos + y;
                if (dy >= GW_LCD_HEIGHT) break;
                const uint8_t *gline = glyph + y * line_bytes;
                /* Byte-safe read (strict -mno-unaligned-access safe on Cortex-M7) */
                uint32_t bits = gline[0];
                if (line_bytes > 1) bits |= ((uint32_t)gline[1] << 8);
                if (line_bytes > 2) bits |= ((uint32_t)gline[2] << 16);
                uint16_t *row = &fb[dy * GW_LCD_WIDTH + x_pos + x_offset];
                for (int x = 0; x < cw; x++) {
                    if (bits & (1U << x))
                        row[x] = color;
                }
            }
        }
        x_offset += cw;
    }

    if (truncated && width >= 6 && (y_pos + font_height - 3) < GW_LCD_HEIGHT) {
        uint16_t dot_c = get_darken_pixel(color, 80);
        uint16_t *row = &fb[(y_pos + font_height - 3) * GW_LCD_WIDTH + x_pos];
        row[width - 1] = dot_c;
        row[width - 3] = dot_c;
        row[width - 5] = dot_c;
    }

    return font_height;
}

int i18n_draw_text(uint16_t x_pos, uint16_t y_pos, uint16_t width, uint16_t max_height,
                   const char *text, uint16_t color, uint16_t color_bg, char transparent, const lang_t *lang)
{
    if (text == NULL || text[0] == 0)
        text = " ";
    if (x_pos >= GW_LCD_WIDTH)
        return 0;

    int text_len = (int)strlen(text);
    if (width < 1)
        width = (uint16_t)i18n_get_text_width(text, lang);
    if (width > (GW_LCD_WIDTH - x_pos))
        width = GW_LCD_WIDTH - x_pos;

    const uint8_t *font = active_font_ptr();
    char buffer[161];
    int height = 0;

    for (int pos = 0; pos < text_len;) {
        if ((height + 12) > max_height)
            break;
        int n = 0;
        int w = 0;
        while (pos + n < text_len && n < 160) {
            uint8_t c = (uint8_t)text[pos + n];
            if (c == '\n') break;
            int cw = font[c];
            if ((width - w) < cw) break;
            buffer[n++] = (char)c;
            w += cw;
        }
        if (n == 0 && pos < text_len && text[pos] != '\n') {
            buffer[n++] = text[pos];
        }
        buffer[n] = '\0';
        height += i18n_draw_text_line(x_pos, y_pos + height, width, buffer, color, color_bg, transparent, lang);
        pos += n;
        if (pos < text_len && text[pos] == '\n')
            pos++;
    }
    return height;
}
