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

/* ASCII (0x20..0x7E): original crisp 1-bit Sans font */
#include "fonts/font_cp1252_Sans_serif.h"
/* Non-ASCII (UTF-8): 12x12 1-bit glyph subset used by translations (generated) */
#include "fonts/font_cjk_subset.h"

#include "rg_i18n_en_us.c"
#include "rg_i18n_zh_cn.c"

const lang_t *gui_lang[LANG_COUNT] = {
    &lang_en_us,
    &lang_zh_cn,
};
const int gui_lang_count = LANG_COUNT;

lang_t *curr_lang = (lang_t *)&lang_en_us;
static int curr_lang_idx = LANG_EN_US;

const char *i18n_tr(txt_id_t id)
{
    if ((unsigned)id >= (unsigned)TXT_COUNT)
        return "";
    const char *s = curr_lang->strings[id];
    return s ? s : en_us_strings[id];
}

void i18n_set_language(int idx)
{
    if (idx < 0 || idx >= LANG_COUNT)
        idx = LANG_EN_US;
    curr_lang_idx = idx;
    curr_lang = (lang_t *)gui_lang[idx];
}

int i18n_get_language(void)
{
    return curr_lang_idx;
}

/* ---------------------------------------------------------------------------
 * Mixed ASCII + UTF-8 glyph engine
 *   - Bytes < 0x80 use the Sans width/bitmap tables exactly as before (zero
 *     overhead for English beyond one branch per character).
 *   - Multi-byte UTF-8 sequences are decoded and looked up by binary search in
 *     the sorted cjk_codepoints[] subset (<= ~10 compares per glyph).
 * ------------------------------------------------------------------------- */

static const uint8_t *const sans_font = (const uint8_t *)font_cp1252_Sans_serif;

/* Decode one UTF-8 code point and advance *pp. Malformed input yields '?'. */
static inline uint32_t utf8_next(const uint8_t **pp)
{
    const uint8_t *p = *pp;
    uint32_t c = *p++;
    if (c < 0x80u) {
        *pp = p;
        return c;
    }
    int extra;
    if ((c & 0xE0u) == 0xC0u)      { c &= 0x1Fu; extra = 1; }
    else if ((c & 0xF0u) == 0xE0u) { c &= 0x0Fu; extra = 2; }
    else if ((c & 0xF8u) == 0xF0u) { c &= 0x07u; extra = 3; }
    else { *pp = p; return '?'; }
    while (extra--) {
        if ((*p & 0xC0u) != 0x80u) { *pp = p; return '?'; }
        c = (c << 6) | (*p++ & 0x3Fu);
    }
    *pp = p;
    return c;
}

/* Returns glyph index in cjk_codepoints[], or -1 if not present */
static int cjk_find(uint32_t cp)
{
    if (cp > 0xFFFFu || CJK_GLYPH_COUNT == 0)
        return -1;
    int lo = 0, hi = (int)CJK_GLYPH_COUNT - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        uint16_t v = cjk_codepoints[mid];
        if (v == cp) return mid;
        if (v < cp) lo = mid + 1;
        else        hi = mid - 1;
    }
    return -1;
}

static inline int glyph_width(uint32_t cp)
{
    if (cp < 0x80u)
        return sans_font[cp];
    return CJK_GLYPH_ADV; /* found or missing-glyph box */
}

static void draw_sans_glyph(uint16_t *fb, int x, int y, uint8_t c, uint16_t color)
{
    int cw = sans_font[c];
    if (cw <= 0) return;
    int d_pos = (int)sans_font[c * 2 + 0x100] + ((int)sans_font[c * 2 + 0x101] << 8);
    int line_bytes = (cw + 7) >> 3;
    const uint8_t *glyph = &sans_font[0x300 + d_pos];
    for (int gy = 0; gy < 12; gy++) {
        int dy = y + gy;
        if (dy >= GW_LCD_HEIGHT) break;
        const uint8_t *gline = glyph + gy * line_bytes;
        /* Byte-safe read (strict -mno-unaligned-access safe on Cortex-M7) */
        uint32_t bits = gline[0];
        if (line_bytes > 1) bits |= ((uint32_t)gline[1] << 8);
        if (line_bytes > 2) bits |= ((uint32_t)gline[2] << 16);
        uint16_t *row = &fb[dy * GW_LCD_WIDTH + x];
        for (int gx = 0; gx < cw; gx++) {
            if (bits & (1U << gx))
                row[gx] = color;
        }
    }
}

static void draw_cjk_glyph(uint16_t *fb, int x, int y, uint32_t cp, uint16_t color)
{
    int gi = cjk_find(cp);
    if (gi < 0) {
        /* Missing glyph: hollow box so untranslated characters are obvious */
        for (int gy = 2; gy <= 10 && (y + gy) < GW_LCD_HEIGHT; gy++) {
            uint16_t *row = &fb[(y + gy) * GW_LCD_WIDTH + x];
            if (gy == 2 || gy == 10) {
                for (int gx = 1; gx <= 9; gx++) row[gx] = color;
            } else {
                row[1] = color;
                row[9] = color;
            }
        }
        return;
    }
    const uint8_t *bm = cjk_bitmaps[gi];
    for (int gy = 0; gy < CJK_GLYPH_H; gy++) {
        int dy = y + gy;
        if (dy >= GW_LCD_HEIGHT) break;
        uint16_t *row = &fb[dy * GW_LCD_WIDTH + x];
        int bit = gy * CJK_GLYPH_W;
        for (int gx = 0; gx < CJK_GLYPH_W; gx++, bit++) {
            if (bm[bit >> 3] & (1u << (bit & 7)))
                row[gx] = color;
        }
    }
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
    int ret = 0;
    const uint8_t *p = (const uint8_t *)text;
    while (*p) {
        if (*p < 0x80u) {
            ret += sans_font[*p++];
        } else {
            ret += glyph_width(utf8_next(&p));
        }
    }
    return ret;
}

int i18n_get_text_lines(const char *text, const int fix_width, const lang_t *lang)
{
    (void)lang;
    if (text == NULL || text[0] == 0)
        return 0;
    int w = 0;
    int lines = 1;
    const uint8_t *p = (const uint8_t *)text;
    while (*p) {
        uint32_t c = utf8_next(&p);
        if (c == '\r') {
            lines++;
        } else if (c == '\n') {
            w = 0;
            lines++;
        } else {
            int cw = glyph_width(c);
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
    const uint8_t *p = (const uint8_t *)text;
    while (*p) {
        uint32_t c = utf8_next(&p);
        int cw = glyph_width(c);
        if ((x_offset + cw) > limit_w)
            break;
        if (c < 0x80u)
            draw_sans_glyph(fb, x_pos + x_offset, y_pos, (uint8_t)c, color);
        else
            draw_cjk_glyph(fb, x_pos + x_offset, y_pos, c, color);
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

    char buffer[161];
    int height = 0;

    for (int pos = 0; pos < text_len;) {
        if ((height + 12) > max_height)
            break;
        int n = 0;
        int w = 0;
        while (pos + n < text_len) {
            const uint8_t *cp = (const uint8_t *)&text[pos + n];
            if (*cp == '\n') break;
            const uint8_t *next = cp;
            uint32_t c = utf8_next(&next);
            int clen = (int)(next - cp);
            int cw = glyph_width(c);
            if ((width - w) < cw || n + clen > 160) break;
            memcpy(&buffer[n], cp, (size_t)clen);
            n += clen;
            w += cw;
        }
        if (n == 0 && pos < text_len && text[pos] != '\n') {
            /* Force progress with one whole (possibly multi-byte) character */
            const uint8_t *cp = (const uint8_t *)&text[pos];
            const uint8_t *next = cp;
            (void)utf8_next(&next);
            n = (int)(next - cp);
            memcpy(buffer, cp, (size_t)n);
        }
        buffer[n] = '\0';
        height += i18n_draw_text_line(x_pos, y_pos + height, width, buffer, color, color_bg, transparent, lang);
        pos += n;
        if (pos < text_len && text[pos] == '\n')
            pos++;
    }
    return height;
}
