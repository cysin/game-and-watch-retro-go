#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "odroid_input.h"
#include "odroid_overlay.h"
#include "emu_interface.h"
#include "rg_emulators.h"

/* Accelerating NJEMU-style UI key-repeat controller */
typedef struct {
    int8_t   held_key;
    uint32_t press_ms;
    uint32_t last_fire_ms;
    bool     wait_release;
} njemu_input_t;

void njemu_input_init(njemu_input_t *in, bool wait_release);
/* Returns pressed/repeated GW_BTN_* index, or -1 if none this tick. */
int  njemu_input_poll(njemu_input_t *in, odroid_gamepad_state_t *js_out);

/* Procedural 1-bit 16x12 hardware & OS pixel-art icons (IntFlash only) */
typedef enum {
    UI_ICON_NES = 0,
    UI_ICON_CPS1,
    UI_ICON_MVS,
    UI_ICON_SNES,
    UI_ICON_GEN,
    UI_ICON_FAV,
    UI_ICON_DECK,
    UI_ICON_WATCH,
    UI_ICON_COUNT
} ui_icon_id_t;

/* Metadata extracted by display-layer ROM title cleaner */
typedef struct {
    bool is_invincible;
    bool is_modified;
    const char *region; /* "US", "EU", "JP", "W", or NULL */
} rom_title_meta_t;

/* Quick Deck return action for browser loop */
typedef enum {
    DECK_ACTION_CLOSE = 0,
    DECK_ACTION_LAUNCH_ROM,
    DECK_ACTION_SYSTEM_MENU,
    DECK_ACTION_REBOOT_STOCK,
    DECK_ACTION_SLEEP,
} deck_action_t;

/* Direct-to-LTDC ChronoDeck / NJEMU graphics primitives (0 DTCM scratch buffers) */
void njemu_ui_fill_rect(int x, int y, int w, int h, uint16_t color);
void njemu_ui_draw_border(int x, int y, int w, int h, uint16_t color);
void njemu_ui_darken_rect(int x, int y, int w, int h);
void njemu_ui_draw_card(int x, int y, int w, int h, uint16_t bg, uint16_t border, bool shadow);
void njemu_ui_draw_chamfer_pill(int x, int y, int w, int h, uint16_t bg, uint16_t border, uint16_t fg, const char *text);
void njemu_ui_draw_bar(int x, int y, int w, int h, int val, int max_val,
                       uint16_t fill_c, uint16_t track_c, uint16_t border_c);
void njemu_ui_draw_scrollbar(int x, int y, int h, int total, int visible, int top);
void njemu_ui_draw_text_r(int x_right, int y, const char *text, uint16_t fg, uint16_t bg, bool transparent);
void njemu_ui_draw_pill(int x, int y, int w, int h, uint16_t bg, uint16_t border, uint16_t fg, const char *text);
void njemu_ui_draw_icon16x12(int x, int y, ui_icon_id_t icon, uint16_t color);
void njemu_ui_draw_7seg_digit(int x, int y, int w, int h, int digit, uint16_t on_c, uint16_t off_c);

/* Unified CHRONO Horology Directional Triangles & Hardware Micro-Keycaps (0 bytes ExtFlash) */
typedef enum {
    UI_KEY_UP = 0,
    UI_KEY_DOWN,
    UI_KEY_UD,
    UI_KEY_LR,
    UI_KEY_LEFT,
    UI_KEY_RIGHT,
} ui_dir_key_t;

void njemu_ui_draw_tri_up(int cx, int y_top, int h, uint16_t color);
void njemu_ui_draw_tri_down(int cx, int y_top, int h, uint16_t color);
void njemu_ui_draw_tri_left(int x_tip, int cy, int w, uint16_t color);
void njemu_ui_draw_tri_right(int x_tip, int cy, int w, uint16_t color);
int  njemu_ui_draw_dir_keycap(int x, int y, ui_dir_key_t dir,
                              uint16_t bg, uint16_t border, uint16_t fg);
int  njemu_ui_measure_footer_dir_hint(ui_dir_key_t dir, const char *label);
int  njemu_ui_measure_footer_key_hint(const char *key, const char *label);
int  njemu_ui_draw_footer_dir_hint(int x, int y, ui_dir_key_t dir,
                                   const char *label, bool accent, uint16_t bar_bg);
int  njemu_ui_draw_footer_key_hint(int x, int y, const char *key,
                                   const char *label, bool accent, uint16_t bar_bg);
void njemu_ui_draw_val_r(int x_right, int y, const char *val,
                         uint16_t fg, uint16_t arr_c, uint16_t bg);

/* Platform identity helpers (signature accents, icons, full display labels) */
uint16_t     njemu_emu_accent_color(emu_id_t emu_id);
ui_icon_id_t njemu_emu_icon_id(emu_id_t emu_id);
const char  *njemu_emu_full_name(emu_id_t emu_id);
const char  *njemu_emu_short_tag(emu_id_t emu_id);

/* Display-layer ROM title cleaner (does not mutate ROM filenames or IDs) */
void njemu_clean_rom_title(const char *raw, char *out, size_t out_sz, rom_title_meta_t *meta);

/* Visual Zelda Game & Watch Controller Keymap Overlay (TIME button in-game / Hub / Library) */
void njemu_draw_help_overlay_frame(bool in_game, emu_id_t emu_id);
void njemu_show_help_overlay(bool in_game, emu_id_t emu_id, void_callback_t repaint);
void njemu_show_help_overlay_for_file(const retro_emulator_file_t *file, void_callback_t repaint);

/* CHRONO Watch Mode (64 MHz Low-Power Precision Clock Standby) */
void njemu_draw_watch_mode_frame(void);
void njemu_show_watch_mode(void);

/* CHRONO Two-Column In-Game Action Deck & Pause Menu */
void njemu_draw_action_deck_frame(emu_id_t emu_id, int col, int row, bool has_save,
                                  uint16_t emu_mhz, uint8_t emu_vos, int fps_i,
                                  uint8_t emu_wfi, const char *toast);
int  njemu_pause_menu(void_callback_t repaint);
