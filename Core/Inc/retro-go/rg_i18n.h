#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "rg_i18n_lang.h"
#include "odroid_settings.h"

#define ODROID_DIALOG_CHOICE_SEPARATOR {0x0F0F0F0E, "-", "-", -1, NULL}

/* Registered UI languages (index persisted in CONFIGFLASH) */
#define LANG_EN_US 0
#define LANG_ZH_CN 1
#define LANG_COUNT 2

extern lang_t *curr_lang;
extern const lang_t *gui_lang[LANG_COUNT];
extern const int gui_lang_count;

/* Translation lookup: returns the active language's UTF-8 string (English fallback) */
const char *i18n_tr(txt_id_t id);
#define TR(id) i18n_tr(id)

void i18n_set_language(int idx);
int  i18n_get_language(void);

int i18n_get_text_height(void);
int i18n_get_text_width(const char *text, const lang_t *lang);
int i18n_get_text_lines(const char *text, const int fix_width, const lang_t *lang);
int i18n_draw_text_line(uint16_t x_pos, uint16_t y_pos, uint16_t width, const char *text, uint16_t color, uint16_t color_bg, char transparent, const lang_t *lang);
int i18n_draw_text(uint16_t x_pos, uint16_t y_pos, uint16_t width, uint16_t max_height, const char *text, uint16_t color, uint16_t color_bg, char transparent, const lang_t *lang);

void odroid_overlay_clock(int x_pos, int y_pos);
