#include <stdio.h>
#include <string.h>

#include "rg_ui_njemu.h"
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
 * Contextual NJEMU Help Overlay (Triggered by TIME Button)
 * ========================================================================== */

void njemu_show_help_overlay(bool in_game, emu_id_t emu_id, void_callback_t repaint)
{
    static const char * const browser_help[][2] = {
        { "D-Pad U/D",   "Move selection (accelerating)" },
        { "SEL / STA",   "Page Up / Page Down (11 rows)" },
        { "D-Pad L/R",   "Switch tab (NES/CPS1/MVS/SNES/MD/*)" },
        { "A Button",    "Launch / Resume saved state" },
        { "B Button",    "Game options & Favorite (*)" },
        { "GAME",        "System Settings & Clock" },
        { "PAUSE/SET",   "Quick-Resume last played game" },
        { "TIME",        "Toggle this Help screen" },
        { "POWER",       "Deep Sleep (D-Pad+PWR: Reboot)" },
    };

    static const char * const nes_help[][2] = {
        { "SEL / STA",   "Switch Pause Menu tabs" },
        { "A / B",       "NES A / B (+ per-game Turbo)" },
        { "GAME / TIME", "Turbo-A / Turbo-B (or Start/Sel)" },
        { "PAUSE tap",   "Open / Close this Pause Menu" },
        { "PAUSE + A/B", "Save & Continue / Load State" },
        { "PAUSE + U/D", "Adjust Brightness" },
        { "PAUSE + L/R", "Adjust Volume (0 = Mute/Eco)" },
        { "PAUSE + TIME","Toggle Fast-Forward speedup" },
        { "POWER / P+P", "Save & Sleep / Sleep (No Save)" },
    };

    static const char * const cps1_help[][2] = {
        { "SEL / STA",   "Menu Tabs | In-game: Coin/Start" },
        { "B / A",       "Arcade Btn 1 / Btn 2 (swappable)" },
        { "GAME / TIME", "Auto(B3/AB) & Turbo-Btn1 (or Dial)" },
        { "PAUSE tap",   "Open / Close this Pause Menu" },
        { "PAUSE + A/B", "Save & Continue / Load State" },
        { "PAUSE + U/D", "Adjust Brightness" },
        { "PAUSE + L/R", "Adjust Volume (0 = Mute/Eco)" },
        { "PAUSE + TIME","Toggle Fast-Forward speedup" },
        { "POWER / P+P", "Save & Sleep / Sleep (No Save)" },
    };

    static const char * const mvs_help[][2] = {
        { "B / A",       "MVS A / B (swappable in INPUT)" },
        { "SEL / STA",   "MVS C / MVS D (fixed all games)" },
        { "GAME / TIME", "1P Start / Insert Coin" },
        { "PAUSE tap",   "Open / Close this Pause Menu" },
        { "PAUSE + A/B", "Save & Continue / Load State" },
        { "PAUSE + U/D", "Adjust Brightness" },
        { "PAUSE + L/R", "Adjust Volume (0 = Zero-Decode)" },
        { "PAUSE + TIME","Toggle Fast-Forward speedup" },
        { "POWER / P+P", "Save & Sleep / Sleep (No Save)" },
    };

    static const char * const snes_help[][2] = {
        { "B / A",       "Preset Action (Def: Y / B; RPG: B / A)" },
        { "SEL / STA",   "Preset Sub (Def: X / A; RPG: Sel / Sta)" },
        { "GAME / TIME", "Preset Aux + G+T Combo (in INPUT tab)" },
        { "PAUSE tap",   "Open / Close Menu (6-Btn Turbo/Preset)" },
        { "PAUSE + A/B", "Save & Continue / Load State" },
        { "PAUSE + U/D", "Adjust Brightness" },
        { "PAUSE + L/R", "Adjust Volume (0 = Zero-Decode Mute)" },
        { "PAUSE + S/S", "Quick-toggle Turbo A / Turbo B" },
        { "POWER / P+P", "Save & Sleep / Sleep (No Save)" },
    };

    static const char * const gen_help[][2] = {
        { "B / A",       "Def: MD B (Act) / MD C (Jump); 4 Presets" },
        { "SEL / STA",   "Def: MD A / Start (6-Btn: A / Y)" },
        { "GAME / TIME", "Def: MD A / Start (6-Btn: X / Z, G+T=Sta)" },
        { "PAUSE tap",   "Open / Close Menu (3/6-Btn, Turbo, Cht)" },
        { "PAUSE + A/B", "Save & Continue / Load State" },
        { "PAUSE + U/D", "Adjust Brightness" },
        { "PAUSE + L/R", "Adjust Volume (0 = Zero-Decode Mute)" },
        { "PAUSE + S/S", "Quick-toggle Turbo A / Turbo B" },
        { "POWER / P+P", "Save & Sleep / Sleep (No Save)" },
    };

    const char * const (*rows)[2] = !in_game ? browser_help
                                             : (emu_id == EMU_ID_GEN ? gen_help
                                                : (emu_id == EMU_ID_SNES ? snes_help
                                                   : (emu_id == EMU_ID_MVS ? mvs_help
                                                      : (emu_id == EMU_ID_CPS1 ? cps1_help : nes_help))));
    int row_count = 9;
    const char *title = !in_game ? "Browser Controls (Zelda G&W)"
                                 : (emu_id == EMU_ID_GEN ? "Sega Genesis Controls & Presets"
                                    : (emu_id == EMU_ID_SNES ? "Super NES Controls & Presets"
                                       : (emu_id == EMU_ID_MVS ? "Neo Geo MVS Controls & Keys"
                                          : (emu_id == EMU_ID_CPS1 ? "CPS-1 Controls & Shortcuts"
                                                                   : "NES Controls & Shortcuts"))));

    power_tier_t prev_tier = power_get_tier();
    power_set_tier(POWER_TIER_P0_64M);

    njemu_input_t in;
    njemu_input_init(&in, true);
    bool dirty = true;
    uint32_t idle_start_s = uptime_get();

    while (1) {
        if (!in_game) {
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

            const int bx = 12, by = 14, bw = 296, bh = 212;
            uint16_t panel_bg = curr_colors->surface_c;
            uint16_t alt_bg   = curr_colors->alt_c;
            uint16_t hdr_bg   = curr_colors->main_c;
            uint16_t border_c = curr_colors->border_c;
            uint16_t text_c   = curr_colors->text_c;
            uint16_t accent   = curr_colors->sel_c;
            uint16_t muted    = curr_colors->dis_c;

            njemu_ui_fill_rect(bx, by, bw, bh, panel_bg);
            njemu_ui_fill_rect(bx, by, bw, 20, hdr_bg);
            njemu_ui_fill_rect(bx, by + 20, bw, 1, accent);
            njemu_ui_draw_border(bx, by, bw, bh, border_c);
            i18n_draw_text_line(bx + 8, by + 4, bw - 16, title, accent, hdr_bg, 1, curr_lang);

            int y = by + 26;
            for (int i = 0; i < row_count; i++) {
                uint16_t rbg = (i & 1) ? alt_bg : panel_bg;
                if (i & 1) {
                    njemu_ui_fill_rect(bx + 4, y - 1, bw - 8, 17, alt_bg);
                }
                i18n_draw_text_line(bx + 10, y + 1, 92, rows[i][0], accent, rbg, 1, curr_lang);
                i18n_draw_text_line(bx + 106, y + 1, bw - 114, rows[i][1], text_c, rbg, 1, curr_lang);
                y += 18;
            }

            njemu_ui_fill_rect(bx + 1, by + bh - 18, bw - 2, 17, hdr_bg);
            njemu_ui_fill_rect(bx + 1, by + bh - 19, bw - 2, 1, border_c);
            i18n_draw_text_line(bx + 56, by + bh - 15, bw - 80, "Press A / B / TIME to close", muted, hdr_bg, 1, curr_lang);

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
        if (common_power_check_idle(js_help.bitmask != 0, in_game)) {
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

/* ============================================================================
 * NJEMU Flat Multi-Tab In-Game Pause Menu (Unified State, 4 Core Tabs)
 * ========================================================================== */

typedef enum {
    PTAB_GAME = 0,
    PTAB_INPUT,
    PTAB_CFG,
    PTAB_DIP,
    PTAB_CHT,
    PTAB_MAX
} pause_tab_id_t;

typedef struct {
    pause_tab_id_t id;
    const char    *label;
} pause_tab_desc_t;

static const char * const turbo_spd_lbl[5] = {
    "24Hz (Fast)", "20Hz", "15Hz (2f)", "10Hz (3f)", "6Hz (5f)"
};
static const char * const power_ov_lbl[4] = {
    "Global", "Auto Eco", "Max Batt", "Perf 280M"
};
static const char * const speed_lbl[] = {
    "0.5x", "0.75x", "1.0x", "1.25x", "1.5x", "2.0x", "3.0x"
};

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
    case PTAB_GAME:  return 11;
    case PTAB_INPUT:
        if (emu_id == EMU_ID_GEN)  return 9; /* Preset + 6 Physical Keys (B/A/SEL/STA/GAME/TIME) + Speed + Clear */
        if (emu_id == EMU_ID_SNES) return 9; /* Preset + 6 Physical Keys (B/A/SEL/STA/GAME/TIME) + Speed + Clear */
        if (emu_id == EMU_ID_MVS)  return 7; /* Swap + 4 Physical Action Keys (B/A/SEL/STA) + Speed + Clear */
        if (emu_id == EMU_ID_CPS1 && cps1_fe_is_dial()) return 7;
        return 6;
    case PTAB_CFG:
        if (emu_id == EMU_ID_GEN)  return 6; /* H32 Scale, Pad Type, Region, Power, Battery HUD, Perf HUD */
        if (emu_id == EMU_ID_SNES) return 4; /* Scale, Power, Battery HUD, Perf HUD */
        if (emu_id == EMU_ID_MVS)  return 6;
        if (emu_id == EMU_ID_CPS1) return cps1_fe_is_qsound() ? 6 : 5;
        return 11;
    case PTAB_DIP:   return 5; /* DIP A, DIP B, DIP C, Reset Defaults, Apply & Reset */
    case PTAB_CHT: {
        int n = ACTIVE_FILE ? ACTIVE_FILE->cheat_count : 0;
        if (n > MAX_CHEAT_CODES) n = MAX_CHEAT_CODES;
        return n + 1; /* Disable All + each cheat */
    }
    default: return 0;
    }
}

static bool tab_item_enabled(pause_tab_id_t tab, int idx, bool has_save)
{
    if (tab == PTAB_GAME && (idx == 2 || idx == 9)) return has_save; /* Load State / Delete State */
    return true;
}

static void format_short_rtc(uint32_t packed, char *out, size_t len)
{
    if (packed == 0u) {
        snprintf(out, len, "Saved");
        return;
    }
    unsigned mon = (packed >> 22) & 0x0Fu;
    unsigned day = (packed >> 17) & 0x1Fu;
    unsigned hr  = (packed >> 12) & 0x1Fu;
    unsigned min = (packed >> 6)  & 0x3Fu;
    snprintf(out, len, "%02u-%02u %02u:%02u", mon, day, hr, min);
}

static void format_dip_bits(uint8_t val, int sel_bit, char *out, size_t len)
{
    /* Format: "FF [11111111]" or mark active bit with brackets */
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

int njemu_pause_menu(void_callback_t repaint)
{
    /* Capture live telemetry before dropping clock to P0 64 MHz */
    runtime_stats_t stats  = odroid_system_get_stats();
    uint16_t emu_mhz       = power_get_sysclk_mhz();
    uint8_t  emu_vos       = power_get_vos_level();
    uint8_t  emu_wfi       = common_cpumon_get_wfi_pct();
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

    /* Build active tab list dynamically (4 core tabs: GAME | INPUT | CFG | CHT, + conditional DIP) */
    pause_tab_desc_t tabs[PTAB_MAX];
    int tab_count = 0;
    tabs[tab_count++] = (pause_tab_desc_t){ PTAB_GAME,  "GAME"  };
    tabs[tab_count++] = (pause_tab_desc_t){ PTAB_INPUT, "INPUT" };
    tabs[tab_count++] = (pause_tab_desc_t){ PTAB_CFG,   "CFG"   };
    if (is_cps1 && !is_qsound) {
        tabs[tab_count++] = (pause_tab_desc_t){ PTAB_DIP, "DIP" };
    }
#if CHEAT_CODES == 1
    if (ACTIVE_FILE && ACTIVE_FILE->cheat_count > 0) {
        tabs[tab_count++] = (pause_tab_desc_t){ PTAB_CHT, "CHT" };
    }
#endif

    static int saved_tab_idx = 0;
    static int saved_cursor[PTAB_MAX] = { 0 };
    if (saved_tab_idx >= tab_count) saved_tab_idx = 0;
    int cur_tab = saved_tab_idx;
    int dip_bit_sel = 0;
    bool dip_dirty = false;
    bool cfg_dirty = false;
    char toast[40] = { 0 };
    uint32_t toast_until_ms = 0;
    int exit_action = 0; /* 0=resume, 1=exit no save, 2=save & sleep, 3=save & exit */
    uint8_t bg_redraws = 2; /* Bake darkened game BG into both LTDC double buffers once */

    njemu_input_t in;
    njemu_input_init(&in, true);
    bool dirty = true;
    uint32_t last_sec = uptime_get();
    rg_app_desc_t *app = odroid_system_get_app();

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

        pause_tab_id_t tid = tabs[cur_tab].id;
        if ((unsigned)tid >= PTAB_MAX) tid = PTAB_GAME;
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

            /* 1. Top Telemetry Bar (y = 0..17, aligned 1:1 with in-game Perf & Battery HUDs) */
            njemu_ui_fill_rect(0, 0, GW_LCD_WIDTH, GW_HUD_BAR_H, main_c);
            char tel[48];
            int fps_i = (stats.totalFPS > 0.5f) ? (int)(stats.totalFPS + 0.5f) : 60;
            snprintf(tel, sizeof(tel), "%s %uM V%u %df W:%u%%",
                     is_gen ? "GENESIS" : (is_snes ? "SNES" : (is_mvs ? "MVS" : (is_cps1 ? "CPS1" : "NES"))),
                     (unsigned)emu_mhz, (unsigned)emu_vos, fps_i, (unsigned)emu_wfi);
            i18n_draw_text_line(5, 3, 210, tel, sel_c, main_c, 1, curr_lang);
            odroid_overlay_draw_clock_battery(GW_LCD_WIDTH - 5, 0);

            /* 2. Tab Strip (y = 18..39) */
            njemu_ui_fill_rect(0, 18, GW_LCD_WIDTH, 22, bg_c);
            njemu_ui_fill_rect(0, 39, GW_LCD_WIDTH, 1, sel_c);
            int tab_w = (GW_LCD_WIDTH - 12) / tab_count;
            for (int t = 0; t < tab_count; t++) {
                int tx = 6 + t * tab_w;
                bool active = (t == cur_tab);
                char tlabel[14];
                if (tabs[t].id == PTAB_CHT && ACTIVE_FILE) {
                    uint8_t act = count_active_cheats_local(ACTIVE_FILE);
                    if (act > 0) snprintf(tlabel, sizeof(tlabel), "CHT(%u)", (unsigned)act);
                    else         snprintf(tlabel, sizeof(tlabel), "CHT");
                } else {
                    snprintf(tlabel, sizeof(tlabel), "%s", tabs[t].label);
                }
                uint16_t tbg = active ? sel_c : surface_c;
                uint16_t tfg = active ? bg_c  : text_c;
                njemu_ui_draw_pill(tx + 1, 20, tab_w - 2, 18, tbg, active ? sel_c : border_c, tfg, tlabel);
            }

            /* 3. Main Content Box (y = 44..216) */
            const int px = 8, py = 44, pw = 304, ph = 172;
            njemu_ui_fill_rect(px, py, pw, ph, surface_c);
            njemu_ui_draw_border(px, py, pw, ph, border_c);

            /* Game title + optional sub-status strip inside panel (y = 46..63) */
            int list_y = py + 20;
            int list_h = ph - 40;
            char sub[56];
            if (tid == PTAB_DIP) {
                snprintf(sub, sizeof(sub), "DIP Switches (L/R:bit  A:toggle)%s", dip_dirty ? " *" : "");
            } else {
                snprintf(sub, sizeof(sub), "%.34s", ACTIVE_FILE ? ACTIVE_FILE->name : "");
            }
            njemu_ui_fill_rect(px + 1, py + 1, pw - 2, 17, main_c);
            njemu_ui_fill_rect(px + 1, py + 18, pw - 2, 1, border_c);
            i18n_draw_text_line(px + 6, py + 3, pw - 12, sub, sel_c, main_c, 1, curr_lang);
            if (tid == PTAB_GAME && ACTIVE_FILE) {
                char st_tag[20];
                if (has_save) {
                    format_short_rtc(odroid_settings_rom_save_time_get(ACTIVE_FILE->id), st_tag, sizeof(st_tag));
                } else {
                    strcpy(st_tag, "No State");
                }
                njemu_ui_draw_text_r(px + pw - 6, py + 3, st_tag, has_save ? badge_s_c : dis_c, main_c, true);
            }

            /* Visible scrolling list */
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

                if (tid == PTAB_GAME) {
                    switch (i) {
                    case 0: strcpy(label, "Resume Game"); break;
                    case 1: strcpy(label, "Save & Continue"); strcpy(val, has_save ? "Update" : "New"); break;
                    case 2:
                        strcpy(label, "Load State");
                        if (has_save && ACTIVE_FILE) {
                            format_short_rtc(odroid_settings_rom_save_time_get(ACTIVE_FILE->id), val, sizeof(val));
                        } else {
                            strcpy(val, "Empty");
                        }
                        break;
                    case 3: strcpy(label, "Save & Sleep"); break;
                    case 4: strcpy(label, "Save & Exit"); break;
                    case 5:
                        strcpy(label, "Brightness");
                        bar_val = odroid_display_get_backlight();
                        bar_max = ODROID_BACKLIGHT_LEVEL_COUNT - 1;
                        snprintf(val, sizeof(val), "%d", bar_val + 1);
                        break;
                    case 6:
                        strcpy(label, "Volume");
                        bar_val = odroid_audio_volume_get();
                        bar_max = ODROID_AUDIO_VOLUME_MAX;
                        if (bar_val == 0) strcpy(val, "MUTE");
                        else snprintf(val, sizeof(val), "%d", bar_val);
                        break;
                    case 7: {
                        strcpy(label, "Speed");
                        int si = app->speedupEnabled - 1;
                        if (si < 0 || si > 6) si = 2;
                        snprintf(val, sizeof(val), "< %s >", speed_lbl[si]);
                        break;
                    }
                    case 8:  strcpy(label, "Reset Game"); break;
                    case 9:  strcpy(label, "Delete State"); strcpy(val, has_save ? "Erase" : "---"); break;
                    case 10: strcpy(label, "Exit (No Save)"); break;
                    }
                } else if (tid == PTAB_INPUT) {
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
                            strcpy(label, "Button Preset");
                            snprintf(val, sizeof(val), "< %s >", gen_preset_lbl[pr]);
                        } else if (i >= 1 && i <= 6) {
                            int bi = i - 1;
                            snprintf(label, sizeof(label), "Turbo %s [%s]", phys_names[bi], gen_role_tbl[pr][bi]);
                            strcpy(val, (tm & phys_bits[bi]) ? "< ON >" : "< Off >");
                        } else if (i == 7) {
                            strcpy(label, "Turbo Speed");
                            snprintf(val, sizeof(val), "< %s >", turbo_spd_lbl[sp]);
                        } else {
                            strcpy(label, "Disable All Turbo");
                            strcpy(val, tm ? "Clear" : "All Off");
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
                            strcpy(label, "Button Preset");
                            snprintf(val, sizeof(val), "< %s >", snes_preset_lbl[pr]);
                        } else if (i >= 1 && i <= 6) {
                            int bi = i - 1;
                            snprintf(label, sizeof(label), "Turbo %s [%s]", phys_names[bi], snes_role_tbl[pr][bi]);
                            strcpy(val, (tm & phys_bits[bi]) ? "< ON >" : "< Off >");
                        } else if (i == 7) {
                            strcpy(label, "Turbo Speed");
                            snprintf(val, sizeof(val), "< %s >", turbo_spd_lbl[sp]);
                        } else {
                            strcpy(label, "Disable All Turbo");
                            strcpy(val, tm ? "Clear" : "All Off");
                        }
                    } else if (is_mvs) {
                        bool sw = mvs_fe_get_swap_ab();
                        switch (i) {
                        case 0: strcpy(label, "Swap B / A");        strcpy(val, sw ? "< A:MVS-A B:B >" : "< B:MVS-A A:B >"); break;
                        case 1: snprintf(label, sizeof(label), "Turbo B [%s]", sw ? "MVS B" : "MVS A"); strcpy(val, (tm & TURBO_PHYS_B) ? "< ON >" : "< Off >"); break;
                        case 2: snprintf(label, sizeof(label), "Turbo A [%s]", sw ? "MVS A" : "MVS B"); strcpy(val, (tm & TURBO_PHYS_A) ? "< ON >" : "< Off >"); break;
                        case 3: strcpy(label, "Turbo SEL [MVS C]"); strcpy(val, (tm & TURBO_PHYS_SELECT) ? "< ON >" : "< Off >"); break;
                        case 4: strcpy(label, "Turbo STA [MVS D]"); strcpy(val, (tm & TURBO_PHYS_START)  ? "< ON >" : "< Off >"); break;
                        case 5: strcpy(label, "Turbo Speed");       snprintf(val, sizeof(val), "< %s >", turbo_spd_lbl[sp]); break;
                        case 6: strcpy(label, "Disable All Turbo"); strcpy(val, tm ? "Clear" : "All Off"); break;
                        }
                    } else {
                        switch (i) {
                        case 0:
                            strcpy(label, "Button Layout");
                            if (is_cps1) {
                                strcpy(val, cps1_fe_get_swap_ab() ? "< A:Btn1 B:Btn2 >" : "< B:Btn1 A:Btn2 >");
                            } else {
                                strcpy(val, nes_fe_get_swap_ab() ? "< A/B Swapped >" : "< B/A Normal >");
                            }
                            break;
                        case 1: strcpy(label, "Turbo B"); strcpy(val, (tm & TURBO_PHYS_B) ? "< ON >" : "< Off >"); break;
                        case 2: strcpy(label, "Turbo A"); strcpy(val, (tm & TURBO_PHYS_A) ? "< ON >" : "< Off >"); break;
                        case 3: strcpy(label, "Turbo Speed"); snprintf(val, sizeof(val), "< %s >", turbo_spd_lbl[sp]); break;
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
                                strcpy(label, "Rotary Dial");
                                snprintf(val, sizeof(val), "< %s >", cps1_fe_get_dial_mode() ? "Auto-Aim" : "GAME/TIME");
                            } else {
                                strcpy(label, "Disable All Turbo");
                                strcpy(val, tm ? "Clear" : "All Off");
                            }
                            break;
                        case 6:
                            strcpy(label, "Disable All Turbo");
                            strcpy(val, tm ? "Clear" : "All Off");
                            break;
                        }
                    }
                } else if (tid == PTAB_CFG) {
                    if (is_gen) {
                        static const char * const gen_reg_lbl[4] = { "Auto", "NTSC-US", "NTSC-JP", "PAL 50" };
                        switch (i) {
                        case 0:
                            strcpy(label, "H32 Scaling");
                            snprintf(val, sizeof(val), "< %s >", gen_fe_get_scale_mode() ? "1:1 Pixel" : "Full 320");
                            break;
                        case 1:
                            strcpy(label, "Controller Pad");
                            snprintf(val, sizeof(val), "< %s >", gen_fe_get_pad_type() ? "6-Button" : "3-Button");
                            break;
                        case 2:
                            strcpy(label, "Region");
                            snprintf(val, sizeof(val), "< %s >", gen_reg_lbl[gen_fe_get_region() & 3u]);
                            break;
                        case 3:
                            strcpy(label, "Power Mode");
                            snprintf(val, sizeof(val), "< %s >",
                                     power_ov_lbl[odroid_settings_rom_power_override_get(ACTIVE_FILE->id)]);
                            break;
                        case 4:
                            strcpy(label, "Battery HUD");
                            snprintf(val, sizeof(val), "< %s >", odroid_settings_battery_hud_get() ? "On" : "Off");
                            break;
                        case 5:
                            strcpy(label, "Perf HUD");
                            snprintf(val, sizeof(val), "< %s >", gen_fe_get_perf_hud() ? "On" : "Off");
                            break;
                        }
                    } else if (is_snes) {
                        static const char * const snes_sc_lbl[3] = { "4:3 Fit", "1:1 Pixel", "Full 320" };
                        switch (i) {
                        case 0:
                            strcpy(label, "Display Scaling");
                            snprintf(val, sizeof(val), "< %s >", snes_sc_lbl[snes_fe_get_scale_mode() % 3u]);
                            break;
                        case 1:
                            strcpy(label, "Power Mode");
                            snprintf(val, sizeof(val), "< %s >",
                                     power_ov_lbl[odroid_settings_rom_power_override_get(ACTIVE_FILE->id)]);
                            break;
                        case 2:
                            strcpy(label, "Battery HUD");
                            snprintf(val, sizeof(val), "< %s >", odroid_settings_battery_hud_get() ? "On" : "Off");
                            break;
                        case 3:
                            strcpy(label, "Perf HUD");
                            snprintf(val, sizeof(val), "< %s >", snes_fe_get_perf_hud() ? "On" : "Off");
                            break;
                        }
                    } else if (is_mvs) {
                        switch (i) {
                        case 0:
                            strcpy(label, "Display Mode");
                            snprintf(val, sizeof(val), "< %s >",
                                     mvs_fe_get_disp_mode() ? "320x224 Full" : "304x224 Crop");
                            break;
                        case 1:
                            strcpy(label, "Power Mode");
                            snprintf(val, sizeof(val), "< %s >",
                                     power_ov_lbl[odroid_settings_rom_power_override_get(ACTIVE_FILE->id)]);
                            break;
                        case 2:
                            strcpy(label, "Battery HUD");
                            snprintf(val, sizeof(val), "< %s >", odroid_settings_battery_hud_get() ? "On" : "Off");
                            break;
                        case 3:
                            strcpy(label, "Perf HUD");
                            snprintf(val, sizeof(val), "< %s >", mvs_fe_get_perf_hud() ? "On" : "Off");
                            break;
                        case 4:
                            strcpy(label, "UniBIOS In-Game Menu");
                            strcpy(val, "A+B+C+Sta");
                            break;
                        case 5:
                            strcpy(label, "MVS Hardware Test");
                            strcpy(val, "Cabinet");
                            break;
                        }
                    } else if (is_cps1) {
                        switch (i) {
                        case 0:
                            strcpy(label, "Display Mode");
                            if (cps1_fe_is_vertical()) {
                                snprintf(val, sizeof(val), "< %s >",
                                         (cps1_fe_get_disp_mode() == 2) ? "YOKO 90" : "TATE");
                            } else {
                                snprintf(val, sizeof(val), "< %s >",
                                         (cps1_fe_get_disp_mode() == 0) ? "Fit 6:5" : "Crop 1:1");
                            }
                            break;
                        case 1:
                            strcpy(label, "Power Mode");
                            snprintf(val, sizeof(val), "< %s >",
                                     power_ov_lbl[odroid_settings_rom_power_override_get(ACTIVE_FILE->id)]);
                            break;
                        case 2:
                            strcpy(label, "Mute Z80 Skip");
                            snprintf(val, sizeof(val), "< %s >", odroid_settings_cps1_z80_mute_skip_get() ? "On" : "Off");
                            break;
                        case 3:
                            strcpy(label, "Battery HUD");
                            snprintf(val, sizeof(val), "< %s >", odroid_settings_battery_hud_get() ? "On" : "Off");
                            break;
                        case 4:
                            strcpy(label, "Perf HUD");
                            snprintf(val, sizeof(val), "< %s >", cps1_fe_get_perf_hud() ? "On" : "Off");
                            break;
                        case 5:
                            strcpy(label, "Arcade Test / Service Menu");
                            strcpy(val, "EEPROM");
                            break;
                        }
                    } else {
                        static const char * const sc_lbl[4] = { "Off 1:1", "Fit", "Full 4:5", "5:6 Wide" };
                        static const char * const fl_lbl[3] = { "Off", "Sharp", "Soft" };
                        static const char * const oc_lbl[3] = { "Off", "2x-Post", "2x-VBlank" };
                        switch (i) {
                        case 0:
                            strcpy(label, "Palette");
                            snprintf(val, sizeof(val), "< %s >", nes_fe_get_palette_name(nes_fe_get_palette()));
                            break;
                        case 1:
                            strcpy(label, "Scaling");
                            snprintf(val, sizeof(val), "< %s >", sc_lbl[odroid_display_get_scaling_mode() & 3]);
                            break;
                        case 2: {
                            int fm = odroid_display_get_filter_mode();
                            if (fm < 0 || fm > 2) fm = 1;
                            strcpy(label, "Filtering");
                            snprintf(val, sizeof(val), "< %s >", fl_lbl[fm]);
                            break;
                        }
                        case 3: strcpy(label, "Crop V Overscan"); snprintf(val, sizeof(val), "< %s >", nes_fe_get_overscan_v() ? "Yes" : "No"); break;
                        case 4: strcpy(label, "Crop H Overscan"); snprintf(val, sizeof(val), "< %s >", nes_fe_get_overscan_h() ? "Yes" : "No"); break;
                        case 5: strcpy(label, "No Sprite Limit"); snprintf(val, sizeof(val), "< %s >", nes_fe_get_sprite_limit() ? "Yes" : "No"); break;
                        case 6: strcpy(label, "CPU Overclock");   snprintf(val, sizeof(val), "< %s >", oc_lbl[nes_fe_get_cpu_oc() % 3]); break;
                        case 7:
                            strcpy(label, "Audio Rate");
                            if (nes_fe_is_mapper85()) strcpy(val, "18kHz FM");
                            else snprintf(val, sizeof(val), "< %s >", odroid_settings_nes_audio_rate_get() ? "48kHz HQ" : "24kHz Eco");
                            break;
                        case 8:
                            strcpy(label, "Power Mode");
                            snprintf(val, sizeof(val), "< %s >",
                                     power_ov_lbl[odroid_settings_rom_power_override_get(ACTIVE_FILE->id)]);
                            break;
                        case 9:
                            strcpy(label, "Battery HUD");
                            snprintf(val, sizeof(val), "< %s >", odroid_settings_battery_hud_get() ? "On" : "Off");
                            break;
                        case 10: strcpy(label, "Perf HUD"); snprintf(val, sizeof(val), "< %s >", nes_fe_get_perf_hud() ? "On" : "Off"); break;
                        }
                    }
                } else if (tid == PTAB_DIP) {
                    uint8_t dips[3];
                    cps1_fe_get_dips(dips);
                    if (i < 3) {
                        snprintf(label, sizeof(label), "DIP %c", 'A' + i);
                        format_dip_bits(dips[i], is_sel ? dip_bit_sel : -1, val, sizeof(val));
                    } else if (i == 3) {
                        strcpy(label, "Reset DIPs to Default");
                    } else {
                        strcpy(label, "Apply DIPs & Reset Game");
                    }
                } else if (tid == PTAB_CHT) {
#if CHEAT_CODES == 1
                    int total_c = (ACTIVE_FILE->cheat_count < MAX_CHEAT_CODES) ? ACTIVE_FILE->cheat_count : MAX_CHEAT_CODES;
                    if (i == 0) {
                        strcpy(label, "Disable All Cheats");
                        snprintf(val, sizeof(val), "%u/%d", (unsigned)count_active_cheats_local(ACTIVE_FILE), total_c);
                    } else {
                        int ci = i - 1;
                        const char *desc = ACTIVE_FILE->cheat_descs[ci] ? ACTIVE_FILE->cheat_descs[ci] : ACTIVE_FILE->cheat_codes[ci];
                        snprintf(label, sizeof(label), "%.36s", desc ? desc : "Cheat");
                        bool on = odroid_settings_ActiveGameGenieCodes_is_enabled(ACTIVE_FILE->id, ci);
                        strcpy(val, on ? "[ON]" : "off");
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
                    bool is_on_val = (strcmp(val, "[ON]") == 0 || strcmp(val, "< ON >") == 0);
                    uint16_t vfg = !en ? dis_c : (is_on_val ? badge_s_c : (is_sel ? sel_fg_c : sel_c));
                    njemu_ui_draw_text_r(px + text_w - 6, ry + 3, val, vfg, rbg, true);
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
                    hint = "Active-low: 1=OFF 0=ON. Reset to apply";
                } else if (tid == PTAB_CHT) {
                    hint = "Cheats apply live immediately (A:Toggle)";
                } else {
                    hint = "Per-game settings auto-saved on exit";
                }
            }
            njemu_ui_fill_rect(px + 1, py + ph - 19, pw - 2, 1, border_c);
            njemu_ui_fill_rect(px + 1, py + ph - 18, pw - 2, 17, toast[0] ? sel_c : alt_c);
            i18n_draw_text_line(px + 6, py + ph - 15, pw - 12, hint,
                                toast[0] ? bg_c : dis_c, toast[0] ? sel_c : alt_c, 1, curr_lang);

            /* 4. Footer Bar (y = 220..239) */
            njemu_ui_fill_rect(0, 220, GW_LCD_WIDTH, 20, main_c);
            njemu_ui_fill_rect(0, 220, GW_LCD_WIDTH, 1, border_c);
            i18n_draw_text_line(6, 224, GW_LCD_WIDTH - 12,
                                "SEL/STA:Tab  A:OK  L/R:Adj  T:Help  B:Play",
                                text_c, main_c, 1, curr_lang);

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
        if (k == GW_BTN_B || k == GW_BTN_PAUSE) {
            exit_action = 0;
            break;
        }
        if (k == GW_BTN_TIME) {
            njemu_show_help_overlay(true, emu_id, repaint);
            njemu_input_init(&in, true);
            bg_redraws = 2;
            dirty = true;
            continue;
        }
        if (k == GW_BTN_SELECT) {
            cur_tab = (cur_tab + tab_count - 1) % tab_count;
            saved_tab_idx = cur_tab;
            dirty = true;
            continue;
        }
        if (k == GW_BTN_START) {
            cur_tab = (cur_tab + 1) % tab_count;
            saved_tab_idx = cur_tab;
            dirty = true;
            continue;
        }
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

        /* Handle tab-specific action */
        if (tid == PTAB_GAME) {
            if (sel == 0 && enter) {
                exit_action = 0;
                break;
            } else if (sel == 1 && enter) {
                /* Save & Continue: save unified State, commit config once, show Saved icon & resume */
                power_set_tier(POWER_TIER_P4_280M);
                odroid_system_emu_save_state(0);
                cfg_dirty = false;
                common_set_ingame_overlay(INGAME_OVERLAY_SAVE);
                exit_action = 0;
                break;
            } else if (sel == 2 && enter && has_save) {
                power_set_tier(POWER_TIER_P4_280M);
                odroid_system_emu_load_state(0);
                common_set_ingame_overlay(INGAME_OVERLAY_LOAD);
                exit_action = 0;
                break;
            } else if (sel == 3 && enter) {
                exit_action = 2; /* Save & Sleep */
                break;
            } else if (sel == 4 && enter) {
                exit_action = 3; /* Save & Exit */
                break;
            } else if (sel == 5 && (dir || enter)) {
                int lv = odroid_display_get_backlight() + (dir ? dir : 1);
                if (lv < 0) lv = 0;
                if (lv >= ODROID_BACKLIGHT_LEVEL_COUNT) lv = ODROID_BACKLIGHT_LEVEL_COUNT - 1;
                odroid_display_set_backlight((int8_t)lv);
                cfg_dirty = true;
            } else if (sel == 6 && (dir || enter)) {
                int lv = odroid_audio_volume_get() + (dir ? dir : 1);
                if (lv < ODROID_AUDIO_VOLUME_MIN) lv = ODROID_AUDIO_VOLUME_MIN;
                if (lv > ODROID_AUDIO_VOLUME_MAX) lv = ODROID_AUDIO_VOLUME_MAX;
                odroid_audio_volume_set((int8_t)lv);
                cfg_dirty = true;
            } else if (sel == 7 && (dir || enter)) {
                int s = (int)app->speedupEnabled + (dir ? dir : 1);
                if (s <= SPEEDUP_MIN) s = SPEEDUP_MAX - 1;
                if (s >= SPEEDUP_MAX) s = SPEEDUP_MIN + 1;
                app->speedupEnabled = (emu_speedup_t)s;
            } else if (sel == 8 && enter) {
                if (odroid_overlay_confirm("Reset game?", false, repaint) == 1) {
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
            } else if (sel == 9 && enter && has_save) {
                if (odroid_overlay_confirm("Delete saved state?", false, repaint) == 1) {
                    store_erase(ACTIVE_FILE->save_address, ACTIVE_FILE->save_size);
                    odroid_settings_rom_save_time_set(ACTIVE_FILE->id, 0u);
                    odroid_settings_commit();
                    cfg_dirty = false;
                    has_save = false;
                    snprintf(toast, sizeof(toast), "Saved state erased.");
                    toast_until_ms = get_elapsed_time() + 1400u;
                }
                bg_redraws = 2;
                njemu_input_init(&in, true);
            } else if (sel == 10 && enter) {
                if (odroid_overlay_confirm("Exit without saving?", false, repaint) == 1) {
                    exit_action = 1;
                    break;
                }
                bg_redraws = 2;
                njemu_input_init(&in, true);
            }
        } else if (tid == PTAB_INPUT) {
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
                    snprintf(toast, sizeof(toast), "All physical Turbo cleared.");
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
                    snprintf(toast, sizeof(toast), "All physical Turbo cleared.");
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
                    snprintf(toast, sizeof(toast), "All physical Turbo cleared.");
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
                snprintf(toast, sizeof(toast), "All physical Turbo cleared.");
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
                } else if (sel == 5 && enter && is_qsound) {
                    cps1_fe_trigger_service_menu();
                    exit_action = 0;
                    break;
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
                snprintf(toast, sizeof(toast), "DIPs restored to default.");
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
                snprintf(toast, sizeof(toast), "All cheats disabled.");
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
        if (odroid_overlay_confirm("DIP changed. Reset game now?", true, repaint) == 1) {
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
