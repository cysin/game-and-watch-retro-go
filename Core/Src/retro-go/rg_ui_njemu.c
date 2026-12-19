#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "rg_ui_njemu.h"
#include "chrono_os.h"
#include "gw_input.h"
#include "gw_lcd.h"
#include "gw_audio.h"
#include "gw_power.h"
#include "emu_interface.h"
#include "rom_manager.h"
#include "rg_i18n.h"
#include "rg_rtc.h"
#include "gui.h"
#include "common.h"
#include "main.h"
#include "main_nes_fceu.h"
#include "main_cps1.h"
#include "main_mvs.h"
#include "main_snes.h"
#include "main_gen.h"
#include "odroid_system.h"
#include "odroid_audio.h"
#include "odroid_display.h"
#include "odroid_settings.h"
#include "cps1_xip_format.h"

/* ============================================================================
 * Direct-to-LTDC NJEMU Graphics Primitives (Zero DTCM Scratch Buffers)
 * ========================================================================== */

void njemu_ui_fill_rect(int x, int y, int w, int h, uint16_t color)
{
    if (w <= 0 || h <= 0) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x >= GW_LCD_WIDTH || y >= GW_LCD_HEIGHT) return;
    if (x + w > GW_LCD_WIDTH)  w = GW_LCD_WIDTH - x;
    if (y + h > GW_LCD_HEIGHT) h = GW_LCD_HEIGHT - y;

    uint16_t *fb = lcd_get_active_buffer();
    for (int row = y; row < y + h; row++) {
        uint16_t *p = &fb[row * GW_LCD_WIDTH + x];
        for (int col = 0; col < w; col++) {
            p[col] = color;
        }
    }
}

void njemu_ui_draw_border(int x, int y, int w, int h, uint16_t color)
{
    if (w < 2 || h < 2) return;
    njemu_ui_fill_rect(x, y, w, 1, color);
    njemu_ui_fill_rect(x, y + h - 1, w, 1, color);
    njemu_ui_fill_rect(x, y, 1, h, color);
    njemu_ui_fill_rect(x + w - 1, y, 1, h, color);
}

void njemu_ui_darken_rect(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x >= GW_LCD_WIDTH || y >= GW_LCD_HEIGHT) return;
    if (x + w > GW_LCD_WIDTH)  w = GW_LCD_WIDTH - x;
    if (y + h > GW_LCD_HEIGHT) h = GW_LCD_HEIGHT - y;

    uint16_t *fb = lcd_get_active_buffer();
    for (int row = y; row < y + h; row++) {
        uint16_t *p = &fb[row * GW_LCD_WIDTH + x];
        for (int col = 0; col < w; col++) {
            /* Fast 25% brightness frosted glass darken (no multiplies) */
            p[col] = (uint16_t)(((p[col] >> 2) & 0x39E7u) + 0x0841u);
        }
    }
}

void njemu_ui_draw_bar(int x, int y, int w, int h, int val, int max_val,
                       uint16_t fill_c, uint16_t track_c, uint16_t border_c)
{
    if (w < 4 || h < 4 || max_val <= 0) return;
    if (val < 0) val = 0;
    if (val > max_val) val = max_val;
    njemu_ui_fill_rect(x, y, w, h, track_c);
    int inner_w = w - 2;
    int fill_w  = (inner_w * val) / max_val;
    if (fill_w > 0) {
        njemu_ui_fill_rect(x + 1, y + 1, fill_w, h - 2, fill_c);
    }
    njemu_ui_draw_border(x, y, w, h, border_c);
}

void njemu_ui_draw_scrollbar(int x, int y, int h, int total, int visible, int top)
{
    if (total <= visible || h < 12) return;
    njemu_ui_fill_rect(x, y, 4, h, curr_colors->surface_c);

    int thumb_h = (h * visible) / total;
    if (thumb_h < 10) thumb_h = 10;
    if (thumb_h > h)  thumb_h = h;

    int max_top = total - visible;
    if (top < 0) top = 0;
    if (top > max_top) top = max_top;
    int thumb_y = y + ((h - thumb_h) * top) / max_top;

    njemu_ui_fill_rect(x, thumb_y, 4, thumb_h, curr_colors->sel_c);
}

void njemu_ui_draw_text_r(int x_right, int y, const char *text, uint16_t fg, uint16_t bg, bool transparent)
{
    if (!text || !text[0]) return;
    int w = i18n_get_text_width(text, curr_lang);
    int x = x_right - w;
    if (x < 0) x = 0;
    i18n_draw_text_line((uint16_t)x, (uint16_t)y, (uint16_t)(w + 2), text, fg, bg, transparent ? 1 : 0, curr_lang);
}

void njemu_ui_draw_pill(int x, int y, int w, int h, uint16_t bg, uint16_t border, uint16_t fg, const char *text)
{
    njemu_ui_fill_rect(x, y, w, h, bg);
    njemu_ui_draw_border(x, y, w, h, border);
    if (text && text[0]) {
        int tw = i18n_get_text_width(text, curr_lang);
        int tx = x + (w - tw) / 2;
        if (tx < x + 2) tx = x + 2;
        int ty = y + (h - i18n_get_text_height()) / 2;
        i18n_draw_text_line((uint16_t)tx, (uint16_t)ty, (uint16_t)(w - 4), text, fg, bg, 1, curr_lang);
    }
}

static inline void ui_put_px(uint16_t *fb, int x, int y, uint16_t c)
{
    if ((unsigned)x < (unsigned)GW_LCD_WIDTH && (unsigned)y < (unsigned)GW_LCD_HEIGHT) {
        fb[y * GW_LCD_WIDTH + x] = c;
    }
}

/* ChronoDeck 1px-chamfered card with optional soft darkened drop shadow */
void njemu_ui_draw_card(int x, int y, int w, int h, uint16_t bg, uint16_t border, bool shadow)
{
    if (w < 6 || h < 6) {
        njemu_ui_fill_rect(x, y, w, h, bg);
        njemu_ui_draw_border(x, y, w, h, border);
        return;
    }
    if (shadow) {
        njemu_ui_darken_rect(x + 2, y + h, w - 1, 2);
        njemu_ui_darken_rect(x + w, y + 2, 2, h - 2);
    }

    /* Interior fill leaving 4 chamfered outer corner pixels untouched */
    njemu_ui_fill_rect(x + 1, y, w - 2, 1, border);
    njemu_ui_fill_rect(x + 1, y + h - 1, w - 2, 1, border);
    njemu_ui_fill_rect(x, y + 1, 1, h - 2, border);
    njemu_ui_fill_rect(x + w - 1, y + 1, 1, h - 2, border);
    njemu_ui_fill_rect(x + 1, y + 1, w - 2, h - 2, bg);

    /* Subtle inner corner bevel pixels */
    uint16_t *fb = lcd_get_active_buffer();
    ui_put_px(fb, x + 1,     y + 1,     border);
    ui_put_px(fb, x + w - 2, y + 1,     border);
    ui_put_px(fb, x + 1,     y + h - 2, border);
    ui_put_px(fb, x + w - 2, y + h - 2, border);
}

void njemu_ui_draw_chamfer_pill(int x, int y, int w, int h, uint16_t bg, uint16_t border, uint16_t fg, const char *text)
{
    if (w < 6 || h < 6) {
        njemu_ui_draw_pill(x, y, w, h, bg, border, fg, text);
        return;
    }
    njemu_ui_fill_rect(x + 1, y, w - 2, 1, border);
    njemu_ui_fill_rect(x + 1, y + h - 1, w - 2, 1, border);
    njemu_ui_fill_rect(x, y + 1, 1, h - 2, border);
    njemu_ui_fill_rect(x + w - 1, y + 1, 1, h - 2, border);
    njemu_ui_fill_rect(x + 1, y + 1, w - 2, h - 2, bg);
    if (text && text[0]) {
        int tw = i18n_get_text_width(text, curr_lang);
        int tx = x + (w - tw) / 2;
        if (tx < x + 2) tx = x + 2;
        int ty = y + (h - i18n_get_text_height()) / 2;
        i18n_draw_text_line((uint16_t)tx, (uint16_t)ty, (uint16_t)(w - 4), text, fg, bg, 1, curr_lang);
    }
}

/* ============================================================================
 * Unified CHRONO Horology Directional Triangles & Hardware Micro-Keycaps
 * ========================================================================== */

void njemu_ui_draw_tri_up(int cx, int y_top, int h, uint16_t color)
{
    for (int r = 0; r < h; r++) {
        njemu_ui_fill_rect(cx - r, y_top + r, r * 2 + 1, 1, color);
    }
}

void njemu_ui_draw_tri_down(int cx, int y_top, int h, uint16_t color)
{
    for (int r = 0; r < h; r++) {
        int span = h - 1 - r;
        njemu_ui_fill_rect(cx - span, y_top + r, span * 2 + 1, 1, color);
    }
}

void njemu_ui_draw_tri_left(int x_tip, int cy, int w, uint16_t color)
{
    for (int col = 0; col < w; col++) {
        njemu_ui_fill_rect(x_tip + col, cy - col, 1, col * 2 + 1, color);
    }
}

void njemu_ui_draw_tri_right(int x_tip, int cy, int w, uint16_t color)
{
    for (int col = 0; col < w; col++) {
        njemu_ui_fill_rect(x_tip - col, cy - col, 1, col * 2 + 1, color);
    }
}

static int dir_keycap_width(ui_dir_key_t dir)
{
    return (dir == UI_KEY_LR) ? 17 : 13;
}

static int text_keycap_width(const char *key)
{
    int kw = i18n_get_text_width(key, curr_lang) + 6;
    return (kw < 13) ? 13 : kw;
}

int njemu_ui_draw_dir_keycap(int x, int y, ui_dir_key_t dir,
                             uint16_t bg, uint16_t border, uint16_t fg)
{
    int w = dir_keycap_width(dir);
    const int h = 14;
    njemu_ui_draw_chamfer_pill(x, y, w, h, bg, border, fg, NULL);
    switch (dir) {
    case UI_KEY_UP:
        njemu_ui_draw_tri_up(x + w / 2, y + 4, 4, fg);
        break;
    case UI_KEY_DOWN:
        njemu_ui_draw_tri_down(x + w / 2, y + 5, 4, fg);
        break;
    case UI_KEY_UD:
        njemu_ui_draw_tri_up(x + w / 2, y + 3, 3, fg);
        njemu_ui_draw_tri_down(x + w / 2, y + 8, 3, fg);
        break;
    case UI_KEY_LEFT:
        njemu_ui_draw_tri_left(x + 4, y + 6, 4, fg);
        break;
    case UI_KEY_RIGHT:
        njemu_ui_draw_tri_right(x + w - 5, y + 6, 4, fg);
        break;
    case UI_KEY_LR:
    default:
        njemu_ui_draw_tri_left(x + 3, y + 7, 4, fg);
        njemu_ui_draw_tri_right(x + w - 4, y + 7, 4, fg);
        break;
    }
    return w;
}

int njemu_ui_measure_footer_dir_hint(ui_dir_key_t dir, const char *label)
{
    int w = dir_keycap_width(dir);
    if (label && label[0]) {
        w += 3 + i18n_get_text_width(label, curr_lang);
    }
    return w;
}

int njemu_ui_measure_footer_key_hint(const char *key, const char *label)
{
    int w = text_keycap_width(key);
    if (label && label[0]) {
        w += 3 + i18n_get_text_width(label, curr_lang);
    }
    return w;
}

int njemu_ui_draw_footer_dir_hint(int x, int y, ui_dir_key_t dir,
                                  const char *label, bool accent, uint16_t bar_bg)
{
    (void)accent;
    uint16_t kbg = curr_colors->surface_c;
    uint16_t kbd = curr_colors->border_c;
    uint16_t kfg = curr_colors->sel_c;
    int kw = njemu_ui_draw_dir_keycap(x, y, dir, kbg, kbd, kfg);
    if (label && label[0]) {
        int lw = i18n_get_text_width(label, curr_lang);
        i18n_draw_text_line((uint16_t)(x + kw + 3), (uint16_t)(y + 1), (uint16_t)(lw + 2),
                            label, curr_colors->text_c, bar_bg, 1, curr_lang);
        return x + kw + 3 + lw;
    }
    return x + kw;
}

int njemu_ui_draw_footer_key_hint(int x, int y, const char *key,
                                  const char *label, bool accent, uint16_t bar_bg)
{
    (void)accent;
    int kw = text_keycap_width(key);
    uint16_t kbg = curr_colors->surface_c;
    uint16_t kbd = curr_colors->border_c;
    uint16_t kfg = curr_colors->sel_c;
    njemu_ui_draw_chamfer_pill(x, y, kw, 14, kbg, kbd, kfg, key);
    if (label && label[0]) {
        int lw = i18n_get_text_width(label, curr_lang);
        i18n_draw_text_line((uint16_t)(x + kw + 3), (uint16_t)(y + 1), (uint16_t)(lw + 2),
                            label, curr_colors->text_c, bar_bg, 1, curr_lang);
        return x + kw + 3 + lw;
    }
    return x + kw;
}

void njemu_ui_draw_val_r(int x_right, int y, const char *val,
                         uint16_t fg, uint16_t arr_c, uint16_t bg)
{
    if (!val || !val[0]) return;
    size_t len = strlen(val);
    if (len >= 4 && val[0] == '<' && val[len - 1] == '>') {
        const char *s = val + 1;
        const char *e = val + len - 1;
        while (s < e && *s == ' ') s++;
        while (e > s && *(e - 1) == ' ') e--;
        char inner[40];
        size_t n = (size_t)(e - s);
        if (n >= sizeof(inner)) n = sizeof(inner) - 1;
        memcpy(inner, s, n);
        inner[n] = '\0';

        int tw = i18n_get_text_width(inner, curr_lang);
        njemu_ui_draw_tri_right(x_right - 1, y + 5, 3, arr_c);
        njemu_ui_draw_text_r(x_right - 7, y, inner, fg, bg, true);
        njemu_ui_draw_tri_left(x_right - 7 - tw - 7, y + 5, 3, arr_c);
    } else if (len >= 2 && val[len - 1] == '>' && val[len - 2] == ' ') {
        const char *e = val + len - 1;
        while (e > val && *(e - 1) == ' ') e--;
        char inner[40];
        size_t n = (size_t)(e - val);
        if (n >= sizeof(inner)) n = sizeof(inner) - 1;
        memcpy(inner, val, n);
        inner[n] = '\0';

        njemu_ui_draw_tri_right(x_right - 1, y + 5, 3, arr_c);
        njemu_ui_draw_text_r(x_right - 7, y, inner, fg, bg, true);
    } else {
        njemu_ui_draw_text_r(x_right, y, val, fg, bg, true);
    }
}

/* 1-bit 16x12 procedural hardware & OS pixel-art icons (192 bytes in Bank 2 IntFlash) */
static const uint16_t ui_icons_16x12[UI_ICON_COUNT][12] = {
    [UI_ICON_NES] = { /* Classic rectangular NES controller */
        0x0000, 0x7FFE, 0x8001, 0x8001, 0x906D, 0xB86D,
        0x9001, 0x8361, 0x8001, 0x8001, 0x7FFE, 0x0000
    },
    [UI_ICON_CPS1] = { /* Capcom arcade balltop fightstick + deck */
        0x1C00, 0x3E00, 0x3E00, 0x1C00, 0x0800, 0x0866,
        0x3FFC, 0x4002, 0xBC6A, 0x8001, 0x7FFE, 0x0000
    },
    [UI_ICON_MVS] = { /* SNK Neo Geo MVS 4-button arcade arc */
        0x7FFE, 0x8001, 0x8661, 0x8661, 0xB00D, 0xB00D,
        0x8001, 0xBFFD, 0x9249, 0x8001, 0x7FFE, 0x0000
    },
    [UI_ICON_SNES] = { /* Super NES dogbone controller with L/R & 4-face diamond */
        0x0000, 0x3C3C, 0x7FFE, 0x8001, 0x9011, 0xB829,
        0x9011, 0x8241, 0x8001, 0x7C3E, 0x381C, 0x0000
    },
    [UI_ICON_GEN] = { /* Sega Genesis crescent pad with ascending A-B-C arc */
        0x0000, 0x1FF8, 0x2004, 0x43C2, 0x9019, 0xB861,
        0x9181, 0x8001, 0x4002, 0x5C3A, 0x381C, 0x0000
    },
    [UI_ICON_FAV] = { /* 5-point Star */
        0x0180, 0x0180, 0x03C0, 0x3FFC, 0x1FF8, 0x0FF0,
        0x07E0, 0x0FF0, 0x1E78, 0x381C, 0x2004, 0x0000
    },
    [UI_ICON_DECK] = { /* Quick Deck cards + sliders */
        0x0000, 0x7E7E, 0x4242, 0x4242, 0x7E7E, 0x0000,
        0x7FFE, 0x5C02, 0x7FFE, 0x7F3E, 0x0000, 0x0000
    },
    [UI_ICON_WATCH] = { /* Retro Watch face */
        0x07E0, 0x1818, 0x2184, 0x4182, 0x4182, 0x41F2,
        0x4002, 0x4002, 0x2004, 0x1818, 0x07E0, 0x0000
    },
};

void njemu_ui_draw_icon16x12(int x, int y, ui_icon_id_t icon, uint16_t color)
{
    if ((unsigned)icon >= (unsigned)UI_ICON_COUNT) return;
    uint16_t *fb = lcd_get_active_buffer();
    const uint16_t *rows = ui_icons_16x12[icon];
    for (int r = 0; r < 12; r++) {
        int dy = y + r;
        if ((unsigned)dy >= (unsigned)GW_LCD_HEIGHT) continue;
        uint16_t bits = rows[r];
        uint16_t *dst = &fb[dy * GW_LCD_WIDTH];
        for (int c = 0; c < 16; c++) {
            if (bits & (0x8000u >> c)) {
                int dx = x + c;
                if ((unsigned)dx < (unsigned)GW_LCD_WIDTH) {
                    dst[dx] = color;
                }
            }
        }
    }
}

/* Beveled procedural 7-segment LCD digit renderer for Watch Mode */
static void draw_h_seg(int x, int y, int len, int thick, uint16_t c)
{
    if (len < 4 || thick < 2) return;
    for (int r = 0; r < thick; r++) {
        int inset = (r == 0 || r == thick - 1) ? 1 : 0;
        njemu_ui_fill_rect(x + inset, y + r, len - inset * 2, 1, c);
    }
}

static void draw_v_seg(int x, int y, int len, int thick, uint16_t c)
{
    if (len < 4 || thick < 2) return;
    for (int col = 0; col < thick; col++) {
        int inset = (col == 0 || col == thick - 1) ? 1 : 0;
        njemu_ui_fill_rect(x + col, y + inset, 1, len - inset * 2, c);
    }
}

void njemu_ui_draw_7seg_digit(int x, int y, int w, int h, int digit, uint16_t on_c, uint16_t off_c)
{
    /* Bits: 0=A(top), 1=B(tr), 2=C(br), 3=D(bot), 4=E(bl), 5=F(tl), 6=G(mid) */
    static const uint8_t seg_mask[10] = {
        0x3Fu, 0x06u, 0x5Bu, 0x4Fu, 0x66u, 0x6Du, 0x7Du, 0x07u, 0x7Fu, 0x6Fu
    };
    uint8_t m = (digit >= 0 && digit <= 9) ? seg_mask[digit] : 0u;
    int t = (w >= 28) ? 6 : 3;
    int g = (w >= 28) ? 2 : 1;
    int hlen = w - 2 * t;
    int mid_y = y + (h - t) / 2;
    int vlen_top = (mid_y - (y + t)) - g;
    int vlen_bot = ((y + h - t) - (mid_y + t)) - g;

    draw_h_seg(x + t,         y,                 hlen, t, (m & 0x01u) ? on_c : off_c); /* A */
    draw_v_seg(x + w - t,     y + t + (g / 2),   vlen_top, t, (m & 0x02u) ? on_c : off_c); /* B */
    draw_v_seg(x + w - t,     mid_y + t + (g/2), vlen_bot, t, (m & 0x04u) ? on_c : off_c); /* C */
    draw_h_seg(x + t,         y + h - t,         hlen, t, (m & 0x08u) ? on_c : off_c); /* D */
    draw_v_seg(x,             mid_y + t + (g/2), vlen_bot, t, (m & 0x10u) ? on_c : off_c); /* E */
    draw_v_seg(x,             y + t + (g / 2),   vlen_top, t, (m & 0x20u) ? on_c : off_c); /* F */
    draw_h_seg(x + t,         mid_y,             hlen, t, (m & 0x40u) ? on_c : off_c); /* G */
}

/* ============================================================================
 * Platform Signature Identity & Display-Layer ROM Title Cleaner
 * ========================================================================== */

#define UI_RGB565(R, G, B) ((uint16_t)((((R) & 0xF8u) << 8) | (((G) & 0xFCu) << 3) | ((B) >> 3)))

uint16_t njemu_emu_accent_color(emu_id_t emu_id)
{
    switch (emu_id) {
    case EMU_ID_NES:  return UI_RGB565(239, 68,  68);  /* NES Crimson */
    case EMU_ID_CPS1: return UI_RGB565(245, 158, 11);  /* CPS-1 Arcade Amber */
    case EMU_ID_MVS:  return UI_RGB565(56,  189, 248); /* Neo Geo MVS Cyan */
    case EMU_ID_SNES: return UI_RGB565(167, 139, 250); /* Super NES Violet */
    case EMU_ID_GEN:  return UI_RGB565(59,  130, 246); /* Sega Genesis Cobalt */
    default:          return curr_colors->sel_c;       /* Favorites / Theme Accent */
    }
}

ui_icon_id_t njemu_emu_icon_id(emu_id_t emu_id)
{
    switch (emu_id) {
    case EMU_ID_NES:  return UI_ICON_NES;
    case EMU_ID_CPS1: return UI_ICON_CPS1;
    case EMU_ID_MVS:  return UI_ICON_MVS;
    case EMU_ID_SNES: return UI_ICON_SNES;
    case EMU_ID_GEN:  return UI_ICON_GEN;
    default:          return UI_ICON_FAV;
    }
}

const char *njemu_emu_full_name(emu_id_t emu_id)
{
    bool jp = odroid_settings_console_region_jp_get();
    switch (emu_id) {
    case EMU_ID_NES:  return jp ? "FAMICOM" : "NINTENDO NES";
    case EMU_ID_CPS1: return "CAPCOM CPS-1";
    case EMU_ID_MVS:  return "NEO GEO MVS";
    case EMU_ID_SNES: return jp ? "SUPER FAMICOM" : "SUPER NES";
    case EMU_ID_GEN:  return jp ? "MEGA DRIVE" : "SEGA GENESIS";
    default:          return TR(TXT_FAVORITES);
    }
}

const char *njemu_emu_short_tag(emu_id_t emu_id)
{
    bool jp = odroid_settings_console_region_jp_get();
    switch (emu_id) {
    case EMU_ID_NES:  return jp ? "FC" : "NES";
    case EMU_ID_CPS1: return "CPS1";
    case EMU_ID_MVS:  return "MVS";
    case EMU_ID_SNES: return jp ? "SFC" : "SNES";
    case EMU_ID_GEN:  return jp ? "MD" : "GEN";
    default:          return "*";
    }
}

static bool ci_contains(const char *hay, const char *needle)
{
    if (!hay || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) return true;
    }
    return false;
}

static const char *ci_strstr(const char *hay, const char *needle)
{
    if (!hay || !needle || !needle[0]) return NULL;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) return p;
    }
    return NULL;
}

static bool classify_paren_tag(const char *tag, size_t len, const char **region_out)
{
    char tmp[32];
    if (len >= sizeof(tmp)) len = sizeof(tmp) - 1;
    memcpy(tmp, tag, len);
    tmp[len] = '\0';

    if (ci_contains(tmp, "usa") || (len == 1 && (tmp[0] == 'U' || tmp[0] == 'u'))) {
        if (region_out && !*region_out) *region_out = "US";
        return true;
    }
    if (ci_contains(tmp, "europe") || (len == 1 && (tmp[0] == 'E' || tmp[0] == 'e'))) {
        if (region_out && !*region_out) *region_out = "EU";
        return true;
    }
    if (ci_contains(tmp, "japan") || (len == 1 && (tmp[0] == 'J' || tmp[0] == 'j'))) {
        if (region_out && !*region_out) *region_out = "JP";
        return true;
    }
    if (ci_contains(tmp, "world") || (len == 1 && (tmp[0] == 'W' || tmp[0] == 'w'))) {
        if (region_out && !*region_out) *region_out = "W";
        return true;
    }
    if (ci_contains(tmp, "prg") || ci_contains(tmp, "rev") || ci_contains(tmp, "korea") ||
        ci_contains(tmp, "beta") || ci_contains(tmp, "proto") || ci_contains(tmp, "unl")) {
        return true;
    }
    return false;
}

static void trim_trailing_junk(char *s)
{
    size_t len = strlen(s);
    while (len > 0) {
        char c = s[len - 1];
        if (c == ' ' || c == '\t' || c == '-' || c == '_' || c == '.') {
            s[--len] = '\0';
        } else {
            break;
        }
    }
}

void njemu_clean_rom_title(const char *raw, char *out, size_t out_sz, rom_title_meta_t *meta)
{
    if (!out || out_sz == 0) return;
    if (meta) {
        meta->is_invincible = false;
        meta->is_modified   = false;
        meta->region        = NULL;
    }
    if (!raw || !raw[0]) {
        out[0] = '\0';
        return;
    }

    char buf[96];
    snprintf(buf, sizeof(buf), "%s", raw);

    bool is_inv = ci_contains(buf, "invincible");
    bool is_mod = ci_contains(buf, "_modified");
    if (meta) {
        meta->is_invincible = is_inv;
        meta->is_modified   = is_mod;
    }

    /* Truncate duplicated archive suffixes like ".zip.Cross Fire (J)-invincible" */
    const char *zip_pos = ci_strstr(buf, ".zip");
    if (zip_pos) {
        buf[zip_pos - buf] = '\0';
    }

    /* Strip trailing invincible / modified hack suffixes */
    const char *inv_pos = ci_strstr(buf, "invincible");
    if (inv_pos && inv_pos > buf) {
        size_t cut = (size_t)(inv_pos - buf);
        if (cut > 0 && (buf[cut - 1] == '.' || buf[cut - 1] == '-' || buf[cut - 1] == '_' || buf[cut - 1] == ' ')) {
            cut--;
        }
        buf[cut] = '\0';
    }
    const char *mod_pos = ci_strstr(buf, "_modified");
    if (mod_pos && mod_pos > buf) {
        buf[mod_pos - buf] = '\0';
    }

    trim_trailing_junk(buf);

    /* Strip trailing metadata tags in (...) and [...] */
    bool changed = true;
    while (changed) {
        changed = false;
        trim_trailing_junk(buf);
        size_t len = strlen(buf);
        if (len < 3) break;

        if (buf[len - 1] == ']') {
            char *open = strrchr(buf, '[');
            if (open) {
                *open = '\0';
                changed = true;
                continue;
            }
        }
        if (buf[len - 1] == ')') {
            char *open = strrchr(buf, '(');
            if (open) {
                const char *reg = NULL;
                if (classify_paren_tag(open + 1, (size_t)(&buf[len - 1] - (open + 1)), &reg)) {
                    if (meta && reg && !meta->region) meta->region = reg;
                    *open = '\0';
                    changed = true;
                    continue;
                }
            }
        }
    }

    trim_trailing_junk(buf);

    if (buf[0] == '\0') {
        snprintf(out, out_sz, "%s", raw);
    } else {
        snprintf(out, out_sz, "%s", buf);
    }
}

/* ============================================================================
 * Accelerating NJEMU Key-Repeat Controller (No HAL_Delay(50) Stutter)
 * ========================================================================== */

static const uint8_t ui_poll_order[] = {
    GW_BTN_POWER, GW_BTN_PAUSE, GW_BTN_B, GW_BTN_A,
    GW_BTN_SELECT, GW_BTN_START, GW_BTN_GAME, GW_BTN_TIME,
    GW_BTN_UP, GW_BTN_DOWN, GW_BTN_LEFT, GW_BTN_RIGHT
};

static bool key_is_repeatable(int k)
{
    return (k == GW_BTN_UP || k == GW_BTN_DOWN ||
            k == GW_BTN_LEFT || k == GW_BTN_RIGHT ||
            k == GW_BTN_SELECT || k == GW_BTN_START);
}

void njemu_input_init(njemu_input_t *in, bool wait_release)
{
    in->held_key     = -1;
    in->press_ms     = 0;
    in->last_fire_ms = 0;
    in->wait_release = wait_release;
}

int njemu_input_poll(njemu_input_t *in, odroid_gamepad_state_t *js_out)
{
    odroid_gamepad_state_t js;
    odroid_input_read_gamepad(&js);
    if (js_out) *js_out = js;

    if (in->wait_release) {
        if (js.bitmask == 0) {
            in->wait_release = false;
        }
        return -1;
    }

    uint32_t now = get_elapsed_time();

    if (in->held_key >= 0) {
        if (!js.values[in->held_key]) {
            in->held_key = -1;
        } else if (key_is_repeatable(in->held_key)) {
            uint32_t held_ms  = now - in->press_ms;
            uint32_t since_ms = now - in->last_fire_ms;
            uint32_t period   = (held_ms >= 600u) ? 45u : 110u;
            if (held_ms >= 180u && since_ms >= period) {
                in->last_fire_ms = now;
                return in->held_key;
            }
            return -1;
        } else {
            return -1;
        }
    }

    for (size_t i = 0; i < sizeof(ui_poll_order) / sizeof(ui_poll_order[0]); i++) {
        int k = ui_poll_order[i];
        if (js.values[k]) {
            in->held_key     = (int8_t)k;
            in->press_ms     = now;
            in->last_fire_ms = now;
            return k;
        }
    }
    return -1;
}

/* ============================================================================
 * Visual Zelda Game & Watch Controller Keymap Overlay (TIME Button)
 * ========================================================================== */

static void format_short_rtc(uint32_t packed, char *out, size_t len)
{
    if (packed == 0u) {
        snprintf(out, len, "%s", TR(TXT_SAVED));
        return;
    }
    unsigned mon = (packed >> 22) & 0x0Fu;
    unsigned day = (packed >> 17) & 0x1Fu;
    unsigned hr  = (packed >> 12) & 0x1Fu;
    unsigned min = (packed >> 6)  & 0x3Fu;
    snprintf(out, len, "%02u-%02u %02u:%02u", mon, day, hr, min);
}

static void draw_round_btn(int cx, int cy, int r, uint16_t fill, uint16_t border)
{
    uint16_t *fb = lcd_get_active_buffer();
    int r2_out = r * r + r / 2;
    int r2_in  = (r - 1) * (r - 1) + (r - 1) / 2;
    for (int dy = -r; dy <= r; dy++) {
        int py = cy + dy;
        if ((unsigned)py >= (unsigned)GW_LCD_HEIGHT) continue;
        uint16_t *row = &fb[py * GW_LCD_WIDTH];
        for (int dx = -r; dx <= r; dx++) {
            int px = cx + dx;
            if ((unsigned)px >= (unsigned)GW_LCD_WIDTH) continue;
            int d2 = dx * dx + dy * dy;
            if (d2 <= r2_in) {
                row[px] = fill;
            } else if (d2 <= r2_out) {
                row[px] = border;
            }
        }
    }
}

static void draw_oval_btn(int x, int y, int w, int h, uint16_t fill)
{
    if (w < 4 || h < 3) return;
    njemu_ui_fill_rect(x + 1, y, w - 2, h, fill);
    njemu_ui_fill_rect(x, y + 1, w, h - 2, fill);
}

static const retro_emulator_file_t *s_help_preview_file = NULL;

void njemu_draw_help_overlay_frame(bool in_game, emu_id_t emu_id)
{
    const int bx = 8, by = 10, bw = 304, bh = 220;
    uint16_t panel_bg  = curr_colors->surface_c;
    uint16_t alt_bg    = curr_colors->alt_c;
    uint16_t hdr_bg    = curr_colors->main_c;
    uint16_t bg_c      = curr_colors->bg_c;
    uint16_t border_c  = curr_colors->border_c;
    uint16_t text_c    = curr_colors->text_c;
    uint16_t accent    = curr_colors->sel_c;
    uint16_t muted     = curr_colors->dis_c;
    uint16_t badge_s_c = curr_colors->badge_s_c;

    /* NEVER call *_fe_* overlay functions (0x2404bxxx) unless that exact emulator
     * overlay is actually loaded and running in AXI SRAM! When previewing from the
     * Game List / Home Drawer (ACTIVE_FILE == NULL), read persisted per-ROM settings
     * safely from Bank 2 odroid_settings_rom_get() instead. */
    bool overlay_live = (in_game && ACTIVE_FILE != NULL && emu_id_for_file(ACTIVE_FILE) == emu_id);
    const retro_emulator_file_t *pfile = overlay_live ? ACTIVE_FILE : s_help_preview_file;
    const rom_config_t *prc = pfile ? odroid_settings_rom_get(pfile->id) : NULL;
    bool prc_valid = (prc && (prc->flags & ROM_FLAG_CONFIGURED));

    uint16_t sys_c = in_game ? njemu_emu_accent_color(emu_id) : accent;
    ui_icon_id_t sys_icon = in_game ? njemu_emu_icon_id(emu_id) : UI_ICON_DECK;

    char title[48];
    const char *lcd_tag = "DECK";
    const char *r_dpad  = TR(TXT_KM_MOVE);
    const char *r_sel   = "Select";
    const char *r_sta   = "Start";
    const char *r_game  = "Start";
    const char *r_time  = "Select";
    const char *r_pause = TR(TXT_KM_MENU);
    const char *r_a     = "A";
    const char *r_b     = "B";
    uint8_t turbo_mask  = 0u;
    if (overlay_live) {
        turbo_mask = odroid_settings_turbo_mask_get();
    } else if (in_game && prc_valid) {
        turbo_mask = (uint8_t)((prc->turbo_cfg & 3u) | ((prc->turbo_ext & 0x0Fu) << 2));
    }

    if (!in_game) {
        snprintf(title, sizeof(title), "%s", TR(TXT_KM_TITLE_OS));
        lcd_tag = "CHRONO";
        r_dpad  = TR(TXT_KM_NAV);
        r_sel   = TR(TXT_K_OPTIONS);
        r_sta   = TR(TXT_K_START);
        r_game  = TR(TXT_K_HOME);
        r_time  = TR(TXT_K_WATCH);
        r_pause = TR(TXT_K_HUB);
        r_a     = TR(TXT_K_START);
        r_b     = TR(TXT_K_HOME);
    } else if (emu_id == EMU_ID_GEN) {
        static const char * const pr_names[4] = { "Action 3B", "ABC 3B", "6-Btn", "Alt 3B" };
        static const char * const map[4][6] = {
            /* B, A, SEL, STA, GAME, TIME */
            { "MD B", "MD C", "MD A", "Start", "MD A", "Start" },
            { "MD A", "MD B", "MD C", "Start", "MD C", "Start" },
            { "MD B", "MD C", "MD A", "MD Y",  "MD X", "MD Z"  },
            { "MD C", "MD B", "MD A", "Start", "Mode", "Start" },
        };
        uint8_t pr = overlay_live ? (gen_fe_get_preset() & 3u)
                                  : (prc_valid ? ((prc->video_cfg >> 2) & 3u) : 0u);
        snprintf(title, sizeof(title), "%s  [%s]", njemu_emu_full_name(EMU_ID_GEN), pr_names[pr]);
        lcd_tag = odroid_settings_console_region_jp_get() ? "MD" : "GENESIS";
        r_b = map[pr][0]; r_a = map[pr][1]; r_sel = map[pr][2];
        r_sta = map[pr][3]; r_game = map[pr][4]; r_time = map[pr][5];
    } else if (emu_id == EMU_ID_SNES) {
        static const char * const pr_names[4] = { "Action", "RPG", "Shooter", "4-Face" };
        static const char * const map[4][6] = {
            { "Y", "B", "X",   "A",   "R",   "Start" },
            { "B", "A", "Sel", "Sta", "Y",   "X"     },
            { "Y", "B", "L",   "R",   "A",   "Start" },
            { "Y", "B", "X",   "A",   "Sel", "Start" },
        };
        uint8_t pr = overlay_live ? (snes_fe_get_preset() & 3u)
                                  : (prc_valid ? ((prc->video_cfg >> 2) & 3u) : 0u);
        snprintf(title, sizeof(title), "%s  [%s]", njemu_emu_full_name(EMU_ID_SNES), pr_names[pr]);
        lcd_tag = njemu_emu_short_tag(EMU_ID_SNES);
        r_b = map[pr][0]; r_a = map[pr][1]; r_sel = map[pr][2];
        r_sta = map[pr][3]; r_game = map[pr][4]; r_time = map[pr][5];
    } else if (emu_id == EMU_ID_MVS) {
        bool sw = overlay_live ? mvs_fe_get_swap_ab()
                               : (prc_valid ? ((prc->flags & ROM_FLAG_SWAP_AB) != 0u) : false);
        snprintf(title, sizeof(title), "NEO GEO MVS  [4-Btn]");
        lcd_tag = "MVS";
        r_b = sw ? "MVS B" : "MVS A";
        r_a = sw ? "MVS A" : "MVS B";
        r_sel = "MVS C"; r_sta = "MVS D";
        r_game = "1P Sta"; r_time = "Coin";
    } else if (emu_id == EMU_ID_CPS1) {
        bool sw = overlay_live ? cps1_fe_get_swap_ab()
                               : (prc_valid ? ((prc->flags & ROM_FLAG_SWAP_AB) != 0u) : false);
        uint8_t gt = overlay_live ? odroid_settings_cps1_gametime_mode_get()
                                  : (prc_valid ? ((prc->turbo_cfg >> 5) & 3u)
                                               : odroid_settings_cps1_gametime_mode_get());
        bool is_dial = false;
        uint8_t dial_mode = 0u;
        if (overlay_live) {
            is_dial = cps1_fe_is_dial();
            dial_mode = cps1_fe_get_dial_mode();
        } else if (pfile && pfile->address && pfile->size >= sizeof(cps1_xip_header_t)) {
            const cps1_xip_header_t *hdr = (const cps1_xip_header_t *)pfile->address;
            if (hdr->magic == CPS1X_MAGIC && (hdr->flags & CPS1X_FLAG_INPUT_DIAL)) {
                is_dial = true;
                dial_mode = (prc_valid && (prc->flags & ROM_FLAG_DIAL_AUTO)) ? 1u : 0u;
            }
        }
        snprintf(title, sizeof(title), "CAPCOM CPS-1  [Arcade]");
        lcd_tag = "CPS-1";
        r_b = sw ? "Btn 2" : "Btn 1";
        r_a = sw ? "Btn 1" : "Btn 2";
        r_sel = "Coin"; r_sta = "1P Sta";
        if (is_dial && dial_mode == 0) {
            r_game = "Dial CW"; r_time = "Dial CCW";
        } else if (gt == 0) { r_game = "B3 / AB"; r_time = "Turbo 1"; }
        else if (gt == 1)   { r_game = "A+B";     r_time = "Turbo 1"; }
        else if (gt == 2)   { r_game = "Btn 3";   r_time = "Turbo 1"; }
        else                { r_game = "Turbo 1"; r_time = "Turbo 2"; }
    } else {
        bool sw = overlay_live ? nes_fe_get_swap_ab()
                               : (prc_valid ? ((prc->flags & ROM_FLAG_SWAP_AB) != 0u) : false);
        bool gt = overlay_live ? (odroid_settings_nes_gametime_mode_get() != 0)
                               : (prc_valid ? (((prc->turbo_cfg >> 5) & 3u) != 0u)
                                            : (odroid_settings_nes_gametime_mode_get() != 0));
        bool jp = odroid_settings_console_region_jp_get();
        snprintf(title, sizeof(title), "%s  [Gamepad]", njemu_emu_full_name(EMU_ID_NES));
        lcd_tag = njemu_emu_short_tag(EMU_ID_NES);
        r_b = sw ? (jp ? "FC A" : "NES A") : (jp ? "FC B" : "NES B");
        r_a = sw ? (jp ? "FC B" : "NES B") : (jp ? "FC A" : "NES A");
        r_sel = "Select"; r_sta = "Start";
        r_game = gt ? TR(TXT_TURBO_A) : "Start";
        r_time = gt ? TR(TXT_TURBO_B) : "Select";
    }

    /* Outer chamfered ChronoDeck card */
    njemu_ui_draw_card(bx, by, bw, bh, panel_bg, border_c, true);
    njemu_ui_fill_rect(bx + 1, by + 1, bw - 2, 20, hdr_bg);
    njemu_ui_fill_rect(bx + 1, by + 21, bw - 2, 2, sys_c);
    njemu_ui_draw_icon16x12(bx + 8, by + 5, sys_icon, sys_c);
    i18n_draw_text_line(bx + 30, by + 5, bw - 38, title, curr_colors->sel_fg_c, hdr_bg, 1, curr_lang);

    /* Procedural Zelda Game & Watch Handheld Silhouette (146x88, exact ~1.66:1 aspect ratio)
     * Matches physical Zelda G&W faceplate:
     *   Left:   G&W emblem (top-left) + D-Pad (lower-left)
     *   Center: Raised bezel + 4:3 LCD + Nintendo badge (no buttons below LCD)
     *   Right:  GAME / TIME / PAUSE stacked vertically (top-right),
     *           SELECT & START side-by-side capsule directly above B & A,
     *           B & A parallel round red buttons at bottom-right,
     *           POWER side button nub on upper-right edge. */
    const int gx = 72, gy = 54, gw = 146, gh = 88;
    njemu_ui_draw_card(gx, gy, gw, gh, hdr_bg, accent, false);
    njemu_ui_draw_border(gx + 3, gy + 3, gw - 6, gh - 6, border_c);

    /* Right-edge physical POWER side button nub */
    njemu_ui_fill_rect(gx + gw, gy + 2, 3, 6, accent);

    /* Top-left decorative GAME & WATCH square faceplate badge */
    njemu_ui_draw_border(gx + 10, gy + 11, 16, 14, border_c);
    njemu_ui_fill_rect(gx + 13, gy + 14, 10, 1, muted);
    njemu_ui_fill_rect(gx + 16, gy + 17, 4,  1, muted);
    njemu_ui_fill_rect(gx + 12, gy + 20, 12, 1, muted);

    /* Center raised bezel + miniature 4:3 LCD screen + Nintendo oval below LCD */
    njemu_ui_draw_border(gx + 35, gy + 6, 70, 76, border_c);
    const int sx = gx + 39, sy = gy + 14, sw = 62, sh = 50;
    njemu_ui_fill_rect(sx, sy, sw, sh, bg_c);
    njemu_ui_draw_border(sx, sy, sw, sh, border_c);
    njemu_ui_draw_icon16x12(sx + (sw - 16) / 2, sy + 11, sys_icon, sys_c);
    {
        int tw = i18n_get_text_width(lcd_tag, curr_lang);
        i18n_draw_text_line((uint16_t)(sx + (sw - tw) / 2), (uint16_t)(sy + 29),
                            (uint16_t)(sw - 4), lcd_tag, text_c, bg_c, 1, curr_lang);
    }
    njemu_ui_draw_border(gx + 60, gy + 70, 20, 6, border_c);

    /* Physical D-Pad (lower-left of faceplate, aligned with SEL/STA & B/A) */
    njemu_ui_fill_rect(gx + 9,  gy + 59, 18, 6, text_c);
    njemu_ui_fill_rect(gx + 15, gy + 53, 6, 18, text_c);
    njemu_ui_fill_rect(gx + 17, gy + 61, 2,  2, hdr_bg);

    /* Physical GAME / TIME / PAUSE oval pills (top-right vertical stack, inner-right) */
    uint16_t c_game = (turbo_mask & TURBO_PHYS_GAME) ? badge_s_c : text_c;
    uint16_t c_time = (turbo_mask & TURBO_PHYS_TIME) ? badge_s_c : text_c;
    draw_oval_btn(gx + 111, gy + 8,  14, 5, c_game);
    draw_oval_btn(gx + 111, gy + 17, 14, 5, c_time);
    draw_oval_btn(gx + 111, gy + 26, 14, 5, accent);

    /* Physical SELECT & START horizontal pills in shared capsule directly ABOVE B & A */
    uint16_t c_sel = (turbo_mask & TURBO_PHYS_SELECT) ? badge_s_c : text_c;
    uint16_t c_sta = (turbo_mask & TURBO_PHYS_START)  ? badge_s_c : text_c;
    njemu_ui_fill_rect(gx + 109, gy + 51, 33, 9, bg_c);
    njemu_ui_draw_border(gx + 109, gy + 51, 33, 9, border_c);
    draw_oval_btn(gx + 112, gy + 53, 11, 5, c_sel);
    draw_oval_btn(gx + 128, gy + 53, 11, 5, c_sta);

    /* Physical B & A round buttons at bottom-right (parallel horizontal pair directly below SEL & STA) */
    const uint16_t gw_red = UI_RGB565(220, 56, 56);
    uint16_t c_b = (turbo_mask & TURBO_PHYS_B) ? badge_s_c : gw_red;
    uint16_t c_a = (turbo_mask & TURBO_PHYS_A) ? badge_s_c : gw_red;
    draw_round_btn(gx + 117, gy + 70, 5, c_b, text_c);
    draw_round_btn(gx + 133, gy + 70, 5, c_a, text_c);

    /* Leader lines & crisp Left / Right / Bottom callouts (zero crossings) */
    /* Left: D-PAD */
    i18n_draw_text_line(bx + 6, gy + 55, 44, TR(TXT_KM_DPAD), accent, panel_bg, 1, curr_lang);
    njemu_ui_fill_rect(bx + 42, gy + 62, (gx + 9) - (bx + 42), 1, border_c);
    i18n_draw_text_line(bx + 6, gy + 69, 58, r_dpad, text_c, panel_bg, 1, curr_lang);

    /* Right column: PWR (side edge), GAME, TIME, PAUSE, SELECT, START */
    const int rx = gx + gw + 8;
    const int rw = (bx + bw - 6) - rx;
    char s_pwr[20], s_g[20], s_t[20], s_p[20], s_sel[20], s_sta[20], s_b[20], s_a[20];
    snprintf(s_pwr, sizeof(s_pwr), "PWR:%s", in_game ? TR(TXT_KM_SAVE_SLP) : TR(TXT_SLEEP));
    snprintf(s_g,   sizeof(s_g),   "G:%s",   r_game);
    snprintf(s_t,   sizeof(s_t),   "T:%s",   r_time);
    snprintf(s_p,   sizeof(s_p),   "P:%s",   r_pause);
    snprintf(s_sel, sizeof(s_sel), "SEL:%s", r_sel);
    snprintf(s_sta, sizeof(s_sta), "STA:%s", r_sta);
    snprintf(s_b,   sizeof(s_b),   "B: %s",  r_b);
    snprintf(s_a,   sizeof(s_a),   "A: %s",  r_a);

    /* PWR side nub -> top-right row */
    njemu_ui_fill_rect(gx + gw + 1, gy - 11, 1, 13, border_c);
    njemu_ui_fill_rect(gx + gw + 1, gy - 11, rx - (gx + gw + 1) - 2, 1, border_c);
    /* GAME -> Row 1 */
    njemu_ui_fill_rect(gx + 125, gy + 10, rx - (gx + 125) - 2, 1, border_c);
    /* TIME -> Row 2 */
    njemu_ui_fill_rect(gx + 125, gy + 19, 11, 1, border_c);
    njemu_ui_fill_rect(gx + 136, gy + 19, 1,  7, border_c);
    njemu_ui_fill_rect(gx + 136, gy + 26, rx - (gx + 136) - 2, 1, border_c);
    /* PAUSE -> Row 3 */
    njemu_ui_fill_rect(gx + 125, gy + 28, 6,  1, border_c);
    njemu_ui_fill_rect(gx + 131, gy + 28, 1, 14, border_c);
    njemu_ui_fill_rect(gx + 131, gy + 42, rx - (gx + 131) - 2, 1, border_c);
    /* SELECT (top exit through open gap above capsule) -> Row 4 */
    njemu_ui_fill_rect(gx + 117, gy + 47, 1,  4, border_c);
    njemu_ui_fill_rect(gx + 117, gy + 47, 34, 1, border_c);
    njemu_ui_fill_rect(gx + 151, gy + 47, 1, 11, border_c);
    njemu_ui_fill_rect(gx + 151, gy + 58, rx - (gx + 151) - 2, 1, border_c);
    /* START (right exit outside handheld) -> Row 5 */
    njemu_ui_fill_rect(gx + 142, gy + 55, 6,  1, border_c);
    njemu_ui_fill_rect(gx + 148, gy + 55, 1, 19, border_c);
    njemu_ui_fill_rect(gx + 148, gy + 74, rx - (gx + 148) - 2, 1, border_c);

    i18n_draw_text_line(rx, gy - 17, rw, s_pwr, muted, panel_bg, 1, curr_lang);
    i18n_draw_text_line(rx, gy + 4,  rw, s_g,   (turbo_mask & TURBO_PHYS_GAME)   ? badge_s_c : text_c, panel_bg, 1, curr_lang);
    i18n_draw_text_line(rx, gy + 20, rw, s_t,   (turbo_mask & TURBO_PHYS_TIME)   ? badge_s_c : text_c, panel_bg, 1, curr_lang);
    i18n_draw_text_line(rx, gy + 36, rw, s_p,   accent, panel_bg, 1, curr_lang);
    i18n_draw_text_line(rx, gy + 52, rw, s_sel, (turbo_mask & TURBO_PHYS_SELECT) ? badge_s_c : text_c, panel_bg, 1, curr_lang);
    i18n_draw_text_line(rx, gy + 68, rw, s_sta, (turbo_mask & TURBO_PHYS_START)  ? badge_s_c : text_c, panel_bg, 1, curr_lang);

    /* Bottom parallel row: B (left) and A (right), directly below B & A buttons */
    njemu_ui_fill_rect(gx + 117, gy + 76, 1, 27, border_c);
    njemu_ui_fill_rect(gx + 110, gy + 103, 8, 1, border_c);
    njemu_ui_draw_text_r(gx + 107, gy + 97, s_b,
                         (turbo_mask & TURBO_PHYS_B) ? badge_s_c : curr_colors->sel_fg_c, panel_bg, true);

    njemu_ui_fill_rect(gx + 133, gy + 76, 1, 27, border_c);
    njemu_ui_fill_rect(gx + 133, gy + 103, 8, 1, border_c);
    i18n_draw_text_line(gx + 143, gy + 97, (bx + bw - 6) - (gx + 143), s_a,
                        (turbo_mask & TURBO_PHYS_A) ? badge_s_c : curr_colors->sel_fg_c, panel_bg, 1, curr_lang);

    /* Bottom 2-line Shortcut Legend Card */
    const int ly = by + bh - 56;
    njemu_ui_draw_card(bx + 8, ly, bw - 16, 34, alt_bg, border_c, false);
    if (in_game) {
        i18n_draw_text_line(bx + 14, ly + 4,  bw - 28, TR(TXT_KM_LEGEND_G1), text_c, alt_bg, 1, curr_lang);
        i18n_draw_text_line(bx + 14, ly + 18, bw - 28, TR(TXT_KM_LEGEND_G2), muted, alt_bg, 1, curr_lang);
    } else {
        i18n_draw_text_line(bx + 14, ly + 4,  bw - 28, TR(TXT_KM_LEGEND_O1), text_c, alt_bg, 1, curr_lang);
        i18n_draw_text_line(bx + 14, ly + 18, bw - 28, TR(TXT_KM_LEGEND_O2), muted, alt_bg, 1, curr_lang);
    }

    /* Footer: clean single-key close cue (A / B / TIME all still close) */
    njemu_ui_fill_rect(bx + 1, by + bh - 18, bw - 2, 17, hdr_bg);
    njemu_ui_fill_rect(bx + 1, by + bh - 19, bw - 2, 1, border_c);
    {
        const int fy = by + bh - 16;
        int w_cls = njemu_ui_measure_footer_key_hint("B", TR(TXT_CLOSE));
        if (in_game && turbo_mask) {
            njemu_ui_fill_rect(bx + 12, fy + 4, 6, 6, badge_s_c);
            i18n_draw_text_line(bx + 22, (uint16_t)(fy + 1), 130, TR(TXT_TURBO_ACTIVE), badge_s_c, hdr_bg, 1, curr_lang);
            (void)njemu_ui_draw_footer_key_hint(bx + bw - 12 - w_cls, fy, "B", TR(TXT_CLOSE), true, hdr_bg);
        } else {
            (void)njemu_ui_draw_footer_key_hint(bx + (bw - w_cls) / 2, fy, "B", TR(TXT_CLOSE), true, hdr_bg);
        }
    }
}

void njemu_show_help_overlay(bool in_game, emu_id_t emu_id, void_callback_t repaint)
{
    bool actually_in_game = (in_game && ACTIVE_FILE != NULL);
    power_tier_t prev_tier = power_get_tier();
    power_set_tier(POWER_TIER_P0_64M);

    njemu_input_t in;
    njemu_input_init(&in, true);
    bool dirty = true;
    uint32_t idle_start_s = uptime_get();

    while (1) {
        if (!actually_in_game) {
            uint16_t menu_to = odroid_settings_MainMenuTimeoutS_get();
            if (menu_to != 0 && (uptime_get() - idle_start_s) > menu_to) {
                odroid_system_sleep();
            }
        }
        if (dirty) {
            wdog_refresh();
            lcd_sleep_while_swap_pending();
            if (repaint) repaint();
            njemu_ui_darken_rect(0, 0, GW_LCD_WIDTH, GW_LCD_HEIGHT);
            njemu_draw_help_overlay_frame(in_game, emu_id);
            lcd_swap();
            dirty = false;
        } else {
            wdog_refresh();
            lcd_wait_for_vblank();
        }

        odroid_gamepad_state_t js_help;
        int k = njemu_input_poll(&in, &js_help);
        if (js_help.bitmask != 0) {
            idle_start_s = uptime_get();
        }
        if (common_power_check_idle(js_help.bitmask != 0, actually_in_game)) {
            njemu_input_init(&in, true);
            dirty = true;
            continue;
        }
        if (k == GW_BTN_A || k == GW_BTN_B || k == GW_BTN_TIME || k == GW_BTN_PAUSE) {
            break;
        }
    }

    /* Wait for key release so caller doesn't re-trigger */
    odroid_gamepad_state_t js;
    while (1) {
        odroid_input_read_gamepad(&js);
        if (js.bitmask == 0) break;
        wdog_refresh();
        lcd_wait_for_vblank();
    }
    power_set_tier(prev_tier);
}

void njemu_show_help_overlay_for_file(const retro_emulator_file_t *file, void_callback_t repaint)
{
    s_help_preview_file = file;
    njemu_show_help_overlay(file != NULL, file ? emu_id_for_file(file) : EMU_ID_UNKNOWN, repaint);
    s_help_preview_file = NULL;
}

/* ============================================================================
 * Retro Game & Watch Low-Power Watch Mode (64 MHz Clock Standby)
 * ========================================================================== */

void njemu_draw_watch_mode_frame(void)
{
    uint16_t bg_c      = curr_colors->bg_c;
    uint16_t main_c    = curr_colors->main_c;
    uint16_t surface_c = curr_colors->surface_c;
    uint16_t sel_c     = curr_colors->sel_c;
    uint16_t sel_fg_c  = curr_colors->sel_fg_c;
    uint16_t text_c    = curr_colors->text_c;
    uint16_t border_c  = curr_colors->border_c;
    uint16_t ghost_c   = get_darken_pixel_d(border_c, bg_c, 22);

    njemu_ui_fill_rect(0, 0, GW_LCD_WIDTH, GW_LCD_HEIGHT, bg_c);

    /* Outer brushed Game & Watch metallic bezel */
    njemu_ui_draw_card(10, 10, 300, 220, surface_c, border_c, false);
    njemu_ui_draw_card(15, 15, 290, 210, bg_c, sel_c, false);

    /* Top bezel header strip */
    njemu_ui_fill_rect(16, 16, 288, 22, main_c);
    njemu_ui_fill_rect(16, 38, 288, 1, border_c);
    chrono_draw_mini_emblem(22, 20, sel_c);
    i18n_draw_text_line(44, 21, 140, "CHRONO WATCH", sel_fg_c, main_c, 1, curr_lang);

    /* Right-aligned battery icon + percentage */
    {
        odroid_battery_state_t bat = odroid_input_read_battery();
        uint16_t pct = bat.percentage > 100 ? 100 : bat.percentage;
        char pstr[12];
        snprintf(pstr, sizeof(pstr), "%u%%", (unsigned)pct);
        int pw = i18n_get_text_width(pstr, curr_lang);
        int px = 296 - pw;
        odroid_overlay_draw_battery(px - 24, 22);
        i18n_draw_text_line((uint16_t)px, 21, (uint16_t)(pw + 2), pstr, sel_c, main_c, 1, curr_lang);
    }

    /* Large centered 7-segment LCD Clock (HH : MM  ss) */
    int hr  = GW_GetCurrentHour();
    int min = GW_GetCurrentMinute();
    int sec = GW_GetCurrentSecond();
    bool colon_on = (GW_GetCurrentSubSeconds() <= 127);

    const int cy = 58;
    const int dw = 38, dh = 68;
    const int x0 = 40;
    njemu_ui_draw_7seg_digit(x0,           cy, dw, dh, hr / 10,  sel_c, ghost_c);
    njemu_ui_draw_7seg_digit(x0 + 44,      cy, dw, dh, hr % 10,  sel_c, ghost_c);

    /* Blinking beveled colon */
    uint16_t col_c = colon_on ? sel_c : ghost_c;
    njemu_ui_fill_rect(x0 + 91, cy + 18, 6, 6, col_c);
    njemu_ui_fill_rect(x0 + 91, cy + 44, 6, 6, col_c);

    njemu_ui_draw_7seg_digit(x0 + 106,     cy, dw, dh, min / 10, sel_c, ghost_c);
    njemu_ui_draw_7seg_digit(x0 + 150,     cy, dw, dh, min % 10, sel_c, ghost_c);

    /* Compact seconds on the right */
    const int sw = 18, sh = 30;
    const int sx = x0 + 200, sy = cy + dh - sh;
    njemu_ui_draw_7seg_digit(sx,      sy, sw, sh, sec / 10, text_c, ghost_c);
    njemu_ui_draw_7seg_digit(sx + 22, sy, sw, sh, sec % 10, text_c, ghost_c);

    /* Date & Weekday strip */
    const char * const wdays[7] = { TR(TXT_WD_MON), TR(TXT_WD_TUE), TR(TXT_WD_WED), TR(TXT_WD_THU), TR(TXT_WD_FRI), TR(TXT_WD_SAT), TR(TXT_WD_SUN) };
    int wd = GW_GetCurrentWeekday();
    if (wd < 1 || wd > 7) wd = 1;
    char dstr[36];
    snprintf(dstr, sizeof(dstr), "%s   20%02d-%02d-%02d",
             wdays[wd - 1], GW_GetCurrentYear(), GW_GetCurrentMonth(), GW_GetCurrentDay());
    int dw_txt = i18n_get_text_width(dstr, curr_lang);
    i18n_draw_text_line((uint16_t)((GW_LCD_WIDTH - dw_txt) / 2), 144,
                        (uint16_t)(dw_txt + 4), dstr, text_c, bg_c, 1, curr_lang);

    /* Subtle divider + Last Played status pill */
    njemu_ui_fill_rect(36, 166, 248, 1, border_c);

    retro_emulator_file_t *last = emulator_find_by_id(odroid_settings_last_played_rom_id_get());
    if (last) {
        char clean[44];
        char strip[64];
        njemu_clean_rom_title(last->name, clean, sizeof(clean), NULL);
        snprintf(strip, sizeof(strip), TR(TXT_FMT_LAST), clean);
        njemu_ui_draw_chamfer_pill(32, 174, 256, 20, surface_c, border_c, sel_fg_c, strip);
    }

    /* Unified centered hardware keycap footer inside Watch bezel */
    {
        const int fy = 200;
        int tot_w = njemu_ui_measure_footer_key_hint("B", TR(TXT_RETURN)) + 18
                  + njemu_ui_measure_footer_key_hint("PWR", TR(TXT_SLEEP));
        int fx = (GW_LCD_WIDTH - tot_w) / 2;
        fx = njemu_ui_draw_footer_key_hint(fx, fy, "B", TR(TXT_RETURN), true, bg_c) + 18;
        (void)njemu_ui_draw_footer_key_hint(fx, fy, "PWR", TR(TXT_SLEEP), false, bg_c);
    }
}

void njemu_show_watch_mode(void)
{
    power_tier_t prev_tier = power_get_tier();
    power_set_tier(POWER_TIER_P0_64M);

    njemu_input_t in;
    njemu_input_init(&in, true);
    bool dirty = true;
    bool last_colon = (GW_GetCurrentSubSeconds() <= 127);
    uint8_t last_sec = GW_GetCurrentSecond();
    uint32_t idle_start_s = uptime_get();

    while (1) {
        bool cur_colon = (GW_GetCurrentSubSeconds() <= 127);
        uint8_t cur_sec = GW_GetCurrentSecond();
        if (cur_colon != last_colon || cur_sec != last_sec) {
            last_colon = cur_colon;
            last_sec   = cur_sec;
            dirty = true;
        }

        uint16_t menu_to = odroid_settings_MainMenuTimeoutS_get();
        if (menu_to != 0 && (uptime_get() - idle_start_s) > menu_to) {
            odroid_system_sleep();
        }

        if (dirty) {
            wdog_refresh();
            lcd_sleep_while_swap_pending();
            njemu_draw_watch_mode_frame();
            lcd_swap();
            dirty = false;
        } else {
            wdog_refresh();
            lcd_wait_for_vblank();
        }

        odroid_gamepad_state_t js;
        int k = njemu_input_poll(&in, &js);
        if (js.bitmask != 0) {
            idle_start_s = uptime_get();
        }
        if (common_power_check_idle(js.bitmask != 0, false)) {
            njemu_input_init(&in, true);
            dirty = true;
            continue;
        }
        if (k == GW_BTN_POWER) {
            odroid_system_sleep();
        } else if (k >= 0) {
            break;
        }
    }

    odroid_gamepad_state_t js;
    while (1) {
        odroid_input_read_gamepad(&js);
        if (js.bitmask == 0) break;
        wdog_refresh();
        lcd_wait_for_vblank();
    }
    power_set_tier(prev_tier);
}

/* ============================================================================
 * CHRONO Two-Column In-Game Action Deck + Clean Per-Emulator Sub-Sheets
 * ========================================================================== */

typedef enum {
    PTAB_GAME = 0,
    PTAB_INPUT,
    PTAB_CFG,
    PTAB_DIP,
    PTAB_CHT,
    PTAB_MAX
} pause_tab_id_t;

static const char * const turbo_spd_lbl[5] = {
    "24Hz (Fast)", "20Hz", "15Hz (2f)", "10Hz (3f)", "6Hz (5f)"
};
static const char *power_ov_lbl_get(uint8_t i)
{
    static const uint16_t ids[4] = { TXT_PWR_GLOBAL, TXT_PWR_AUTO_ECO, TXT_PWR_MAX_BATT, TXT_PWR_PERF };
    return TR((txt_id_t)ids[i & 3u]);
}

static uint8_t count_active_cheats_local(const retro_emulator_file_t *file)
{
    if (!file) return 0;
    uint8_t cnt = 0;
    int n = (file->cheat_count < MAX_CHEAT_CODES) ? file->cheat_count : MAX_CHEAT_CODES;
    for (int i = 0; i < n; i++) {
        if (odroid_settings_ActiveGameGenieCodes_is_enabled(file->id, i)) cnt++;
    }
    return cnt;
}

static int tab_item_count(pause_tab_id_t tab, emu_id_t emu_id)
{
    switch (tab) {
    case PTAB_GAME:  return 7;
    case PTAB_INPUT:
        if (emu_id == EMU_ID_GEN)  return 9;
        if (emu_id == EMU_ID_SNES) return 9;
        if (emu_id == EMU_ID_MVS)  return 7;
        if (emu_id == EMU_ID_CPS1 && cps1_fe_is_dial()) return 7;
        return 6;
    case PTAB_CFG:
        if (emu_id == EMU_ID_GEN)  return 6;
        if (emu_id == EMU_ID_SNES) return 4;
        if (emu_id == EMU_ID_MVS)  return 6;
        if (emu_id == EMU_ID_CPS1) return 6; /* Row 5 = Service Menu (QSound) or DIP Switches */
        return 11;
    case PTAB_DIP:   return 5;
    case PTAB_CHT: {
        int n = ACTIVE_FILE ? ACTIVE_FILE->cheat_count : 0;
        if (n > MAX_CHEAT_CODES) n = MAX_CHEAT_CODES;
        return n + 1;
    }
    default: return 0;
    }
}

static bool tab_item_enabled(pause_tab_id_t tab, int idx, bool has_save)
{
    if (tab == PTAB_GAME && idx == 2) return has_save; /* Load State */
    return true;
}

static void format_dip_bits(uint8_t val, int sel_bit, char *out, size_t len)
{
    char bits[12];
    int p = 0;
    for (int b = 7; b >= 0; b--) {
        if (b == sel_bit) bits[p++] = '[';
        bits[p++] = ((val >> b) & 1u) ? '1' : '0';
        if (b == sel_bit) bits[p++] = ']';
    }
    bits[p] = '\0';
    snprintf(out, len, "0x%02X %s", (unsigned)val, bits);
}

static const char *deck_input_summary(emu_id_t emu_id)
{
    if (emu_id == EMU_ID_GEN) {
        static const char * const gp[4] = { "Act 3B", "ABC 3B", "6-Btn", "Alt 3B" };
        return gp[gen_fe_get_preset() & 3u];
    }
    if (emu_id == EMU_ID_SNES) {
        static const char * const sp[4] = { "Action", "RPG", "Shoot", "4-Face" };
        return sp[snes_fe_get_preset() & 3u];
    }
    if (emu_id == EMU_ID_MVS)  return mvs_fe_get_swap_ab()  ? TR(TXT_SWAPPED) : TR(TXT_NORMAL);
    if (emu_id == EMU_ID_CPS1) return cps1_fe_get_swap_ab() ? TR(TXT_SWAPPED) : TR(TXT_NORMAL);
    return nes_fe_get_swap_ab() ? TR(TXT_SWAPPED) : TR(TXT_NORMAL);
}

void njemu_draw_action_deck_frame(emu_id_t emu_id, int col, int row, bool has_save,
                                  uint16_t emu_mhz, uint8_t emu_vos, int fps_i,
                                  uint8_t emu_wfi, const char *toast)
{
    uint16_t bg_c      = curr_colors->bg_c;
    uint16_t main_c    = curr_colors->main_c;
    uint16_t sel_c     = curr_colors->sel_c;
    uint16_t dis_c     = curr_colors->dis_c;
    uint16_t surface_c = curr_colors->surface_c;
    uint16_t alt_c     = curr_colors->alt_c;
    uint16_t text_c    = curr_colors->text_c;
    uint16_t sel_bg_c  = curr_colors->sel_bg_c;
    uint16_t sel_fg_c  = curr_colors->sel_fg_c;
    uint16_t border_c  = curr_colors->border_c;
    uint16_t badge_s_c = curr_colors->badge_s_c;
    uint16_t badge_c_c = curr_colors->badge_c_c;
    uint16_t sys_c     = njemu_emu_accent_color(emu_id);

    /* 1. Top 18px Telemetry Bar (exact 1:1 alignment with in-game Perf & Battery HUDs) */
    njemu_ui_fill_rect(0, 0, GW_LCD_WIDTH, GW_HUD_BAR_H, main_c);
    char tel[48];
    snprintf(tel, sizeof(tel), "%s %uM V%u %df W:%u%%",
             njemu_emu_short_tag(emu_id), (unsigned)emu_mhz, (unsigned)emu_vos, fps_i, (unsigned)emu_wfi);
    i18n_draw_text_line(5, 3, 210, tel, sel_c, main_c, 1, curr_lang);
    odroid_overlay_draw_clock_battery(GW_LCD_WIDTH - 5, 0);

    /* 2. Game Identity Banner (y = 18..39) */
    njemu_ui_fill_rect(0, 18, GW_LCD_WIDTH, 20, bg_c);
    njemu_ui_fill_rect(0, 38, GW_LCD_WIDTH, 2, sys_c);
    njemu_ui_draw_icon16x12(8, 22, njemu_emu_icon_id(emu_id), sys_c);
    {
        char title[48];
        snprintf(title, sizeof(title), "%s", TR(TXT_GAME_PAUSED));
        if (ACTIVE_FILE) njemu_clean_rom_title(ACTIVE_FILE->name, title, sizeof(title), NULL);
        char st_tag[20];
        if (has_save && ACTIVE_FILE) {
            format_short_rtc(odroid_settings_rom_save_time_get(ACTIVE_FILE->id), st_tag, sizeof(st_tag));
        } else {
            strcpy(st_tag, TR(TXT_NO_SAVE));
        }
        int sw = i18n_get_text_width(st_tag, curr_lang) + 10;
        njemu_ui_draw_text_r(GW_LCD_WIDTH - 8, 22, st_tag, has_save ? badge_s_c : dis_c, bg_c, true);
        i18n_draw_text_line(29, 22, (uint16_t)(GW_LCD_WIDTH - 38 - sw), title, sel_fg_c, bg_c, 1, curr_lang);
    }

    /* 3. Left Card: ACTIONS (x = 8..128, w = 120, y = 44..214, h = 170) */
    const int lx = 8, ly = 44, lw = 120, lh = 170;
    njemu_ui_draw_card(lx, ly, lw, lh, surface_c, (col == 0) ? sel_c : border_c, true);
    njemu_ui_fill_rect(lx + 1, ly + 1, lw - 2, 18, main_c);
    njemu_ui_fill_rect(lx + 1, ly + 19, lw - 2, 1, border_c);
    njemu_ui_fill_rect(lx + 7, ly + 5, 3, 9, (col == 0) ? sel_c : dis_c);
    i18n_draw_text_line(lx + 14, ly + 4, lw - 20, TR(TXT_ACTIONS), (col == 0) ? sel_c : dis_c, main_c, 1, curr_lang);

    const char * const left_lbls[7] = {
        TR(TXT_RESUME_GAME), TR(TXT_SAVE_CONTINUE), TR(TXT_LOAD_STATE),
        TR(TXT_SAVE_SLEEP), TR(TXT_SAVE_HOME), TR(TXT_RESET_GAME), TR(TXT_EXIT_NO_SAVE)
    };
    for (int i = 0; i < 7; i++) {
        int ry = ly + 23 + i * 20;
        bool is_sel = (col == 0 && row == i);
        bool en = (i != 2) || has_save;
        uint16_t rbg = is_sel ? sel_bg_c : ((i & 1) ? alt_c : surface_c);
        uint16_t rfg = !en ? dis_c : (is_sel ? sel_fg_c : ((i == 6) ? C_ORANGE : text_c));

        njemu_ui_fill_rect(lx + 4, ry, lw - 8, 18, rbg);
        if (is_sel) {
            njemu_ui_fill_rect(lx + 4, ry, 3, 18, sys_c);
        }
        i18n_draw_text_line(lx + 11, (uint16_t)(ry + 3), lw - 18, left_lbls[i], rfg, rbg, 1, curr_lang);
    }

    /* 4. Right Card: QUICK DECK (x = 134..312, w = 178, y = 44..214, h = 170) */
    const int rx = 134, ry0 = 44, rw = 178, rh = 170;
    njemu_ui_draw_card(rx, ry0, rw, rh, surface_c, (col == 1) ? sel_c : border_c, true);
    njemu_ui_fill_rect(rx + 1, ry0 + 1, rw - 2, 18, main_c);
    njemu_ui_fill_rect(rx + 1, ry0 + 19, rw - 2, 1, border_c);
    njemu_ui_fill_rect(rx + 7, ry0 + 5, 3, 9, (col == 1) ? sel_c : dis_c);
    i18n_draw_text_line(rx + 14, ry0 + 4, rw - 20, TR(TXT_QUICK_DECK), (col == 1) ? sel_c : dis_c, main_c, 1, curr_lang);

    for (int i = 0; i < 6; i++) {
        int ry = ry0 + 23 + i * 20;
        bool is_sel = (col == 1 && row == i);
        uint16_t rbg = is_sel ? sel_bg_c : ((i & 1) ? alt_c : surface_c);
        uint16_t rfg = is_sel ? sel_fg_c : text_c;

        njemu_ui_fill_rect(rx + 4, ry, rw - 8, 18, rbg);
        if (is_sel) {
            njemu_ui_fill_rect(rx + 4, ry, 3, 18, sel_c);
        }

        if (i == 0) {
            int bri = odroid_display_get_backlight();
            char v[12];
            snprintf(v, sizeof(v), "%d", bri + 1);
            i18n_draw_text_line(rx + 11, (uint16_t)(ry + 3), 68, TR(TXT_BRIGHTNESS), rfg, rbg, 1, curr_lang);
            njemu_ui_draw_bar(rx + 81, ry + 5, 56, 8, bri, ODROID_BACKLIGHT_LEVEL_COUNT - 1,
                              sel_c, bg_c, is_sel ? sel_c : border_c);
            njemu_ui_draw_text_r(rx + rw - 8, ry + 3, v, is_sel ? sel_fg_c : sel_c, rbg, true);
        } else if (i == 1) {
            int vol = odroid_audio_volume_get();
            char v[12];
            if (vol == 0) strcpy(v, TR(TXT_MUTE));
            else snprintf(v, sizeof(v), "%d", vol);
            i18n_draw_text_line(rx + 11, (uint16_t)(ry + 3), 68, TR(TXT_VOLUME), rfg, rbg, 1, curr_lang);
            njemu_ui_draw_bar(rx + 81, ry + 5, 56, 8, vol, ODROID_AUDIO_VOLUME_MAX,
                              vol == 0 ? C_ORANGE : sel_c, bg_c, is_sel ? sel_c : border_c);
            njemu_ui_draw_text_r(rx + rw - 8, ry + 3, v, vol == 0 ? C_ORANGE : (is_sel ? sel_fg_c : sel_c), rbg, true);
        } else if (i == 2) {
            char v[20];
            snprintf(v, sizeof(v), "%s >", deck_input_summary(emu_id));
            i18n_draw_text_line(rx + 11, (uint16_t)(ry + 3), 52, TR(TXT_INPUT), rfg, rbg, 1, curr_lang);
            njemu_ui_draw_val_r(rx + rw - 8, ry + 3, v, is_sel ? sel_fg_c : sel_c, is_sel ? sel_c : dis_c, rbg);
        } else if (i == 3) {
            int tot = (ACTIVE_FILE && ACTIVE_FILE->cheat_count > 0)
                      ? ((ACTIVE_FILE->cheat_count < MAX_CHEAT_CODES) ? ACTIVE_FILE->cheat_count : MAX_CHEAT_CODES)
                      : 0;
            uint8_t act = tot > 0 ? count_active_cheats_local(ACTIVE_FILE) : 0;
            char v[20];
            if (tot == 0) strcpy(v, TR(TXT_NONE));
            else snprintf(v, sizeof(v), "%u/%d >", (unsigned)act, tot);
            i18n_draw_text_line(rx + 11, (uint16_t)(ry + 3), 62, TR(TXT_CHEATS), tot ? rfg : dis_c, rbg, 1, curr_lang);
            njemu_ui_draw_val_r(rx + rw - 8, ry + 3, v,
                                tot == 0 ? dis_c : (act ? badge_c_c : (is_sel ? sel_fg_c : sel_c)),
                                is_sel ? sel_c : dis_c, rbg);
        } else if (i == 4) {
            i18n_draw_text_line(rx + 11, (uint16_t)(ry + 3), 84, TR(TXT_CORE_VIDEO), rfg, rbg, 1, curr_lang);
            njemu_ui_draw_val_r(rx + rw - 8, ry + 3, TR(TXT_SETUP_GO), is_sel ? sel_fg_c : dis_c, is_sel ? sel_c : dis_c, rbg);
        } else {
            i18n_draw_text_line(rx + 11, (uint16_t)(ry + 3), 72, TR(TXT_K_KEYMAP), rfg, rbg, 1, curr_lang);
            njemu_ui_draw_val_r(rx + rw - 8, ry + 3, "Zelda >", is_sel ? sel_fg_c : dis_c, is_sel ? sel_c : dis_c, rbg);
        }
    }

    /* 5. Unified 22px Context-Aware Hardware Keycap Bar / Live Toast (y = 218..239) */
    bool has_toast = (toast && toast[0]);
    njemu_ui_fill_rect(0, 218, GW_LCD_WIDTH, 22, has_toast ? sel_c : main_c);
    njemu_ui_fill_rect(0, 218, GW_LCD_WIDTH, 1, border_c);
    if (has_toast) {
        i18n_draw_text_line(8, 223, GW_LCD_WIDTH - 16, toast, bg_c, sel_c, 1, curr_lang);
    } else {
        int fx = 6;
        const int fy = 222;
        const int fgap = 7;
        if (col == 0) {
            fx = njemu_ui_draw_footer_dir_hint(fx, fy, UI_KEY_LR, TR(TXT_K_DECK), true, main_c) + fgap;
            fx = njemu_ui_draw_footer_key_hint(fx, fy, "A", TR(TXT_OK), true, main_c) + fgap;
            fx = njemu_ui_draw_footer_key_hint(fx, fy, "T", TR(TXT_K_KEYMAP), false, main_c) + fgap;
            (void)njemu_ui_draw_footer_key_hint(fx, fy, "B", TR(TXT_K_RESUME_PLAY), false, main_c);
        } else if (row <= 1) {
            fx = njemu_ui_draw_footer_dir_hint(fx, fy, UI_KEY_LR, TR(TXT_K_ADJUST), true, main_c) + fgap;
            fx = njemu_ui_draw_footer_key_hint(fx, fy, "SEL", TR(TXT_K_COL), false, main_c) + fgap;
            fx = njemu_ui_draw_footer_key_hint(fx, fy, "T", TR(TXT_K_KEYMAP), false, main_c) + fgap;
            (void)njemu_ui_draw_footer_key_hint(fx, fy, "B", TR(TXT_K_RESUME_PLAY), false, main_c);
        } else if (row == 2) {
            fx = njemu_ui_draw_footer_dir_hint(fx, fy, UI_KEY_LR, TR(TXT_K_SET), true, main_c) + 5;
            fx = njemu_ui_draw_footer_key_hint(fx, fy, "A", TR(TXT_K_MORE), true, main_c) + 5;
            fx = njemu_ui_draw_footer_key_hint(fx, fy, "SEL", TR(TXT_K_COL), false, main_c) + 5;
            fx = njemu_ui_draw_footer_key_hint(fx, fy, "T", TR(TXT_K_KEYS), false, main_c) + 5;
            (void)njemu_ui_draw_footer_key_hint(fx, fy, "B", TR(TXT_K_RESUME_PLAY), false, main_c);
        } else {
            fx = njemu_ui_draw_footer_dir_hint(fx, fy, UI_KEY_LEFT, TR(TXT_K_ACTIONS), false, main_c) + fgap;
            fx = njemu_ui_draw_footer_key_hint(fx, fy, "A", TR(TXT_K_OPEN), true, main_c) + fgap;
            fx = njemu_ui_draw_footer_key_hint(fx, fy, "T", TR(TXT_K_KEYMAP), false, main_c) + fgap;
            (void)njemu_ui_draw_footer_key_hint(fx, fy, "B", TR(TXT_K_RESUME_PLAY), false, main_c);
        }
    }
}

int njemu_pause_menu(void_callback_t repaint)
{
    runtime_stats_t stats  = odroid_system_get_stats();
    uint16_t emu_mhz       = power_get_sysclk_mhz();
    uint8_t  emu_vos       = power_get_vos_level();
    uint8_t  emu_wfi       = common_cpumon_get_wfi_pct();
    int      fps_i         = (stats.totalFPS > 0.5f) ? (int)(stats.totalFPS + 0.5f) : 60;
    power_tier_t prev_tier = power_get_tier();

    emu_id_t emu_id = emu_id_for_file(ACTIVE_FILE);
    bool is_cps1    = (emu_id == EMU_ID_CPS1);
    bool is_mvs     = (emu_id == EMU_ID_MVS);
    bool is_snes    = (emu_id == EMU_ID_SNES);
    bool is_gen     = (emu_id == EMU_ID_GEN);
    bool is_qsound  = is_cps1 ? cps1_fe_is_qsound() : false;
    bool has_save   = emu_file_has_save(ACTIVE_FILE);

    odroid_audio_mute(true);
    audio_set_menu_pause(true);
    power_set_tier(POWER_TIER_P0_64M);

    pause_tab_id_t tid = PTAB_GAME; /* PTAB_GAME = Two-Column Action Deck; others = sub-sheets */
    int deck_col = 0;
    int deck_row[2] = { 0, 0 };
    static int saved_cursor[PTAB_MAX] = { 0 };
    int dip_bit_sel = 0;
    bool dip_dirty = false;
    bool cfg_dirty = false;
    char toast[40] = { 0 };
    uint32_t toast_until_ms = 0;
    int exit_action = 0; /* 0=resume, 1=exit no save, 2=save & sleep, 3=save & home */
    uint8_t bg_redraws = 2;

    njemu_input_t in;
    njemu_input_init(&in, true);
    bool dirty = true;
    uint32_t last_sec = uptime_get();

    while (1) {
        uint32_t now_s = uptime_get();
        if (now_s != last_sec) {
            last_sec = now_s;
            dirty = true;
        }
        if (toast[0] && get_elapsed_time() >= toast_until_ms) {
            toast[0] = '\0';
            dirty = true;
        }

        if (deck_col == 0 && deck_row[0] == 2 && !has_save) deck_row[0] = 0;

        int n_items = tab_item_count(tid, emu_id);
        int *cur_sel = &saved_cursor[tid];
        if (*cur_sel < 0) *cur_sel = 0;
        if (*cur_sel >= n_items) *cur_sel = n_items - 1;
        if (!tab_item_enabled(tid, *cur_sel, has_save)) *cur_sel = 0;

        if (dirty) {
            wdog_refresh();
            lcd_sleep_while_swap_pending();
            if (bg_redraws > 0) {
                if (repaint) repaint();
                njemu_ui_darken_rect(0, 0, GW_LCD_WIDTH, GW_LCD_HEIGHT);
                bg_redraws--;
            }

            if (tid == PTAB_GAME) {
                njemu_draw_action_deck_frame(emu_id, deck_col, deck_row[deck_col], has_save,
                                             emu_mhz, emu_vos, fps_i, emu_wfi, toast);
            } else {
                /* Sub-sheet view (Input & Turbo / Core & Video / CPS1 DIP / Cheats) */
                uint16_t bg_c      = curr_colors->bg_c;
                uint16_t main_c    = curr_colors->main_c;
                uint16_t sel_c     = curr_colors->sel_c;
                uint16_t dis_c     = curr_colors->dis_c;
                uint16_t surface_c = curr_colors->surface_c;
                uint16_t alt_c     = curr_colors->alt_c;
                uint16_t text_c    = curr_colors->text_c;
                uint16_t sel_bg_c  = curr_colors->sel_bg_c;
                uint16_t sel_fg_c  = curr_colors->sel_fg_c;
                uint16_t border_c  = curr_colors->border_c;
                uint16_t badge_s_c = curr_colors->badge_s_c;
                uint16_t sys_c     = njemu_emu_accent_color(emu_id);

                /* Top telemetry bar */
                njemu_ui_fill_rect(0, 0, GW_LCD_WIDTH, GW_HUD_BAR_H, main_c);
                char tel[48];
                snprintf(tel, sizeof(tel), "%s %uM V%u %df W:%u%%",
                         njemu_emu_short_tag(emu_id), (unsigned)emu_mhz, (unsigned)emu_vos, fps_i, (unsigned)emu_wfi);
                i18n_draw_text_line(5, 3, 210, tel, sel_c, main_c, 1, curr_lang);
                odroid_overlay_draw_clock_battery(GW_LCD_WIDTH - 5, 0);

                /* Sub-sheet Breadcrumb Header */
                const char *sname = (tid == PTAB_INPUT) ? TR(TXT_SH_INPUT_TURBO)
                                    : (tid == PTAB_CFG) ? TR(TXT_SH_CORE_VIDEO)
                                    : (tid == PTAB_DIP) ? TR(TXT_SH_CPS1_DIP)
                                    : TR(TXT_SH_LIVE_CHEATS);
                njemu_ui_fill_rect(0, 18, GW_LCD_WIDTH, 20, bg_c);
                njemu_ui_fill_rect(0, 38, GW_LCD_WIDTH, 2, sys_c);
                njemu_ui_draw_icon16x12(8, 22, njemu_emu_icon_id(emu_id), sys_c);
                i18n_draw_text_line(29, 22, 180, sname, sel_fg_c, bg_c, 1, curr_lang);
                {
                    const char *blbl = (tid == PTAB_DIP) ? TR(TXT_K_VIDEO) : TR(TXT_K_DECK);
                    int bw_b = njemu_ui_measure_footer_key_hint("B", blbl);
                    (void)njemu_ui_draw_footer_key_hint(GW_LCD_WIDTH - 8 - bw_b, 21, "B", blbl, false, bg_c);
                }

                /* Main Content Card (y = 44..214, exact alignment with Action Deck & 22px footer) */
                const int px = 8, py = 44, pw = 304, ph = 170;
                njemu_ui_draw_card(px, py, pw, ph, surface_c, border_c, true);

                int list_y = py + 20;
                int list_h = ph - 40;
                char sub[56];
                if (tid == PTAB_DIP) {
                    snprintf(sub, sizeof(sub), TR(TXT_FMT_DIP_HDR), dip_dirty ? " *" : "");
                } else if (ACTIVE_FILE) {
                    njemu_clean_rom_title(ACTIVE_FILE->name, sub, sizeof(sub), NULL);
                } else {
                    sub[0] = '\0';
                }
                njemu_ui_fill_rect(px + 1, py + 1, pw - 2, 17, main_c);
                njemu_ui_fill_rect(px + 1, py + 18, pw - 2, 1, border_c);
                i18n_draw_text_line(px + 8, py + 3, pw - 16, sub, sel_c, main_c, 1, curr_lang);

                const int row_h = 18;
                int max_vis = list_h / row_h; /* 7 rows */
                int top = 0;
                if (n_items > max_vis) {
                    top = *cur_sel - max_vis / 2;
                    if (top < 0) top = 0;
                    if (top > n_items - max_vis) top = n_items - max_vis;
                }
                int show_n = (n_items - top < max_vis) ? (n_items - top) : max_vis;
                int text_w = pw - ((n_items > max_vis) ? 16 : 10);

                for (int r = 0; r < show_n; r++) {
                    int i = top + r;
                    int ry = list_y + r * row_h;
                    bool is_sel = (i == *cur_sel);
                    bool en = tab_item_enabled(tid, i, has_save);
                    uint16_t rbg = is_sel ? sel_bg_c : ((r & 1) ? alt_c : surface_c);
                    uint16_t rfg = !en ? dis_c : (is_sel ? sel_fg_c : text_c);
                    njemu_ui_fill_rect(px + 3, ry, text_w, row_h - 1, rbg);
                    if (is_sel) {
                        njemu_ui_fill_rect(px + 3, ry, 3, row_h - 1, sel_c);
                    }

                    char label[44] = "";
                    char val[32]   = "";
                    int bar_val = -1, bar_max = 0;

                    if (tid == PTAB_INPUT) {
                    uint8_t tm = odroid_settings_turbo_mask_get();
                    uint8_t sp = odroid_settings_turbo_interval_get();
                    if (is_gen) {
                        static const char * const gen_preset_lbl[4] = {
                            "Action 3-Btn", "ABC Classic", "6-Btn Fight", "Alt 3-Btn"
                        };
                        static const char * const gen_role_tbl[4][6] = {
                            { "MD B", "MD C", "MD A", "Sta",  "MD A", "Sta" },
                            { "MD A", "MD B", "MD C", "Sta",  "MD C", "Sta" },
                            { "MD B", "MD C", "MD A", "MD Y", "MD X", "MD Z" },
                            { "MD C", "MD B", "MD A", "Sta",  "Mode", "Sta" },
                        };
                        static const char * const phys_names[6] = {
                            "B", "A", "SEL", "STA", "GAME", "TIME"
                        };
                        static const uint8_t phys_bits[6] = {
                            TURBO_PHYS_B, TURBO_PHYS_A, TURBO_PHYS_SELECT,
                            TURBO_PHYS_START, TURBO_PHYS_GAME, TURBO_PHYS_TIME
                        };
                        uint8_t pr = gen_fe_get_preset() & 3u;
                        if (i == 0) {
                            strcpy(label, TR(TXT_BUTTON_PRESET));
                            snprintf(val, sizeof(val), "< %s >", gen_preset_lbl[pr]);
                        } else if (i >= 1 && i <= 6) {
                            int bi = i - 1;
                            snprintf(label, sizeof(label), TR(TXT_FMT_TURBO_ROLE), phys_names[bi], gen_role_tbl[pr][bi]);
                            strcpy(val, (tm & phys_bits[bi]) ? TR(TXT_VAL_ON_UP) : TR(TXT_VAL_OFF));
                        } else if (i == 7) {
                            strcpy(label, TR(TXT_TURBO_SPEED));
                            snprintf(val, sizeof(val), "< %s >", turbo_spd_lbl[sp]);
                        } else {
                            strcpy(label, TR(TXT_DISABLE_ALL_TURBO));
                            strcpy(val, tm ? TR(TXT_CLEAR) : TR(TXT_ALL_OFF));
                        }
                    } else if (is_snes) {
                        static const char * const snes_preset_lbl[4] = {
                            "Action/Plat", "RPG/Zelda", "Shooter/LR", "4-Face"
                        };
                        /* Physical key -> SNES role tag for each of the 4 presets: {B, A, SEL, STA, GAME, TIME} */
                        static const char * const snes_role_tbl[4][6] = {
                            { "Y", "B", "X",   "A",   "R",   "Sta" },
                            { "B", "A", "Sel", "Sta", "Y",   "X"   },
                            { "Y", "B", "L",   "R",   "A",   "Sta" },
                            { "Y", "B", "X",   "A",   "Sel", "Sta" },
                        };
                        static const char * const phys_names[6] = {
                            "B", "A", "SEL", "STA", "GAME", "TIME"
                        };
                        static const uint8_t phys_bits[6] = {
                            TURBO_PHYS_B, TURBO_PHYS_A, TURBO_PHYS_SELECT,
                            TURBO_PHYS_START, TURBO_PHYS_GAME, TURBO_PHYS_TIME
                        };
                        uint8_t pr = snes_fe_get_preset() & 3u;
                        if (i == 0) {
                            strcpy(label, TR(TXT_BUTTON_PRESET));
                            snprintf(val, sizeof(val), "< %s >", snes_preset_lbl[pr]);
                        } else if (i >= 1 && i <= 6) {
                            int bi = i - 1;
                            snprintf(label, sizeof(label), TR(TXT_FMT_TURBO_ROLE), phys_names[bi], snes_role_tbl[pr][bi]);
                            strcpy(val, (tm & phys_bits[bi]) ? TR(TXT_VAL_ON_UP) : TR(TXT_VAL_OFF));
                        } else if (i == 7) {
                            strcpy(label, TR(TXT_TURBO_SPEED));
                            snprintf(val, sizeof(val), "< %s >", turbo_spd_lbl[sp]);
                        } else {
                            strcpy(label, TR(TXT_DISABLE_ALL_TURBO));
                            strcpy(val, tm ? TR(TXT_CLEAR) : TR(TXT_ALL_OFF));
                        }
                    } else if (is_mvs) {
                        bool sw = mvs_fe_get_swap_ab();
                        switch (i) {
                        case 0: strcpy(label, TR(TXT_SWAP_BA));        strcpy(val, sw ? "< A:MVS-A B:B >" : "< B:MVS-A A:B >"); break;
                        case 1: snprintf(label, sizeof(label), TR(TXT_FMT_TURBO_B_ROLE), sw ? "MVS B" : "MVS A"); strcpy(val, (tm & TURBO_PHYS_B) ? TR(TXT_VAL_ON_UP) : TR(TXT_VAL_OFF)); break;
                        case 2: snprintf(label, sizeof(label), TR(TXT_FMT_TURBO_A_ROLE), sw ? "MVS A" : "MVS B"); strcpy(val, (tm & TURBO_PHYS_A) ? TR(TXT_VAL_ON_UP) : TR(TXT_VAL_OFF)); break;
                        case 3: strcpy(label, TR(TXT_TURBO_SEL_MVS)); strcpy(val, (tm & TURBO_PHYS_SELECT) ? TR(TXT_VAL_ON_UP) : TR(TXT_VAL_OFF)); break;
                        case 4: strcpy(label, TR(TXT_TURBO_STA_MVS)); strcpy(val, (tm & TURBO_PHYS_START)  ? TR(TXT_VAL_ON_UP) : TR(TXT_VAL_OFF)); break;
                        case 5: strcpy(label, TR(TXT_TURBO_SPEED));       snprintf(val, sizeof(val), "< %s >", turbo_spd_lbl[sp]); break;
                        case 6: strcpy(label, TR(TXT_DISABLE_ALL_TURBO)); strcpy(val, tm ? TR(TXT_CLEAR) : TR(TXT_ALL_OFF)); break;
                        }
                    } else {
                        switch (i) {
                        case 0:
                            strcpy(label, TR(TXT_BUTTON_LAYOUT));
                            if (is_cps1) {
                                strcpy(val, cps1_fe_get_swap_ab() ? "< A:Btn1 B:Btn2 >" : "< B:Btn1 A:Btn2 >");
                            } else {
                                strcpy(val, nes_fe_get_swap_ab() ? TR(TXT_VAL_AB_SWAPPED) : TR(TXT_VAL_BA_NORMAL));
                            }
                            break;
                        case 1: strcpy(label, TR(TXT_TURBO_B)); strcpy(val, (tm & TURBO_PHYS_B) ? TR(TXT_VAL_ON_UP) : TR(TXT_VAL_OFF)); break;
                        case 2: strcpy(label, TR(TXT_TURBO_A)); strcpy(val, (tm & TURBO_PHYS_A) ? TR(TXT_VAL_ON_UP) : TR(TXT_VAL_OFF)); break;
                        case 3: strcpy(label, TR(TXT_TURBO_SPEED)); snprintf(val, sizeof(val), "< %s >", turbo_spd_lbl[sp]); break;
                        case 4:
                            strcpy(label, "GAME / TIME");
                            if (is_cps1) {
                                static const char * const cgt[4] = { "Auto+T1", "AB+T1", "B3+T1", "Turbo 1/2" };
                                snprintf(val, sizeof(val), "< %s >", cgt[odroid_settings_cps1_gametime_mode_get()]);
                            } else {
                                snprintf(val, sizeof(val), "< %s >",
                                         odroid_settings_nes_gametime_mode_get() ? "Turbo A/B" : "Start/Sel");
                            }
                            break;
                        case 5:
                            if (is_cps1 && cps1_fe_is_dial()) {
                                strcpy(label, TR(TXT_ROTARY_DIAL));
                                snprintf(val, sizeof(val), "< %s >", cps1_fe_get_dial_mode() ? TR(TXT_AUTO_AIM) : "GAME/TIME");
                            } else {
                                strcpy(label, TR(TXT_DISABLE_ALL_TURBO));
                                strcpy(val, tm ? TR(TXT_CLEAR) : TR(TXT_ALL_OFF));
                            }
                            break;
                        case 6:
                            strcpy(label, TR(TXT_DISABLE_ALL_TURBO));
                            strcpy(val, tm ? TR(TXT_CLEAR) : TR(TXT_ALL_OFF));
                            break;
                        }
                    }
                } else if (tid == PTAB_CFG) {
                    if (is_gen) {
                        const char * const gen_reg_lbl[4] = { TR(TXT_AUTO), "NTSC-US", "NTSC-JP", "PAL 50" };
                        switch (i) {
                        case 0:
                            strcpy(label, TR(TXT_H32_SCALING));
                            snprintf(val, sizeof(val), "< %s >", gen_fe_get_scale_mode() ? "1:1 Pixel" : "Full 320");
                            break;
                        case 1:
                            strcpy(label, TR(TXT_CONTROLLER_PAD));
                            snprintf(val, sizeof(val), "< %s >", gen_fe_get_pad_type() ? TR(TXT_6_BUTTON) : TR(TXT_3_BUTTON));
                            break;
                        case 2:
                            strcpy(label, TR(TXT_REGION));
                            snprintf(val, sizeof(val), "< %s >", gen_reg_lbl[gen_fe_get_region() & 3u]);
                            break;
                        case 3:
                            strcpy(label, TR(TXT_POWER_MODE));
                            snprintf(val, sizeof(val), "< %s >",
                                     power_ov_lbl_get(odroid_settings_rom_power_override_get(ACTIVE_FILE->id)));
                            break;
                        case 4:
                            strcpy(label, TR(TXT_BATTERY_HUD));
                            snprintf(val, sizeof(val), "< %s >", odroid_settings_battery_hud_get() ? TR(TXT_ON) : TR(TXT_OFF));
                            break;
                        case 5:
                            strcpy(label, TR(TXT_PERF_HUD));
                            snprintf(val, sizeof(val), "< %s >", gen_fe_get_perf_hud() ? TR(TXT_ON) : TR(TXT_OFF));
                            break;
                        }
                    } else if (is_snes) {
                        static const char * const snes_sc_lbl[3] = { "4:3 Fit", "1:1 Pixel", "Full 320" };
                        switch (i) {
                        case 0:
                            strcpy(label, TR(TXT_DISPLAY_SCALING));
                            snprintf(val, sizeof(val), "< %s >", snes_sc_lbl[snes_fe_get_scale_mode() % 3u]);
                            break;
                        case 1:
                            strcpy(label, TR(TXT_POWER_MODE));
                            snprintf(val, sizeof(val), "< %s >",
                                     power_ov_lbl_get(odroid_settings_rom_power_override_get(ACTIVE_FILE->id)));
                            break;
                        case 2:
                            strcpy(label, TR(TXT_BATTERY_HUD));
                            snprintf(val, sizeof(val), "< %s >", odroid_settings_battery_hud_get() ? TR(TXT_ON) : TR(TXT_OFF));
                            break;
                        case 3:
                            strcpy(label, TR(TXT_PERF_HUD));
                            snprintf(val, sizeof(val), "< %s >", snes_fe_get_perf_hud() ? TR(TXT_ON) : TR(TXT_OFF));
                            break;
                        }
                    } else if (is_mvs) {
                        switch (i) {
                        case 0:
                            strcpy(label, TR(TXT_DISPLAY_MODE));
                            snprintf(val, sizeof(val), "< %s >",
                                     mvs_fe_get_disp_mode() ? "320x224 Full" : "304x224 Crop");
                            break;
                        case 1:
                            strcpy(label, TR(TXT_POWER_MODE));
                            snprintf(val, sizeof(val), "< %s >",
                                     power_ov_lbl_get(odroid_settings_rom_power_override_get(ACTIVE_FILE->id)));
                            break;
                        case 2:
                            strcpy(label, TR(TXT_BATTERY_HUD));
                            snprintf(val, sizeof(val), "< %s >", odroid_settings_battery_hud_get() ? TR(TXT_ON) : TR(TXT_OFF));
                            break;
                        case 3:
                            strcpy(label, TR(TXT_PERF_HUD));
                            snprintf(val, sizeof(val), "< %s >", mvs_fe_get_perf_hud() ? TR(TXT_ON) : TR(TXT_OFF));
                            break;
                        case 4:
                            strcpy(label, TR(TXT_UNIBIOS_MENU));
                            strcpy(val, "A+B+C+Sta");
                            break;
                        case 5:
                            strcpy(label, TR(TXT_MVS_HW_TEST));
                            strcpy(val, TR(TXT_CABINET));
                            break;
                        }
                    } else if (is_cps1) {
                        switch (i) {
                        case 0:
                            strcpy(label, TR(TXT_DISPLAY_MODE));
                            if (cps1_fe_is_vertical()) {
                                snprintf(val, sizeof(val), "< %s >",
                                         (cps1_fe_get_disp_mode() == 2) ? "YOKO 90" : "TATE");
                            } else {
                                snprintf(val, sizeof(val), "< %s >",
                                         (cps1_fe_get_disp_mode() == 0) ? "Fit 6:5" : "Crop 1:1");
                            }
                            break;
                        case 1:
                            strcpy(label, TR(TXT_POWER_MODE));
                            snprintf(val, sizeof(val), "< %s >",
                                     power_ov_lbl_get(odroid_settings_rom_power_override_get(ACTIVE_FILE->id)));
                            break;
                        case 2:
                            strcpy(label, TR(TXT_MUTE_Z80_SKIP));
                            snprintf(val, sizeof(val), "< %s >", odroid_settings_cps1_z80_mute_skip_get() ? TR(TXT_ON) : TR(TXT_OFF));
                            break;
                        case 3:
                            strcpy(label, TR(TXT_BATTERY_HUD));
                            snprintf(val, sizeof(val), "< %s >", odroid_settings_battery_hud_get() ? TR(TXT_ON) : TR(TXT_OFF));
                            break;
                        case 4:
                            strcpy(label, TR(TXT_PERF_HUD));
                            snprintf(val, sizeof(val), "< %s >", cps1_fe_get_perf_hud() ? TR(TXT_ON) : TR(TXT_OFF));
                            break;
                        case 5:
                            if (is_qsound) {
                                strcpy(label, TR(TXT_ARCADE_SERVICE));
                                strcpy(val, "EEPROM");
                            } else {
                                strcpy(label, TR(TXT_CPS1_DIP));
                                strcpy(val, TR(TXT_EDIT_GO));
                            }
                            break;
                        }
                    } else {
                        static const char * const sc_lbl[4] = { "Off 1:1", "Fit", "Full 4:5", "5:6 Wide" };
                        const char * const fl_lbl[3] = { TR(TXT_OFF), TR(TXT_SHARP), TR(TXT_SOFT) };
                        const char * const oc_lbl[3] = { TR(TXT_OFF), "2x-Post", "2x-VBlank" };
                        switch (i) {
                        case 0:
                            strcpy(label, TR(TXT_PALETTE));
                            snprintf(val, sizeof(val), "< %s >", nes_fe_get_palette_name(nes_fe_get_palette()));
                            break;
                        case 1:
                            strcpy(label, TR(TXT_SCALING));
                            snprintf(val, sizeof(val), "< %s >", sc_lbl[odroid_display_get_scaling_mode() & 3]);
                            break;
                        case 2: {
                            int fm = odroid_display_get_filter_mode();
                            if (fm < 0 || fm > 2) fm = 1;
                            strcpy(label, TR(TXT_FILTERING));
                            snprintf(val, sizeof(val), "< %s >", fl_lbl[fm]);
                            break;
                        }
                        case 3: strcpy(label, TR(TXT_CROP_V_OVERSCAN)); snprintf(val, sizeof(val), "< %s >", nes_fe_get_overscan_v() ? TR(TXT_YES) : TR(TXT_NO)); break;
                        case 4: strcpy(label, TR(TXT_CROP_H_OVERSCAN)); snprintf(val, sizeof(val), "< %s >", nes_fe_get_overscan_h() ? TR(TXT_YES) : TR(TXT_NO)); break;
                        case 5: strcpy(label, TR(TXT_NO_SPRITE_LIMIT)); snprintf(val, sizeof(val), "< %s >", nes_fe_get_sprite_limit() ? TR(TXT_YES) : TR(TXT_NO)); break;
                        case 6: strcpy(label, TR(TXT_CPU_OVERCLOCK));   snprintf(val, sizeof(val), "< %s >", oc_lbl[nes_fe_get_cpu_oc() % 3]); break;
                        case 7:
                            strcpy(label, TR(TXT_AUDIO_RATE));
                            if (nes_fe_is_mapper85()) strcpy(val, "18kHz FM");
                            else snprintf(val, sizeof(val), "< %s >", odroid_settings_nes_audio_rate_get() ? "48kHz HQ" : "24kHz Eco");
                            break;
                        case 8:
                            strcpy(label, TR(TXT_POWER_MODE));
                            snprintf(val, sizeof(val), "< %s >",
                                     power_ov_lbl_get(odroid_settings_rom_power_override_get(ACTIVE_FILE->id)));
                            break;
                        case 9:
                            strcpy(label, TR(TXT_BATTERY_HUD));
                            snprintf(val, sizeof(val), "< %s >", odroid_settings_battery_hud_get() ? TR(TXT_ON) : TR(TXT_OFF));
                            break;
                        case 10: strcpy(label, TR(TXT_PERF_HUD)); snprintf(val, sizeof(val), "< %s >", nes_fe_get_perf_hud() ? TR(TXT_ON) : TR(TXT_OFF)); break;
                        }
                    }
                } else if (tid == PTAB_DIP) {
                    uint8_t dips[3];
                    cps1_fe_get_dips(dips);
                    if (i < 3) {
                        snprintf(label, sizeof(label), "DIP %c", 'A' + i);
                        format_dip_bits(dips[i], is_sel ? dip_bit_sel : -1, val, sizeof(val));
                    } else if (i == 3) {
                        strcpy(label, TR(TXT_RESET_DIPS));
                    } else {
                        strcpy(label, TR(TXT_APPLY_DIPS));
                    }
                } else if (tid == PTAB_CHT) {
#if CHEAT_CODES == 1
                    int total_c = (ACTIVE_FILE->cheat_count < MAX_CHEAT_CODES) ? ACTIVE_FILE->cheat_count : MAX_CHEAT_CODES;
                    if (i == 0) {
                        strcpy(label, TR(TXT_DISABLE_ALL_CHEATS));
                        snprintf(val, sizeof(val), "%u/%d", (unsigned)count_active_cheats_local(ACTIVE_FILE), total_c);
                    } else {
                        int ci = i - 1;
                        const char *desc = ACTIVE_FILE->cheat_descs[ci] ? ACTIVE_FILE->cheat_descs[ci] : ACTIVE_FILE->cheat_codes[ci];
                        snprintf(label, sizeof(label), "%.36s", desc ? desc : TR(TXT_CHEAT));
                        bool on = odroid_settings_ActiveGameGenieCodes_is_enabled(ACTIVE_FILE->id, ci);
                        strcpy(val, on ? TR(TXT_CHEAT_ON) : TR(TXT_CHEAT_OFF));
                    }
#endif
                }

                i18n_draw_text_line(px + 10, ry + 3, (uint16_t)(text_w - 10), label, rfg, rbg, 1, curr_lang);
                if (bar_val >= 0) {
                    int bx = px + text_w - 118;
                    njemu_ui_draw_bar(bx, ry + 4, 78, 10, bar_val, bar_max,
                                      sel_c, bg_c, is_sel ? sel_c : border_c);
                    njemu_ui_draw_text_r(px + text_w - 6, ry + 3, val, is_sel ? sel_fg_c : sel_c, rbg, true);
                } else if (val[0]) {
                    bool is_on_val = (strcmp(val, TR(TXT_CHEAT_ON)) == 0 || strcmp(val, TR(TXT_VAL_ON_UP)) == 0);
                    uint16_t vfg = !en ? dis_c : (is_on_val ? badge_s_c : (is_sel ? sel_fg_c : sel_c));
                    njemu_ui_draw_val_r(px + text_w - 6, ry + 3, val, vfg, is_sel ? sel_c : dis_c, rbg);
                }
            }

            if (n_items > max_vis) {
                njemu_ui_draw_scrollbar(px + pw - 8, list_y, list_h, n_items, max_vis, top);
            }

            /* Contextual bottom hint / toast inside content box (y = 197..215) */
            const char *hint = toast[0] ? toast : "";
            if (!hint[0]) {
                if (tid == PTAB_INPUT) {
                    if (is_gen) {
                        static const char * const gen_preset_hint[4] = {
                            "B:MD-B A:MD-C SEL/G:MD-A STA/T:Start",
                            "B:MD-A A:MD-B SEL/G:MD-C STA/T:Start",
                            "B:B A:C S:A St:Y G:X T:Z G+T:Sta S+S:Md",
                            "B:MD-C A:MD-B SEL:MD-A G:Mode STA/T:Sta"
                        };
                        hint = gen_preset_hint[gen_fe_get_preset() & 3u];
                    } else if (is_snes) {
                        static const char * const snes_preset_hint[4] = {
                            "B:Y A:B SEL:X STA:A G:R T:Sta G+T:Sel",
                            "B:B A:A SEL:Sel STA:Sta G:Y T:X G+T:LR",
                            "B:Y A:B SEL:L STA:R G:A T:Sta G+T:Sel",
                            "B:Y A:B SEL:X STA:A G:Sel T:Sta +G/T:LR"
                        };
                        hint = snes_preset_hint[snes_fe_get_preset() & 3u];
                    } else if (is_mvs) {
                        hint = mvs_fe_get_swap_ab()
                               ? "A:A  B:B  SEL:C  STA:D  GAME:1P  TIME:Coin"
                               : "B:A  A:B  SEL:C  STA:D  GAME:1P  TIME:Coin";
                    } else if (is_cps1) {
                        uint8_t gt = odroid_settings_cps1_gametime_mode_get();
                        if (is_cps1 && cps1_fe_is_dial() && cps1_fe_get_dial_mode() == 0)
                            hint = "Dial: GAME=CW  TIME=CCW";
                        else if (gt == 0) hint = "GAME=Btn3(or A+B)  TIME=Turbo-Btn1";
                        else if (gt == 1) hint = "GAME=A+B MegaCrash  TIME=Turbo-Btn1";
                        else if (gt == 2) hint = "GAME=Button 3  TIME=Turbo-Btn1";
                        else              hint = "GAME=Turbo-Btn1  TIME=Turbo-Btn2";
                    } else {
                        hint = odroid_settings_nes_gametime_mode_get()
                               ? "GAME=Turbo-A Hold  TIME=Turbo-B Hold"
                               : "GAME=Start  TIME=Select";
                    }
                } else if (tid == PTAB_DIP) {
                    hint = TR(TXT_HINT_DIP);
                } else if (tid == PTAB_CHT) {
                    hint = TR(TXT_HINT_CHEATS_LIVE);
                } else {
                    hint = TR(TXT_HINT_PER_GAME);
                }
            }
            njemu_ui_fill_rect(px + 1, py + ph - 19, pw - 2, 1, border_c);
            njemu_ui_fill_rect(px + 1, py + ph - 18, pw - 2, 17, toast[0] ? sel_c : alt_c);
            i18n_draw_text_line(px + 6, py + ph - 15, pw - 12, hint,
                                toast[0] ? bg_c : dis_c, toast[0] ? sel_c : alt_c, 1, curr_lang);

                /* Unified 22px Context-Aware Hardware Keycap Bar for Sub-Sheets (y = 218..239) */
                njemu_ui_fill_rect(0, 218, GW_LCD_WIDTH, 22, main_c);
                njemu_ui_fill_rect(0, 218, GW_LCD_WIDTH, 1, border_c);
                {
                    int fx = 6;
                    const int fy = 222;
                    const int fgap = 7;
                    if (tid == PTAB_CHT) {
                        fx = njemu_ui_draw_footer_dir_hint(fx, fy, UI_KEY_UD, TR(TXT_K_SELECT), false, main_c) + fgap;
                        fx = njemu_ui_draw_footer_key_hint(fx, fy, "A", TR(TXT_K_TOGGLE), true, main_c) + fgap;
                    } else if (tid == PTAB_DIP) {
                        fx = njemu_ui_draw_footer_dir_hint(fx, fy, UI_KEY_LR, TR(TXT_K_BIT), true, main_c) + fgap;
                        fx = njemu_ui_draw_footer_key_hint(fx, fy, "A", TR(TXT_K_TOGGLE), true, main_c) + fgap;
                    } else {
                        fx = njemu_ui_draw_footer_dir_hint(fx, fy, UI_KEY_LR, TR(TXT_K_ADJUST), true, main_c) + fgap;
                        fx = njemu_ui_draw_footer_key_hint(fx, fy, "A", TR(TXT_K_TOGGLE), true, main_c) + fgap;
                    }
                    fx = njemu_ui_draw_footer_key_hint(fx, fy, "T", TR(TXT_K_KEYMAP), false, main_c) + fgap;
                    (void)njemu_ui_draw_footer_key_hint(fx, fy, "B", TR(TXT_BACK), false, main_c);
                }
            }

            lcd_swap();
            dirty = false;
        } else {
            wdog_refresh();
            lcd_wait_for_vblank();
        }

        odroid_gamepad_state_t js;
        int k = njemu_input_poll(&in, &js);

        if (common_power_check_idle(js.bitmask != 0, true)) {
            njemu_input_init(&in, true);
            dirty = true;
            continue;
        }

        if (k < 0) continue;

        if (k == GW_BTN_POWER) {
            exit_action = 2;
            break;
        }
        if (k == GW_BTN_TIME) {
            njemu_show_help_overlay(true, emu_id, repaint);
            njemu_input_init(&in, true);
            bg_redraws = 2;
            dirty = true;
            continue;
        }
        if (k == GW_BTN_PAUSE) {
            exit_action = 0;
            break;
        }
        if (k == GW_BTN_B) {
            if (tid == PTAB_DIP) {
                tid = PTAB_CFG;
                bg_redraws = 2;
                dirty = true;
                continue;
            } else if (tid != PTAB_GAME) {
                tid = PTAB_GAME;
                bg_redraws = 2;
                dirty = true;
                continue;
            }
            exit_action = 0;
            break;
        }

        /* Handle Two-Column Action Deck navigation & actions */
        if (tid == PTAB_GAME) {
            int max_rows = (deck_col == 0) ? 7 : 6;
            if (k == GW_BTN_SELECT || k == GW_BTN_START) {
                deck_col ^= 1;
                if (deck_col == 0 && deck_row[0] == 2 && !has_save) deck_row[0] = 0;
                dirty = true;
                continue;
            }
            if (k == GW_BTN_UP) {
                deck_row[deck_col] = (deck_row[deck_col] + max_rows - 1) % max_rows;
                if (deck_col == 0 && deck_row[0] == 2 && !has_save) deck_row[0] = 1;
                dirty = true;
                continue;
            }
            if (k == GW_BTN_DOWN) {
                deck_row[deck_col] = (deck_row[deck_col] + 1) % max_rows;
                if (deck_col == 0 && deck_row[0] == 2 && !has_save) deck_row[0] = 3;
                dirty = true;
                continue;
            }

            int r = deck_row[deck_col];
            int dir = (k == GW_BTN_RIGHT) ? 1 : ((k == GW_BTN_LEFT) ? -1 : 0);
            bool enter = (k == GW_BTN_A);

            if (deck_col == 0) {
                if (dir != 0) {
                    deck_col = 1;
                    dirty = true;
                    continue;
                }
                if (!enter) continue;
                if (r == 0) {
                    exit_action = 0;
                    break;
                } else if (r == 1) {
                    power_set_tier(POWER_TIER_P4_280M);
                    odroid_system_emu_save_state(0);
                    cfg_dirty = false;
                    common_set_ingame_overlay(INGAME_OVERLAY_SAVE);
                    exit_action = 0;
                    break;
                } else if (r == 2 && has_save) {
                    power_set_tier(POWER_TIER_P4_280M);
                    odroid_system_emu_load_state(0);
                    common_set_ingame_overlay(INGAME_OVERLAY_LOAD);
                    exit_action = 0;
                    break;
                } else if (r == 3) {
                    exit_action = 2; /* Save & Sleep */
                    break;
                } else if (r == 4) {
                    exit_action = 3; /* Save & Home */
                    break;
                } else if (r == 5) {
                    if (odroid_overlay_confirm(TR(TXT_CONFIRM_RESET_GAME), false, repaint) == 1) {
                        if (is_gen)       gen_fe_reset_game();
                        else if (is_snes) snes_fe_reset_game();
                        else if (is_mvs)  mvs_fe_reset_game();
                        else if (is_cps1) cps1_fe_reset_game();
                        else              nes_fe_reset_game();
                        dip_dirty = false;
                        exit_action = 0;
                        break;
                    }
                    bg_redraws = 2;
                    njemu_input_init(&in, true);
                } else if (r == 6) {
                    if (odroid_overlay_confirm(TR(TXT_CONFIRM_EXIT_NOSAVE), false, repaint) == 1) {
                        exit_action = 1;
                        break;
                    }
                    bg_redraws = 2;
                    njemu_input_init(&in, true);
                }
            } else {
                /* Right Column: QUICK DECK */
                if (r == 0 && (dir || enter)) {
                    int lv = odroid_display_get_backlight() + (dir ? dir : 1);
                    if (lv < 0) lv = 0;
                    if (lv >= ODROID_BACKLIGHT_LEVEL_COUNT) lv = ODROID_BACKLIGHT_LEVEL_COUNT - 1;
                    odroid_display_set_backlight((int8_t)lv);
                    cfg_dirty = true;
                } else if (r == 1 && (dir || enter)) {
                    int lv = odroid_audio_volume_get() + (dir ? dir : 1);
                    if (lv < ODROID_AUDIO_VOLUME_MIN) lv = ODROID_AUDIO_VOLUME_MIN;
                    if (lv > ODROID_AUDIO_VOLUME_MAX) lv = ODROID_AUDIO_VOLUME_MAX;
                    odroid_audio_volume_set((int8_t)lv);
                    cfg_dirty = true;
                } else if (r == 2) {
                    if (dir != 0) {
                        if (is_gen)       gen_fe_set_preset((uint8_t)((gen_fe_get_preset() + (dir < 0 ? 3u : 1u)) & 3u));
                        else if (is_snes) snes_fe_set_preset((uint8_t)((snes_fe_get_preset() + (dir < 0 ? 3u : 1u)) & 3u));
                        else if (is_mvs)  mvs_fe_set_swap_ab(!mvs_fe_get_swap_ab());
                        else if (is_cps1) cps1_fe_set_swap_ab(!cps1_fe_get_swap_ab());
                        else              nes_fe_set_swap_ab(!nes_fe_get_swap_ab());
                        cfg_dirty = true;
                    } else if (enter) {
                        tid = PTAB_INPUT;
                        bg_redraws = 2;
                    }
                } else if (r == 3) {
                    if (dir < 0) {
                        deck_col = 0;
                    } else if (enter && ACTIVE_FILE && ACTIVE_FILE->cheat_count > 0) {
                        tid = PTAB_CHT;
                        bg_redraws = 2;
                    }
                } else if (r == 4) {
                    if (dir < 0) {
                        deck_col = 0;
                    } else if (enter) {
                        tid = PTAB_CFG;
                        bg_redraws = 2;
                    }
                } else if (r == 5) {
                    if (dir < 0) {
                        deck_col = 0;
                    } else if (enter) {
                        njemu_show_help_overlay(true, emu_id, repaint);
                        njemu_input_init(&in, true);
                        bg_redraws = 2;
                    }
                }
            }
            dirty = true;
            continue;
        }

        /* Sub-Sheet navigation */
        if (k == GW_BTN_UP) {
            for (int step = 0; step < n_items; step++) {
                *cur_sel = (*cur_sel + n_items - 1) % n_items;
                if (tab_item_enabled(tid, *cur_sel, has_save)) break;
            }
            dirty = true;
            continue;
        }
        if (k == GW_BTN_DOWN) {
            for (int step = 0; step < n_items; step++) {
                *cur_sel = (*cur_sel + 1) % n_items;
                if (tab_item_enabled(tid, *cur_sel, has_save)) break;
            }
            dirty = true;
            continue;
        }

        int sel = *cur_sel;
        int dir = (k == GW_BTN_RIGHT) ? 1 : ((k == GW_BTN_LEFT) ? -1 : 0);
        bool enter = (k == GW_BTN_A);
        if (!dir && !enter) continue;

        /* Handle sub-sheet action */
        if (tid == PTAB_INPUT) {
            uint8_t tm = odroid_settings_turbo_mask_get();
            if (is_gen) {
                static const uint8_t phys_bits[6] = {
                    TURBO_PHYS_B, TURBO_PHYS_A, TURBO_PHYS_SELECT,
                    TURBO_PHYS_START, TURBO_PHYS_GAME, TURBO_PHYS_TIME
                };
                if (sel == 0) {
                    uint8_t pr = gen_fe_get_preset();
                    pr = (uint8_t)((pr + (dir < 0 ? 3u : 1u)) & 3u);
                    gen_fe_set_preset(pr);
                    cfg_dirty = true;
                } else if (sel >= 1 && sel <= 6) {
                    odroid_settings_turbo_mask_set((uint8_t)(tm ^ phys_bits[sel - 1]));
                    cfg_dirty = true;
                } else if (sel == 7) {
                    uint8_t sp = odroid_settings_turbo_interval_get();
                    sp = (uint8_t)((sp + (dir < 0 ? 4u : 1u)) % 5u);
                    odroid_settings_turbo_interval_set(sp);
                    cfg_dirty = true;
                } else {
                    odroid_settings_turbo_mask_set(0u);
                    cfg_dirty = true;
                    snprintf(toast, sizeof(toast), "%s", TR(TXT_TOAST_TURBO_CLEARED));
                    toast_until_ms = get_elapsed_time() + 1200u;
                }
            } else if (is_snes) {
                static const uint8_t phys_bits[6] = {
                    TURBO_PHYS_B, TURBO_PHYS_A, TURBO_PHYS_SELECT,
                    TURBO_PHYS_START, TURBO_PHYS_GAME, TURBO_PHYS_TIME
                };
                if (sel == 0) {
                    uint8_t pr = snes_fe_get_preset();
                    pr = (uint8_t)((pr + (dir < 0 ? 3u : 1u)) & 3u);
                    snes_fe_set_preset(pr);
                    cfg_dirty = true;
                } else if (sel >= 1 && sel <= 6) {
                    odroid_settings_turbo_mask_set((uint8_t)(tm ^ phys_bits[sel - 1]));
                    cfg_dirty = true;
                } else if (sel == 7) {
                    uint8_t sp = odroid_settings_turbo_interval_get();
                    sp = (uint8_t)((sp + (dir < 0 ? 4u : 1u)) % 5u);
                    odroid_settings_turbo_interval_set(sp);
                    cfg_dirty = true;
                } else {
                    odroid_settings_turbo_mask_set(0u);
                    cfg_dirty = true;
                    snprintf(toast, sizeof(toast), "%s", TR(TXT_TOAST_TURBO_CLEARED));
                    toast_until_ms = get_elapsed_time() + 1200u;
                }
            } else if (is_mvs) {
                static const uint8_t mvs_bits[4] = {
                    TURBO_PHYS_B, TURBO_PHYS_A, TURBO_PHYS_SELECT, TURBO_PHYS_START
                };
                if (sel == 0) {
                    mvs_fe_set_swap_ab(!mvs_fe_get_swap_ab());
                    cfg_dirty = true;
                } else if (sel >= 1 && sel <= 4) {
                    odroid_settings_turbo_mask_set((uint8_t)(tm ^ mvs_bits[sel - 1]));
                    cfg_dirty = true;
                } else if (sel == 5) {
                    uint8_t sp = odroid_settings_turbo_interval_get();
                    sp = (uint8_t)((sp + (dir < 0 ? 4u : 1u)) % 5u);
                    odroid_settings_turbo_interval_set(sp);
                    cfg_dirty = true;
                } else {
                    odroid_settings_turbo_mask_set(0u);
                    cfg_dirty = true;
                    snprintf(toast, sizeof(toast), "%s", TR(TXT_TOAST_TURBO_CLEARED));
                    toast_until_ms = get_elapsed_time() + 1200u;
                }
            } else if (sel == 0) {
                if (is_cps1) cps1_fe_set_swap_ab(!cps1_fe_get_swap_ab());
                else         nes_fe_set_swap_ab(!nes_fe_get_swap_ab());
                cfg_dirty = true;
            } else if (sel == 1) {
                odroid_settings_turbo_mask_set((uint8_t)(tm ^ TURBO_PHYS_B));
                cfg_dirty = true;
            } else if (sel == 2) {
                odroid_settings_turbo_mask_set((uint8_t)(tm ^ TURBO_PHYS_A));
                cfg_dirty = true;
            } else if (sel == 3) {
                uint8_t sp = odroid_settings_turbo_interval_get();
                sp = (uint8_t)((sp + (dir < 0 ? 4u : 1u)) % 5u);
                odroid_settings_turbo_interval_set(sp);
                cfg_dirty = true;
            } else if (sel == 4) {
                if (is_cps1) {
                    uint8_t m = odroid_settings_cps1_gametime_mode_get();
                    m = (uint8_t)((m + (dir < 0 ? 3u : 1u)) % 4u);
                    odroid_settings_cps1_gametime_mode_set(m);
                } else {
                    odroid_settings_nes_gametime_mode_set(odroid_settings_nes_gametime_mode_get() ^ 1u);
                }
                cfg_dirty = true;
            } else if (sel == 5 && is_cps1 && cps1_fe_is_dial()) {
                cps1_fe_set_dial_mode(cps1_fe_get_dial_mode() ^ 1u);
                cfg_dirty = true;
            } else {
                odroid_settings_turbo_mask_set(0u);
                cfg_dirty = true;
                snprintf(toast, sizeof(toast), "%s", TR(TXT_TOAST_TURBO_CLEARED));
                toast_until_ms = get_elapsed_time() + 1200u;
            }
        } else if (tid == PTAB_CFG) {
            if (is_gen) {
                if (sel == 0) {
                    gen_fe_set_scale_mode(gen_fe_get_scale_mode() ^ 1u);
                    bg_redraws = 2;
                    cfg_dirty = true;
                } else if (sel == 1) {
                    gen_fe_set_pad_type(gen_fe_get_pad_type() ^ 1u);
                    cfg_dirty = true;
                } else if (sel == 2) {
                    uint8_t rg = gen_fe_get_region();
                    rg = (uint8_t)((rg + (dir < 0 ? 3u : 1u)) & 3u);
                    gen_fe_set_region(rg);
                    cfg_dirty = true;
                } else if (sel == 3) {
                    uint8_t ov = odroid_settings_rom_power_override_get(ACTIVE_FILE->id);
                    ov = (uint8_t)((ov + (dir < 0 ? 3u : 1u)) % 4u);
                    odroid_settings_rom_power_override_set(ACTIVE_FILE->id, ov);
                    cfg_dirty = true;
                } else if (sel == 4) {
                    odroid_settings_battery_hud_set(!odroid_settings_battery_hud_get());
                    cfg_dirty = true;
                } else if (sel == 5) {
                    gen_fe_set_perf_hud(!gen_fe_get_perf_hud());
                    cfg_dirty = true;
                }
            } else if (is_snes) {
                if (sel == 0) {
                    uint8_t sc = snes_fe_get_scale_mode();
                    sc = (uint8_t)((sc + (dir < 0 ? 2u : 1u)) % 3u);
                    snes_fe_set_scale_mode(sc);
                    bg_redraws = 2;
                    cfg_dirty = true;
                } else if (sel == 1) {
                    uint8_t ov = odroid_settings_rom_power_override_get(ACTIVE_FILE->id);
                    ov = (uint8_t)((ov + (dir < 0 ? 3u : 1u)) % 4u);
                    odroid_settings_rom_power_override_set(ACTIVE_FILE->id, ov);
                    cfg_dirty = true;
                } else if (sel == 2) {
                    odroid_settings_battery_hud_set(!odroid_settings_battery_hud_get());
                    cfg_dirty = true;
                } else if (sel == 3) {
                    snes_fe_set_perf_hud(!snes_fe_get_perf_hud());
                    cfg_dirty = true;
                }
            } else if (is_mvs) {
                if (sel == 0) {
                    mvs_fe_set_disp_mode(mvs_fe_get_disp_mode() ^ 1u);
                    bg_redraws = 2;
                    cfg_dirty = true;
                } else if (sel == 1) {
                    uint8_t ov = odroid_settings_rom_power_override_get(ACTIVE_FILE->id);
                    ov = (uint8_t)((ov + (dir < 0 ? 3u : 1u)) % 4u);
                    odroid_settings_rom_power_override_set(ACTIVE_FILE->id, ov);
                    cfg_dirty = true;
                } else if (sel == 2) {
                    odroid_settings_battery_hud_set(!odroid_settings_battery_hud_get());
                    cfg_dirty = true;
                } else if (sel == 3) {
                    mvs_fe_set_perf_hud(!mvs_fe_get_perf_hud());
                    cfg_dirty = true;
                } else if (sel == 4 && enter) {
                    mvs_fe_trigger_unibios_menu();
                    exit_action = 0;
                    break;
                } else if (sel == 5 && enter) {
                    mvs_fe_trigger_test_menu();
                    exit_action = 0;
                    break;
                }
            } else if (is_cps1) {
                if (sel == 0) {
                    uint8_t dm = cps1_fe_get_disp_mode();
                    if (cps1_fe_is_vertical()) dm = (dm == 2) ? 3 : 2;
                    else                       dm = (dm == 0) ? 1 : 0;
                    cps1_fe_set_disp_mode(dm);
                    bg_redraws = 2;
                    cfg_dirty = true;
                } else if (sel == 1) {
                    uint8_t ov = odroid_settings_rom_power_override_get(ACTIVE_FILE->id);
                    ov = (uint8_t)((ov + (dir < 0 ? 3u : 1u)) % 4u);
                    odroid_settings_rom_power_override_set(ACTIVE_FILE->id, ov);
                    cfg_dirty = true;
                } else if (sel == 2) {
                    uint8_t z = odroid_settings_cps1_z80_mute_skip_get() ^ 1u;
                    odroid_settings_cps1_z80_mute_skip_set(z);
                    cps1_fe_set_z80_mute_skip(z);
                    cfg_dirty = true;
                } else if (sel == 3) {
                    odroid_settings_battery_hud_set(!odroid_settings_battery_hud_get());
                    cfg_dirty = true;
                } else if (sel == 4) {
                    cps1_fe_set_perf_hud(!cps1_fe_get_perf_hud());
                    cfg_dirty = true;
                } else if (sel == 5 && enter) {
                    if (is_qsound) {
                        cps1_fe_trigger_service_menu();
                        exit_action = 0;
                        break;
                    } else {
                        tid = PTAB_DIP;
                        bg_redraws = 2;
                    }
                }
            } else {
                if (sel == 0) {
                    uint8_t cnt = nes_fe_get_palette_count();
                    uint8_t p   = nes_fe_get_palette();
                    p = (uint8_t)((p + (dir < 0 ? (cnt - 1u) : 1u)) % cnt);
                    nes_fe_set_palette(p);
                    bg_redraws = 2;
                    cfg_dirty = true;
                } else if (sel == 1) {
                    int m = odroid_display_get_scaling_mode() + (dir < 0 ? -1 : 1);
                    if (m < 0) m = ODROID_DISPLAY_SCALING_COUNT - 1;
                    if (m >= ODROID_DISPLAY_SCALING_COUNT) m = 0;
                    odroid_display_set_scaling_mode((odroid_display_scaling_t)m);
                    bg_redraws = 2;
                    cfg_dirty = true;
                } else if (sel == 2) {
                    int m = odroid_display_get_filter_mode() + (dir < 0 ? -1 : 1);
                    if (m < 0) m = ODROID_DISPLAY_FILTER_COUNT - 1;
                    if (m >= ODROID_DISPLAY_FILTER_COUNT) m = 0;
                    odroid_display_set_filter_mode((odroid_display_filter_t)m);
                    bg_redraws = 2;
                    cfg_dirty = true;
                } else if (sel == 3) {
                    nes_fe_set_overscan_v(!nes_fe_get_overscan_v());
                    bg_redraws = 2;
                    cfg_dirty = true;
                } else if (sel == 4) {
                    nes_fe_set_overscan_h(!nes_fe_get_overscan_h());
                    bg_redraws = 2;
                    cfg_dirty = true;
                } else if (sel == 5) {
                    nes_fe_set_sprite_limit(!nes_fe_get_sprite_limit());
                    cfg_dirty = true;
                } else if (sel == 6) {
                    uint8_t oc = nes_fe_get_cpu_oc();
                    oc = (uint8_t)((oc + (dir < 0 ? 2u : 1u)) % 3u);
                    nes_fe_set_cpu_oc(oc);
                    cfg_dirty = true;
                } else if (sel == 7 && !nes_fe_is_mapper85()) {
                    odroid_settings_nes_audio_rate_set(odroid_settings_nes_audio_rate_get() ^ 1u);
                    nes_fe_mark_audio_rate_dirty();
                    cfg_dirty = true;
                } else if (sel == 8) {
                    uint8_t ov = odroid_settings_rom_power_override_get(ACTIVE_FILE->id);
                    ov = (uint8_t)((ov + (dir < 0 ? 3u : 1u)) % 4u);
                    odroid_settings_rom_power_override_set(ACTIVE_FILE->id, ov);
                    cfg_dirty = true;
                } else if (sel == 9) {
                    odroid_settings_battery_hud_set(!odroid_settings_battery_hud_get());
                    cfg_dirty = true;
                } else if (sel == 10) {
                    nes_fe_set_perf_hud(!nes_fe_get_perf_hud());
                    cfg_dirty = true;
                }
            }
        } else if (tid == PTAB_DIP && is_cps1) {
            if (sel < 3) {
                if (dir != 0) {
                    /* Left moves toward MSB (bit 7), Right moves toward LSB (bit 0) */
                    dip_bit_sel = (dip_bit_sel - dir + 8) & 7;
                } else if (enter) {
                    uint8_t dips[3];
                    cps1_fe_get_dips(dips);
                    cps1_fe_set_dip(sel, (uint8_t)(dips[sel] ^ (1u << dip_bit_sel)));
                    dip_dirty = true;
                    cfg_dirty = true;
                }
            } else if (sel == 3 && enter) {
                cps1_fe_reset_dips();
                dip_dirty = true;
                cfg_dirty = true;
                snprintf(toast, sizeof(toast), "%s", TR(TXT_TOAST_DIPS_DEFAULT));
                toast_until_ms = get_elapsed_time() + 1300u;
            } else if (sel == 4 && enter) {
                cps1_fe_reset_game();
                dip_dirty = false;
                exit_action = 0;
                break;
            }
        } else if (tid == PTAB_CHT) {
#if CHEAT_CODES == 1
            int total_c = (ACTIVE_FILE->cheat_count < MAX_CHEAT_CODES) ? ACTIVE_FILE->cheat_count : MAX_CHEAT_CODES;
            if (sel == 0) {
                for (int c = 0; c < total_c; c++) {
                    odroid_settings_ActiveGameGenieCodes_set(ACTIVE_FILE->id, c, false);
                }
                emu_apply_live_cheats(ACTIVE_FILE);
                cfg_dirty = true;
                snprintf(toast, sizeof(toast), "%s", TR(TXT_TOAST_CHEATS_OFF));
                toast_until_ms = get_elapsed_time() + 1200u;
            } else {
                int ci = sel - 1;
                bool on = odroid_settings_ActiveGameGenieCodes_is_enabled(ACTIVE_FILE->id, ci);
                odroid_settings_ActiveGameGenieCodes_set(ACTIVE_FILE->id, ci, !on);
                emu_apply_live_cheats(ACTIVE_FILE);
                cfg_dirty = true;
            }
#endif
        }

        dirty = true;
    }

    /* NJEMU DIP-change reset prompt on exit */
    if (exit_action == 0 && dip_dirty && is_cps1) {
        if (odroid_overlay_confirm(TR(TXT_CONFIRM_DIP_RESET), true, repaint) == 1) {
            cps1_fe_reset_game();
        }
    }

    /* Wait cleanly for release before returning to gameplay */
    if (exit_action == 0) {
        odroid_gamepad_state_t js;
        while (1) {
            odroid_input_read_gamepad(&js);
            if (js.bitmask == 0) break;
            wdog_refresh();
            lcd_wait_for_vblank();
        }
    }

    odroid_settings_StartupFile_set(NULL);

    if (exit_action == 1) {
        /* Exit (No Save): switch_app(0) commits StartupFile=0 + any dirty cfg in one write */
        odroid_system_switch_app(0);
    } else if (exit_action == 2) {
        /* Save & Sleep: deferred save + sleep commits save_ts + cfg + StartupFile once */
        power_set_tier(POWER_TIER_P4_280M);
        odroid_system_emu_save_state_deferred(0);
        odroid_system_sleep();
    } else if (exit_action == 3) {
        /* Save & Exit: deferred save + switch_app(0) commits save_ts + cfg + StartupFile=0 once */
        power_set_tier(POWER_TIER_P4_280M);
        odroid_system_emu_save_state_deferred(0);
        odroid_system_switch_app(0);
    } else if (cfg_dirty) {
        /* Commit config at P0 64 MHz (NOR flash erase is hardware-timed, no 280 MHz boost needed) */
        odroid_settings_commit();
    }

    (void)odroid_system_get_stats();
    power_set_tier(prev_tier);
    audio_set_menu_pause(false);
    odroid_audio_mute(false);
    return 0;
}
