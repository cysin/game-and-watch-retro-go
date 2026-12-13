#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "odroid_input.h"
#include "odroid_overlay.h"
#include "emu_interface.h"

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

/* Direct-to-LTDC NJEMU graphics primitives (0 DTCM scratch buffers) */
void njemu_ui_fill_rect(int x, int y, int w, int h, uint16_t color);
void njemu_ui_draw_border(int x, int y, int w, int h, uint16_t color);
void njemu_ui_darken_rect(int x, int y, int w, int h);
void njemu_ui_draw_bar(int x, int y, int w, int h, int val, int max_val,
                       uint16_t fill_c, uint16_t track_c, uint16_t border_c);
void njemu_ui_draw_scrollbar(int x, int y, int h, int total, int visible, int top);
void njemu_ui_draw_text_r(int x_right, int y, const char *text, uint16_t fg, uint16_t bg, bool transparent);
void njemu_ui_draw_pill(int x, int y, int w, int h, uint16_t bg, uint16_t border, uint16_t fg, const char *text);

/* Contextual NJEMU Help Overlay (TIME button in Browser or Pause Menu) */
void njemu_show_help_overlay(bool in_game, emu_id_t emu_id, void_callback_t repaint);

/* NJEMU Flat Multi-Tab In-Game Pause Menu */
int  njemu_pause_menu(void_callback_t repaint);
