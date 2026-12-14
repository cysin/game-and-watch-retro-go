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

/* Standard RGB888 -> RGB565 conversion (no legacy channel swap hacks) */
#define _2C_(C) ((uint16_t)((((C) >> 8) & 0xF800u) | (((C) >> 5) & 0x07E0u) | (((C) >> 3) & 0x001Fu)))

/* 8 curated high-contrast handheld UI themes (Theme 0: Zelda Emerald & Gold) */
const colors_t gui_colors[] = {
    { /* 0: Zelda Gold — tailored for Zelda G&W emerald shell & gold bezel */
        .name      = "Zelda Gold",
        .bg_c      = _2C_(0x0A120E),
        .main_c    = _2C_(0x153324),
        .sel_c     = _2C_(0xF5C542),
        .dis_c     = _2C_(0x7E9A8A),
        .surface_c = _2C_(0x111E17),
        .alt_c     = _2C_(0x0E1913),
        .text_c    = _2C_(0xEEF2EA),
        .sel_bg_c  = _2C_(0x224B36),
        .sel_fg_c  = _2C_(0xFFF4CC),
        .border_c  = _2C_(0x2A5940),
        .badge_s_c = _2C_(0x4ADE80),
        .badge_c_c = _2C_(0xFB923C),
    },
    { /* 1: NJEMU Blue — classic PSP NJEMU midnight cobalt & slate */
        .name      = "NJEMU Blue",
        .bg_c      = _2C_(0x0B101D),
        .main_c    = _2C_(0x1A2E5A),
        .sel_c     = _2C_(0x4FC3F7),
        .dis_c     = _2C_(0x7C8FA8),
        .surface_c = _2C_(0x121A2E),
        .alt_c     = _2C_(0x0F1626),
        .text_c    = _2C_(0xE6EDF7),
        .sel_bg_c  = _2C_(0x1F3F7A),
        .sel_fg_c  = _2C_(0xFFFFFF),
        .border_c  = _2C_(0x32508C),
        .badge_s_c = _2C_(0x4ADE80),
        .badge_c_c = _2C_(0xFACC15),
    },
    { /* 2: Carbon Dark — modern handheld minimal charcoal & cyan */
        .name      = "Carbon Dark",
        .bg_c      = _2C_(0x0D0F12),
        .main_c    = _2C_(0x1E242C),
        .sel_c     = _2C_(0x38BDF8),
        .dis_c     = _2C_(0x838D9B),
        .surface_c = _2C_(0x161A20),
        .alt_c     = _2C_(0x12151A),
        .text_c    = _2C_(0xECEFF4),
        .sel_bg_c  = _2C_(0x1F3447),
        .sel_fg_c  = _2C_(0xF8FAFC),
        .border_c  = _2C_(0x343E4B),
        .badge_s_c = _2C_(0x34D399),
        .badge_c_c = _2C_(0xFBBF24),
    },
    { /* 3: NES Classic — matte charcoal, deep crimson & gold accents */
        .name      = "NES Classic",
        .bg_c      = _2C_(0x111012),
        .main_c    = _2C_(0x3A1418),
        .sel_c     = _2C_(0xEF4444),
        .dis_c     = _2C_(0x9B8F8E),
        .surface_c = _2C_(0x1C1A1E),
        .alt_c     = _2C_(0x161518),
        .text_c    = _2C_(0xF3EFEA),
        .sel_bg_c  = _2C_(0x4C191E),
        .sel_fg_c  = _2C_(0xFFF5F5),
        .border_c  = _2C_(0x6E2B32),
        .badge_s_c = _2C_(0xF5C542),
        .badge_c_c = _2C_(0x38BDF8),
    },
    { /* 4: Nord Frost — arctic slate & glacier cyan */
        .name      = "Nord Frost",
        .bg_c      = _2C_(0x1A1E26),
        .main_c    = _2C_(0x2E3646),
        .sel_c     = _2C_(0x88C0D0),
        .dis_c     = _2C_(0x8894A8),
        .surface_c = _2C_(0x242A35),
        .alt_c     = _2C_(0x1F242E),
        .text_c    = _2C_(0xECEFF4),
        .sel_bg_c  = _2C_(0x374659),
        .sel_fg_c  = _2C_(0xFFFFFF),
        .border_c  = _2C_(0x4C566A),
        .badge_s_c = _2C_(0xA3BE8C),
        .badge_c_c = _2C_(0xEBCB8B),
    },
    { /* 5: Amber Retro — warm CRT amber on deep obsidian */
        .name      = "Amber Retro",
        .bg_c      = _2C_(0x0A0805),
        .main_c    = _2C_(0x2B1E0C),
        .sel_c     = _2C_(0xF59E0B),
        .dis_c     = _2C_(0x9E825E),
        .surface_c = _2C_(0x16120B),
        .alt_c     = _2C_(0x110E08),
        .text_c    = _2C_(0xF5DEC0),
        .sel_bg_c  = _2C_(0x422C0E),
        .sel_fg_c  = _2C_(0xFFF3D6),
        .border_c  = _2C_(0x5C3E18),
        .badge_s_c = _2C_(0x84CC16),
        .badge_c_c = _2C_(0xFB7185),
    },
    { /* 6: Sakura Dark — deep plum night & blossom pink */
        .name      = "Sakura Dark",
        .bg_c      = _2C_(0x140E16),
        .main_c    = _2C_(0x361D3D),
        .sel_c     = _2C_(0xF472B6),
        .dis_c     = _2C_(0xA188A8),
        .surface_c = _2C_(0x201624),
        .alt_c     = _2C_(0x1A121D),
        .text_c    = _2C_(0xF6ECF8),
        .sel_bg_c  = _2C_(0x4B2352),
        .sel_fg_c  = _2C_(0xFFF0F7),
        .border_c  = _2C_(0x63376E),
        .badge_s_c = _2C_(0x4ADE80),
        .badge_c_c = _2C_(0xFCD34D),
    },
    { /* 7: Forest Olive — classic handheld olive & lime leaf */
        .name      = "Forest Olive",
        .bg_c      = _2C_(0x0F1711),
        .main_c    = _2C_(0x263829),
        .sel_c     = _2C_(0xA3E635),
        .dis_c     = _2C_(0x7F9B82),
        .surface_c = _2C_(0x18241B),
        .alt_c     = _2C_(0x141E16),
        .text_c    = _2C_(0xDCEAD8),
        .sel_bg_c  = _2C_(0x2E4A32),
        .sel_fg_c  = _2C_(0xF4FCE8),
        .border_c  = _2C_(0x46664B),
        .badge_s_c = _2C_(0x34D399),
        .badge_c_c = _2C_(0xFACC15),
    },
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

/* Measure & right-align colored XIP hardware/state badges: "* [S] [C] [V] [Q]" */
typedef struct {
    const char *text;
    uint16_t    color;
} badge_tok_t;

static int collect_rom_badges(const retro_emulator_file_t *file, badge_tok_t out[5])
{
    int n = 0;
    if (!file) return 0;

    if (odroid_settings_rom_is_favorite(file->id)) {
        out[n++] = (badge_tok_t){ "*", curr_colors->sel_c };
    }
    if (emu_file_has_save(file)) {
        out[n++] = (badge_tok_t){ "[S]", curr_colors->badge_s_c };
    }
#if CHEAT_CODES == 1
    if (file->cheat_count > 0) {
        out[n++] = (badge_tok_t){ "[C]", curr_colors->badge_c_c };
    }
#endif
    /* Direct XIP CPS1 header flag inspection (<1 us, 0 RAM cost) */
    if (file->address && file->size >= sizeof(cps1_xip_header_t)) {
        const cps1_xip_header_t *hdr = (const cps1_xip_header_t *)file->address;
        if (hdr->magic == CPS1X_MAGIC) {
            if (hdr->flags & CPS1X_FLAG_VERTICAL) {
                out[n++] = (badge_tok_t){ "[V]", curr_colors->dis_c };
            }
            if (hdr->flags & CPS1X_FLAG_QSOUND) {
                out[n++] = (badge_tok_t){ "[Q]", curr_colors->dis_c };
            }
        }
    }
    return n;
}

static int draw_rom_badges(int x_right, int y, const badge_tok_t *toks, int count, uint16_t rbg)
{
    int cur_x = x_right;
    for (int i = count - 1; i >= 0; i--) {
        int tw = i18n_get_text_width(toks[i].text, curr_lang);
        cur_x -= tw;
        if (cur_x < 0) cur_x = 0;
        i18n_draw_text_line((uint16_t)cur_x, (uint16_t)y, (uint16_t)(tw + 2),
                            toks[i].text, toks[i].color, rbg, 1, curr_lang);
        if (i > 0) cur_x -= 4;
    }
    return x_right - cur_x;
}

/* Zone 1: Top 24px Header — interactive system pills [NES n] [CPS1 n] [* n] + Clock + Battery */
void gui_draw_status(tab_t *tab)
{
    (void)tab;
    uint16_t main_c    = curr_colors->main_c;
    uint16_t bg_c      = curr_colors->bg_c;
    uint16_t sel_c     = curr_colors->sel_c;
    uint16_t surface_c = curr_colors->surface_c;
    uint16_t border_c  = curr_colors->border_c;
    uint16_t text_c    = curr_colors->text_c;

    njemu_ui_fill_rect(0, 0, ODROID_SCREEN_WIDTH, BROWSER_HDR_H, main_c);
    njemu_ui_fill_rect(0, BROWSER_HDR_H - 1, ODROID_SCREEN_WIDTH, 1, sel_c);

    int tx = 4;
    bool compact = (gui.tabcount >= 6);
    int pill_pad = compact ? 4 : ((gui.tabcount >= 5) ? 4 : ((gui.tabcount >= 4) ? 6 : 8));
    int pill_gap = (gui.tabcount >= 5) ? 1 : ((gui.tabcount >= 4) ? 2 : 3);
    for (int i = 0; i < gui.tabcount; i++) {
        tab_t *t = gui.tabs[i];
        if (!t) continue;
        bool active = (i == gui.selected);

        int count = t->initialized ? (t->is_empty ? 0 : t->listbox.length) : 0;
        if (!t->initialized && t->arg) {
            count = ((retro_emulator_t *)t->arg)->roms.count;
        }
        char pill[24];
        if (compact && !active) {
            if (strlen(t->name) > 4) {
                snprintf(pill, sizeof(pill), "%.3s...", t->name);
            } else {
                snprintf(pill, sizeof(pill), "%s", t->name);
            }
        } else {
            snprintf(pill, sizeof(pill), "%.8s %u", t->name, (unsigned)(count & 0xFFFF));
        }
        int pw = i18n_get_text_width(pill, curr_lang) + pill_pad;
        int min_w = compact ? 14 : 18;
        if (pw < min_w) pw = min_w;
        if (tx + pw > 228) break;

        uint16_t pbg = active ? sel_c  : surface_c;
        uint16_t pfg = active ? bg_c   : text_c;
        uint16_t pbd = active ? sel_c  : border_c;
        njemu_ui_draw_pill(tx, 3, pw, 18, pbg, pbd, pfg, pill);
        tx += pw + pill_gap;
    }

    odroid_overlay_draw_clock_battery(ODROID_SCREEN_WIDTH - 5, 3);
}

/* Zone 3: Bottom 20px Footer Hint Bar + cursor counter */
void gui_draw_header(tab_t *tab)
{
    uint16_t main_c   = curr_colors->main_c;
    uint16_t sel_c    = curr_colors->sel_c;
    uint16_t text_c   = curr_colors->text_c;
    uint16_t border_c = curr_colors->border_c;
    int fy = ODROID_SCREEN_HEIGHT - BROWSER_FTR_H;

    njemu_ui_fill_rect(0, fy, ODROID_SCREEN_WIDTH, BROWSER_FTR_H, main_c);
    njemu_ui_fill_rect(0, fy, ODROID_SCREEN_WIDTH, 1, border_c);

    i18n_draw_text_line(6, fy + 4, 254, "A:Play  B:Opt  SEL/STA:Pg  G:Sys  T:Help",
                        text_c, main_c, 1, curr_lang);

    if (tab && !tab->is_empty && tab->listbox.length > 0) {
        char pos[24];
        snprintf(pos, sizeof(pos), "%d/%d", tab->listbox.cursor + 1, tab->listbox.length);
        njemu_ui_draw_text_r(ODROID_SCREEN_WIDTH - 6, fy + 4, pos, sel_c, main_c, true);
    }
}

/* Zone 2: Middle 196px NJEMU 11-Row ROM List + Proportional Scrollbar */
void gui_draw_list(tab_t *tab)
{
    uint16_t bg_c     = curr_colors->bg_c;
    uint16_t alt_bg   = curr_colors->alt_c;
    uint16_t sel_c    = curr_colors->sel_c;
    uint16_t sel_bg_c = curr_colors->sel_bg_c;
    uint16_t sel_fg_c = curr_colors->sel_fg_c;
    uint16_t text_c   = curr_colors->text_c;
    uint16_t dis_c    = curr_colors->dis_c;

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
        uint16_t rbg = is_sel ? sel_bg_c : ((r & 1) ? alt_bg : bg_c);
        uint16_t rfg = is_sel ? sel_fg_c : text_c;

        njemu_ui_fill_rect(2, ry, row_w, BROWSER_ROW_H - 1, rbg);
        if (is_sel) {
            njemu_ui_fill_rect(2, ry, 3, BROWSER_ROW_H - 1, sel_c);
            i18n_draw_text_line(8, ry + 2, 10, ">", sel_c, rbg, 1, curr_lang);
        }

        const retro_emulator_file_t *file = (const retro_emulator_file_t *)list->items[idx].arg;
        badge_tok_t toks[5];
        int n_toks = collect_rom_badges(file, toks);
        int bw = 0;
        if (n_toks > 0) {
            bw = draw_rom_badges(row_w - 2, ry + 2, toks, n_toks, rbg) + 8;
        }

        int name_x = 18;
        int name_w = row_w - name_x - bw - 2;
        if (name_w < 32) name_w = 32;
        i18n_draw_text_line((uint16_t)name_x, (uint16_t)(ry + 2), (uint16_t)name_w,
                            list->items[idx].text, rfg, rbg, 1, curr_lang);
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
