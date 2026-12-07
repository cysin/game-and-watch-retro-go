#include <odroid_system.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <assert.h>

#include "gui.h"
#include "gw_lcd.h"
#include "bitmaps.h"
#include "gw_linker.h"
#include "main.h"
#include "rg_i18n.h"
#include "rg_ui_njemu.h"
#include "emu_interface.h"
#include "odroid_settings.h"
#include "cps1_xip_format.h"

#if !defined(GNW_TARGET_ZELDA)
#define GNW_TARGET_ZELDA 0
#endif

/* NJEMU 3-Zone 320x240 Browser Geometry */
#define BROWSER_HDR_H      24
#define BROWSER_FTR_H      20
#define BROWSER_LIST_Y     (BROWSER_HDR_H)
#define BROWSER_LIST_H     (ODROID_SCREEN_HEIGHT - BROWSER_HDR_H - BROWSER_FTR_H) /* 196 px */
#define BROWSER_ROW_H      17
#define BROWSER_ROWS_VIS   11 /* 11 * 17 = 187 px inside 196 px middle zone */

#if GNW_TARGET_ZELDA != 0
#define _2CC(C) (((C >> 0) & 0xF800) | ((C >> 13) & 0x7E0) | ((C >> 3) & 0x1F))
#else
#define _2CC(C) (((C >> 8) & 0xF800) | ((C >> 5) & 0x7E0) | ((C >> 3) & 0x1F))
#endif
#define _2C_(C) (((C >> 8) & 0xF800) | ((C >> 5) & 0x7E0) | ((C >> 3) & 0x1F))

const colors_t gui_colors[] = {
    {_2C_(0x000000), _2CC(0x600000), _2C_(0xD08828), _2C_(0x584010)},
    {_2C_(0x000000), _2CC(0x900000), _2C_(0xD08828), _2C_(0x584010)},
    {_2C_(0x000000), _2CC(0x300000), _2C_(0xD08828), _2C_(0x584010)},
    {_2C_(0x000000), _2CC(0x600000), _2C_(0xFFD700), _2C_(0x604008)},
    {_2C_(0x000000), _2CC(0x900000), _2C_(0xFFD700), _2C_(0x604008)},
    {_2C_(0x000000), _2CC(0x300000), _2C_(0xFFD700), _2C_(0x604008)},
    {_2CC(0x100000), _2CC(0x600000), _2C_(0xD08828), _2C_(0x584010)},
    {_2CC(0x100000), _2CC(0x900000), _2C_(0xD08828), _2C_(0x584010)},
    {_2CC(0x100000), _2CC(0x600000), _2C_(0xFFD700), _2C_(0x604008)},
    {_2CC(0x100000), _2CC(0x900000), _2C_(0xFFD700), _2C_(0x604008)},
    {_2C_(0x000000), _2CC(0x006000), _2C_(0xD08828), _2C_(0x584010)},
    {_2C_(0x000000), _2CC(0x006000), _2C_(0xFFD700), _2C_(0x604008)},
    {_2C_(0x32435F), _2C_(0x865F48), _2C_(0xE1DCD9), _2C_(0x8F8681)},
    {_2C_(0x2F1812), _2C_(0x40686A), _2C_(0xB78338), _2C_(0x915C4C)},
    {_2C_(0x002C2F), _2C_(0x023459), _2C_(0xB2A59F), _2C_(0x1E646E)},
    {_2C_(0x5D353E), _2C_(0x804838), _2C_(0xB2D6CE), _2C_(0x024B40)},
    {_2C_(0x171516), _2C_(0x2B3C1A), _2C_(0xFFE083), _2C_(0xE99A24)},
    {_2C_(0x3C1832), _2C_(0x92617E), _2C_(0xCC5B3B), _2C_(0x982827)},
    {_2C_(0x2E1E11), _2C_(0x655C57), _2C_(0xFEF0BF), _2C_(0xF3B749)},
    {_2C_(0x2C413C), _2C_(0x61271C), _2C_(0xE5D1AC), _2C_(0xEF6E2C)},
    {_2C_(0x252839), _2C_(0x9AB878), _2C_(0xF2DE99), _2C_(0xE98D24)},
    {_2C_(0x702020), _2C_(0x867182), _2C_(0xF2D3C1), _2C_(0xD36D3D)},
    {_2C_(0x32435F), _2C_(0x80341F), _2C_(0xE8C7B6), _2C_(0xEB9772)},
    {_2C_(0x704020), _2CC(0x801008), _2C_(0xACB320), _2C_(0x786C10)},
    {_2C_(0x525E76), _2C_(0x85683D), _2C_(0xDFE4DE), _2C_(0x126F80)},
    {_2C_(0x603010), _2C_(0x6D8DB6), _2C_(0xFFCC71), _2C_(0x9EA2AB)},
};

colors_t *curr_colors = (colors_t *)(&gui_colors[0]);
int gui_colors_count = (int)(sizeof(gui_colors) / sizeof(gui_colors[0]));

retro_gui_t gui;

void gui_event(gui_event_t event, tab_t *tab)
{
    if (tab && tab->event_handler)
        (*tab->event_handler)(event, tab);
}

tab_t *gui_add_tab(const char *name, const void *logo, const void *header, void *arg, void *event_handler)
{
    tab_t *tab = rg_calloc(1, sizeof(tab_t));
    snprintf(tab->name, sizeof(tab->name), "%s", name);
    snprintf(tab->status, sizeof(tab->status), "Ready");

    tab->event_handler = event_handler;
    tab->img_header    = header;
    tab->img_logo      = logo;
    tab->initialized   = false;
    tab->is_empty      = false;
    tab->arg           = arg;

    gui.tabs[gui.tabcount++] = tab;
    return tab;
}

void gui_init_tab(tab_t *tab)
{
    if (!tab || tab->initialized) return;
    tab->initialized = true;

    tab_t *selected_tab = gui_get_tab(odroid_settings_MainMenuSelectedTab_get());
    if (selected_tab && tab == selected_tab) {
        tab->listbox.cursor = odroid_settings_MainMenuCursor_get();
    }

    gui_event(TAB_INIT, tab);

    if (tab->listbox.length <= 0) {
        tab->listbox.cursor = 0;
    } else {
        if (tab->listbox.cursor >= tab->listbox.length) tab->listbox.cursor = tab->listbox.length - 1;
        if (tab->listbox.cursor < 0) tab->listbox.cursor = 0;
    }
}

tab_t *gui_get_tab(int index)
{
    return (index >= 0 && index < gui.tabcount) ? gui.tabs[index] : NULL;
}

tab_t *gui_get_current_tab(void)
{
    return gui_get_tab(gui.selected);
}

tab_t *gui_set_current_tab(int index)
{
    if (gui.tabcount <= 0) return NULL;
    index %= gui.tabcount;
    if (index < 0) index += gui.tabcount;
    gui.selected = index;
    return gui_get_tab(gui.selected);
}

void gui_save_current_tab(void)
{
    tab_t *tab = gui_get_current_tab();
    if (!tab) return;
    odroid_settings_MainMenuCursor_set((uint16_t)tab->listbox.cursor);
    odroid_settings_MainMenuSelectedTab_set((uint16_t)gui.selected);
    odroid_settings_commit();
}

listbox_item_t *gui_get_selected_item(tab_t *tab)
{
    if (!tab) return NULL;
    listbox_t *list = &tab->listbox;
    if (list->cursor >= 0 && list->cursor < list->length)
        return &list->items[list->cursor];
    return NULL;
}

static int list_comparator(const void *p, const void *q)
{
    return strcasecmp(((const listbox_item_t *)p)->text, ((const listbox_item_t *)q)->text);
}

void gui_sort_list(tab_t *tab, int sort_mode)
{
    (void)sort_mode;
    if (!tab || tab->listbox.length <= 1) return;
    qsort((void *)tab->listbox.items, (size_t)tab->listbox.length, sizeof(listbox_item_t), list_comparator);
}

void gui_resize_list(tab_t *tab, int new_size)
{
    if (!tab) return;
    int cur_size = tab->listbox.length;
    if (new_size == cur_size) return;

    if (new_size <= 0) {
        rg_free(tab->listbox.items);
        tab->listbox.items  = NULL;
        tab->listbox.length = 0;
        tab->listbox.cursor = 0;
        return;
    }

    tab->listbox.items = rg_realloc(tab->listbox.items, (size_t)new_size * sizeof(listbox_item_t));
    if (new_size > cur_size) {
        memset(&tab->listbox.items[cur_size], 0, (size_t)(new_size - cur_size) * sizeof(listbox_item_t));
    }

    tab->listbox.length = new_size;
    if (tab->listbox.cursor >= new_size) tab->listbox.cursor = new_size - 1;
    if (tab->listbox.cursor < 0)         tab->listbox.cursor = 0;
}

void gui_scroll_list(tab_t *tab, scroll_mode_t mode)
{
    if (!tab) return;
    listbox_t *list = &tab->listbox;
    if (list->length <= 0) return;

    int cur = list->cursor;
    int old = cur;

    switch (mode) {
    case LINE_UP:
        cur = (cur > 0) ? (cur - 1) : (list->length - 1);
        break;
    case LINE_DOWN:
        cur = (cur < list->length - 1) ? (cur + 1) : 0;
        break;
    case PAGE_UP:
        cur -= BROWSER_ROWS_VIS;
        if (cur < 0) cur = 0;
        break;
    case PAGE_DOWN:
        cur += BROWSER_ROWS_VIS;
        if (cur >= list->length) cur = list->length - 1;
        break;
    case FIRST_ROW:
        cur = 0;
        break;
    case LAST_ROW:
        cur = list->length - 1;
        break;
    }

    list->cursor = cur;
    if (cur != old) {
        gui_event(TAB_SCROLL, tab);
    }
}

/* Format concise XIP hardware & state badges for a ROM row: "* [S] [C] [V] [Q]" */
static void build_rom_badges(const retro_emulator_file_t *file, char *out, size_t len)
{
    out[0] = '\0';
    if (!file) return;
    size_t p = 0;

    if (odroid_settings_rom_is_favorite(file->id)) {
        p += (size_t)snprintf(out + p, len - p, "*");
    }
    if (emu_file_has_save(file)) {
        p += (size_t)snprintf(out + p, len - p, "%s[S]", p ? " " : "");
    }
#if CHEAT_CODES == 1
    if (file->cheat_count > 0) {
        p += (size_t)snprintf(out + p, len - p, "%s[C]", p ? " " : "");
    }
#endif
    /* Direct XIP CPS1 header flag inspection (<1 us, 0 RAM cost) */
    if (file->address && file->size >= sizeof(cps1_xip_header_t)) {
        const cps1_xip_header_t *hdr = (const cps1_xip_header_t *)file->address;
        if (hdr->magic == CPS1X_MAGIC) {
            if (hdr->flags & CPS1X_FLAG_VERTICAL) {
                p += (size_t)snprintf(out + p, len - p, "%s[V]", p ? " " : "");
            }
            if (hdr->flags & CPS1X_FLAG_QSOUND) {
                (void)snprintf(out + p, len - p, "%s[Q]", p ? " " : "");
            }
        }
    }
}

/* Zone 1: Top 24px Header — interactive system pills [FC n] [CPS1 n] [* n] + Clock + Battery */
void gui_draw_status(tab_t *tab)
{
    (void)tab;
    uint16_t main_c = curr_colors->main_c;
    uint16_t bg_c   = curr_colors->bg_c;
    uint16_t sel_c  = curr_colors->sel_c;
    uint16_t dis_c  = curr_colors->dis_c;

    njemu_ui_fill_rect(0, 0, ODROID_SCREEN_WIDTH, BROWSER_HDR_H, main_c);
    njemu_ui_fill_rect(0, BROWSER_HDR_H - 1, ODROID_SCREEN_WIDTH, 1, sel_c);

    int tx = 4;
    for (int i = 0; i < gui.tabcount; i++) {
        tab_t *t = gui.tabs[i];
        if (!t) continue;
        bool active = (i == gui.selected);

        int count = t->initialized ? (t->is_empty ? 0 : t->listbox.length) : 0;
        if (!t->initialized && t->arg) {
            count = ((retro_emulator_t *)t->arg)->roms.count;
        }
        char pill[24];
        snprintf(pill, sizeof(pill), "%.8s %u", t->name, (unsigned)(count & 0xFFFF));
        int pw = i18n_get_text_width(pill, curr_lang) + 12;
        if (pw < 38) pw = 38;
        if (tx + pw > 236) break;

        uint16_t pbg = active ? sel_c : get_darken_pixel_d(main_c, bg_c, 45);
        uint16_t pfg = active ? bg_c  : sel_c;
        uint16_t pbd = active ? sel_c : dis_c;
        njemu_ui_draw_pill(tx, 3, pw, 18, pbg, pbd, pfg, pill);
        tx += pw + 4;
    }

    odroid_overlay_clock(248, 7);
    uint16_t percentage = odroid_input_read_battery().percentage;
    if ((percentage > 20) || ((get_elapsed_time() % 1000) < 800)) {
        odroid_overlay_draw_battery(ODROID_SCREEN_WIDTH - 24, 7);
    }
}

/* Zone 3: Bottom 20px Footer Hint Bar + cursor counter */
void gui_draw_header(tab_t *tab)
{
    uint16_t main_c = curr_colors->main_c;
    uint16_t sel_c  = curr_colors->sel_c;
    int fy = ODROID_SCREEN_HEIGHT - BROWSER_FTR_H;

    njemu_ui_fill_rect(0, fy, ODROID_SCREEN_WIDTH, BROWSER_FTR_H, main_c);
    njemu_ui_fill_rect(0, fy, ODROID_SCREEN_WIDTH, 1, sel_c);

    i18n_draw_text_line(6, fy + 4, 254, "A:Play  B:Opt  SEL/STA:Pg  G:Sys  T:Help",
                        sel_c, main_c, 1, curr_lang);

    if (tab && !tab->is_empty && tab->listbox.length > 0) {
        char pos[24];
        snprintf(pos, sizeof(pos), "%d/%d", tab->listbox.cursor + 1, tab->listbox.length);
        njemu_ui_draw_text_r(ODROID_SCREEN_WIDTH - 6, fy + 4, pos, sel_c, main_c, true);
    }
}

/* Zone 2: Middle 196px NJEMU 11-Row ROM List + Proportional Scrollbar */
void gui_draw_list(tab_t *tab)
{
    uint16_t bg_c   = curr_colors->bg_c;
    uint16_t main_c = curr_colors->main_c;
    uint16_t sel_c  = curr_colors->sel_c;
    uint16_t dis_c  = curr_colors->dis_c;
    uint16_t alt_bg = get_darken_pixel_d(main_c, bg_c, 14);
    /* High-contrast readable text for unselected rows */
    uint16_t txt_c  = get_shined_pixel(main_c, 55);

    njemu_ui_fill_rect(0, BROWSER_LIST_Y, ODROID_SCREEN_WIDTH, BROWSER_LIST_H, bg_c);

    if (!tab || tab->is_empty || tab->listbox.length <= 0) {
        const char *msg = (tab && strcmp(tab->name, "*") == 0)
            ? "No favorites yet. Press B on any game to add (*)."
            : "No ROMs found in this system.";
        int tw = i18n_get_text_width(msg, curr_lang);
        int tx = (ODROID_SCREEN_WIDTH - tw) / 2;
        if (tx < 8) tx = 8;
        i18n_draw_text_line((uint16_t)tx, BROWSER_LIST_Y + 86,
                            (uint16_t)(ODROID_SCREEN_WIDTH - 16), msg, dis_c, bg_c, 1, curr_lang);
        return;
    }

    listbox_t *list = &tab->listbox;
    int total = list->length;
    int cur   = list->cursor;
    if (cur < 0) cur = 0;
    if (cur >= total) cur = total - 1;

    int top = 0;
    if (total > BROWSER_ROWS_VIS) {
        top = cur - (BROWSER_ROWS_VIS / 2);
        if (top < 0) top = 0;
        if (top > total - BROWSER_ROWS_VIS) top = total - BROWSER_ROWS_VIS;
    }

    int show_n = (total - top < BROWSER_ROWS_VIS) ? (total - top) : BROWSER_ROWS_VIS;
    int row_w  = (total > BROWSER_ROWS_VIS) ? (ODROID_SCREEN_WIDTH - 10) : (ODROID_SCREEN_WIDTH - 4);

    for (int r = 0; r < show_n; r++) {
        int idx = top + r;
        int ry  = BROWSER_LIST_Y + 4 + r * BROWSER_ROW_H;
        bool is_sel = (idx == cur);
        uint16_t rbg = is_sel ? sel_c : ((r & 1) ? alt_bg : bg_c);
        uint16_t rfg = is_sel ? bg_c  : txt_c;
        uint16_t bfg = is_sel ? bg_c  : sel_c;

        njemu_ui_fill_rect(2, ry, row_w, BROWSER_ROW_H - 1, rbg);

        const retro_emulator_file_t *file = (const retro_emulator_file_t *)list->items[idx].arg;
        char badges[28];
        build_rom_badges(file, badges, sizeof(badges));
        int bw = badges[0] ? (i18n_get_text_width(badges, curr_lang) + 8) : 0;

        if (is_sel) {
            i18n_draw_text_line(6, ry + 2, 10, ">", bg_c, sel_c, 1, curr_lang);
        }

        int name_x = 16;
        int name_w = row_w - name_x - bw - 4;
        if (name_w < 32) name_w = 32;
        i18n_draw_text_line((uint16_t)name_x, (uint16_t)(ry + 2), (uint16_t)name_w,
                            list->items[idx].text, rfg, rbg, 1, curr_lang);

        if (badges[0]) {
            njemu_ui_draw_text_r(row_w - 2, ry + 2, badges, bfg, rbg, true);
        }
    }

    if (total > BROWSER_ROWS_VIS) {
        njemu_ui_draw_scrollbar(ODROID_SCREEN_WIDTH - 6, BROWSER_LIST_Y + 4,
                                BROWSER_ROWS_VIS * BROWSER_ROW_H - 1,
                                total, BROWSER_ROWS_VIS, top);
    }
}

void gui_redraw_callback(void)
{
    tab_t *tab = gui_get_current_tab();
    gui_draw_status(tab);
    gui_draw_list(tab);
    gui_draw_header(tab);
}

void gui_redraw(void)
{
    lcd_sleep_while_swap_pending();
    gui_redraw_callback();
    lcd_swap();
}

void gui_draw_notice(const char *text, uint16_t color)
{
    njemu_ui_draw_pill(90, 108, 140, 24, curr_colors->bg_c, color, color, text);
}

void gui_draw_cover(retro_emulator_file_t *file)
{
    (void)file;
}
