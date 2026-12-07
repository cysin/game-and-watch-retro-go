#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "rg_i18n_lang.h"
#include "odroid_settings.h"

#define ODROID_DIALOG_CHOICE_SEPARATOR {0x0F0F0F0E, "-", "-", -1, NULL}

#define FONT_COUNT 2

extern uint8_t curr_font;
extern const char *gui_fonts[FONT_COUNT];
extern const int gui_font_count;

extern lang_t *curr_lang;
extern const lang_t *gui_lang[1];
extern const int gui_lang_count;

int i18n_get_text_height(void);
int i18n_get_text_width(const char *text, const lang_t *lang);
int i18n_get_text_lines(const char *text, const int fix_width, const lang_t *lang);
int i18n_draw_text_line(uint16_t x_pos, uint16_t y_pos, uint16_t width, const char *text, uint16_t color, uint16_t color_bg, char transparent, const lang_t *lang);
int i18n_draw_text(uint16_t x_pos, uint16_t y_pos, uint16_t width, uint16_t max_height, const char *text, uint16_t color, uint16_t color_bg, char transparent, const lang_t *lang);

void odroid_overlay_clock(int x_pos, int y_pos);
