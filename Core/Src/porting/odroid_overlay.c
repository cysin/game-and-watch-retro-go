#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "gw_buttons.h"
#include "bitmaps/font_basic.h"
#include "gw_lcd.h"
#include "gw_multisync.h"
#include "common.h"
#include "odroid_system.h"
#include "odroid_overlay.h"
#include "rg_ui_njemu.h"
#include "main.h"
#include "rom_manager.h"
#include "bitmaps.h"
#include "gui.h"
#include "rg_rtc.h"
#include "rg_i18n.h"

static short font_size = 8;

#define MAX_OPTIONS_COUNT 24

void odroid_overlay_init()
{
    odroid_overlay_set_font_size(odroid_settings_FontSize_get());
}

void odroid_overlay_set_font_size(int size)
{
    font_size = MAX(8, MIN(32, size));
    odroid_settings_FontSize_set(font_size);
}

int odroid_overlay_get_font_size()
{
    return font_size;
}

int odroid_overlay_get_font_width()
{
    return 8;
}

void odroid_overlay_draw_logo(uint16_t x_pos, uint16_t y_pos, const retro_logo_image *logo, uint16_t color)
{
    uint16_t *dst_img = lcd_get_active_buffer();
    int w = (logo->width + 7) / 8;
    for (int i = 0; i < w; i++)
        for (int y = 0; y < logo->height; y++)
        {
            const char glyph = logo->logo[y * w + i];
            //for (int x = 0; x < 8; x++)
            if (glyph & 0x80)
                dst_img[(y + y_pos) * 320 + i * 8 + 0 + x_pos] = color;
            if (glyph & 0x40)
                dst_img[(y + y_pos) * 320 + i * 8 + 1 + x_pos] = color;
            if (glyph & 0x20)
                dst_img[(y + y_pos) * 320 + i * 8 + 2 + x_pos] = color;
            if (glyph & 0x10)
                dst_img[(y + y_pos) * 320 + i * 8 + 3 + x_pos] = color;
            if (glyph & 0x08)
                dst_img[(y + y_pos) * 320 + i * 8 + 4 + x_pos] = color;
            if (glyph & 0x04)
                dst_img[(y + y_pos) * 320 + i * 8 + 5 + x_pos] = color;
            if (glyph & 0x02)
                dst_img[(y + y_pos) * 320 + i * 8 + 6 + x_pos] = color;
            if (glyph & 0x01)
                dst_img[(y + y_pos) * 320 + i * 8 + 7 + x_pos] = color;
        }
};

int odroid_overlay_draw_text_line(uint16_t x_pos, uint16_t y_pos, uint16_t width, const char *text, uint16_t color, uint16_t color_bg)
{
    const int font_height = 8;
    const int font_width = 8;
    if (x_pos >= GW_LCD_WIDTH || y_pos >= GW_LCD_HEIGHT || width == 0)
        return font_height;
    if (x_pos + width > GW_LCD_WIDTH)
        width = GW_LCD_WIDTH - x_pos;

    uint16_t *fb = lcd_get_active_buffer();
    int text_len = text ? (int)strlen(text) : 0;
    int chars = width / font_width;

    for (int i = 0; i < chars; i++)
    {
        uint8_t ch = (i < text_len) ? (uint8_t)text[i] : (uint8_t)' ';
        const char *glyph = font8x8_basic[(ch < 128) ? ch : ' '];
        int gx = x_pos + i * font_width;
        for (int y = 0; y < font_height; y++)
        {
            int dy = y_pos + y;
            if (dy >= GW_LCD_HEIGHT) break;
            uint16_t *row = &fb[dy * GW_LCD_WIDTH + gx];
            uint8_t bits = (uint8_t)glyph[y];
            for (int x = 0; x < 8; x++)
                row[x] = (bits & (1U << x)) ? color : color_bg;
        }
    }

    int rem = width - chars * font_width;
    if (rem > 0)
    {
        int gx = x_pos + chars * font_width;
        for (int y = 0; y < font_height && (y_pos + y) < GW_LCD_HEIGHT; y++)
        {
            uint16_t *row = &fb[(y_pos + y) * GW_LCD_WIDTH + gx];
            for (int x = 0; x < rem; x++)
                row[x] = color_bg;
        }
    }

    return font_height;
}

int odroid_overlay_draw_text(uint16_t x_pos, uint16_t y_pos, uint16_t width, const char *text, uint16_t color, uint16_t color_bg)
{
    int text_len = 1;
    int height = 0;

    if (text == NULL || text[0] == 0)
        text = " ";

    text_len = strlen(text);

    if (width < 1)
        width = text_len * odroid_overlay_get_font_width();

    if (width > (ODROID_SCREEN_WIDTH - x_pos))
        width = (ODROID_SCREEN_WIDTH - x_pos);

    int line_len = width / odroid_overlay_get_font_width();
    char buffer[ODROID_SCREEN_WIDTH / 8 + 1];

    for (int pos = 0; pos < text_len;)
    {
        sprintf(buffer, "%.*s", line_len, text + pos);
        if (strchr(buffer, '\n'))
            *(strchr(buffer, '\n')) = 0;
        height += odroid_overlay_draw_text_line(x_pos, y_pos + height, width, buffer, color, color_bg);
        pos += strlen(buffer);
        if (*(text + pos) == 0 || *(text + pos) == '\n')
            pos++;
    }

    return height;
}

void odroid_overlay_draw_fill_rect(int x, int y, int width, int height, uint16_t color)
{
    if (width <= 0 || height <= 0)
        return;

    int x0 = (x < 0) ? 0 : x;
    int y0 = (y < 0) ? 0 : y;
    int x1 = x + width;
    int y1 = y + height;
    if (x1 > GW_LCD_WIDTH)  x1 = GW_LCD_WIDTH;
    if (y1 > GW_LCD_HEIGHT) y1 = GW_LCD_HEIGHT;
    if (x0 >= x1 || y0 >= y1)
        return;

    uint16_t *fb = lcd_get_active_buffer();
    for (int dy = y0; dy < y1; dy++)
    {
        uint16_t *row = &fb[dy * GW_LCD_WIDTH + x0];
        for (int dx = 0; dx < (x1 - x0); dx++)
            row[dx] = color;
    }
}

void odroid_overlay_draw_rect(int x, int y, int width, int height, int border, uint16_t color)
{
    if (width <= 0 || height <= 0 || border <= 0)
        return;

    odroid_overlay_draw_fill_rect(x, y, width, border, color);                   // T
    odroid_overlay_draw_fill_rect(x, y + height - border, width, border, color); // B
    odroid_overlay_draw_fill_rect(x, y, border, height, color);                  // L
    odroid_overlay_draw_fill_rect(x + width - border, y, border, height, color); // R
}

static void draw_clock_digit(uint16_t *fb, const uint8_t clock, uint16_t px, uint16_t py, uint16_t color)
{
    static const unsigned char *CLOCK_DIGITS[] = {img_clock_00, img_clock_01, img_clock_02, img_clock_03, img_clock_04, img_clock_05, img_clock_06, img_clock_07, img_clock_08, img_clock_09};
    const unsigned char *img = CLOCK_DIGITS[clock];
    for (uint8_t y = 0; y < 10; y++)
        for (uint8_t x = 0; x < 6; x++)
            if (img[y] & (1 << (7 - x)))
                fb[px + x + GW_LCD_WIDTH * (py + y)] = color;
};

void odroid_overlay_clock(int x_pos, int y_pos)
{
    uint16_t *dst_img = lcd_get_active_buffer();

#ifdef RETRO_LCD_CLOCK_ARTIFACTS
    uint16_t color = get_darken_pixel(curr_colors->main_c, 75);
    draw_clock_digit(dst_img, 8, x_pos + 30, y_pos, color);
    draw_clock_digit(dst_img, 8, x_pos + 22, y_pos, color);
    draw_clock_digit(dst_img, 8, x_pos + 8, y_pos, color);
    draw_clock_digit(dst_img, 8, x_pos, y_pos, color);

    color = (GW_GetCurrentSubSeconds() <= 127) ? curr_colors->sel_c : color;
#else
    uint16_t color = (GW_GetCurrentSubSeconds() <= 127) ? curr_colors->sel_c : curr_colors->main_c;
#endif

    odroid_overlay_draw_fill_rect(x_pos + 17, y_pos + 2, 2, 2, color);
    odroid_overlay_draw_fill_rect(x_pos + 17, y_pos + 6, 2, 2, color);

    int minute = GW_GetCurrentMinute();
    int hour = GW_GetCurrentHour();
    draw_clock_digit(dst_img, minute % 10, x_pos + 30, y_pos, curr_colors->sel_c);
    draw_clock_digit(dst_img, minute / 10, x_pos + 22, y_pos, curr_colors->sel_c);
    draw_clock_digit(dst_img, hour % 10, x_pos + 8, y_pos, curr_colors->sel_c);
    draw_clock_digit(dst_img, hour / 10, x_pos, y_pos, curr_colors->sel_c);
};

static void draw_battery_icon_ex(int x_pos, int y_pos, uint16_t color_border,
                                 uint16_t color_empty, uint16_t color_normal_fill,
                                 odroid_battery_state_t bat)
{
    uint16_t percentage = bat.percentage > 100 ? 100 : bat.percentage;
    odroid_battery_charge_state_t battery_state = bat.state;
    uint16_t color_fill = color_normal_fill;
    uint16_t width_fill = (uint16_t)((14u * percentage + 50u) / 100u);
    if (percentage > 0 && width_fill == 0) width_fill = 1;
    if (width_fill > 14) width_fill = 14;
    const uint16_t width_empty = 16;

    static const unsigned char IMG_C_OUT[10] = {
        0x0e, 0x1e, 0x3c, 0x7f, 0xff, 0xff, 0xfe, 0x3c, 0x78, 0x70,
    };
    static const unsigned char IMG_C[10] = {
        0x00, 0x04, 0x08, 0x18, 0x3e, 0x7c, 0x18, 0x10, 0x20, 0x00,
    };

    if (percentage < 20)      color_fill = C_RED;
    else if (percentage < 40) color_fill = C_ORANGE;

    odroid_overlay_draw_fill_rect(x_pos + 1, y_pos + 1, width_empty, 8, color_empty);
    odroid_overlay_draw_rect(x_pos, y_pos, 18, 10, 1, color_border);
    odroid_overlay_draw_rect(x_pos + 17, y_pos + 3, 1, 4, 1, color_empty);
    odroid_overlay_draw_rect(x_pos + 18, y_pos + 2, 1, 6, 1, color_border);
    odroid_overlay_draw_rect(x_pos + 19, y_pos + 3, 1, 4, 1, color_border);

    pixel_t *dest = lcd_get_active_buffer();

    switch (battery_state)
    {
    case ODROID_BATTERY_CHARGE_STATE_BATTERY_MISSING:
    case ODROID_BATTERY_CHARGE_STATE_CHARGING:
        odroid_overlay_draw_fill_rect(x_pos + 2, y_pos + 2, width_fill, 6,
            (battery_state == ODROID_BATTERY_CHARGE_STATE_BATTERY_MISSING) ? 0x0000 : 0x07E0);
        if ((get_elapsed_time() % 1000) < 800)
        {
            for (int y = 0; y < 10; y++)
            {
                for (int x = 0; x < 8; x++)
                {
                    if (IMG_C[y] & (0x80 >> x))
                        dest[(y_pos + y) * ODROID_SCREEN_WIDTH + x_pos + 5 + x] = 0xFFFF;
                    else if (IMG_C_OUT[y] & (0x80 >> x))
                        dest[(y_pos + y) * ODROID_SCREEN_WIDTH + x_pos + 5 + x] = color_empty;
                }
            }
        }
        break;
    case ODROID_BATTERY_CHARGE_STATE_DISCHARGING:
        odroid_overlay_draw_fill_rect(x_pos + 2, y_pos + 2, width_fill, 6, color_fill);
        break;
    case ODROID_BATTERY_CHARGE_STATE_FULL:
        odroid_overlay_draw_fill_rect(x_pos + 2, y_pos + 2, width_empty - 2, 6, 0x07E0);
        break;
    }
}

void odroid_overlay_draw_battery(int x_pos, int y_pos)
{
    odroid_battery_state_t bat = odroid_input_read_battery();
    draw_battery_icon_ex(x_pos, y_pos, curr_colors->sel_c, curr_colors->main_c, curr_colors->sel_c, bat);
}

static int format_battery_pct(odroid_battery_state_t bat, char *out, size_t len, uint16_t *txt_c_out)
{
    uint16_t pct = bat.percentage > 100 ? 100 : bat.percentage;
    snprintf(out, len, "%u%%", (unsigned)pct);

    uint16_t txt_c = curr_colors->sel_c;
    if (bat.state == ODROID_BATTERY_CHARGE_STATE_CHARGING ||
        bat.state == ODROID_BATTERY_CHARGE_STATE_FULL) {
        txt_c = curr_colors->badge_s_c;
    } else if (pct < 20) {
        bool low_crit = (pct <= 15);
        bool blink_hi = ((get_elapsed_time() % 1000u) < 500u);
        txt_c = (low_crit && !blink_hi) ? curr_colors->sel_fg_c : C_RED;
    } else if (pct < 40) {
        txt_c = C_ORANGE;
    }
    if (txt_c_out) *txt_c_out = txt_c;
    return i18n_get_text_width(out, curr_lang);
}

/* Draw right-aligned [HH:MM + Battery Icon + %] inside a GW_HUD_BAR_H (18px) top bar */
void odroid_overlay_draw_clock_battery(int x_right, int y_bar)
{
    odroid_battery_state_t bat = odroid_input_read_battery();
    char pct_str[8];
    uint16_t pct_c = curr_colors->sel_c;
    int pct_w = format_battery_pct(bat, pct_str, sizeof(pct_str), &pct_c);

    const int clk_w = 36;
    const int bat_w = 20;
    const int gap_cb = 6;
    const int gap_bp = 4;

    int x_pct = x_right - pct_w;
    int x_bat = x_pct - gap_bp - bat_w;
    int x_clk = x_bat - gap_cb - clk_w;
    if (x_clk < 0) x_clk = 0;

    odroid_overlay_clock(x_clk, y_bar + 4);
    draw_battery_icon_ex(x_bat, y_bar + 4, curr_colors->sel_c, curr_colors->main_c, curr_colors->sel_c, bat);
    i18n_draw_text_line((uint16_t)x_pct, (uint16_t)(y_bar + 3), (uint16_t)(pct_w + 2),
                        pct_str, pct_c, curr_colors->main_c, 1, curr_lang);
}

/* Top-right in-game Battery HUD (Time + Battery Icon + %), height = GW_HUD_BAR_H (18px) */
void odroid_overlay_draw_battery_hud(void)
{
    odroid_battery_state_t bat = odroid_input_read_battery();
    char pct_str[8];
    int pct_w = format_battery_pct(bat, pct_str, sizeof(pct_str), NULL);

    /* [6px pad][36px clock][6px gap][20px icon][4px gap][pct_w][5px pad] */
    int box_w = 6 + 36 + 6 + 20 + 4 + pct_w + 5;
    int rx = GW_LCD_WIDTH - box_w;
    if (rx < 0) rx = 0;

    bool low_crit = (bat.state == ODROID_BATTERY_CHARGE_STATE_DISCHARGING && bat.percentage <= 15);
    uint16_t border_c = low_crit ? C_RED : curr_colors->border_c;

    njemu_ui_fill_rect(rx, 0, box_w, GW_HUD_BAR_H, curr_colors->main_c);
    njemu_ui_fill_rect(rx, GW_HUD_BAR_H - 1, box_w, 1, border_c);
    njemu_ui_fill_rect(rx, 0, 1, GW_HUD_BAR_H, border_c);

    odroid_overlay_draw_clock_battery(GW_LCD_WIDTH - 5, 0);
}

/* Top-left in-game Perf HUD matching Pause Menu telemetry bar, height = GW_HUD_BAR_H (18px) */
void odroid_overlay_draw_perf_hud(const char *text)
{
    if (!text || !text[0]) return;
    int tw = i18n_get_text_width(text, curr_lang);
    int box_w = tw + 11;
    if (box_w > 206) box_w = 206;

    njemu_ui_fill_rect(0, 0, box_w, GW_HUD_BAR_H, curr_colors->main_c);
    njemu_ui_fill_rect(0, GW_HUD_BAR_H - 1, box_w, 1, curr_colors->border_c);
    njemu_ui_fill_rect(box_w - 1, 0, 1, GW_HUD_BAR_H, curr_colors->border_c);

    i18n_draw_text_line(5, 3, (uint16_t)(box_w - 8), text,
                        curr_colors->sel_c, curr_colors->main_c, 1, curr_lang);
}

static int get_dialog_items_count(odroid_dialog_choice_t *options)
{
    odroid_dialog_choice_t last = ODROID_DIALOG_CHOICE_LAST;

    if (options == NULL)
        return 0;

    for (int i = 0; i < MAX_OPTIONS_COUNT+1; i++)
        if (options[i].id == last.id && options[i].enabled == last.enabled)
            return i;
    return 0;
}

uint16_t get_darken_pixel_d(uint16_t color, uint16_t color1, uint16_t darken)
{
    if (darken > 100) darken = 100;
    int r1 = (color1 >> 11) & 0x1F;
    int g1 = (color1 >> 5)  & 0x3F;
    int b1 =  color1        & 0x1F;
    int r2 = (color  >> 11) & 0x1F;
    int g2 = (color  >> 5)  & 0x3F;
    int b2 =  color         & 0x1F;
    int r = r1 + ((r2 - r1) * (int)darken) / 100;
    int g = g1 + ((g2 - g1) * (int)darken) / 100;
    int b = b1 + ((b2 - b1) * (int)darken) / 100;
    return (uint16_t)(((r & 0x1F) << 11) | ((g & 0x3F) << 5) | (b & 0x1F));
}

uint16_t get_darken_pixel(uint16_t color, uint16_t darken)
{
    int16_t r = (int16_t)((color & 0b1111100000000000) * darken / 100) & 0b1111100000000000;
    int16_t g = (int16_t)((color & 0b0000011111100000) * darken / 100) & 0b0000011111100000;
    int16_t b = (int16_t)((color & 0b0000000000011111) * darken / 100) & 0b0000000000011111;
    return r | g | b;
}

uint16_t get_shined_pixel(uint16_t color, uint16_t shined)
{
    int16_t r = (int16_t)((color & 0b1111100000000000) + (0b1111100000000000 - (color & 0b1111100000000000)) / 100 * shined) & 0b1111100000000000;
    int16_t g = (int16_t)((color & 0b0000011111100000) + (0b0000011111100000 - (color & 0b0000011111100000)) / 100 * shined) & 0b0000011111100000;
    int16_t b = (int16_t)((color & 0b0000000000011111) + (0b0000000000011111 - (color & 0b0000000000011111)) * shined / 100) & 0b0000000000011111;
    return r | g | b;
}

void odroid_overlay_darken_all()
{
    njemu_ui_darken_rect(0, 0, ODROID_SCREEN_WIDTH, ODROID_SCREEN_HEIGHT);
}

void odroid_overlay_draw_dialog(const char *header, odroid_dialog_choice_t *options, int sel)
{
    int row_margin = 1;
    int row_height = i18n_get_text_height() + row_margin * 2;
    int box_width = 64;
    int box_height = 64;
    int box_padding = 6;
    int line_padding = 6;
    int cen_space = 12;
    uint16_t box_color        = curr_colors->surface_c;
    uint16_t box_border_color = curr_colors->border_c;
    uint16_t box_text_color   = curr_colors->text_c;
    odroid_dialog_choice_t separator = ODROID_DIALOG_CHOICE_SEPARATOR;

    int options_count = get_dialog_items_count(options);

    uint16_t *i_left = rg_alloc(options_count * 2, MEM_ANY);
    uint16_t *i_right = rg_alloc(options_count * 2, MEM_ANY);
    uint16_t *i_width = rg_alloc(options_count * 2, MEM_ANY);
    uint8_t *i_height = rg_alloc(options_count * 1, MEM_ANY);

    uint16_t max_left = 0;
    uint16_t max_right = 0;
    uint16_t max_width = 0;
    uint16_t max_height = 0;
    bool had_right = false;
    bool had_extent = false;

    for (int i = 0; i < options_count; i++)
        if (options[i].update_cb != NULL)
            options[i].update_cb(&options[i], ODROID_DIALOG_INIT, sel); // A hack to transport currently selected item

    for (int i = 0; i < options_count; i++)
    {
        if (options[i].value && options[i].value[0])
        {
            i_left[i] = i18n_get_text_width(options[i].label, curr_lang);
            i_right[i] = i18n_get_text_width(options[i].value, curr_lang);
            if (options[i].id == 0x0F0F0E0E) {
                i_right[i] += 34; /* Reserve space for 4 mini theme swatches + gap */
            } else if (options[i].id == 0x0F0F0E01 || options[i].id == 0x0F0F0E02) {
                i_right[i] += 76; /* Reserve space for graphical slider bar + gap */
            }
            i_width[i] = i_left[i] + i_right[i] + cen_space; //center space
            had_right = true;
            if (max_left < i_left[i])
                max_left = i_left[i];
            if (max_right < i_right[i])
                max_right = i_right[i];
            if (max_width < i_width[i])
                max_width = i_width[i];
            if (max_width < (max_left + max_right + cen_space))
                max_width = max_left + max_right +  cen_space;
        }
        else
        {
            i_left[i] = 0;
            i_right[i] = 0;
            i_width[i] = i18n_get_text_width(options[i].label, curr_lang);
            if (max_width < i_width[i])
                max_width = i_width[i];
        }
        i_height[i] = row_height;
    };

    if (header && header[0]) {
        uint16_t hw = (uint16_t)(i18n_get_text_width(header, curr_lang) + 8);
        if (max_width < hw) max_width = hw;
    }

    if (max_width > (ODROID_SCREEN_WIDTH - 40))
    {
        max_width = ODROID_SCREEN_WIDTH - 40;
        if (had_right)
            max_width -= cen_space;
        if (max_left > (max_width * 2 / 5))
            max_left = max_width * 2 / 5;
        if (max_left < (max_width - max_right))
            max_left = (max_width - max_right);

        if (max_right > (max_width * 3 / 5))
            max_right = max_width * 3 / 5;
        if (max_right < (max_width - max_left))
            max_right = (max_width - max_left);
        if (had_right)
            max_width += cen_space;
    };

    for (int i = 0; i < options_count; i++)
    {
        if (options[i].value && options[i].value[0])
        {
            if (i_right[i] > max_right)
            {
                i_right[i] = max_right;
                int linecount = i18n_get_text_lines(options[i].value, max_right, curr_lang);
                if (linecount > 8)
                    linecount = 8;
                i_height[i] = linecount * i18n_get_text_height() + row_margin * 2;
            }
        }
        else
        {
            if (i_width[i] > max_width)
            {
                i_width[i] = max_width;
                int linecount = i18n_get_text_lines(options[i].label, max_width, curr_lang);
                if (linecount > 8)
                    linecount = 8;
                i_height[i] = linecount * i18n_get_text_height() + row_margin * 2;
            }
        }
        if (options[i].id == separator.id)
            i_height[i] = row_margin * 2 + 5;

        max_height += i_height[i];
    };

    const int footer_h = 20; /* 1px divider + 19px unified keycap footer strip */
    box_width = max_width + box_padding * 2 + line_padding * 2 ;
    if (box_width < 136) box_width = 136;
    box_height = max_height + (header ? row_height + 8 : 0) + box_padding * 2 + footer_h;

    had_extent = box_height > (ODROID_SCREEN_HEIGHT - 10);

    int box_x = (ODROID_SCREEN_WIDTH - box_width) / 2;
    int box_y = (ODROID_SCREEN_HEIGHT - box_height) / 2;
    int start_index = 0;
    int end_index = options_count - 1;
    bool had_prior = false;
    bool had_next = false;

    if (had_extent)
    {
        start_index = sel;
        if (start_index < 0)
            start_index = 0;
        int max_bh = ODROID_SCREEN_HEIGHT - 20 - (header ? row_height + 8 : 0) - box_padding * 2 - footer_h;
        max_bh -= i_height[start_index];
        box_height += i_height[start_index];
        while ((max_bh > 0) && (start_index > 0))
        {
            start_index --;
            max_bh -= i_height[start_index];
            box_height += i_height[start_index];
            if (max_bh < 0)
            {
              box_height -= i_height[start_index];
              start_index ++;
            }
        };

        box_height = (header ? row_height + 8 : 0) + box_padding * 2 + footer_h;
        max_bh = ODROID_SCREEN_HEIGHT - 20;
        //max height;
        for (int i = start_index; i < options_count; i ++)
        {
            if ((box_height + i_height[i]) <= max_bh)
            {
                box_height += i_height[i];
                end_index = i;
            }
        }
        had_prior = start_index > 0;
        had_next = end_index < (options_count - 1);
        if (had_prior)
            box_height += 7;
        if (had_next)
            box_height += 7;
        box_y = (ODROID_SCREEN_HEIGHT - box_height) / 2;
    };

    int x = box_x + box_padding;
    int y = box_y + box_padding;
    uint16_t fg, bg, inner_width = box_width - (box_padding * 2);

    /* Draw unified ChronoDeck chamfered card + soft shadow upfront */
    int full_h = box_height;
    njemu_ui_draw_card(box_x - 1, box_y - 1, box_width + 2, full_h + 2, box_color, box_border_color, true);

    if (header)
    {
        odroid_overlay_draw_fill_rect(box_x + 1, box_y, box_width - 2, 1, curr_colors->main_c);
        odroid_overlay_draw_fill_rect(box_x, box_y + 1, box_width, row_height + 5, curr_colors->main_c);
        odroid_overlay_draw_fill_rect(box_x, box_y + row_height + 6, box_width, 2, curr_colors->sel_c);
        i18n_draw_text_line(x + 2, box_y + 4, inner_width - 4, header, curr_colors->sel_fg_c, curr_colors->main_c, 1, curr_lang);
        y += row_height + 8;
    }

    if (had_prior)
    {
        odroid_overlay_draw_fill_rect(x, y, inner_width, 7, box_color);
        njemu_ui_draw_tri_up(box_x + box_width / 2, y + 1, 4, curr_colors->sel_c);
        y += 7;
    }

    for (int i = start_index; i <= end_index; i++)
    {
        bool is_sel = (i == sel && options[i].enabled >= 1);
        uint16_t label_fg, val_fg;
        if (is_sel) {
            bg       = curr_colors->sel_bg_c;
            label_fg = curr_colors->sel_fg_c;
            val_fg   = curr_colors->sel_fg_c;
        } else if (options[i].enabled == 0) {
            bg       = box_color;
            label_fg = curr_colors->dis_c;
            val_fg   = box_text_color;
        } else if (options[i].enabled < 0) {
            bg       = box_color;
            /* Confirm/alert message rows have no value; show crisp primary text */
            label_fg = (options[i].value && options[i].value[0]) ? curr_colors->dis_c : box_text_color;
            val_fg   = curr_colors->dis_c;
        } else {
            bg       = box_color;
            label_fg = box_text_color;
            val_fg   = box_text_color;
        }
        fg = label_fg;

        odroid_overlay_draw_fill_rect(x, y, inner_width, i_height[i] + 2 * row_margin, bg);
        if (is_sel) {
            odroid_overlay_draw_fill_rect(x, y, 3, i_height[i], curr_colors->sel_c);
        }
        if (options[i].id == separator.id)
        {
            odroid_overlay_draw_fill_rect(x, y, inner_width, i_height[i] + 2 * row_margin, box_color);
            odroid_overlay_draw_fill_rect(x + 6, y + row_margin + 2, inner_width - 12, 1, box_border_color);
        }
        else
        {
            if (options[i].id == 0x0F0F0E0E) // Theme selector: 4 swatches + name
            {
                i18n_draw_text_line(x + line_padding, y + row_margin, max_left, options[i].label, label_fg, bg, 1, curr_lang);
                int txt_w = i18n_get_text_width(options[i].value, curr_lang);
                int txt_x = x + inner_width - line_padding - txt_w;
                i18n_draw_text_line(txt_x, y + row_margin, txt_w, options[i].value, val_fg, bg, 1, curr_lang);
                const uint16_t swatches[4] = {
                    curr_colors->bg_c, curr_colors->main_c, curr_colors->sel_c, curr_colors->text_c
                };
                int sw_w = 6;
                int sw_h = i_height[i] - 2 * row_margin - 2;
                if (sw_h < 6) sw_h = 6;
                int sw_x = txt_x - 6 - 4 * sw_w - 2;
                int sw_y = y + row_margin + 1;
                if (sw_x > x + line_padding + i_left[i] + 4) {
                    for (int j = 0; j < 4; j++) {
                        odroid_overlay_draw_fill_rect(sw_x + 1 + j * sw_w, sw_y + 1, sw_w, sw_h - 2, swatches[j]);
                    }
                    odroid_overlay_draw_rect(sw_x, sw_y, 4 * sw_w + 2, sw_h, 1, is_sel ? curr_colors->sel_c : box_border_color);
                }
            }
            else if (options[i].id == 0x0F0F0E01 || options[i].id == 0x0F0F0E02) // Brightness / Volume graphical bar
            {
                bool is_bri = (options[i].id == 0x0F0F0E01);
                int bval = is_bri ? odroid_display_get_backlight() : odroid_audio_volume_get();
                int bmax = is_bri ? (ODROID_BACKLIGHT_LEVEL_COUNT - 1) : ODROID_AUDIO_VOLUME_MAX;
                i18n_draw_text_line(x + line_padding, y + row_margin, max_left, options[i].label, label_fg, bg, 1, curr_lang);
                int txt_w = i18n_get_text_width(options[i].value, curr_lang);
                int txt_x = x + inner_width - line_padding - txt_w;
                uint16_t vcol = (!is_bri && bval == 0) ? C_ORANGE : val_fg;
                i18n_draw_text_line(txt_x, y + row_margin, txt_w, options[i].value, vcol, bg, 1, curr_lang);
                int bar_w = 66;
                int bar_x = x + inner_width - line_padding - 38 - bar_w;
                if (bar_x > x + line_padding + i_left[i] + 4) {
                    njemu_ui_draw_bar(bar_x, y + row_margin + 2, bar_w, 8, bval, bmax,
                                      (!is_bri && bval == 0) ? C_ORANGE : curr_colors->sel_c,
                                      curr_colors->bg_c, is_sel ? curr_colors->sel_c : box_border_color);
                }
            }
            else
            {
                if (options[i].value && options[i].value[0])
                {
                    i18n_draw_text_line(x + line_padding, y + row_margin, max_left, options[i].label, label_fg, bg, 0, curr_lang);
                    int txt_w = i18n_get_text_width(options[i].value, curr_lang);
                    txt_w = (txt_w > max_right) ? max_right : txt_w;
                    i18n_draw_text(
                        x + inner_width - line_padding - txt_w,
                        y + row_margin,
                        txt_w, i_height[i],
                        options[i].value, val_fg, bg, 0, curr_lang);
                }
                else
                    i18n_draw_text(
                        x + line_padding,
                        y + row_margin,
                        inner_width - 2 * line_padding,
                        i_height[i],
                        options[i].label, fg, bg, 0, curr_lang);

            }
        }
        y += i_height[i];
    };
    if (had_next) {
        odroid_overlay_draw_fill_rect(x, y, inner_width, 7, box_color);
        njemu_ui_draw_tri_down(box_x + box_width / 2, y + 2, 4, curr_colors->sel_c);
        y += 7;
    }

    /* Unified CHRONO Modal Hardware Keycap Footer Strip */
    {
        int fy_bar = box_y + box_height - footer_h;
        odroid_overlay_draw_fill_rect(box_x, fy_bar, box_width, 1, box_border_color);
        odroid_overlay_draw_fill_rect(box_x, fy_bar + 1, box_width, footer_h - 2, curr_colors->main_c);
        odroid_overlay_draw_fill_rect(box_x + 1, fy_bar + footer_h - 1, box_width - 2, 1, curr_colors->main_c);

        bool has_sel = false;
        for (int i = 0; i < options_count; i++) {
            if (options[i].enabled >= 1) { has_sel = true; break; }
        }
        bool scrollable = (had_prior || had_next);
        int fy = fy_bar + 3;
        const int gap = 10;

        if (has_sel) {
            int w_ok   = njemu_ui_measure_footer_key_hint("A", "OK");
            int w_back = njemu_ui_measure_footer_key_hint("B", "Back");
            int w_scr  = scrollable ? (njemu_ui_measure_footer_dir_hint(UI_KEY_UD, "Scroll") + gap) : 0;
            bool show_scr = scrollable && (w_scr + w_ok + gap + w_back <= box_width - 12);
            int tot_w = (show_scr ? w_scr : 0) + w_ok + gap + w_back;
            int fx = box_x + (box_width - tot_w) / 2;
            if (show_scr) {
                fx = njemu_ui_draw_footer_dir_hint(fx, fy, UI_KEY_UD, "Scroll", false, curr_colors->main_c) + gap;
            }
            fx = njemu_ui_draw_footer_key_hint(fx, fy, "A", "OK", true, curr_colors->main_c) + gap;
            (void)njemu_ui_draw_footer_key_hint(fx, fy, "B", "Back", false, curr_colors->main_c);
        } else {
            int w_cls = njemu_ui_measure_footer_key_hint("B", "Close");
            int w_scr = scrollable ? (njemu_ui_measure_footer_dir_hint(UI_KEY_UD, "Scroll") + gap) : 0;
            bool show_scr = scrollable && (w_scr + w_cls <= box_width - 12);
            int tot_w = (show_scr ? w_scr : 0) + w_cls;
            int fx = box_x + (box_width - tot_w) / 2;
            if (show_scr) {
                fx = njemu_ui_draw_footer_dir_hint(fx, fy, UI_KEY_UD, "Scroll", false, curr_colors->main_c) + gap;
            }
            (void)njemu_ui_draw_footer_key_hint(fx, fy, "B", "Close", true, curr_colors->main_c);
        }
    }

    rg_free(i_left);
    rg_free(i_right);
    rg_free(i_width);
    rg_free(i_height);
}

static int odroid_overlay_dialog_find_next_item(odroid_dialog_choice_t *options, int size, int selected_index, int direction)
{
    size--; // Ignore last ODROID_DIALOG_CHOICE_LAST entry

    if (direction == 0) // Search direction none
    {
        if (options[selected_index].enabled >= 1)
            return selected_index;
        else
            direction = -1; // Search direction up
    }

    for (int i = 0; i <= size; i++)
    {
        if (direction > 0)  // Search direction down
        {
            if (selected_index >= size)
                selected_index = 0;
            else
                selected_index++;
        }
        else // Search direction up
        {
            if (selected_index <= 0)
                selected_index = size;
            else
                selected_index--;
        }

        if (options[selected_index].enabled >= 1)
            break;
    }

    return selected_index;
}

// Please note: It is up to the caller to restore the screen
int odroid_overlay_dialog(const char *header, odroid_dialog_choice_t *options, int selected, void_callback_t repaint)
{
    int options_count = get_dialog_items_count(options);
    int sel = odroid_overlay_dialog_find_next_item(options, options_count, selected < 0 ? (options_count + selected) : selected, 0);
    int last_sel = sel;
    int last_key = -1;
    int repeat = 0;
    bool select = false;
    bool debounce = true;
    odroid_gamepad_state_t joystick;

    void _repaint()
    {
        wdog_refresh();
        lcd_sleep_while_swap_pending();
        lcd_clear_active_buffer();

        // Repaint background (if enabled)
        if (repaint != NULL)
        {
            repaint();
        }
        // Darken background (if needed)
        odroid_overlay_darken_all();
        // Draw dialog on top of darken background
        odroid_overlay_draw_dialog(header, options, sel);
        // Show
        lcd_swap();
    }

    bool dirty = true;
    uint32_t last_tick_s = uptime_get();
    uint32_t idle_start_s = last_tick_s;
    bool allow_sleep = (odroid_system_get_app()->id != 0);
    power_tier_t prev_tier = power_get_tier();
    power_set_tier(POWER_TIER_P0_64M);

    while (1)
    {
        uint32_t now_s = uptime_get();
        if (now_s != last_tick_s) {
            last_tick_s = now_s;
            dirty = true; /* Refresh clock/battery once per second */
            if (!allow_sleep) {
                uint16_t menu_to = odroid_settings_MainMenuTimeoutS_get();
                if (menu_to != 0 && (now_s - idle_start_s) > menu_to) {
                    odroid_system_sleep();
                }
            }
        }

        if (dirty) {
            _repaint();
            dirty = false;
        } else {
            wdog_refresh();
            lcd_wait_for_vblank();
        }

        odroid_input_read_gamepad(&joystick);
        if (joystick.bitmask != 0) {
            idle_start_s = uptime_get();
        }

        if (common_power_check_idle(joystick.bitmask != 0, allow_sleep)) {
            /* First keypress after auto-dim restores backlight cleanly without activating item */
            debounce = true;
            dirty = true;
            continue;
        }

        // Ignore all buttons until all buttons are released once (only on entry)
        if (debounce && !odroid_input_key_is_pressed(ODROID_INPUT_ANY)) {
            debounce = false;
        }

        if (!debounce && (last_key < 0 || ((repeat >= 30) && (repeat % 5 == 0))))
        {
            if (joystick.values[ODROID_INPUT_UP]) // G&W UP button
            {
                last_key = ODROID_INPUT_UP;
                sel = odroid_overlay_dialog_find_next_item(options, options_count, sel, -1);
                repeat++;
                dirty = true;
            }
            else if (joystick.values[ODROID_INPUT_DOWN]) // G&W DOWN button
            {
                last_key = ODROID_INPUT_DOWN;
                sel = odroid_overlay_dialog_find_next_item(options, options_count, sel, 1);
                repeat++;
                dirty = true;
            }
            else if (joystick.values[ODROID_INPUT_B]) // G&W B button
            {
                last_key = ODROID_INPUT_B;
                sel = -1;
                break;
            }
            else if (joystick.values[ODROID_INPUT_VOLUME]) // G&W PAUSE/SET button
            {
                last_key = ODROID_INPUT_VOLUME;
                sel = -1;
                break;
            }
            else if (joystick.values[ODROID_INPUT_SELECT]) // G&W TIME button
            {
                last_key = ODROID_INPUT_SELECT;
                sel = -1;
                break;
            }
            else if (joystick.values[ODROID_INPUT_START]) // G&W GAME button
            {
                last_key = ODROID_INPUT_START;
                sel = -1;
                break;
            }
            else if (joystick.values[ODROID_INPUT_Y]) // G&W (zelda) SELECT button
            {
                last_key = ODROID_INPUT_Y;
                sel = -1;
                break;
            }
            else if (joystick.values[ODROID_INPUT_X]) // G&W (zelda) START button
            {
                last_key = ODROID_INPUT_X;
                sel = -1;
                break;
            }
            else if (joystick.values[ODROID_INPUT_MENU]) // Not an existing G&W button
            {
                last_key = ODROID_INPUT_MENU;
                sel = -1;
                break;
            }
            else if (joystick.values[ODROID_INPUT_POWER]) // G&W POWER button
            {
                sel = -1;
                if (allow_sleep) {
                    power_set_tier(POWER_TIER_P4_280M);
                    odroid_system_emu_save_state_deferred(0);
                }
                odroid_system_sleep();
                break;
            }

            if (options[sel].enabled >= 1)
            {
                select = false;
                if (joystick.values[ODROID_INPUT_LEFT]) // G&W LEFT button
                {
                    last_key = ODROID_INPUT_LEFT;
                    if (options[sel].update_cb != NULL)
                    {
                        select = options[sel].update_cb(&options[sel], ODROID_DIALOG_PREV, repeat);
                    }
                    repeat++;
                    dirty = true;
                }
                else if (joystick.values[ODROID_INPUT_RIGHT]) // G&W RIGHT button
                {
                    last_key = ODROID_INPUT_RIGHT;
                    if (options[sel].update_cb != NULL)
                    {
                        select = options[sel].update_cb(&options[sel], ODROID_DIALOG_NEXT, repeat);
                    }
                    repeat++;
                    dirty = true;
                }
                else if (joystick.values[ODROID_INPUT_A]) // G&W A button
                {
                    last_key = ODROID_INPUT_A;
                    if (options[sel].update_cb != NULL)
                    {
                        select = options[sel].update_cb(&options[sel], ODROID_DIALOG_ENTER, 0);
                    }
                    else
                        select = true;
                    dirty = true;
                }

                if (select)
                    break;
            }
        }
        last_sel = sel;
        if (repeat > 0)
            repeat++;
        if (last_key >= 0)
        {
            if (!joystick.values[last_key])
            {
                last_key = -1;
                repeat = 0;
            }
        }
    }

    // Wait cleanly in __WFI until the button is released (no 60FPS darken spin)
    int tmp_sel = sel;
    sel = last_sel;
    if (dirty) {
        _repaint();
    }
    while (last_key >= 0) {
        odroid_input_read_gamepad(&joystick);
        if (!joystick.values[last_key]) break;
        wdog_refresh();
        lcd_wait_for_vblank();
    }
    sel = tmp_sel;
    power_set_tier(prev_tier);

    return sel < 0 ? sel : options[sel].id;
}

int odroid_overlay_confirm(const char *text, bool yes_selected, void_callback_t repaint)
{
    odroid_dialog_choice_t choices[] = {
        {0, text, "", -1, NULL},
        ODROID_DIALOG_CHOICE_SEPARATOR,
        {1, curr_lang->s_Yes, "", 1, NULL},
        {0, curr_lang->s_No, "", 1, NULL},
        ODROID_DIALOG_CHOICE_LAST,
    };
    return odroid_overlay_dialog(curr_lang->s_PlsChose, choices, yes_selected ? 2 : 3, repaint);
}

void odroid_overlay_alert(const char *text)
{
    odroid_dialog_choice_t choices[] = {
        {0, text, "", -1, NULL},
        ODROID_DIALOG_CHOICE_SEPARATOR,
        {1, curr_lang->s_OK, "", 1, NULL},
        ODROID_DIALOG_CHOICE_LAST,
    };
    odroid_overlay_dialog(curr_lang->s_Confirm, choices, 2, NULL);
}

static bool volume_update_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    (void)repeat;
    int8_t level = odroid_audio_volume_get();
    int8_t min = ODROID_AUDIO_VOLUME_MIN;
    int8_t max = ODROID_AUDIO_VOLUME_MAX;

    if (event == ODROID_DIALOG_PREV && level > min)
        odroid_audio_volume_set(--level);

    if (event == ODROID_DIALOG_NEXT && level < max)
        odroid_audio_volume_set(++level);

    if (level == 0)
        sprintf(option->value, "MUTE");
    else
        sprintf(option->value, "%d/%d", level, max);
    return event == ODROID_DIALOG_ENTER;
}

static bool brightness_update_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    (void)repeat;
    int8_t level = odroid_display_get_backlight();
    int8_t max = ODROID_BACKLIGHT_LEVEL_COUNT - 1;

    if (event == ODROID_DIALOG_PREV && level > 0)
        odroid_display_set_backlight(--level);

    if (event == ODROID_DIALOG_NEXT && level < max)
        odroid_display_set_backlight(++level);

    sprintf(option->value, "%d/%d", level + 1, ODROID_BACKLIGHT_LEVEL_COUNT);
    return event == ODROID_DIALOG_ENTER;
}

static bool turbo_buttons_update_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    const char *GW_Turbo_Buttons[] = {curr_lang->s_Turbo_None, curr_lang->s_Turbo_A, curr_lang->s_Turbo_B, curr_lang->s_Turbo_AB};
    int8_t turbo_buttons = odroid_settings_turbo_buttons_get();

    if (event == ODROID_DIALOG_PREV)
    {
        if (turbo_buttons > 0)
            odroid_settings_turbo_buttons_set(--turbo_buttons);
        else
        {
            turbo_buttons = 4 - 1;
            odroid_settings_turbo_buttons_set(4 - 1);
        }
    }
    else if (event == ODROID_DIALOG_NEXT)
    {
        if (turbo_buttons < 4 - 1)
            odroid_settings_turbo_buttons_set(++turbo_buttons);
        else
        {
            turbo_buttons = 0;
            odroid_settings_turbo_buttons_set(0);
        }
    }
    sprintf(option->value, "%s", (char *)GW_Turbo_Buttons[turbo_buttons]);
    return event == ODROID_DIALOG_ENTER;
}

int odroid_overlay_settings_menu(odroid_dialog_choice_t *extra_options, void_callback_t repaint)
{
    static char bright_value[25];
    static char volume_value[25];
    static char turbo_value[25];

    odroid_dialog_choice_t options[MAX_OPTIONS_COUNT] = {
        {0x0F0F0E01, curr_lang->s_Brightness, bright_value, 1, &brightness_update_cb},
        {0x0F0F0E02, curr_lang->s_Volume, volume_value, 1, &volume_update_cb},
        {2, curr_lang->s_Turbo_Button, turbo_value, 1, &turbo_buttons_update_cb},

        ODROID_DIALOG_CHOICE_LAST,
    };

    if (extra_options)
    {
        int options_count = get_dialog_items_count(options);
        int extra_options_count = get_dialog_items_count(extra_options);
        int max_copy = MAX_OPTIONS_COUNT - 1 - options_count;
        if (extra_options_count > max_copy) extra_options_count = max_copy;
        if (extra_options_count > 0)
        {
            memcpy(&options[options_count], extra_options, extra_options_count * sizeof(odroid_dialog_choice_t));
            options[options_count + extra_options_count] = (odroid_dialog_choice_t)ODROID_DIALOG_CHOICE_LAST;
        }
    }

    int ret = odroid_overlay_dialog(curr_lang->s_OptionsTit, options, 0, repaint);

    odroid_settings_commit();

    return ret;
}
