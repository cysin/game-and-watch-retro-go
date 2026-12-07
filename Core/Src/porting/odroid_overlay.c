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

void odroid_overlay_draw_battery(int x_pos, int y_pos)
{
    uint16_t percentage = odroid_input_read_battery().percentage;
    odroid_battery_charge_state_t battery_state = odroid_input_read_battery().state;
    uint16_t color_fill = curr_colors->sel_c;
    uint16_t color_border = curr_colors->sel_c;
    uint16_t color_empty = curr_colors->main_c;
    uint16_t width_fill = 14 * percentage / 100;
    uint16_t width_empty = 16; // - width_fill;
    const unsigned char IMG_C_OUT[] = {
        // width8, height:10
        0x0e, //  ____###_
        0x1e, //  ___####_
        0x3c, //  __####__
        0x7f, //  _#######
        0xff, //  ########
        0xff, //  ########
        0xfe, //  #######_
        0x3c, //  __####__
        0x78, //  _####___
        0x70, //  _###____
    };
    const unsigned char IMG_C[] = {
        // width8, height:10
        0x00, //  ________
        0x04, //  _____#__
        0x08, //  ____#___
        0x18, //  ___##___
        0x3e, //  __#####_
        0x7c, //  _#####__
        0x18, //  ___##___
        0x10, //  ___#____
        0x20, //  __#_____
        0x00, //  ________
    };

    if (percentage < 20) color_fill = C_RED;
    else if (percentage < 40)
        color_fill = C_ORANGE;

    odroid_overlay_draw_rect(x_pos, y_pos, 18, 10, 1, color_border);
    odroid_overlay_draw_rect(x_pos + 17, y_pos + 3, 1, 4, 1, color_empty);
    odroid_overlay_draw_rect(x_pos + 18, y_pos + 2, 1, 6, 1, color_border);
    odroid_overlay_draw_rect(x_pos + 19, y_pos + 3, 1, 4, 1, color_border);
    //odroid_overlay_draw_fill_rect(x_pos + 1, y_pos + 1, width_empty, 8, color_empty);
    //odroid_overlay_draw_fill_rect(x_pos + 2, y_pos + 2, width_fill, 6, color_fill);
    pixel_t *dest = lcd_get_active_buffer();

    switch (battery_state)
    {
    case ODROID_BATTERY_CHARGE_STATE_BATTERY_MISSING:
    case ODROID_BATTERY_CHARGE_STATE_CHARGING:
        odroid_overlay_draw_fill_rect(x_pos + 2, y_pos + 2, width_fill, 6, (battery_state == ODROID_BATTERY_CHARGE_STATE_BATTERY_MISSING) ? 0x00 : 0x07E0);
        if ((get_elapsed_time() % 1000) < 800)
        {
            for (int y = 0; y < 10; y++)
            {
                for (int x = 0; x < 8; x++)
                {
                    if (IMG_C[y] & (0x80 >> x))
                    {
                        dest[(y_pos + y) * ODROID_SCREEN_WIDTH + x_pos + 5 + x] = 0x0FFFF;
                    }
                    else if (IMG_C_OUT[y] & (0x80 >> x))
                        dest[(y_pos + y) * ODROID_SCREEN_WIDTH + x_pos + 5 + x] = color_empty;
                };
            };
        };
        //
        break;
    case ODROID_BATTERY_CHARGE_STATE_DISCHARGING:
        odroid_overlay_draw_fill_rect(x_pos + 2, y_pos + 2, width_fill, 6, color_fill);
        //odroid_overlay_draw_fill_rect(x_pos + 22 / 2 - 3, y_pos + 10 / 2 - 1, 6, 2, color_battery);
        break;
    case ODROID_BATTERY_CHARGE_STATE_FULL:
        odroid_overlay_draw_fill_rect(x_pos + 2, y_pos + 2, width_empty - 2, 6, 0x07E0);
        break;
    }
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
    int16_t r = (color1 & 0xF800);
    if ((color & 0xF800) > (color1 & 0xF800))
        r = (int16_t)((color1 & 0xF800) + (((color & 0xF800) - (color1 & 0xF800)) * darken / 100)) & 0xF800;
    int16_t g = (color1 & 0x7E0);
    if ((color & 0x07E0) > (color1 & 0x07E0))
        g = (int16_t)((color1 & 0x07E0) + (((color & 0x07E0) - (color1 & 0x07E0)) * darken / 100)) & 0x07E0;
    int16_t b = (color1 & 0x1F);
    if ((color & 0x001F) > (color1 & 0x001F))
        b = (int16_t)((color1 & 0x001F) + (((color & 0x001F) - (color1 & 0x001F)) * darken / 100)) & 0x001F;
    return r | g | b;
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

__attribute__((optimize("unroll-loops")))
void odroid_overlay_darken_all()
{
    uint16_t *dst_img = lcd_get_active_buffer();

    for (int y = 0; y < ODROID_SCREEN_HEIGHT; y++)
        for (int x = 0; x < ODROID_SCREEN_WIDTH; x++)
            dst_img[y * ODROID_SCREEN_WIDTH + x] = get_darken_pixel(dst_img[y * ODROID_SCREEN_WIDTH + x], 40);
}

void odroid_overlay_draw_dialog(const char *header, odroid_dialog_choice_t *options, int sel)
{
    int row_margin = 1;
    int row_height = i18n_get_text_height() + row_margin * 2;
    int box_width = 64;
    int box_height = 64;
    int box_padding = 6;
    int line_padding = 4;
    int cen_space = 12;
    int box_color = curr_colors->bg_c;
    int box_border_color = curr_colors->dis_c;
    int box_text_color = curr_colors->sel_c;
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

    box_width = max_width + box_padding * 2 + line_padding * 2 ;
    box_height = max_height + (header ? row_height + 8 : 0) + box_padding * 2;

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
        int max_bh = ODROID_SCREEN_HEIGHT - 20 - (header ? row_height + 8 : 0) - box_padding * 2;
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

        box_height = (header ? row_height + 8 : 0) + box_padding * 2;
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
            box_height += 5;
        if (had_next)
            box_height += 5;
        box_y = (ODROID_SCREEN_HEIGHT - box_height) / 2;
    };

    int x = box_x + box_padding;
    int y = box_y + box_padding;


    uint16_t fg, bg, color, inner_width = box_width - (box_padding * 2);
    if (header)
    {
        odroid_overlay_draw_rect(box_x - 1, box_y - 1, box_width + 2, row_height + 8, 1, box_border_color);
        odroid_overlay_draw_fill_rect(box_x, box_y, box_width, row_height + 7, curr_colors->main_c);
        i18n_draw_text_line(x, box_y + 5, inner_width - 8, header, curr_colors->sel_c, curr_colors->main_c, 0, curr_lang);
        odroid_overlay_draw_fill_rect(x + inner_width - 2, box_y + 5, 4, 4, curr_colors->sel_c);
        odroid_overlay_draw_fill_rect(x + inner_width, box_y + 11, 2, 4, curr_colors->dis_c);
        y += row_height + 8;
    }

    if (had_prior)
    {
        odroid_overlay_draw_fill_rect(x, y, inner_width, 5, curr_colors->bg_c);
        odroid_overlay_draw_fill_rect(x + 16, y + 2, inner_width - 32, 1, get_darken_pixel(curr_colors->main_c,70));
        odroid_overlay_draw_fill_rect(x + 10, y + 3, inner_width - 20, 1, curr_colors->main_c);
        odroid_overlay_draw_fill_rect(x + 6, y + 4, inner_width - 12, 1, get_darken_pixel(box_border_color, 80));
        y += 5;
    }

    for (int i = start_index; i <= end_index; i++)
    {
        color = options[i].enabled >= 0 ? box_text_color : curr_colors->dis_c;
        if (options[i].enabled >= 0)
        {
            fg = (i == sel) ? box_color : color;
            bg = (i == sel) ? color : box_color;
        }
        else
        {
            fg = color;
            bg = curr_colors->bg_c;
        }

        odroid_overlay_draw_fill_rect(x, y, inner_width, i_height[i] + 2 * row_margin, bg);
        if (options[i].id == separator.id)
        {
            odroid_overlay_draw_fill_rect(x, y, inner_width, i_height[i] + 2 * row_margin, curr_colors->bg_c);
            odroid_overlay_draw_fill_rect(x + 6, y + row_margin + 2, inner_width - 12, 1, box_border_color);
        }
        else
        {
            if (options[i].id == 0x0F0F0E0E) //color select
            {
                i18n_draw_text_line(x + line_padding, y + row_margin, max_left, options[i].label, fg, bg, 0, curr_lang);
                uint16_t *color = (uint16_t *)(options[i].value);
                int c_b_w = (max_right - 2) / 4;
                for (int j=0; j < 4; j++) {
                    odroid_overlay_draw_fill_rect(
                        x + inner_width - line_padding - (4 - j) * c_b_w - 1,
                        y + row_margin,
                        c_b_w,
                        i_height[i] - 2 * row_margin,
                        color[j + 1]);
                };
                odroid_overlay_draw_rect(x + inner_width - line_padding - 4 * c_b_w - 2, y + row_margin, 4 * c_b_w + 2, i_height[i] - 2 * row_margin, 1, fg);
            }
            else
            {
                if (options[i].value && options[i].value[0])
                {
                    i18n_draw_text_line(x + line_padding, y + row_margin, max_left, options[i].label, fg, bg, 0, curr_lang);
                    int txt_w = i18n_get_text_width(options[i].value, curr_lang);
                    txt_w = (txt_w > max_right) ? max_right : txt_w;
                    i18n_draw_text(
                        x + inner_width - line_padding - txt_w,
                        y + row_margin,
                        txt_w, i_height[i],
                         options[i].value, fg, bg, 0, curr_lang);
                    //left,right paint;
                }
                else  //single paint;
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
        odroid_overlay_draw_fill_rect(x, y, inner_width, 5, curr_colors->bg_c);
        odroid_overlay_draw_fill_rect(x + 6, y + 1, inner_width - 12, 1, get_darken_pixel(box_border_color, 80));
        odroid_overlay_draw_fill_rect(x + 10, y + 2, inner_width - 20, 1, curr_colors->main_c);
        odroid_overlay_draw_fill_rect(x + 16, y + 3, inner_width - 32, 1, get_darken_pixel(curr_colors->main_c, 70));
        y += 5;
    }

    box_y = header ? box_y + row_height + 8 : box_y;
    box_height = y - box_y + box_padding;
    odroid_overlay_draw_rect(box_x, box_y, box_width, box_height, box_padding, box_color);
    odroid_overlay_draw_rect(box_x - 1, box_y - 1, box_width + 2, box_height + 2, 1, box_border_color);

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
    bool allow_sleep = (odroid_system_get_app()->id != 0);

    while (1)
    {
        uint32_t now_s = uptime_get();
        if (now_s != last_tick_s) {
            last_tick_s = now_s;
            dirty = true; /* Refresh clock/battery once per second */
        }

        if (dirty) {
            _repaint();
            dirty = false;
        } else {
            wdog_refresh();
            lcd_wait_for_vblank();
        }

        odroid_input_read_gamepad(&joystick);

        if (common_power_check_idle(joystick.bitmask != 0, allow_sleep)) {
            /* First keypress after auto-dim restores backlight cleanly without activating item */
            debounce = true;
            dirty = true;
            continue;
        }

        // Ignore all buttons until all buttons are released once (only on entry)
        if (debounce && !odroid_input_key_is_pressed(ODROID_INPUT_ANY)) {
            wdog_refresh();
            HAL_Delay(50); // Poor mans debounce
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
                power_set_tier(POWER_TIER_P4_280M);
#if OFF_SAVESTATE == 1
                // Slot 1 is a common slot used only for power off/power on
                odroid_system_emu_save_state(1);
#else
                odroid_system_emu_save_state(0);
#endif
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
    int8_t level = odroid_audio_volume_get();
    int8_t min = ODROID_AUDIO_VOLUME_MIN;
    int8_t max = ODROID_AUDIO_VOLUME_MAX;
    char volume_value[ODROID_AUDIO_VOLUME_MAX - ODROID_AUDIO_VOLUME_MIN + 2]; // One extra byte for the null byte

    if (event == ODROID_DIALOG_PREV && level > min)
        odroid_audio_volume_set(--level);

    if (event == ODROID_DIALOG_NEXT && level < max)
        odroid_audio_volume_set(++level);

    // The swapping of colors is done for the selected option only to ensure a visual pleasing bar graph while being inverted
    char a = event == ODROID_DIALOG_INIT && option->id == repeat ? curr_lang->s_Fill[0] : curr_lang->s_Full[0];
    char b = event == ODROID_DIALOG_INIT && option->id == repeat ? curr_lang->s_Full[0] : curr_lang->s_Fill[0];

    for (int i = ODROID_AUDIO_VOLUME_MIN; i <= ODROID_AUDIO_VOLUME_MAX; i++)
        volume_value[i - ODROID_AUDIO_VOLUME_MIN] = (i - ODROID_AUDIO_VOLUME_MIN) <= level ? a : b;

    volume_value[ODROID_AUDIO_VOLUME_MAX + 1] = 0;
    sprintf(option->value, "%s", (char *)volume_value);
    return event == ODROID_DIALOG_ENTER;
}

static bool brightness_update_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    int8_t level = odroid_display_get_backlight();
    int8_t max = ODROID_BACKLIGHT_LEVEL_COUNT - 1;
    char bright_value[max + 2];

    if (event == ODROID_DIALOG_PREV && level > 0)
        odroid_display_set_backlight(--level);

    if (event == ODROID_DIALOG_NEXT && level < max)
        odroid_display_set_backlight(++level);

    char a = event == ODROID_DIALOG_INIT && option->id == repeat ? curr_lang->s_Fill[0] : curr_lang->s_Full[0];
    char b = event == ODROID_DIALOG_INIT && option->id == repeat ? curr_lang->s_Full[0] : curr_lang->s_Fill[0];

    for (int i = ODROID_BACKLIGHT_LEVEL0; i <= ODROID_BACKLIGHT_LEVEL9; i++)
        bright_value[i - ODROID_BACKLIGHT_LEVEL0] = (i - ODROID_BACKLIGHT_LEVEL0) <= level ? a : b;

    bright_value[max + 1] = 0;
    sprintf(option->value, "%s", (char *)bright_value);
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
        {0, curr_lang->s_Brightness, bright_value, 1, &brightness_update_cb},
        {1, curr_lang->s_Volume, volume_value, 1, &volume_update_cb},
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
