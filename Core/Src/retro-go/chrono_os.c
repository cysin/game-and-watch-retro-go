#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "chrono_os.h"
#include "rg_ui_njemu.h"
#include "rg_i18n.h"
#include "rg_rtc.h"
#include "rg_emulators.h"
#include "gui.h"
#include "common.h"
#include "gw_lcd.h"
#include "gw_input.h"
#include "gw_power.h"
#include "odroid_system.h"
#include "odroid_audio.h"
#include "odroid_display.h"
#include "odroid_settings.h"
#include "odroid_overlay.h"
#include "cps1_xip_format.h"
#include "main.h"

/* ============================================================================
 * 1. CHRONO OS Brand Identity: Horology Hourglass Emblem & Bespoke Wordmark
 *    100% Procedural / IntFlash Only (0 Bytes ExtFlash)
 * ========================================================================== */

/* 16x14 Horology Octagon + Twin-Triangle Hourglass Mini Emblem (28 bytes) */
static const uint16_t chrono_mini_emblem[14] = {
    0x0FF0, 0x318C, 0x4002, 0x4FF2, 0x87E1, 0x83C1, 0xC183,
    0xC183, 0x83C1, 0x87E1, 0x4FF2, 0x4002, 0x318C, 0x0FF0
};

void chrono_draw_mini_emblem(int x, int y, uint16_t color)
{
    uint16_t *fb = lcd_get_active_buffer();
    for (int r = 0; r < 14; r++) {
        int dy = y + r;
        if ((unsigned)dy >= (unsigned)GW_LCD_HEIGHT) continue;
        uint16_t bits = chrono_mini_emblem[r];
        uint16_t *dst = &fb[dy * GW_LCD_WIDTH];
        for (int c = 0; c < 16; c++) {
            if (bits & (0x8000u >> c)) {
                int dx = x + c;
                if ((unsigned)dx < (unsigned)GW_LCD_WIDTH) dst[dx] = color;
            }
        }
    }
}

static void draw_octagon_ring(int cx, int cy, int r, int thick, uint16_t c)
{
    if (r < 4) return;
    int cut = (r * 41) / 100; /* ~r / (1 + sqrt(2)) for crisp 45-deg bezel */
    int flat = r - cut;

    for (int t = 0; t < thick; t++) {
        int rr = r - t;
        int ff = flat;
        if (ff > rr) ff = rr;
        /* Top & bottom horizontal edges */
        njemu_ui_fill_rect(cx - ff, cy - rr, ff * 2 + 1, 1, c);
        njemu_ui_fill_rect(cx - ff, cy + rr, ff * 2 + 1, 1, c);
        /* Left & right vertical edges */
        njemu_ui_fill_rect(cx - rr, cy - ff, 1, ff * 2 + 1, c);
        njemu_ui_fill_rect(cx + rr, cy - ff, 1, ff * 2 + 1, c);
        /* 4 diagonal 45-degree bevels */
        int steps = rr - ff;
        for (int s = 0; s <= steps; s++) {
            njemu_ui_fill_rect(cx - ff - s, cy - rr + s, 1, 1, c);
            njemu_ui_fill_rect(cx + ff + s, cy - rr + s, 1, 1, c);
            njemu_ui_fill_rect(cx - ff - s, cy + rr - s, 1, 1, c);
            njemu_ui_fill_rect(cx + ff + s, cy + rr - s, 1, 1, c);
        }
    }
}

void chrono_draw_emblem_large(int cx, int cy, int radius, int sand_phase,
                              uint16_t ring_c, uint16_t glass_c, uint16_t sand_c)
{
    /* Outer precision chamfered watch bezel + inner dial hairline */
    draw_octagon_ring(cx, cy, radius, 2, ring_c);
    if (radius >= 14) {
        draw_octagon_ring(cx, cy, radius - 4, 1, curr_colors->border_c);
        /* 4 cardinal horology dial ticks (12 / 6 / 9 / 3 o'clock) */
        njemu_ui_fill_rect(cx - 1, cy - radius + 2, 3, 4, ring_c);
        njemu_ui_fill_rect(cx - 1, cy + radius - 5, 3, 4, ring_c);
        njemu_ui_fill_rect(cx - radius + 2, cy - 1, 4, 3, ring_c);
        njemu_ui_fill_rect(cx + radius - 5, cy - 1, 4, 3, ring_c);
    }

    /* Twin-triangle precision hourglass crystal inside bezel */
    int hh = (radius * 55) / 100;
    if (hh < 5) return;
    int hw = hh - 1;

    /* Upper & lower horizontal crystal caps */
    njemu_ui_fill_rect(cx - hw, cy - hh, hw * 2 + 1, 2, glass_c);
    njemu_ui_fill_rect(cx - hw, cy + hh - 1, hw * 2 + 1, 2, glass_c);

    /* Converging diagonal crystal walls + golden sand fill */
    for (int dy = 2; dy < hh; dy++) {
        int span = ((hh - dy) * hw) / hh;
        if (span < 1) span = 1;
        /* Upper chamber outline + sand */
        njemu_ui_fill_rect(cx - span, cy - hh + dy, 1, 1, glass_c);
        njemu_ui_fill_rect(cx + span, cy - hh + dy, 1, 1, glass_c);
        if (dy >= 4 && span > 1) {
            njemu_ui_fill_rect(cx - span + 1, cy - hh + dy, span * 2 - 1, 1, sand_c);
        }
        /* Lower chamber outline + accumulated sand base */
        njemu_ui_fill_rect(cx - span, cy + hh - 1 - dy, 1, 1, glass_c);
        njemu_ui_fill_rect(cx + span, cy + hh - 1 - dy, 1, 1, glass_c);
        if (dy <= 5 && span > 1) {
            njemu_ui_fill_rect(cx - span + 1, cy + hh - 1 - dy, span * 2 - 1, 1, sand_c);
        }
    }

    /* Center glowing aperture + animated falling sand grain */
    njemu_ui_fill_rect(cx - 1, cy - 1, 3, 2, sand_c);
    if (sand_phase >= 0 && hh >= 8) {
        int gy = cy + 1 + (sand_phase % (hh - 4));
        njemu_ui_fill_rect(cx, gy, 1, 2, sand_c);
    }
}

/* Bespoke 14x16 chamfered geometric wordmark glyphs for C, H, R, O, N, O */
static void draw_geo_letter(int x, int y, char ch, uint16_t fg)
{
    const int w = 13, h = 16, t = 2;
    switch (ch) {
    case 'C':
        njemu_ui_fill_rect(x + 2, y,         w - 4, t, fg);
        njemu_ui_fill_rect(x + 2, y + h - t, w - 4, t, fg);
        njemu_ui_fill_rect(x,     y + 2,     t, h - 4, fg);
        njemu_ui_fill_rect(x + 1, y + 1,     2, 2, fg);
        njemu_ui_fill_rect(x + 1, y + h - 3, 2, 2, fg);
        njemu_ui_fill_rect(x + w - t, y + 2, t, 3, fg);
        njemu_ui_fill_rect(x + w - t, y + h - 5, t, 3, fg);
        break;
    case 'H':
        njemu_ui_fill_rect(x,         y,     t, h, fg);
        njemu_ui_fill_rect(x + w - t, y,     t, h, fg);
        njemu_ui_fill_rect(x + t,     y + 7, w - t * 2, t, fg);
        break;
    case 'R':
        njemu_ui_fill_rect(x,         y,     t, h, fg);
        njemu_ui_fill_rect(x + t,     y,     w - t - 2, t, fg);
        njemu_ui_fill_rect(x + t,     y + 7, w - t - 2, t, fg);
        njemu_ui_fill_rect(x + w - t, y + 2, t, 5, fg);
        njemu_ui_fill_rect(x + w - 3, y + 1, 2, 2, fg);
        njemu_ui_fill_rect(x + w - 3, y + 6, 2, 2, fg);
        for (int k = 0; k < 7; k++) {
            njemu_ui_fill_rect(x + 5 + k, y + 9 + k, 2, 1, fg);
        }
        break;
    case 'O':
        njemu_ui_fill_rect(x + 2,     y,         w - 4, t, fg);
        njemu_ui_fill_rect(x + 2,     y + h - t, w - 4, t, fg);
        njemu_ui_fill_rect(x,         y + 2,     t, h - 4, fg);
        njemu_ui_fill_rect(x + w - t, y + 2,     t, h - 4, fg);
        njemu_ui_fill_rect(x + 1,     y + 1,     2, 2, fg);
        njemu_ui_fill_rect(x + w - 3, y + 1,     2, 2, fg);
        njemu_ui_fill_rect(x + 1,     y + h - 3, 2, 2, fg);
        njemu_ui_fill_rect(x + w - 3, y + h - 3, 2, 2, fg);
        break;
    case 'N':
        njemu_ui_fill_rect(x,         y, t, h, fg);
        njemu_ui_fill_rect(x + w - t, y, t, h, fg);
        for (int k = 0; k < 12; k++) {
            int dx = x + 2 + (k * 7) / 11;
            njemu_ui_fill_rect(dx, y + 2 + k, 2, 1, fg);
        }
        break;
    default:
        break;
    }
}

void chrono_draw_wordmark(int x, int y, uint16_t fg, uint16_t accent, uint16_t bg)
{
    static const char word[6] = { 'C', 'H', 'R', 'O', 'N', 'O' };
    int cx = x;
    for (int i = 0; i < 6; i++) {
        draw_geo_letter(cx, y, word[i], fg);
        cx += 18;
    }
    /* Chamfered OS badge pill beside wordmark */
    njemu_ui_draw_chamfer_pill(cx + 3, y, 28, 16, accent, accent, bg, "OS");
}

void chrono_draw_boot_frame(int step)
{
    uint16_t bg_c   = curr_colors->bg_c;
    uint16_t sel_c  = curr_colors->sel_c;
    uint16_t fg_c   = curr_colors->sel_fg_c;
    uint16_t dis_c  = curr_colors->dis_c;
    uint16_t brd_c  = curr_colors->border_c;

    njemu_ui_fill_rect(0, 0, GW_LCD_WIDTH, GW_LCD_HEIGHT, bg_c);

    /* Subtle outer precision hairline bezel */
    njemu_ui_draw_card(10, 10, 300, 220, bg_c, brd_c, false);

    /* Expanding Horology Hourglass Emblem centered at (160, 74) */
    int rad = (step < 4) ? (10 + step * 4) : 24;
    int sand_p = (step >= 3) ? ((step - 3) * 3) : -1;
    uint16_t r_col = (step < 3) ? get_darken_pixel_d(sel_c, bg_c, (uint16_t)(40 + step * 20)) : sel_c;
    chrono_draw_emblem_large(160, 74, rad, sand_p, r_col, fg_c, sel_c);

    /* Wordmark fades in cleanly from step 3 onward (width = 6*18 + 31 = 139 px) */
    if (step >= 3) {
        int pct = (step == 3) ? 45 : ((step == 4) ? 75 : 100);
        uint16_t wf = get_darken_pixel_d(fg_c, bg_c, (uint16_t)pct);
        uint16_t wa = get_darken_pixel_d(sel_c, bg_c, (uint16_t)pct);
        chrono_draw_wordmark((GW_LCD_WIDTH - 139) / 2, 114, wf, wa, bg_c);
    }

    /* Subtitle + 5 Console Signature LED Dots from step 5 onward */
    if (step >= 5) {
        const char *sub = "POCKET ARCHIVE";
        int sw = i18n_get_text_width(sub, curr_lang);
        int sx = (GW_LCD_WIDTH - sw) / 2;
        njemu_ui_fill_rect(sx - 34, 145, 26, 1, brd_c);
        njemu_ui_fill_rect(sx + sw + 8, 145, 26, 1, brd_c);
        i18n_draw_text_line((uint16_t)sx, 140, (uint16_t)(sw + 4), sub, dis_c, bg_c, 1, curr_lang);

        static const emu_id_t sys_list[5] = {
            EMU_ID_NES, EMU_ID_CPS1, EMU_ID_MVS, EMU_ID_SNES, EMU_ID_GEN
        };
        int lit = step - 4;
        if (lit > 5) lit = 5;
        const int cw = 44, gap = 8;
        const int x0 = (GW_LCD_WIDTH - (5 * cw + 4 * gap)) / 2;
        for (int i = 0; i < 5; i++) {
            int cx = x0 + i * (cw + gap);
            bool on = (i < lit);
            uint16_t sc = on ? njemu_emu_accent_color(sys_list[i]) : brd_c;
            njemu_ui_draw_card(cx, 164, cw, 34, curr_colors->surface_c, sc, false);
            njemu_ui_draw_icon16x12(cx + (cw - 16) / 2, 170, njemu_emu_icon_id(sys_list[i]), sc);
            const char *tag = njemu_emu_short_tag(sys_list[i]);
            int tw = i18n_get_text_width(tag, curr_lang);
            i18n_draw_text_line((uint16_t)(cx + (cw - tw) / 2), 184, (uint16_t)(cw - 4),
                                tag, on ? curr_colors->text_c : dis_c, curr_colors->surface_c, 1, curr_lang);
        }
    }
}

void chrono_draw_sleep_frame(int collapse_px)
{
    uint16_t bg_c  = curr_colors->bg_c;
    uint16_t sel_c = curr_colors->sel_c;
    uint16_t fg_c  = curr_colors->sel_fg_c;
    uint16_t dis_c = curr_colors->dis_c;

    if (collapse_px <= 0) {
        njemu_ui_fill_rect(0, 0, GW_LCD_WIDTH, GW_LCD_HEIGHT, bg_c);
        chrono_draw_emblem_large(160, 92, 22, 2, sel_c, fg_c, sel_c);
        chrono_draw_wordmark((GW_LCD_WIDTH - 139) / 2, 130, fg_c, sel_c, bg_c);
        const char *msg = TR(TXT_STANDBY);
        int mw = i18n_get_text_width(msg, curr_lang);
        i18n_draw_text_line((uint16_t)((GW_LCD_WIDTH - mw) / 2), 158, (uint16_t)(mw + 4), msg, dis_c, bg_c, 1, curr_lang);
        return;
    }

    /* Precision horizontal shutter collapse to black */
    if (collapse_px >= 118) {
        njemu_ui_fill_rect(0, 0, GW_LCD_WIDTH, GW_LCD_HEIGHT, 0x0000);
        njemu_ui_fill_rect(80, 119, 160, 2, sel_c);
        return;
    }
    njemu_ui_fill_rect(0, 0, GW_LCD_WIDTH, collapse_px, 0x0000);
    njemu_ui_fill_rect(0, GW_LCD_HEIGHT - collapse_px, GW_LCD_WIDTH, collapse_px, 0x0000);
    njemu_ui_fill_rect(0, collapse_px, GW_LCD_WIDTH, 1, sel_c);
    njemu_ui_fill_rect(0, GW_LCD_HEIGHT - collapse_px - 1, GW_LCD_WIDTH, 1, sel_c);
}

void chrono_boot_ceremony(void)
{
    odroid_gamepad_state_t js;
    bool released_once = false;

    /* Phase 1: Play full 10-step boot animation smoothly (~70 ms/step) without
     * being aborted by POWER / LEFT buttons still held from cold boot or dual-boot. */
    for (int step = 0; step <= 9; step++) {
        wdog_refresh();
        lcd_sleep_while_swap_pending();
        chrono_draw_boot_frame(step);
        lcd_swap();

        odroid_input_read_gamepad(&js);
        if (js.bitmask == 0) {
            released_once = true;
        }

        if (step < 9) {
            uint32_t t0 = get_elapsed_time();
            while (get_elapsed_time_since(t0) < 70u) {
                wdog_refresh();
                lcd_wait_for_vblank();
                odroid_input_read_gamepad(&js);
                if (js.bitmask == 0) {
                    released_once = true;
                }
            }
        }
    }

    /* Phase 2: Hold the completed boot screen for 3 seconds before entering Home.
     * Only a deliberate fresh face-button press (A / B / GAME) after all boot keys
     * have been released can skip the hold early. */
    const uint16_t skip_mask = (uint16_t)((1u << GW_BTN_A) | (1u << GW_BTN_B) | (1u << GW_BTN_GAME));
    uint32_t hold_t0 = get_elapsed_time();
    while (get_elapsed_time_since(hold_t0) < 3000u) {
        wdog_refresh();
        lcd_wait_for_vblank();
        odroid_input_read_gamepad(&js);
        if (js.bitmask == 0) {
            released_once = true;
        } else if (released_once && (js.bitmask & skip_mask) != 0) {
            break;
        }
    }
}

void chrono_sleep_ceremony(void)
{
    /* Phase 1: Show full CHRONO OS STANDBY screen for 1.0 second */
    wdog_refresh();
    lcd_sleep_while_swap_pending();
    chrono_draw_sleep_frame(0);
    lcd_swap();
    uint32_t hold_t0 = get_elapsed_time();
    while (get_elapsed_time_since(hold_t0) < 1000u) {
        wdog_refresh();
        lcd_wait_for_vblank();
    }

    /* Phase 2: Crisp 60 fps (2x faster) horizontal shutter collapse (~216 ms total) */
    static const int steps[12] = { 9, 18, 30, 42, 57, 72, 85, 98, 106, 112, 116, 120 };
    for (int i = 0; i < 12; i++) {
        wdog_refresh();
        lcd_sleep_while_swap_pending();
        chrono_draw_sleep_frame(0);
        chrono_draw_sleep_frame(steps[i]);
        lcd_swap();
        if (i == 11) {
            /* Brief 2-frame hold on final gold horizontal line before cutting to black */
            lcd_wait_for_vblank();
            wdog_refresh();
            lcd_wait_for_vblank();
        }
    }
    lcd_sleep_while_swap_pending();
    njemu_ui_fill_rect(0, 0, GW_LCD_WIDTH, GW_LCD_HEIGHT, 0x0000);
    lcd_swap();
    lcd_sleep_while_swap_pending();
}

/* ============================================================================
 * 2. Procedural Physical Cartridge & Arcade PCB Renderer
 * ========================================================================== */

void chrono_draw_cartridge_mini(int x, int y, emu_id_t eid, bool has_save)
{
    /* Compact 52x62 physical cartridge silhouette for Home Hero Card */
    const int w = 52, h = 62;
    uint16_t sys_c  = njemu_emu_accent_color(eid);
    uint16_t bg_c   = curr_colors->bg_c;
    uint16_t body_c = curr_colors->main_c;
    uint16_t brd_c  = curr_colors->border_c;

    if (eid == EMU_ID_GEN) {
        /* Curved-arch Genesis cartridge silhouette */
        njemu_ui_fill_rect(x + 6, y,     w - 12, 2, sys_c);
        njemu_ui_fill_rect(x + 2, y + 2, w - 4,  3, body_c);
        njemu_ui_draw_card(x, y + 4, w, h - 4, body_c, brd_c, true);
        njemu_ui_fill_rect(x + w - 4, y + 22, 4, 8, bg_c); /* Side lock notch */
    } else if (eid == EMU_ID_SNES) {
        /* Beveled SNES cart with side grip pillars */
        njemu_ui_draw_card(x, y, w, h, body_c, brd_c, true);
        njemu_ui_fill_rect(x + 3, y + 4, 5, h - 10, bg_c);
        njemu_ui_fill_rect(x + w - 8, y + 4, 5, h - 10, bg_c);
    } else if (eid == EMU_ID_CPS1) {
        /* Arcade PCB card (unified full 52x62 silhouette, 4 brass corner mounts + top IC chips) */
        njemu_ui_draw_card(x, y, w, h, body_c, brd_c, true);
        njemu_ui_fill_rect(x + 3, y + 3, 2, 2, curr_colors->sel_c);
        njemu_ui_fill_rect(x + w - 5, y + 3, 2, 2, curr_colors->sel_c);
        njemu_ui_fill_rect(x + 3, y + h - 5, 2, 2, curr_colors->sel_c);
        njemu_ui_fill_rect(x + w - 5, y + h - 5, 2, 2, curr_colors->sel_c);
        for (int ic = 0; ic < 3; ic++) {
            njemu_ui_draw_border(x + 11 + ic * 11, y + 4, 8, 5, brd_c);
        }
    } else {
        /* NES / MVS classic rectangular cart with top grip ribs */
        njemu_ui_draw_card(x, y, w, h, body_c, brd_c, true);
        for (int r = 0; r < 4; r++) {
            njemu_ui_fill_rect(x + 5, y + 3 + r * 2, (eid == EMU_ID_NES) ? 18 : (w - 10), 1, brd_c);
        }
    }

    /* Recessed inner artwork label */
    int lx = (eid == EMU_ID_SNES) ? (x + 10) : (x + 6);
    int lw = (eid == EMU_ID_SNES) ? (w - 20) : (w - 12);
    int ly = y + 14;
    int lh = 34;
    njemu_ui_draw_card(lx, ly, lw, lh, bg_c, sys_c, false);
    njemu_ui_fill_rect(lx + 1, ly + 1, lw - 2, 5, sys_c);
    njemu_ui_draw_icon16x12(lx + (lw - 16) / 2, ly + 11, njemu_emu_icon_id(eid), sys_c);

    /* Bottom system micro-tag + Save status LED */
    const char *tag = njemu_emu_short_tag(eid);
    int tw = i18n_get_text_width(tag, curr_lang);
    i18n_draw_text_line((uint16_t)(x + (w - tw) / 2), (uint16_t)(y + h - 13),
                        (uint16_t)(w - 6), tag, curr_colors->sel_fg_c, body_c, 1, curr_lang);
    if (has_save) {
        njemu_ui_fill_rect(lx + lw - 6, ly + lh - 6, 4, 4, curr_colors->badge_s_c);
    }
}

/* Clean word-boundary wrapper for Cartridge & Hero titles (no mid-word splits) */
static void draw_wrapped_words(int x, int y, int max_w, int max_lines,
                               const char *text, uint16_t fg, uint16_t bg)
{
    if (!text || !text[0] || max_lines <= 0 || max_w < 16) return;
    const char *p = text;
    for (int line = 0; line < max_lines && *p; line++) {
        while (*p == ' ') p++;
        if (!*p) break;

        char buf[64];
        int fit_len = 0;
        int last_space = -1;
        int len = 0;

        while (p[len] && len < (int)sizeof(buf) - 1) {
            buf[len] = p[len];
            buf[len + 1] = '\0';
            if (i18n_get_text_width(buf, curr_lang) > max_w) {
                break;
            }
            if (p[len] == ' ') last_space = len;
            len++;
            fit_len = len;
        }

        if (p[fit_len] != '\0' && line < max_lines - 1 && last_space > 0) {
            fit_len = last_space;
        }
        if (fit_len <= 0) fit_len = 1;

        memcpy(buf, p, (size_t)fit_len);
        buf[fit_len] = '\0';
        /* On final line, let i18n_draw_text_line add clean "..." if more text remains */
        if (line == max_lines - 1 && p[fit_len] != '\0') {
            i18n_draw_text_line((uint16_t)x, (uint16_t)(y + line * 13), (uint16_t)max_w,
                                p, fg, bg, 1, curr_lang);
            break;
        }
        i18n_draw_text_line((uint16_t)x, (uint16_t)(y + line * 13), (uint16_t)max_w,
                            buf, fg, bg, 1, curr_lang);
        p += fit_len;
    }
}

void chrono_draw_cartridge_large(int x, int y, emu_id_t eid, const char *clean_title,
                                 bool has_save, int cht_act, int cht_tot,
                                 bool is_fav, bool is_inv, bool is_vert, bool is_qsound)
{
    /* Full 104x108 physical cartridge / arcade PCB artwork in Library Right Pane */
    const int w = 104, h = 108;
    uint16_t sys_c    = njemu_emu_accent_color(eid);
    uint16_t bg_c     = curr_colors->bg_c;
    uint16_t body_c   = curr_colors->main_c;
    uint16_t dark_c   = get_darken_pixel_d(body_c, bg_c, 55);
    uint16_t brd_c    = curr_colors->border_c;
    uint16_t sel_c    = curr_colors->sel_c;
    uint16_t text_c   = curr_colors->sel_fg_c;

    /* 1. Platform-distinctive physical casing silhouette */
    if (eid == EMU_ID_NES) {
        /* NES Cartridge: top-left stepped notch + vertical grip ribs (clean unified bottom) */
        njemu_ui_draw_card(x, y, w, h, body_c, brd_c, true);
        njemu_ui_fill_rect(x + 1, y + 1, 22, 16, dark_c);
        for (int g = 0; g < 6; g++) {
            njemu_ui_fill_rect(x + 4 + g * 3, y + 3, 1, 12, brd_c);
        }
    } else if (eid == EMU_ID_CPS1) {
        /* Capcom CPS-1 Arcade PCB: full 104x108 board + 4 brass corner mounts + top ROM ICs */
        njemu_ui_draw_card(x, y, w, h, body_c, brd_c, true);
        /* 4 brass PCB corner mounting holes */
        njemu_ui_draw_border(x + 3, y + 3, 5, 5, sel_c);
        njemu_ui_draw_border(x + w - 8, y + 3, 5, 5, sel_c);
        njemu_ui_draw_border(x + 3, y + h - 8, 5, 5, sel_c);
        njemu_ui_draw_border(x + w - 8, y + h - 8, 5, 5, sel_c);
        /* Top ROM IC chips along PCB top */
        for (int ic = 0; ic < 4; ic++) {
            njemu_ui_fill_rect(x + 15 + ic * 20, y + 4, 14, 7, dark_c);
            njemu_ui_draw_border(x + 15 + ic * 20, y + 4, 14, 7, brd_c);
        }
    } else if (eid == EMU_ID_MVS) {
        /* Neo Geo MVS Cartridge: heavy ribbed top + left cyan spine + SNK bezel */
        njemu_ui_draw_card(x, y, w, h, dark_c, brd_c, true);
        for (int r = 0; r < 4; r++) {
            njemu_ui_fill_rect(x + 6, y + 3 + r * 3, w - 12, 1, brd_c);
        }
        njemu_ui_fill_rect(x + 2, y + 16, 5, h - 22, sys_c);
    } else if (eid == EMU_ID_SNES) {
        /* Super NES Cartridge: chamfered shoulders + twin vertical grip grooves */
        njemu_ui_fill_rect(x + 8, y, w - 16, 4, body_c);
        njemu_ui_draw_card(x, y + 2, w, h - 2, body_c, brd_c, true);
        njemu_ui_fill_rect(x + 3, y + 12, 7, h - 22, dark_c);
        njemu_ui_fill_rect(x + w - 10, y + 12, 7, h - 22, dark_c);
        njemu_ui_fill_rect(x + 14, y + 5, w - 28, 3, brd_c); /* Top grip bar */
    } else {
        /* Sega Genesis Cartridge: curved top arch + right lock notch */
        njemu_ui_fill_rect(x + 12, y,     w - 24, 2, sys_c);
        njemu_ui_fill_rect(x + 6,  y + 2, w - 12, 3, dark_c);
        njemu_ui_draw_card(x, y + 4, w, h - 4, dark_c, brd_c, true);
        njemu_ui_fill_rect(x + w - 5, y + 32, 5, 14, bg_c); /* Signature right notch */
        njemu_ui_draw_border(x + w - 6, y + 32, 6, 14, brd_c);
    }

    /* 2. Front Artwork Sticker Recess */
    int lx = (eid == EMU_ID_SNES) ? (x + 13) : (x + 10);
    int lw = (eid == EMU_ID_SNES) ? (w - 26) : (w - 20);
    int ly = y + 17;
    int lh = h - 32;
    njemu_ui_draw_card(lx, ly, lw, lh, bg_c, sys_c, false);

    /* Top color header stripe inside sticker */
    njemu_ui_fill_rect(lx + 1, ly + 1, lw - 2, 16, sys_c);
    njemu_ui_draw_icon16x12(lx + 4, ly + 3, njemu_emu_icon_id(eid), bg_c);
    const char *stag = njemu_emu_short_tag(eid);
    i18n_draw_text_line((uint16_t)(lx + 24), (uint16_t)(ly + 3), (uint16_t)(lw - 26),
                        stag, bg_c, sys_c, 1, curr_lang);

    /* Word-wrapped cleaned game title on the cartridge label (up to 3 clean lines) */
    if (clean_title && clean_title[0]) {
        draw_wrapped_words(lx + 5, ly + 21, lw - 10, 3, clean_title, text_c, bg_c);
    }

    /* Bottom hardware status LEDs inside sticker footer */
    int led_y = ly + lh - 12;
    njemu_ui_fill_rect(lx + 3, led_y - 2, lw - 6, 1, brd_c);
    int led_x = lx + 5;
    if (has_save) {
        njemu_ui_fill_rect(led_x, led_y + 2, 5, 5, curr_colors->badge_s_c);
        led_x += 8;
    }
    if (cht_tot > 0) {
        uint16_t cc = (cht_act > 0) ? curr_colors->badge_c_c : brd_c;
        njemu_ui_fill_rect(led_x, led_y + 2, 5, 5, cc);
        led_x += 8;
    }
    if (is_inv) {
        i18n_draw_text_line((uint16_t)led_x, (uint16_t)(led_y - 1), 24, "INV", curr_colors->dis_c, bg_c, 1, curr_lang);
    } else if (is_vert) {
        i18n_draw_text_line((uint16_t)led_x, (uint16_t)(led_y - 1), 24, "TATE", curr_colors->dis_c, bg_c, 1, curr_lang);
    } else if (is_qsound) {
        i18n_draw_text_line((uint16_t)led_x, (uint16_t)(led_y - 1), 28, "QSND", curr_colors->dis_c, bg_c, 1, curr_lang);
    }
    if (is_fav) {
        njemu_ui_draw_text_r(lx + lw - 4, led_y - 1, "*", sel_c, bg_c, true);
    }
}

/* ============================================================================
 * Helpers shared by Home, Split Library & Control Hub
 * ========================================================================== */

static emu_id_t chrono_tab_emu_id(const tab_t *tab)
{
    if (!tab) return EMU_ID_UNKNOWN;
    if (strcmp(tab->name, "NES") == 0)     return EMU_ID_NES;
    if (strcmp(tab->name, "CPS1") == 0)    return EMU_ID_CPS1;
    if (strcmp(tab->name, "MVS") == 0)     return EMU_ID_MVS;
    if (strcmp(tab->name, "SNES") == 0)    return EMU_ID_SNES;
    if (strcmp(tab->name, "GENESIS") == 0) return EMU_ID_GEN;
    return EMU_ID_UNKNOWN;
}

static void chrono_fmt_rtc_short(uint32_t packed, char *out, size_t len)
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

static void chrono_count_cheats(const retro_emulator_file_t *file, int *act_out, int *tot_out)
{
    int act = 0, tot = 0;
#if CHEAT_CODES == 1
    if (file && file->cheat_count > 0) {
        tot = (file->cheat_count < MAX_CHEAT_CODES) ? file->cheat_count : MAX_CHEAT_CODES;
        for (int i = 0; i < tot; i++) {
            if (odroid_settings_ActiveGameGenieCodes_is_enabled(file->id, i)) act++;
        }
    }
#else
    (void)file;
#endif
    if (act_out) *act_out = act;
    if (tot_out) *tot_out = tot;
}

static void chrono_inspect_cps1_flags(const retro_emulator_file_t *file, bool *vert, bool *qsnd)
{
    *vert = false;
    *qsnd = false;
    if (file && file->address && file->size >= sizeof(cps1_xip_header_t)) {
        const cps1_xip_header_t *hdr = (const cps1_xip_header_t *)file->address;
        if (hdr->magic == CPS1X_MAGIC) {
            *vert = (hdr->flags & CPS1X_FLAG_VERTICAL) != 0;
            *qsnd = (hdr->flags & CPS1X_FLAG_QSOUND) != 0;
        }
    }
}

/* ============================================================================
 * 3. Screen 1: CHRONO OS HOME LAUNCHER
 * ========================================================================== */

void chrono_draw_home_frame(int zone, int hero_idx, int dock_idx,
                            retro_emulator_file_t **recent, int recent_n)
{
    uint16_t bg_c      = curr_colors->bg_c;
    uint16_t main_c    = curr_colors->main_c;
    uint16_t surface_c = curr_colors->surface_c;
    uint16_t sel_c     = curr_colors->sel_c;
    uint16_t sel_bg_c  = curr_colors->sel_bg_c;
    uint16_t sel_fg_c  = curr_colors->sel_fg_c;
    uint16_t text_c    = curr_colors->text_c;
    uint16_t dis_c     = curr_colors->dis_c;
    uint16_t border_c  = curr_colors->border_c;
    uint16_t badge_s_c = curr_colors->badge_s_c;

    njemu_ui_fill_rect(0, 0, GW_LCD_WIDTH, GW_LCD_HEIGHT, bg_c);

    /* 1. Top Precision Status Bar (y = 0..23) */
    njemu_ui_fill_rect(0, 0, GW_LCD_WIDTH, 24, main_c);
    njemu_ui_fill_rect(0, 23, GW_LCD_WIDTH, 1, border_c);
    chrono_draw_mini_emblem(7, 5, sel_c);
    i18n_draw_text_line(27, 6, 70, "CHRONO", sel_fg_c, main_c, 1, curr_lang);
    njemu_ui_draw_chamfer_pill(79, 5, 22, 14, sel_c, sel_c, bg_c, "OS");
    odroid_overlay_draw_clock_battery(GW_LCD_WIDTH - 5, 3);

    /* 2. HERO "CONTINUE PLAYING" CARD (y = 29..117, h = 88 px) */
    const int hx = 8, hy = 29, hw = 304, hh = 88;
    bool hero_focus = (zone == 0);
    if (recent_n > 0) {
        if (hero_idx < 0) hero_idx = 0;
        if (hero_idx >= recent_n) hero_idx = recent_n - 1;
        retro_emulator_file_t *rf = recent[hero_idx];
        emu_id_t reid  = emu_id_for_file(rf);
        uint16_t sys_c = njemu_emu_accent_color(reid);
        bool has_sv    = emu_file_has_save(rf);
        int cht_act = 0, cht_tot = 0;
        chrono_count_cheats(rf, &cht_act, &cht_tot);

        njemu_ui_draw_card(hx, hy, hw, hh, hero_focus ? sel_bg_c : surface_c,
                           hero_focus ? sel_c : border_c, true);
        njemu_ui_fill_rect(hx + 1, hy + 2, 3, hh - 4, sys_c);

        /* Miniature physical cartridge on left */
        chrono_draw_cartridge_mini(hx + 11, hy + 13, reid, has_sv);

        /* Right metadata & launch CTA */
        const int tx = hx + 73;
        const int tw = (hx + hw - 10) - tx;
        uint16_t card_bg = hero_focus ? sel_bg_c : surface_c;

        /* Zone 0 header: active gold jewel pip when focused; mirrored [UP] keycap when Dock is focused */
        if (hero_focus) {
            njemu_ui_fill_rect(tx, hy + 7, 3, 9, sel_c);
            i18n_draw_text_line((uint16_t)(tx + 7), (uint16_t)(hy + 6), 130, TR(TXT_CONTINUE_PLAYING),
                                sel_c, card_bg, 1, curr_lang);
        } else {
            int kw = njemu_ui_draw_dir_keycap(tx, hy + 5, UI_KEY_UP, main_c, sel_c, sel_c);
            i18n_draw_text_line((uint16_t)(tx + kw + 5), (uint16_t)(hy + 6), 130, TR(TXT_CONTINUE_PLAYING),
                                text_c, card_bg, 1, curr_lang);
        }

        /* Recent carousel indicator (< * = * >) with crisp procedural chevrons when >1 recent game */
        if (recent_n > 1) {
            int pips_w = (recent_n - 1) * 4 + 8 + (recent_n - 1) * 3;
            int total_cw = 4 + 4 + pips_w + 4 + 4;
            int dx = (hx + hw - 10) - total_cw;
            int cy_p = hy + 11;
            uint16_t arr_c = hero_focus ? sel_c : dis_c;
            uint16_t act_c = hero_focus ? sel_c : dis_c;

            njemu_ui_draw_tri_left(dx, cy_p, 4, arr_c);
            dx += 8;
            for (int i = 0; i < recent_n; i++) {
                int pw = (i == hero_idx) ? 8 : 4;
                njemu_ui_fill_rect(dx, cy_p - 2, pw, 4, (i == hero_idx) ? act_c : border_c);
                dx += pw + 3;
            }
            njemu_ui_draw_tri_right(dx + 4, cy_p, 4, arr_c);
        }

        char clean[56];
        njemu_clean_rom_title(rf->name, clean, sizeof(clean), NULL);
        draw_wrapped_words(tx, hy + 23, tw, 2, clean, sel_fg_c, card_bg);

        /* Console pill + Save timestamp + Cheat pill */
        const char *stag = njemu_emu_short_tag(reid);
        njemu_ui_draw_chamfer_pill(tx, hy + 49, 36, 14, bg_c, sys_c, sys_c, stag);
        char st_line[56];
        if (has_sv) {
            char ts[20];
            chrono_fmt_rtc_short(odroid_settings_rom_save_time_get(rf->id), ts, sizeof(ts));
            if (cht_tot > 0 && cht_act > 0) snprintf(st_line, sizeof(st_line), TR(TXT_FMT_SAVE_CHT), ts, cht_act, cht_tot);
            else                            snprintf(st_line, sizeof(st_line), TR(TXT_FMT_SAVED_TS), ts);
        } else if (cht_tot > 0) {
            snprintf(st_line, sizeof(st_line), TR(TXT_FMT_READY_CHEATS), cht_act, cht_tot);
        } else {
            snprintf(st_line, sizeof(st_line), "%s", TR(TXT_READY_TO_PLAY));
        }
        i18n_draw_text_line((uint16_t)(tx + 42), (uint16_t)(hy + 50), (uint16_t)(tw - 42),
                            st_line, has_sv ? badge_s_c : dis_c, card_bg, 1, curr_lang);

        /* Bottom Action CTA pill inside Hero */
        const char *cta = has_sv ? TR(TXT_CTA_RESUME) : TR(TXT_CTA_LAUNCH);
        njemu_ui_draw_chamfer_pill(tx, hy + 68, 86, 15,
                                   hero_focus ? sel_c : main_c,
                                   hero_focus ? sel_c : border_c,
                                   hero_focus ? bg_c  : text_c, cta);
        i18n_draw_text_line((uint16_t)(tx + 94), (uint16_t)(hy + 70), 120,
                            TR(TXT_B_DETAILS), dis_c, card_bg, 1, curr_lang);
    } else {
        /* Fresh boot welcome hero card (no recent games yet) */
        njemu_ui_draw_card(hx, hy, hw, hh, surface_c, hero_focus ? sel_c : border_c, true);
        chrono_draw_emblem_large(hx + 36, hy + 44, 20, 3, sel_c, sel_fg_c, sel_c);
        i18n_draw_text_line(hx + 72, hy + 16, 220, TR(TXT_WELCOME), sel_c, surface_c, 1, curr_lang);
        i18n_draw_text_line(hx + 72, hy + 36, 220, TR(TXT_WELCOME_L2), text_c, surface_c, 1, curr_lang);
        i18n_draw_text_line(hx + 72, hy + 52, 220, TR(TXT_WELCOME_L3), dis_c, surface_c, 1, curr_lang);
    }

    /* 3. CONSOLE DOCK (6 Interactive Hardware Cards, y = 121..213) */
    int n_tabs = gui.tabcount;
    if (n_tabs > 6) n_tabs = 6;
    if (dock_idx < 0) dock_idx = 0;
    if (dock_idx >= n_tabs && n_tabs > 0) dock_idx = n_tabs - 1;

    tab_t *sel_tab = gui_get_tab(dock_idx);
    emu_id_t sel_eid = chrono_tab_emu_id(sel_tab);
    uint16_t sel_sys_c = njemu_emu_accent_color(sel_eid);

    /* Zone 1 Seam Header: fixed vertical bar + "CONSOLES" (constant geometry across both zones) */
    {
        uint16_t dock_hdr_c = (zone == 1) ? sel_c : dis_c;
        njemu_ui_fill_rect(8, 123, 3, 9, dock_hdr_c);
        i18n_draw_text_line(15, 122, 90, TR(TXT_CONSOLES_HDR), dock_hdr_c, bg_c, 1, curr_lang);
    }

    if (sel_tab) {
        int cnt = sel_tab->is_empty ? 0 : sel_tab->listbox.length;
        char dinfo[40];
        snprintf(dinfo, sizeof(dinfo), "%s  (%d)", njemu_emu_full_name(sel_eid), cnt);
        if (zone == 1) {
            int dw = i18n_get_text_width(dinfo, curr_lang);
            int rx_text = GW_LCD_WIDTH - 17;
            njemu_ui_draw_tri_right(GW_LCD_WIDTH - 9, 127, 4, sel_c);
            njemu_ui_draw_text_r(rx_text, 122, dinfo, sel_sys_c, bg_c, true);
            njemu_ui_draw_tri_left(rx_text - dw - 10, 127, 4, sel_c);
        } else {
            uint16_t calm_sys = get_darken_pixel_d(sel_sys_c, dis_c, 70);
            njemu_ui_draw_text_r(GW_LCD_WIDTH - 9, 122, dinfo, calm_sys, bg_c, true);
        }
    }

    const int cw = 48, ch = 70, cgap = 3;
    int total_dw = n_tabs * cw + (n_tabs > 0 ? (n_tabs - 1) * cgap : 0);
    int dx0 = (GW_LCD_WIDTH - total_dw) / 2;

    for (int i = 0; i < n_tabs; i++) {
        tab_t *t = gui_get_tab(i);
        emu_id_t eid = chrono_tab_emu_id(t);
        uint16_t sc  = njemu_emu_accent_color(eid);
        bool active  = (zone == 1 && i == dock_idx);
        bool primed  = (zone == 0 && i == dock_idx);
        int cx = dx0 + i * (cw + cgap);
        int cy = active ? 137 : 141;
        uint16_t cbg = active ? sel_bg_c : surface_c;
        uint16_t cbd = active ? sel_c : (primed ? get_darken_pixel_d(sc, border_c, 60) : border_c);

        njemu_ui_draw_card(cx, cy, cw, ch, cbg, cbd, active);
        /* Signature color top cap */
        njemu_ui_fill_rect(cx + 2, cy + 1, cw - 4, active ? 3 : 2, sc);

        /* Hardware pixel-art icon */
        njemu_ui_draw_icon16x12(cx + (cw - 16) / 2, cy + 14, njemu_emu_icon_id(eid), sc);

        /* Short label */
        const char *lbl = (eid == EMU_ID_UNKNOWN) ? TR(TXT_FAV_SHORT) : njemu_emu_short_tag(eid);
        int lw = i18n_get_text_width(lbl, curr_lang);
        i18n_draw_text_line((uint16_t)(cx + (cw - lw) / 2), (uint16_t)(cy + 33),
                            (uint16_t)(cw - 4), lbl, active ? sel_fg_c : text_c, cbg, 1, curr_lang);

        /* Game count */
        int cnt = (t && !t->is_empty) ? t->listbox.length : 0;
        char cstr[8];
        snprintf(cstr, sizeof(cstr), "%d", cnt);
        int nw = i18n_get_text_width(cstr, curr_lang);
        i18n_draw_text_line((uint16_t)(cx + (cw - nw) / 2), (uint16_t)(cy + 50),
                            (uint16_t)(cw - 4), cstr, active ? sel_c : dis_c, cbg, 1, curr_lang);
    }

    /* 4. Context-Aware Silkscreen Hardware Keycap Bar (y = 218..239) */
    njemu_ui_fill_rect(0, 218, GW_LCD_WIDTH, 22, main_c);
    njemu_ui_fill_rect(0, 218, GW_LCD_WIDTH, 1, border_c);
    {
        int fx = 6;
        const int fy = 222;
        const int fgap = 8;
        if (zone == 0) {
            fx = njemu_ui_draw_footer_dir_hint(fx, fy, UI_KEY_DOWN, TR(TXT_K_CONSOLES), true, main_c) + fgap;
            if (recent_n > 1) {
                fx = njemu_ui_draw_footer_dir_hint(fx, fy, UI_KEY_LR, TR(TXT_K_RECENT), false, main_c) + fgap;
            }
            fx = njemu_ui_draw_footer_key_hint(fx, fy, "A", TR(TXT_K_PLAY), true, main_c) + fgap;
            if (recent_n <= 1) {
                fx = njemu_ui_draw_footer_key_hint(fx, fy, "B", TR(TXT_K_OPTIONS), false, main_c) + fgap;
            }
            fx = njemu_ui_draw_footer_key_hint(fx, fy, "T", TR(TXT_K_WATCH), false, main_c) + fgap;
            (void)njemu_ui_draw_footer_key_hint(fx, fy, "P", TR(TXT_K_HUB), false, main_c);
        } else {
            if (recent_n > 0) {
                fx = njemu_ui_draw_footer_dir_hint(fx, fy, UI_KEY_UP, TR(TXT_K_RECENT), true, main_c) + fgap;
            }
            fx = njemu_ui_draw_footer_dir_hint(fx, fy, UI_KEY_LR, TR(TXT_K_CONSOLE), true, main_c) + fgap;
            fx = njemu_ui_draw_footer_key_hint(fx, fy, "A", TR(TXT_K_OPEN), true, main_c) + fgap;
            fx = njemu_ui_draw_footer_key_hint(fx, fy, "T", TR(TXT_K_WATCH), false, main_c) + fgap;
            (void)njemu_ui_draw_footer_key_hint(fx, fy, "P", TR(TXT_K_HUB), false, main_c);
        }
    }
}

/* ============================================================================
 * 4. Screen 2: SPLIT CARTRIDGE LIBRARY (Left List + Right Live Pixel Cartridge)
 * ========================================================================== */

#define LIB_HDR_H     28
#define LIB_FTR_H     22
#define LIB_ROWS_VIS  9
#define LIB_ROW_H     20

void chrono_draw_library_frame(tab_t *tab, int x_off)
{
    if (!tab) tab = gui_get_current_tab();
    uint16_t bg_c      = curr_colors->bg_c;
    uint16_t main_c    = curr_colors->main_c;
    uint16_t surface_c = curr_colors->surface_c;
    uint16_t alt_c     = curr_colors->alt_c;
    uint16_t sel_c     = curr_colors->sel_c;
    uint16_t sel_bg_c  = curr_colors->sel_bg_c;
    uint16_t sel_fg_c  = curr_colors->sel_fg_c;
    uint16_t text_c    = curr_colors->text_c;
    uint16_t dis_c     = curr_colors->dis_c;
    uint16_t border_c  = curr_colors->border_c;
    uint16_t badge_s_c = curr_colors->badge_s_c;
    uint16_t badge_c_c = curr_colors->badge_c_c;

    emu_id_t tab_eid = chrono_tab_emu_id(tab);
    uint16_t sys_c   = njemu_emu_accent_color(tab_eid);
    bool is_fav_tab  = (tab && strcmp(tab->name, "*") == 0);

    njemu_ui_fill_rect(0, 0, GW_LCD_WIDTH, GW_LCD_HEIGHT, bg_c);

    /* 1. Top Interactive Console Switcher Header (y = 0..27) */
    njemu_ui_fill_rect(0, 0, GW_LCD_WIDTH, LIB_HDR_H - 2, main_c);
    njemu_ui_fill_rect(0, LIB_HDR_H - 2, GW_LCD_WIDTH, 2, sys_c);

    /* Fixed-width chamfered horizontal console switcher capsule (x = 4..162, w = 159 px) */
    {
        const int sx = 4, sy = 3, sw = 159, sh = 20;
        njemu_ui_draw_chamfer_pill(sx, sy, sw, sh, surface_c, border_c, sel_fg_c, NULL);
        /* Flanking gold directional chevrons (flash crisp white on active slide direction) */
        uint16_t l_arr = (x_off < 0) ? sel_fg_c : sel_c;
        uint16_t r_arr = (x_off > 0) ? sel_fg_c : sel_c;
        njemu_ui_draw_tri_left(sx + 5, sy + 9, 4, l_arr);
        njemu_ui_draw_tri_right(sx + sw - 6, sy + 9, 4, r_arr);

        /* Platform icon + full console name + fixed count pill */
        njemu_ui_draw_icon16x12(sx + 14, sy + 4, njemu_emu_icon_id(tab_eid), sys_c);
        const char *fname = njemu_emu_full_name(tab_eid);
        i18n_draw_text_line((uint16_t)(sx + 33), (uint16_t)(sy + 4), 88,
                            fname, sel_fg_c, surface_c, 1, curr_lang);

        int cnt = (tab && !tab->is_empty) ? tab->listbox.length : 0;
        char cbuf[12];
        snprintf(cbuf, sizeof(cbuf), "%d", cnt);
        njemu_ui_draw_chamfer_pill(sx + sw - 36, sy + 3, 22, 14, bg_c, sys_c, sys_c, cbuf);
    }

    /* 6-Console Color-Coded Jewel Pagination Track (x = 169..213, safely left of Clock >= 220) */
    {
        int n_tabs = gui.tabcount;
        if (n_tabs > 6) n_tabs = 6;
        int gx = 169;
        for (int i = 0; i < n_tabs; i++) {
            tab_t *t = gui_get_tab(i);
            bool is_cur = (t == tab);
            uint16_t tc = njemu_emu_accent_color(chrono_tab_emu_id(t));
            int gw = is_cur ? 10 : 4;
            uint16_t gc = is_cur ? tc : get_darken_pixel_d(tc, main_c, 45);
            njemu_ui_fill_rect(gx, 11, gw, 4, gc);
            if (is_cur) {
                njemu_ui_fill_rect(gx + 1, 10, gw - 2, 1, sel_fg_c);
            }
            gx += gw + 3;
        }
    }

    odroid_overlay_draw_clock_battery(GW_LCD_WIDTH - 5, 4);

    /* 2. Empty state (e.g. Favorites empty) */
    if (!tab || tab->is_empty || tab->listbox.length <= 0) {
        njemu_ui_draw_card(28, 70, 264, 96, surface_c, border_c, true);
        njemu_ui_draw_icon16x12(152, 82, is_fav_tab ? UI_ICON_FAV : njemu_emu_icon_id(tab_eid), sys_c);
        const char *m1 = is_fav_tab ? TR(TXT_NO_FAV_YET) : TR(TXT_NO_GAMES_SLOT);
        const char *m2 = is_fav_tab ? TR(TXT_HINT_ADD_FAV) : TR(TXT_HINT_B_HOME);
        const char *m3 = TR(TXT_HINT_LR_CONSOLE);
        int w1 = i18n_get_text_width(m1, curr_lang);
        int w2 = i18n_get_text_width(m2, curr_lang);
        int w3 = i18n_get_text_width(m3, curr_lang);
        i18n_draw_text_line((uint16_t)((GW_LCD_WIDTH - w1) / 2), 104, (uint16_t)(w1 + 4), m1, sel_fg_c, surface_c, 1, curr_lang);
        i18n_draw_text_line((uint16_t)((GW_LCD_WIDTH - w2) / 2), 124, (uint16_t)(w2 + 4), m2, dis_c, surface_c, 1, curr_lang);
        i18n_draw_text_line((uint16_t)((GW_LCD_WIDTH - w3) / 2), 144, (uint16_t)(w3 + 4), m3, sel_c, surface_c, 1, curr_lang);
    } else {
        /* Left Pane: Clean 9-Row Game List (x = 4..192, w = 188 px) */
        listbox_t *list = &tab->listbox;
        int total = list->length;
        int cur   = list->cursor;
        if (cur < 0) cur = 0;
        if (cur >= total) cur = total - 1;

        int top = 0;
        if (total > LIB_ROWS_VIS) {
            top = cur - (LIB_ROWS_VIS / 2);
            if (top < 0) top = 0;
            if (top > total - LIB_ROWS_VIS) top = total - LIB_ROWS_VIS;
        }
        int show_n = (total - top < LIB_ROWS_VIS) ? (total - top) : LIB_ROWS_VIS;
        int list_w = (total > LIB_ROWS_VIS) ? 184 : 189;

        for (int r = 0; r < show_n; r++) {
            int idx = top + r;
            int ry  = LIB_HDR_H + 5 + r * LIB_ROW_H;
            int rx  = 4 + x_off;
            bool is_sel = (idx == cur);
            uint16_t rbg = is_sel ? sel_bg_c : ((r & 1) ? alt_c : bg_c);
            uint16_t rfg = is_sel ? sel_fg_c : text_c;

            const retro_emulator_file_t *file = (const retro_emulator_file_t *)list->items[idx].arg;
            emu_id_t feid = file ? emu_id_for_file(file) : tab_eid;
            uint16_t f_sys_c = njemu_emu_accent_color(feid);

            if (is_sel) {
                njemu_ui_draw_card(rx, ry, list_w, LIB_ROW_H - 2, sel_bg_c, sel_c, false);
                njemu_ui_fill_rect(rx + 1, ry + 1, 3, LIB_ROW_H - 4, f_sys_c);
            } else if (r & 1) {
                njemu_ui_fill_rect(rx, ry, list_w, LIB_ROW_H - 2, alt_c);
            }

            /* Compact right status dots (Save mint dot, Cheat amber dot, Favorite star) */
            int right_used = 4;
            if (file && x_off == 0) {
                int dot_x = rx + list_w - 8;
                if (file->cheat_count > 0) {
                    njemu_ui_fill_rect(dot_x, ry + 7, 4, 4, badge_c_c);
                    dot_x -= 7;
                    right_used += 7;
                }
                if (emu_file_has_save(file)) {
                    njemu_ui_fill_rect(dot_x, ry + 7, 4, 4, badge_s_c);
                    dot_x -= 7;
                    right_used += 7;
                }
                if (!is_fav_tab && odroid_settings_rom_is_favorite(file->id)) {
                    njemu_ui_draw_text_r(dot_x + 4, ry + 3, "*", sel_c, rbg, true);
                    right_used += 9;
                }
            }

            char clean[56];
            njemu_clean_rom_title(list->items[idx].text, clean, sizeof(clean), NULL);
            int nx = rx + 9;
            int nw = list_w - 11 - right_used;
            if (nx >= 0 && nx < 194 && nw > 16) {
                if (nx + nw > 194) nw = 194 - nx;
                i18n_draw_text_line((uint16_t)nx, (uint16_t)(ry + 3), (uint16_t)nw,
                                    clean, rfg, rbg, 1, curr_lang);
            }
        }

        if (total > LIB_ROWS_VIS && x_off == 0) {
            njemu_ui_draw_scrollbar(190, LIB_HDR_H + 5, LIB_ROWS_VIS * LIB_ROW_H - 2,
                                    total, LIB_ROWS_VIS, top);
        }

        /* Right Pane: Live Physical Cartridge + Metadata Card (x = 198..315, w = 118 px) */
        const retro_emulator_file_t *sel_file = (const retro_emulator_file_t *)list->items[cur].arg;
        if (sel_file) {
            emu_id_t feid = emu_id_for_file(sel_file);
            char clean[56];
            rom_title_meta_t meta;
            njemu_clean_rom_title(sel_file->name, clean, sizeof(clean), &meta);

            bool has_sv = emu_file_has_save(sel_file);
            bool is_fav = odroid_settings_rom_is_favorite(sel_file->id);
            int cht_act = 0, cht_tot = 0;
            chrono_count_cheats(sel_file, &cht_act, &cht_tot);
            bool is_vert = false, is_qsnd = false;
            chrono_inspect_cps1_flags(sel_file, &is_vert, &is_qsnd);

            /* Subtle right showcase backdrop card */
            njemu_ui_draw_card(198, LIB_HDR_H + 4, 118, 182, surface_c, border_c, false);

            /* Procedural Physical Cartridge (104x108) centered at x=205, y=38 */
            chrono_draw_cartridge_large(205, LIB_HDR_H + 9, feid, clean,
                                        has_sv, cht_act, cht_tot, is_fav,
                                        meta.is_invincible, is_vert, is_qsnd);

            /* Live Cartridge Info Rows below cartridge (y = 152..210) */
            const int iy = LIB_HDR_H + 123;
            njemu_ui_fill_rect(204, iy - 3, 106, 1, border_c);

            /* Row 1: Save state timestamp */
            if (has_sv) {
                char ts[20], sline[28];
                chrono_fmt_rtc_short(odroid_settings_rom_save_time_get(sel_file->id), ts, sizeof(ts));
                snprintf(sline, sizeof(sline), TR(TXT_FMT_SAV), ts);
                i18n_draw_text_line(204, (uint16_t)iy, 106, sline, badge_s_c, surface_c, 1, curr_lang);
            } else {
                i18n_draw_text_line(204, (uint16_t)iy, 106, TR(TXT_NO_SAVE_STATE), dis_c, surface_c, 1, curr_lang);
            }

            /* Row 2: Cheats or Invincible Mod */
            if (cht_tot > 0) {
                char cline[28];
                snprintf(cline, sizeof(cline), TR(TXT_FMT_CHEATS_LINE), cht_act, cht_tot, cht_act ? TR(TXT_ON_UP) : "");
                i18n_draw_text_line(204, (uint16_t)(iy + 16), 106, cline,
                                    cht_act ? badge_c_c : text_c, surface_c, 1, curr_lang);
            } else if (meta.is_invincible) {
                i18n_draw_text_line(204, (uint16_t)(iy + 16), 106, TR(TXT_INVINCIBLE_MOD), sel_c, surface_c, 1, curr_lang);
            } else {
                i18n_draw_text_line(204, (uint16_t)(iy + 16), 106, TR(TXT_ORIGINAL_ROM), dis_c, surface_c, 1, curr_lang);
            }

            /* Row 3: Quick action cue */
            const char *cta = has_sv ? TR(TXT_A_RESUME_STATE) : TR(TXT_A_START_GAME);
            i18n_draw_text_line(204, (uint16_t)(iy + 33), 106, cta, sel_c, surface_c, 1, curr_lang);
        }
    }

    /* 3. Bottom Hardware Keycap Action Bar (y = 218..239) */
    njemu_ui_fill_rect(0, GW_LCD_HEIGHT - LIB_FTR_H, GW_LCD_WIDTH, LIB_FTR_H, main_c);
    njemu_ui_fill_rect(0, GW_LCD_HEIGHT - LIB_FTR_H, GW_LCD_WIDTH, 1, border_c);
    {
        int fx = 6;
        const int fy = GW_LCD_HEIGHT - LIB_FTR_H + 4;
        const int fgap = 7;
        bool has_items = (tab && !tab->is_empty && tab->listbox.length > 0);
        fx = njemu_ui_draw_footer_dir_hint(fx, fy, UI_KEY_LR, TR(TXT_K_CONSOLE), true, main_c) + fgap;
        if (has_items) {
            fx = njemu_ui_draw_footer_key_hint(fx, fy, "A", TR(TXT_K_PLAY), true, main_c) + fgap;
            fx = njemu_ui_draw_footer_key_hint(fx, fy, "SEL", TR(TXT_K_OPTIONS), false, main_c) + fgap;
        }
        (void)njemu_ui_draw_footer_key_hint(fx, fy, "B", TR(TXT_K_HOME), false, main_c);
    }
    if (tab && !tab->is_empty && tab->listbox.length > 0) {
        char pos[24];
        snprintf(pos, sizeof(pos), "%d/%d", tab->listbox.cursor + 1, tab->listbox.length);
        njemu_ui_draw_text_r(GW_LCD_WIDTH - 6, GW_LCD_HEIGHT - LIB_FTR_H + 5, pos, sel_c, main_c, true);
    }
}

/* ============================================================================
 * 5. Screen 3: DUAL-PANE CONTROL HUB (Replaces All Retro-Go Nested Dialogs!)
 * ========================================================================== */

typedef enum {
    HUB_CAT_DISPLAY = 0,
    HUB_CAT_POWER,
    HUB_CAT_CLOCK,
    HUB_CAT_SYSTEM,
    HUB_CAT_COUNT
} hub_cat_t;

static int hub_row_count(int cat)
{
    switch (cat) {
    case HUB_CAT_DISPLAY: return 7;
    case HUB_CAT_POWER:   return 5;
    case HUB_CAT_CLOCK:   return 7;
    case HUB_CAT_SYSTEM:  return 6;
    default: return 0;
    }
}

void chrono_draw_control_hub_frame(int cat_idx, int row_idx, const chrono_hw_info_t *hw)
{
    const char * const cat_titles[HUB_CAT_COUNT] = { TR(TXT_HUB_DISPLAY), TR(TXT_HUB_POWER), TR(TXT_HUB_CLOCK), TR(TXT_HUB_SYSTEM) };
    const char * const cat_subs[HUB_CAT_COUNT]   = { TR(TXT_HUB_SUB_DISPLAY), TR(TXT_HUB_SUB_POWER), TR(TXT_HUB_SUB_CLOCK), TR(TXT_HUB_SUB_SYSTEM) };
    const char * const power_lbl[3]  = { TR(TXT_PWR_AUTO_ECO), TR(TXT_PWR_MAX_BATT), TR(TXT_PWR_PERF) };
    const char * const dim_lbl[3]    = { TR(TXT_OFF), "30s", "60s" };
    const char * const islp_lbl[3]   = { TR(TXT_OFF), TR(TXT_5_MIN), TR(TXT_10_MIN) };
    static const char * const tspd_lbl[5]   = { "24Hz", "20Hz", "15Hz", "10Hz", "6Hz" };
    const char * const wdays[7]      = { TR(TXT_WD_MON), TR(TXT_WD_TUE), TR(TXT_WD_WED), TR(TXT_WD_THU), TR(TXT_WD_FRI), TR(TXT_WD_SAT), TR(TXT_WD_SUN) };

    uint16_t bg_c      = curr_colors->bg_c;
    uint16_t main_c    = curr_colors->main_c;
    uint16_t surface_c = curr_colors->surface_c;
    uint16_t alt_c     = curr_colors->alt_c;
    uint16_t sel_c     = curr_colors->sel_c;
    uint16_t sel_bg_c  = curr_colors->sel_bg_c;
    uint16_t sel_fg_c  = curr_colors->sel_fg_c;
    uint16_t text_c    = curr_colors->text_c;
    uint16_t dis_c     = curr_colors->dis_c;
    uint16_t border_c  = curr_colors->border_c;
    uint16_t badge_s_c = curr_colors->badge_s_c;

    njemu_ui_fill_rect(0, 0, GW_LCD_WIDTH, GW_LCD_HEIGHT, bg_c);

    /* 1. Top Header (y = 0..25) */
    njemu_ui_fill_rect(0, 0, GW_LCD_WIDTH, 24, main_c);
    njemu_ui_fill_rect(0, 24, GW_LCD_WIDTH, 2, sel_c);
    chrono_draw_mini_emblem(7, 5, sel_c);
    i18n_draw_text_line(27, 6, 150, TR(TXT_CONTROL_HUB), sel_fg_c, main_c, 1, curr_lang);
    odroid_overlay_draw_clock_battery(GW_LCD_WIDTH - 5, 3);

    /* 2. Left Navigation Rail (x = 6..88, 4 large tactile cards) */
    for (int c = 0; c < HUB_CAT_COUNT; c++) {
        int cy = 31 + c * 46;
        bool act = (c == cat_idx);
        uint16_t cbg = act ? sel_bg_c : surface_c;
        njemu_ui_draw_card(6, cy, 82, 42, cbg, act ? sel_c : border_c, false);
        if (act) {
            njemu_ui_fill_rect(7, cy + 2, 3, 38, sel_c);
        }
        i18n_draw_text_line(14, (uint16_t)(cy + 7), 70, cat_titles[c],
                            act ? sel_fg_c : text_c, cbg, 1, curr_lang);
        i18n_draw_text_line(14, (uint16_t)(cy + 23), 70, cat_subs[c],
                            act ? sel_c : dis_c, cbg, 1, curr_lang);
    }

    /* 3. Right Detail Pane (x = 94..314, w = 220, y = 31..213, h = 182) */
    const int px = 94, py = 31, pw = 220, ph = 182;
    njemu_ui_draw_card(px, py, pw, ph, surface_c, border_c, true);
    njemu_ui_fill_rect(px + 1, py + 1, pw - 2, 20, main_c);
    njemu_ui_fill_rect(px + 1, py + 21, pw - 2, 1, border_c);
    njemu_ui_fill_rect(px + 7, py + 6, 3, 9, sel_c);
    i18n_draw_text_line(px + 14, py + 5, pw - 22, cat_titles[cat_idx], sel_c, main_c, 1, curr_lang);

    int y = py + 26;
    const int row_h = 20;

    /* Category-specific top telemetry banner for POWER & CLOCK */
    if (cat_idx == HUB_CAT_POWER) {
        char pinfo[64];
        if (hw && hw->batt_mv[0]) {
            snprintf(pinfo, sizeof(pinfo), TR(TXT_FMT_BATT_HW), hw->batt_mv, hw->batt_state);
        } else {
            odroid_battery_state_t b = odroid_input_read_battery();
            snprintf(pinfo, sizeof(pinfo), TR(TXT_FMT_BATT_MV), b.millivolts, (unsigned)b.percentage);
        }
        njemu_ui_draw_card(px + 6, y, pw - 12, 20, bg_c, border_c, false);
        i18n_draw_text_line(px + 12, (uint16_t)(y + 4), pw - 24, pinfo, badge_s_c, bg_c, 1, curr_lang);
        y += 25;
    } else if (cat_idx == HUB_CAT_CLOCK) {
        int wd = GW_GetCurrentWeekday();
        if (wd < 1 || wd > 7) wd = 1;
        char cprev[40];
        snprintf(cprev, sizeof(cprev), "%02d:%02d:%02d   %s  20%02d-%02d-%02d",
                 GW_GetCurrentHour(), GW_GetCurrentMinute(), GW_GetCurrentSecond(),
                 wdays[wd - 1], GW_GetCurrentYear(), GW_GetCurrentMonth(), GW_GetCurrentDay());
        njemu_ui_draw_card(px + 6, y, pw - 12, 20, bg_c, sel_c, false);
        int cw = i18n_get_text_width(cprev, curr_lang);
        i18n_draw_text_line((uint16_t)(px + (pw - cw) / 2), (uint16_t)(y + 4),
                            (uint16_t)(pw - 16), cprev, sel_fg_c, bg_c, 1, curr_lang);
        y += 24;
    }

    int n_rows = hub_row_count(cat_idx);
    int eff_row_h = (cat_idx == HUB_CAT_CLOCK) ? 18 : row_h;

    for (int r = 0; r < n_rows; r++) {
        int ry = y + r * eff_row_h;
        bool is_sel = (r == row_idx);
        uint16_t rbg = is_sel ? sel_bg_c : ((r & 1) ? alt_c : surface_c);
        uint16_t rfg = is_sel ? sel_fg_c : text_c;

        njemu_ui_fill_rect(px + 5, ry, pw - 10, eff_row_h - 2, rbg);
        if (is_sel) {
            njemu_ui_fill_rect(px + 5, ry, 3, eff_row_h - 2, sel_c);
        }

        char lbl[32] = "";
        char val[32] = "";
        int bar_v = -1, bar_m = 0;
        bool is_theme = false;
        uint16_t vcol = is_sel ? sel_fg_c : sel_c;

        if (cat_idx == HUB_CAT_DISPLAY) {
            switch (r) {
            case 0:
                strcpy(lbl, TR(TXT_BRIGHTNESS));
                bar_v = odroid_display_get_backlight();
                bar_m = ODROID_BACKLIGHT_LEVEL_COUNT - 1;
                snprintf(val, sizeof(val), "%d/10", bar_v + 1);
                break;
            case 1:
                strcpy(lbl, TR(TXT_VOLUME));
                bar_v = odroid_audio_volume_get();
                bar_m = ODROID_AUDIO_VOLUME_MAX;
                if (bar_v == 0) { strcpy(val, TR(TXT_MUTE)); vcol = C_ORANGE; }
                else            { snprintf(val, sizeof(val), "%d/9", bar_v); }
                break;
            case 2:
                strcpy(lbl, TR(TXT_THEME));
                snprintf(val, sizeof(val), "%s", curr_colors->name);
                is_theme = true;
                break;
            case 3:
                strcpy(lbl, TR(TXT_LANGUAGE));
                snprintf(val, sizeof(val), "< %s >", curr_lang->name);
                break;
            case 4:
                strcpy(lbl, TR(TXT_CONSOLE_NAMES));
                strcpy(val, odroid_settings_console_region_jp_get() ? "< FC/SFC/MD >" : "< NES/SNES/GEN >");
                break;
            case 5:
                strcpy(lbl, TR(TXT_BATTERY_HUD));
                strcpy(val, odroid_settings_battery_hud_get() ? TR(TXT_VAL_ON) : TR(TXT_VAL_OFF));
                if (odroid_settings_battery_hud_get()) vcol = badge_s_c;
                break;
            case 6: {
                uint8_t sp = odroid_settings_turbo_interval_get();
                if (sp > 4) sp = 2;
                strcpy(lbl, TR(TXT_TURBO_SPEED));
                snprintf(val, sizeof(val), "< %s >", tspd_lbl[sp]);
                break;
            }
            }
        } else if (cat_idx == HUB_CAT_POWER) {
            switch (r) {
            case 0: {
                uint8_t p = odroid_settings_power_profile_get();
                if (p > 2) p = 0;
                strcpy(lbl, TR(TXT_POWER_MODE));
                snprintf(val, sizeof(val), "< %s >", power_lbl[p]);
                break;
            }
            case 1: {
                uint8_t d = odroid_settings_auto_dim_get();
                if (d > 2) d = 0;
                strcpy(lbl, TR(TXT_AUTO_DIM));
                snprintf(val, sizeof(val), "< %s >", dim_lbl[d]);
                break;
            }
            case 2: {
                uint8_t s = odroid_settings_ingame_sleep_get();
                if (s > 2) s = 0;
                strcpy(lbl, TR(TXT_GAME_SLEEP));
                snprintf(val, sizeof(val), "< %s >", islp_lbl[s]);
                break;
            }
            case 3: {
                uint16_t mt = odroid_settings_MainMenuTimeoutS_get();
                strcpy(lbl, TR(TXT_IDLE_SLEEP));
                if (mt == 0) strcpy(val, TR(TXT_VAL_OFF));
                else         snprintf(val, sizeof(val), TR(TXT_FMT_VAL_MIN), (unsigned)(mt / 60u));
                break;
            }
            case 4:
                strcpy(lbl, TR(TXT_DEEP_SLEEP_NOW));
                strcpy(val, TR(TXT_POWER_OFF_GO));
                break;
            }
        } else if (cat_idx == HUB_CAT_CLOCK) {
            switch (r) {
            case 0: strcpy(lbl, TR(TXT_HOUR));   snprintf(val, sizeof(val), "< %02d >", GW_GetCurrentHour());   break;
            case 1: strcpy(lbl, TR(TXT_MINUTE)); snprintf(val, sizeof(val), "< %02d >", GW_GetCurrentMinute()); break;
            case 2: strcpy(lbl, TR(TXT_SECOND)); snprintf(val, sizeof(val), "< %02d >", GW_GetCurrentSecond()); break;
            case 3: strcpy(lbl, TR(TXT_YEAR));   snprintf(val, sizeof(val), "< 20%02d >", GW_GetCurrentYear()); break;
            case 4: strcpy(lbl, TR(TXT_MONTH));  snprintf(val, sizeof(val), "< %02d >", GW_GetCurrentMonth());  break;
            case 5: strcpy(lbl, TR(TXT_DAY));    snprintf(val, sizeof(val), "< %02d >", GW_GetCurrentDay());    break;
            case 6: strcpy(lbl, TR(TXT_OPEN_WATCH_MODE)); strcpy(val, TR(TXT_LAUNCH_GO)); break;
            }
        } else if (cat_idx == HUB_CAT_SYSTEM) {
            switch (r) {
            case 0: strcpy(lbl, TR(TXT_CONTROLLER_KEYMAP)); strcpy(val, "Zelda G&W >"); break;
            case 1:
#if INTFLASH_BANK == 2
                strcpy(lbl, TR(TXT_REBOOT_STOCK));
                strcpy(val, "Bank 1 >");
#else
                strcpy(lbl, TR(TXT_ABOUT_CHRONO));
                strcpy(val, "64M");
#endif
                break;
            case 2: strcpy(lbl, TR(TXT_HW_FLASH_INFO)); strcpy(val, TR(TXT_INSPECT_GO)); break;
            case 3:
                strcpy(lbl, TR(TXT_DEBUG_CLOCK));
                strcpy(val, odroid_settings_DebugMenuDebugClockAlwaysOn_get() ? TR(TXT_VAL_ALWAYS) : TR(TXT_VAL_AUTO));
                break;
            case 4:
                strcpy(lbl, TR(TXT_MULTISYNC_BORDER));
                strcpy(val, odroid_settings_DebugMenuMultisyncDebug_get() ? TR(TXT_VAL_ON) : TR(TXT_VAL_OFF));
                break;
            case 5:
                strcpy(lbl, TR(TXT_RESET_ALL));
                strcpy(val, TR(TXT_FACTORY_GO));
                vcol = C_ORANGE;
                break;
            }
        }

        int ty = ry + (eff_row_h - 14) / 2;
        i18n_draw_text_line(px + 12, (uint16_t)ty, 126, lbl, rfg, rbg, 1, curr_lang);

        if (bar_v >= 0) {
            njemu_ui_draw_bar(px + pw - 96, ry + (eff_row_h - 10) / 2, 54, 8, bar_v, bar_m,
                              (cat_idx == HUB_CAT_DISPLAY && r == 1 && bar_v == 0) ? C_ORANGE : sel_c,
                              bg_c, is_sel ? sel_c : border_c);
            njemu_ui_draw_text_r(px + pw - 9, ty, val, vcol, rbg, true);
        } else if (is_theme) {
            int nw = i18n_get_text_width(val, curr_lang);
            int nx = px + pw - 9 - nw;
            i18n_draw_text_line((uint16_t)nx, (uint16_t)ty, (uint16_t)(nw + 2), val, vcol, rbg, 1, curr_lang);
            const uint16_t sw[4] = { bg_c, main_c, sel_c, text_c };
            int sx = nx - 30;
            for (int j = 0; j < 4; j++) {
                njemu_ui_fill_rect(sx + 1 + j * 6, ty + 2, 6, 8, sw[j]);
            }
            njemu_ui_draw_border(sx, ty + 1, 26, 10, is_sel ? sel_c : border_c);
        } else if (val[0]) {
            njemu_ui_draw_val_r(px + pw - 9, ty, val, vcol, is_sel ? sel_c : dis_c, rbg);
        }
    }

    /* Footer inside SYSTEM card: CHRONO OS 64M + author contact */
    if (cat_idx == HUB_CAT_SYSTEM) {
        njemu_ui_fill_rect(px + 6, py + ph - 20, pw - 12, 1, border_c);
        i18n_draw_text_line(px + 10, (uint16_t)(py + ph - 16), pw - 18,
                            "CHRONO OS 64M | blueflycn@gmail.com", dis_c, surface_c, 1, curr_lang);
    }

    /* 4. Unified 22px Hardware Keycap Hint Bar (y = 218..239) */
    njemu_ui_fill_rect(0, 218, GW_LCD_WIDTH, 22, main_c);
    njemu_ui_fill_rect(0, 218, GW_LCD_WIDTH, 1, border_c);
    {
        int fx = 6;
        const int fy = 222;
        const int fgap = 7;
        fx = njemu_ui_draw_footer_key_hint(fx, fy, "SEL", TR(TXT_K_TAB), true, main_c) + fgap;
        fx = njemu_ui_draw_footer_dir_hint(fx, fy, UI_KEY_UD, TR(TXT_K_ROW), false, main_c) + fgap;
        fx = njemu_ui_draw_footer_dir_hint(fx, fy, UI_KEY_LR, TR(TXT_K_ADJUST), true, main_c) + fgap;
        fx = njemu_ui_draw_footer_key_hint(fx, fy, "T", TR(TXT_K_WATCH), false, main_c) + fgap;
        (void)njemu_ui_draw_footer_key_hint(fx, fy, "B", TR(TXT_BACK), false, main_c);
    }
}

static void show_hw_debug_dialog(void_callback_t bg_repaint)
{
    chrono_hw_info_t hw;
    chrono_platform_get_hw_info(&hw);

    odroid_dialog_choice_t info[] = {
        { -1, TR(TXT_OS_BUILD),     hw.git_hash,   0, NULL },
        { -1, "Flash JEDEC",  hw.jedec_id,   0, NULL },
        { -1, TR(TXT_FLASH_CHIP),   hw.flash_name, 0, NULL },
        { -1, "SR / CR",      hw.flash_sr,   0, NULL },
        { -1, TR(TXT_ERASE_BLOCK),  hw.erase_size, 0, NULL },
        ODROID_DIALOG_CHOICE_SEPARATOR,
        { -1, "Batt Raw/EMA", hw.batt_adc,   0, NULL },
        { -1, "Batt PC4/Pct", hw.batt_mv,    0, NULL },
        { -1, TR(TXT_BATT_STATE),   hw.batt_state, 0, NULL },
        ODROID_DIALOG_CHOICE_SEPARATOR,
        { -1, "DBGMCU ID",    hw.dbgmcu_id,  0, NULL },
        { -1, "DBGMCU CR",    hw.dbgmcu_cr,  0, NULL },
        ODROID_DIALOG_CHOICE_SEPARATOR,
        { 0,  TR(TXT_CLOSE),        "",            1, NULL },
        ODROID_DIALOG_CHOICE_LAST
    };
    odroid_overlay_dialog(TR(TXT_HW_TITLE), info, -1, bg_repaint);
}

static int s_hub_cat = 0;
static int s_hub_row = 0;
static chrono_hw_info_t s_hub_hw;

static void hub_self_repaint(void)
{
    chrono_draw_control_hub_frame(s_hub_cat, s_hub_row, &s_hub_hw);
}

void chrono_show_control_hub(void_callback_t bg_repaint)
{
    (void)bg_repaint;
    power_tier_t prev_tier = power_get_tier();
    power_set_tier(POWER_TIER_P0_64M);

    s_hub_cat = 0;
    s_hub_row = 0;
    chrono_platform_get_hw_info(&s_hub_hw);

    bool cfg_dirty = false;
    bool dirty = true;
    uint32_t last_sec = uptime_get();
    uint32_t idle_start_s = last_sec;

    njemu_input_t in;
    njemu_input_init(&in, true);

    while (1) {
        uint32_t now_s = uptime_get();
        if (now_s != last_sec) {
            last_sec = now_s;
            if (s_hub_cat == HUB_CAT_POWER) {
                chrono_platform_get_hw_info(&s_hub_hw);
            }
            dirty = true;
            uint16_t menu_to = odroid_settings_MainMenuTimeoutS_get();
            if (menu_to != 0 && (now_s - idle_start_s) > menu_to) {
                if (cfg_dirty) odroid_settings_commit();
                odroid_system_sleep();
            }
        }

        int n_rows = hub_row_count(s_hub_cat);
        if (s_hub_row >= n_rows) s_hub_row = n_rows - 1;
        if (s_hub_row < 0) s_hub_row = 0;

        if (dirty) {
            wdog_refresh();
            lcd_sleep_while_swap_pending();
            chrono_draw_control_hub_frame(s_hub_cat, s_hub_row, &s_hub_hw);
            lcd_swap();
            dirty = false;
        } else {
            wdog_refresh();
            lcd_wait_for_vblank();
        }

        odroid_gamepad_state_t js;
        int k = njemu_input_poll(&in, &js);
        if (js.bitmask != 0) idle_start_s = uptime_get();
        if (common_power_check_idle(js.bitmask != 0, false)) {
            njemu_input_init(&in, true);
            dirty = true;
            continue;
        }
        if (k < 0) continue;

        if (k == GW_BTN_B || k == GW_BTN_PAUSE || k == GW_BTN_GAME) {
            break;
        }
        if (k == GW_BTN_POWER) {
            if (cfg_dirty) odroid_settings_commit();
            odroid_system_sleep();
        }
        if (k == GW_BTN_TIME) {
            if (cfg_dirty) { odroid_settings_commit(); cfg_dirty = false; }
            njemu_show_watch_mode();
            njemu_input_init(&in, true);
            dirty = true;
            continue;
        }
        if (k == GW_BTN_SELECT) {
            s_hub_cat = (s_hub_cat + HUB_CAT_COUNT - 1) % HUB_CAT_COUNT;
            s_hub_row = 0;
            if (s_hub_cat == HUB_CAT_POWER) chrono_platform_get_hw_info(&s_hub_hw);
            dirty = true;
            continue;
        }
        if (k == GW_BTN_START) {
            s_hub_cat = (s_hub_cat + 1) % HUB_CAT_COUNT;
            s_hub_row = 0;
            if (s_hub_cat == HUB_CAT_POWER) chrono_platform_get_hw_info(&s_hub_hw);
            dirty = true;
            continue;
        }
        if (k == GW_BTN_UP) {
            s_hub_row = (s_hub_row + n_rows - 1) % n_rows;
            dirty = true;
            continue;
        }
        if (k == GW_BTN_DOWN) {
            s_hub_row = (s_hub_row + 1) % n_rows;
            dirty = true;
            continue;
        }

        int dir = (k == GW_BTN_RIGHT) ? 1 : ((k == GW_BTN_LEFT) ? -1 : 0);
        bool enter = (k == GW_BTN_A);
        if (!dir && !enter) continue;

        if (s_hub_cat == HUB_CAT_DISPLAY) {
            if (s_hub_row == 0) {
                int lv = odroid_display_get_backlight() + (dir ? dir : 1);
                if (lv < 0) lv = 0;
                if (lv >= ODROID_BACKLIGHT_LEVEL_COUNT) lv = ODROID_BACKLIGHT_LEVEL_COUNT - 1;
                odroid_display_set_backlight((int8_t)lv);
                cfg_dirty = true;
            } else if (s_hub_row == 1) {
                int lv = odroid_audio_volume_get() + (dir ? dir : 1);
                if (lv < ODROID_AUDIO_VOLUME_MIN) lv = ODROID_AUDIO_VOLUME_MIN;
                if (lv > ODROID_AUDIO_VOLUME_MAX) lv = ODROID_AUDIO_VOLUME_MAX;
                odroid_audio_volume_set((int8_t)lv);
                cfg_dirty = true;
            } else if (s_hub_row == 2) {
                int c = odroid_settings_colors_get() + (dir < 0 ? -1 : 1);
                if (c < 0) c = gui_colors_count - 1;
                if (c >= gui_colors_count) c = 0;
                odroid_settings_colors_set((int8_t)c);
                curr_colors = (colors_t *)&gui_colors[c];
                cfg_dirty = true;
            } else if (s_hub_row == 3) {
                int lg = odroid_settings_language_get() + (dir < 0 ? -1 : 1);
                if (lg < 0) lg = gui_lang_count - 1;
                if (lg >= gui_lang_count) lg = 0;
                odroid_settings_language_set((int8_t)lg);
                i18n_set_language(lg);
                cfg_dirty = true;
            } else if (s_hub_row == 4) {
                odroid_settings_console_region_jp_set(!odroid_settings_console_region_jp_get());
                cfg_dirty = true;
            } else if (s_hub_row == 5) {
                odroid_settings_battery_hud_set(!odroid_settings_battery_hud_get());
                cfg_dirty = true;
            } else if (s_hub_row == 6) {
                uint8_t sp = odroid_settings_turbo_interval_get();
                sp = (uint8_t)((sp + (dir < 0 ? 4u : 1u)) % 5u);
                odroid_settings_turbo_interval_set(sp);
                cfg_dirty = true;
            }
        } else if (s_hub_cat == HUB_CAT_POWER) {
            if (s_hub_row == 0) {
                uint8_t p = odroid_settings_power_profile_get();
                p = (uint8_t)((p + (dir < 0 ? 2u : 1u)) % 3u);
                odroid_settings_power_profile_set(p);
                cfg_dirty = true;
            } else if (s_hub_row == 1) {
                uint8_t d = odroid_settings_auto_dim_get();
                d = (uint8_t)((d + (dir < 0 ? 2u : 1u)) % 3u);
                odroid_settings_auto_dim_set(d);
                cfg_dirty = true;
            } else if (s_hub_row == 2) {
                uint8_t s = odroid_settings_ingame_sleep_get();
                s = (uint8_t)((s + (dir < 0 ? 2u : 1u)) % 3u);
                odroid_settings_ingame_sleep_set(s);
                cfg_dirty = true;
            } else if (s_hub_row == 3) {
                int t = (int)odroid_settings_MainMenuTimeoutS_get() + (dir < 0 ? -60 : 60);
                if (t < 0) t = 0;
                if (t > 3600) t = 3600;
                odroid_settings_MainMenuTimeoutS_set((uint16_t)t);
                cfg_dirty = true;
            } else if (s_hub_row == 4 && enter) {
                if (cfg_dirty) odroid_settings_commit();
                odroid_system_sleep();
            }
        } else if (s_hub_cat == HUB_CAT_CLOCK) {
            int step = (dir < 0) ? -1 : 1;
            if (s_hub_row == 0)      GW_AddToCurrentHour((int8_t)step);
            else if (s_hub_row == 1) GW_AddToCurrentMinute((int8_t)step);
            else if (s_hub_row == 2) GW_AddToCurrentSecond((int8_t)step);
            else if (s_hub_row == 3) GW_AddToCurrentYear((int8_t)step);
            else if (s_hub_row == 4) GW_AddToCurrentMonth((int8_t)step);
            else if (s_hub_row == 5) GW_AddToCurrentDay((int8_t)step);
            else if (s_hub_row == 6 && enter) {
                if (cfg_dirty) { odroid_settings_commit(); cfg_dirty = false; }
                njemu_show_watch_mode();
                njemu_input_init(&in, true);
            }
        } else if (s_hub_cat == HUB_CAT_SYSTEM) {
            if (s_hub_row == 0 && enter) {
                njemu_show_help_overlay(false, EMU_ID_UNKNOWN, hub_self_repaint);
                njemu_input_init(&in, true);
            } else if (s_hub_row == 1 && enter) {
#if INTFLASH_BANK == 2
                if (cfg_dirty) odroid_settings_commit();
                chrono_platform_reboot_stock_os();
#endif
            } else if (s_hub_row == 2 && enter) {
                show_hw_debug_dialog(hub_self_repaint);
                njemu_input_init(&in, true);
            } else if (s_hub_row == 3) {
                bool on = !odroid_settings_DebugMenuDebugClockAlwaysOn_get();
                odroid_settings_DebugMenuDebugClockAlwaysOn_set(on);
                chrono_platform_update_debug_clock();
                cfg_dirty = true;
            } else if (s_hub_row == 4) {
                bool on = !odroid_settings_DebugMenuMultisyncDebug_get();
                odroid_settings_DebugMenuMultisyncDebug_set(on);
                cfg_dirty = true;
            } else if (s_hub_row == 5 && enter) {
                if (odroid_overlay_confirm(TR(TXT_CONFIRM_RESET_ALL), false, hub_self_repaint) == 1) {
                    odroid_settings_reset();
                    odroid_system_switch_app(0);
                }
                njemu_input_init(&in, true);
            }
        }
        dirty = true;
    }

    if (cfg_dirty) {
        odroid_settings_commit();
    }
    odroid_gamepad_state_t js_rel;
    while (1) {
        odroid_input_read_gamepad(&js_rel);
        if (js_rel.bitmask == 0) break;
        wdog_refresh();
        lcd_wait_for_vblank();
    }
    power_set_tier(prev_tier);
}

/* ============================================================================
 * 6. Main CHRONO OS Event Loop (Home Launcher <-> Split Cartridge Library)
 * ========================================================================== */

typedef enum {
    CHRONO_VIEW_HOME = 0,
    CHRONO_VIEW_LIBRARY,
} chrono_view_t;

static chrono_view_t s_cur_view = CHRONO_VIEW_HOME;
static int s_home_zone = 0; /* 0 = Hero Continue Card, 1 = Console Dock */
static int s_home_hero = 0;
static int s_home_dock = 0;
static retro_emulator_file_t *s_recent[3] = { NULL, NULL, NULL };
static int s_recent_n = 0;

static void chrono_active_bg_repaint(void)
{
    if (s_cur_view == CHRONO_VIEW_HOME) {
        chrono_draw_home_frame(s_home_zone, s_home_hero, s_home_dock, s_recent, s_recent_n);
    } else {
        chrono_draw_library_frame(gui_get_current_tab(), 0);
    }
}

static void chrono_animate_library_slide(int dir)
{
    static const int offs[3] = { 48, 22, 8 };
    tab_t *tab = gui_get_current_tab();
    if (!tab) return;

    odroid_gamepad_state_t prev_js;
    odroid_input_read_gamepad(&prev_js);

    for (int f = 0; f < 3; f++) {
        odroid_gamepad_state_t cur_js;
        odroid_input_read_gamepad(&cur_js);
        if ((cur_js.bitmask & ~prev_js.bitmask) != 0) break;
        wdog_refresh();
        lcd_sleep_while_swap_pending();
        chrono_draw_library_frame(tab, dir * offs[f]);
        lcd_swap();
    }
}

/* Launch game immediately: auto-resumes saved state if present, else starts fresh! */
static void chrono_instant_launch(retro_emulator_file_t *file)
{
    if (!file) return;
    gui_save_current_tab();
    emulator_start(file, emu_file_has_save(file), false, 0);
}

/* B Button: Slide-in Cartridge Detail Drawer (New Game / Cheats / Fav / Delete / Keymap / Info) */
static void chrono_show_cartridge_drawer(retro_emulator_file_t *file)
{
    if (!file) return;
    char clean[48];
    njemu_clean_rom_title(file->name, clean, sizeof(clean), NULL);

    int last_sel_id = -1;
    while (true) {
        /* Rebuild drawer options each pass so Cheat count / Favorite / Save state stay live */
        bool has_save = emu_file_has_save(file);
        bool is_fav   = odroid_settings_rom_is_favorite(file->id);
        char cheat_val[20] = "";
        char ts[24] = "";

        odroid_dialog_choice_t choices[10];
        int idx = 0;
        if (has_save) {
            chrono_fmt_rtc_short(odroid_settings_rom_save_time_get(file->id), ts, sizeof(ts));
            choices[idx++] = (odroid_dialog_choice_t){ 0, TR(TXT_RESUME_STATE),       ts, 1, NULL };
            choices[idx++] = (odroid_dialog_choice_t){ 1, TR(TXT_NEW_GAME_FRESH),   "", 1, NULL };
        } else {
            choices[idx++] = (odroid_dialog_choice_t){ 1, TR(TXT_LAUNCH_CART),   "", 1, NULL };
        }
        choices[idx++] = (odroid_dialog_choice_t)ODROID_DIALOG_CHOICE_SEPARATOR;
        choices[idx++] = (odroid_dialog_choice_t){ 3, is_fav ? TR(TXT_FAV_REMOVE) : TR(TXT_FAV_ADD), "", 1, NULL };

        int cht_act = 0, cht_tot = 0;
        chrono_count_cheats(file, &cht_act, &cht_tot);
        if (cht_tot > 0) {
            snprintf(cheat_val, sizeof(cheat_val), "%d/%d", cht_act, cht_tot);
            choices[idx++] = (odroid_dialog_choice_t){ 4, TR(TXT_CHEATS), cheat_val, 1, NULL };
        }
        if (has_save) {
            choices[idx++] = (odroid_dialog_choice_t){ 2, TR(TXT_DELETE_SAVED_STATE), "", 1, NULL };
        }
        choices[idx++] = (odroid_dialog_choice_t){ 6, TR(TXT_CONTROLLER_KEYMAP), "", 1, NULL };
        choices[idx++] = (odroid_dialog_choice_t){ 5, TR(TXT_CARTRIDGE_INFO),    "", 1, NULL };
        choices[idx++] = (odroid_dialog_choice_t)ODROID_DIALOG_CHOICE_LAST;

        int init_idx = 0;
        if (last_sel_id >= 0) {
            for (int i = 0; i < idx - 1; i++) {
                if (choices[i].id == last_sel_id) {
                    init_idx = i;
                    break;
                }
            }
        }

        int sel = odroid_overlay_dialog(clean, choices, init_idx, chrono_active_bg_repaint);
        if (sel < 0) {
            break; /* B pressed in drawer -> return cleanly to Game List / Home */
        }
        last_sel_id = sel;

        if (sel == 0 || sel == 1) {
            gui_save_current_tab();
            emulator_start(file, sel == 0, false, 0);
            break;
        } else if (sel == 2) {
            if (odroid_overlay_confirm(TR(TXT_CONFIRM_DELETE_STATE), false, chrono_active_bg_repaint) == 1) {
                store_erase(file->save_address, file->save_size);
                odroid_settings_rom_save_time_set(file->id, 0u);
                odroid_settings_commit();
                last_sel_id = -1;
            }
        } else if (sel == 3) {
            odroid_settings_rom_toggle_favorite(file->id);
            odroid_settings_commit();
            emulator_refresh_favorites();
        } else if (sel == 4) {
            emulator_show_cheats_dialog(file, chrono_active_bg_repaint);
        } else if (sel == 5) {
            emulator_show_file_info_ex(file, chrono_active_bg_repaint);
        } else if (sel == 6) {
            njemu_show_help_overlay_for_file(file, chrono_active_bg_repaint);
        }
    }
}

void chrono_os_loop(void)
{
    for (int i = 0; i < gui.tabcount; i++) {
        gui_init_tab(gui.tabs[i]);
    }

    gui.selected = odroid_settings_MainMenuSelectedTab_get();
    if (gui.selected < 0 || gui.selected >= gui.tabcount) gui.selected = 0;

    s_recent_n  = emulator_get_recent_files(s_recent, 3);
    s_cur_view  = CHRONO_VIEW_HOME;
    s_home_dock = gui.selected;
    s_home_hero = 0;
    s_home_zone = (s_recent_n > 0) ? 0 : 1;

    power_set_tier(POWER_TIER_P0_64M);
    common_power_note_activity();

    njemu_input_t in;
    njemu_input_init(&in, true);
    bool dirty = true;
    uint32_t last_redraw_s = uptime_get();
    gui.idle_start = last_redraw_s;

    while (true) {
        wdog_refresh();

        uint32_t now_s = uptime_get();
        if (now_s != last_redraw_s) {
            last_redraw_s = now_s;
            dirty = true;
        }

        if (dirty) {
            lcd_sleep_while_swap_pending();
            chrono_active_bg_repaint();
            lcd_swap();
            dirty = false;
        } else {
            lcd_wait_for_vblank();
        }

        int k = njemu_input_poll(&in, &gui.joystick);
        if (common_power_check_idle(gui.joystick.bitmask != 0, false)) {
            njemu_input_init(&in, true);
            gui.idle_start = uptime_get();
            dirty = true;
            continue;
        }

        if (k >= 0) {
            gui.idle_start = uptime_get();
            dirty = true;

            /* Universal Hardware Silkscreen Actions (TIME = Watch, PAUSE = Control Hub, POWER = Sleep) */
            if (k == GW_BTN_POWER) {
                if (gui.joystick.values[GW_BTN_UP] || gui.joystick.values[GW_BTN_DOWN] ||
                    gui.joystick.values[GW_BTN_LEFT] || gui.joystick.values[GW_BTN_RIGHT]) {
                    odroid_system_switch_app(0);
                    return;
                }
                odroid_system_sleep();
            } else if (k == GW_BTN_TIME) {
                njemu_show_watch_mode();
                njemu_input_init(&in, true);
                continue;
            } else if (k == GW_BTN_PAUSE) {
                chrono_show_control_hub(chrono_active_bg_repaint);
                s_recent_n = emulator_get_recent_files(s_recent, 3);
                njemu_input_init(&in, true);
                continue;
            }

            if (s_cur_view == CHRONO_VIEW_HOME) {
                int n_dock = (gui.tabcount > 6) ? 6 : gui.tabcount;
                if (k == GW_BTN_UP) {
                    if (s_recent_n > 0) s_home_zone = 0;
                } else if (k == GW_BTN_DOWN) {
                    s_home_zone = 1;
                } else if (k == GW_BTN_LEFT) {
                    if (s_home_zone == 0 && s_recent_n > 1) {
                        s_home_hero = (s_home_hero + s_recent_n - 1) % s_recent_n;
                    } else if (n_dock > 0) {
                        s_home_zone = 1;
                        s_home_dock = (s_home_dock + n_dock - 1) % n_dock;
                    }
                } else if (k == GW_BTN_RIGHT) {
                    if (s_home_zone == 0 && s_recent_n > 1) {
                        s_home_hero = (s_home_hero + 1) % s_recent_n;
                    } else if (n_dock > 0) {
                        s_home_zone = 1;
                        s_home_dock = (s_home_dock + 1) % n_dock;
                    }
                } else if (k == GW_BTN_A || k == GW_BTN_GAME) {
                    if (s_home_zone == 0 && s_recent_n > 0 && s_recent[s_home_hero]) {
                        chrono_instant_launch(s_recent[s_home_hero]);
                    } else if (n_dock > 0) {
                        gui_set_current_tab(s_home_dock);
                        s_cur_view = CHRONO_VIEW_LIBRARY;
                        njemu_input_init(&in, true);
                    }
                } else if (k == GW_BTN_B) {
                    if (s_home_zone == 0 && s_recent_n > 0 && s_recent[s_home_hero]) {
                        chrono_show_cartridge_drawer(s_recent[s_home_hero]);
                        s_recent_n = emulator_get_recent_files(s_recent, 3);
                        njemu_input_init(&in, true);
                    } else if (n_dock > 0) {
                        /* Quick peek into selected console */
                        gui_set_current_tab(s_home_dock);
                        s_cur_view = CHRONO_VIEW_LIBRARY;
                        njemu_input_init(&in, true);
                    }
                } else if (k == GW_BTN_SELECT || k == GW_BTN_START) {
                    s_home_zone ^= 1;
                    if (s_recent_n == 0) s_home_zone = 1;
                }
            } else {
                /* CHRONO_VIEW_LIBRARY: Split Cartridge View */
                tab_t *tab = gui_get_current_tab();
                if (k == GW_BTN_UP) {
                    gui_scroll_list(tab, LINE_UP);
                } else if (k == GW_BTN_DOWN) {
                    gui_scroll_list(tab, LINE_DOWN);
                } else if (k == GW_BTN_LEFT) {
                    gui.selected = (gui.selected + gui.tabcount - 1) % gui.tabcount;
                    tab = gui_set_current_tab(gui.selected);
                    if (!tab->initialized) gui_init_tab(tab);
                    s_home_dock = gui.selected;
                    chrono_animate_library_slide(-1);
                } else if (k == GW_BTN_RIGHT) {
                    gui.selected = (gui.selected + 1) % gui.tabcount;
                    tab = gui_set_current_tab(gui.selected);
                    if (!tab->initialized) gui_init_tab(tab);
                    s_home_dock = gui.selected;
                    chrono_animate_library_slide(1);
                } else if (k == GW_BTN_B || k == GW_BTN_GAME) {
                    /* B / GAME returns cleanly to Home Launcher */
                    s_home_dock = gui.selected;
                    s_recent_n = emulator_get_recent_files(s_recent, 3);
                    s_cur_view = CHRONO_VIEW_HOME;
                    njemu_input_init(&in, true);
                } else if (k == GW_BTN_A || k == GW_BTN_START) {
                    listbox_item_t *item = gui_get_selected_item(tab);
                    retro_emulator_file_t *file = item ? (retro_emulator_file_t *)item->arg : NULL;
                    if (file) {
                        chrono_instant_launch(file);
                    }
                    njemu_input_init(&in, true);
                } else if (k == GW_BTN_SELECT) {
                    listbox_item_t *item = gui_get_selected_item(tab);
                    retro_emulator_file_t *file = item ? (retro_emulator_file_t *)item->arg : NULL;
                    if (file) {
                        chrono_show_cartridge_drawer(file);
                        s_recent_n = emulator_get_recent_files(s_recent, 3);
                    }
                    njemu_input_init(&in, true);
                }
            }
        }

        uint32_t idle_s = uptime_get() - gui.idle_start;
        if (odroid_settings_MainMenuTimeoutS_get() != 0 &&
            (idle_s > odroid_settings_MainMenuTimeoutS_get())) {
            odroid_system_sleep();
        }
    }
}
