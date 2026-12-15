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

/* ChronoDeck 3-Zone 320x240 Browser Geometry */
#define BROWSER_HDR_H      32
#define BROWSER_FTR_H      22
#define BROWSER_LIST_Y     (BROWSER_HDR_H)
#define BROWSER_LIST_H     (ODROID_SCREEN_HEIGHT - BROWSER_HDR_H - BROWSER_FTR_H) /* 186 px */
#define BROWSER_ROW_H      18
#define BROWSER_ROWS_VIS   10 /* 10 * 18 = 180 px inside 186 px middle zone */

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

static emu_id_t tab_to_emu_id(const tab_t *tab)
{
    if (!tab) return EMU_ID_UNKNOWN;
    if (strcmp(tab->name, "NES") == 0)     return EMU_ID_NES;
    if (strcmp(tab->name, "CPS1") == 0)    return EMU_ID_CPS1;
    if (strcmp(tab->name, "MVS") == 0)     return EMU_ID_MVS;
    if (strcmp(tab->name, "SNES") == 0)    return EMU_ID_SNES;
    if (strcmp(tab->name, "GENESIS") == 0) return EMU_ID_GEN;
    return EMU_ID_UNKNOWN;
}

static void fmt_short_save_time(uint32_t packed, char *out, size_t len)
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

/* Measure & right-align crisp colored micro-badges */
typedef struct {
    const char *text;
    uint16_t    fg;
    uint16_t    border;
    bool        pill;
} badge_tok_t;

static int collect_rom_badges(const retro_emulator_file_t *file, bool is_fav_tab,
                              const rom_title_meta_t *meta, badge_tok_t out[6])
{
    int n = 0;
    if (!file) return 0;

    if (is_fav_tab) {
        emu_id_t eid = emu_id_for_file(file);
        uint16_t sc = njemu_emu_accent_color(eid);
        out[n++] = (badge_tok_t){ njemu_emu_short_tag(eid), sc, sc, true };
    } else if (odroid_settings_rom_is_favorite(file->id)) {
        out[n++] = (badge_tok_t){ "*", curr_colors->sel_c, 0, false };
    }

    if (emu_file_has_save(file)) {
        out[n++] = (badge_tok_t){ "S", curr_colors->badge_s_c, curr_colors->badge_s_c, true };
    }

#if CHEAT_CODES == 1
    if (file->cheat_count > 0) {
        out[n++] = (badge_tok_t){ "C", curr_colors->badge_c_c, curr_colors->badge_c_c, true };
    }
#endif

    if (meta && meta->is_invincible) {
        out[n++] = (badge_tok_t){ "INV", curr_colors->dis_c, curr_colors->border_c, true };
    }

    /* Direct XIP CPS1 header flag inspection (<1 us, 0 RAM cost) */
    if (file->address && file->size >= sizeof(cps1_xip_header_t)) {
        const cps1_xip_header_t *hdr = (const cps1_xip_header_t *)file->address;
        if (hdr->magic == CPS1X_MAGIC) {
            if (hdr->flags & CPS1X_FLAG_VERTICAL) {
                out[n++] = (badge_tok_t){ "V", curr_colors->dis_c, curr_colors->border_c, true };
            }
            if (hdr->flags & CPS1X_FLAG_QSOUND) {
                out[n++] = (badge_tok_t){ "Q", curr_colors->dis_c, curr_colors->border_c, true };
            }
        }
    }
    return n;
}

static int draw_rom_badges(int x_right, int ry, const badge_tok_t *toks, int count, uint16_t rbg)
{
    int cur_x = x_right;
    for (int i = count - 1; i >= 0; i--) {
        int tw = i18n_get_text_width(toks[i].text, curr_lang);
        if (toks[i].pill) {
            int pw = tw + 6;
            if (pw < 13) pw = 13;
            cur_x -= pw;
            if (cur_x >= 0 && cur_x + pw <= ODROID_SCREEN_WIDTH) {
                njemu_ui_draw_chamfer_pill(cur_x, ry + 1, pw, 14, curr_colors->bg_c,
                                           toks[i].border, toks[i].fg, toks[i].text);
            }
        } else {
            cur_x -= tw;
            if (cur_x >= 0 && cur_x + tw <= ODROID_SCREEN_WIDTH) {
                i18n_draw_text_line((uint16_t)cur_x, (uint16_t)(ry + 2), (uint16_t)(tw + 2),
                                    toks[i].text, toks[i].fg, rbg, 1, curr_lang);
            }
        }
        if (i > 0) cur_x -= 3;
    }
    return x_right - cur_x;
}

/* Zone 1: Focused Platform Header (32px) — Icon Badge + Full System Name + 6-Dot Progress + Clock/Battery */
void gui_draw_status(tab_t *tab)
{
    if (!tab) tab = gui_get_current_tab();
    uint16_t main_c   = curr_colors->main_c;
    uint16_t bg_c     = curr_colors->bg_c;
    uint16_t sel_fg_c = curr_colors->sel_fg_c;
    uint16_t dis_c    = curr_colors->dis_c;
    uint16_t border_c = curr_colors->border_c;

    emu_id_t eid   = tab_to_emu_id(tab);
    uint16_t sys_c = njemu_emu_accent_color(eid);

    njemu_ui_fill_rect(0, 0, ODROID_SCREEN_WIDTH, BROWSER_HDR_H - 2, main_c);
    njemu_ui_fill_rect(0, BROWSER_HDR_H - 2, ODROID_SCREEN_WIDTH, 2, sys_c);

    /* Hardware pixel-art icon badge on left */
    njemu_ui_draw_card(6, 5, 24, 20, bg_c, sys_c, false);
    njemu_ui_draw_icon16x12(10, 9, njemu_emu_icon_id(eid), sys_c);

    /* Full untruncated platform name (row 1) */
    const char *full_name = njemu_emu_full_name(eid);
    i18n_draw_text_line(36, 3, 180, full_name, sel_fg_c, main_c, 1, curr_lang);

    /* Minimal tab progress indicator (< • === • • • >) + game count (row 2) */
    int dx = 36;
    i18n_draw_text_line((uint16_t)dx, 16, 10, "<", dis_c, main_c, 1, curr_lang);
    dx += 9;
    for (int i = 0; i < gui.tabcount; i++) {
        bool active = (i == gui.selected);
        int dw = active ? 10 : 4;
        njemu_ui_fill_rect(dx, 20, dw, 4, active ? sys_c : border_c);
        dx += dw + 3;
    }
    i18n_draw_text_line((uint16_t)dx, 16, 10, ">", dis_c, main_c, 1, curr_lang);
    dx += 12;

    int count = (tab && tab->initialized) ? (tab->is_empty ? 0 : tab->listbox.length) : 0;
    if (tab && !tab->initialized && tab->arg) {
        count = ((retro_emulator_t *)tab->arg)->roms.count;
    }
    char cnt_str[20];
    snprintf(cnt_str, sizeof(cnt_str), "%d %s", count, (count == 1) ? "game" : "games");
    if (dx + 50 < 220) {
        i18n_draw_text_line((uint16_t)dx, 16, (uint16_t)(218 - dx), cnt_str, dis_c, main_c, 1, curr_lang);
    }

    /* Right-aligned Clock + Battery vertically centered in header */
    odroid_overlay_draw_clock_battery(ODROID_SCREEN_WIDTH - 5, 6);
}

/* Zone 3: Dynamic Contextual Info Footer (22px) — Selected ROM metadata + cursor counter */
void gui_draw_header(tab_t *tab)
{
    uint16_t main_c   = curr_colors->main_c;
    uint16_t sel_c    = curr_colors->sel_c;
    uint16_t text_c   = curr_colors->text_c;
    uint16_t dis_c    = curr_colors->dis_c;
    uint16_t border_c = curr_colors->border_c;
    int fy = ODROID_SCREEN_HEIGHT - BROWSER_FTR_H;

    njemu_ui_fill_rect(0, fy, ODROID_SCREEN_WIDTH, BROWSER_FTR_H, main_c);
    njemu_ui_fill_rect(0, fy, ODROID_SCREEN_WIDTH, 1, border_c);

    char info[64];
    uint16_t info_c = text_c;
    listbox_item_t *item = (tab && !tab->is_empty) ? gui_get_selected_item(tab) : NULL;
    const retro_emulator_file_t *file = item ? (const retro_emulator_file_t *)item->arg : NULL;

    if (file) {
        bool has_save = emu_file_has_save(file);
        int cht_tot = 0, cht_act = 0;
#if CHEAT_CODES == 1
        cht_tot = (file->cheat_count < MAX_CHEAT_CODES) ? file->cheat_count : MAX_CHEAT_CODES;
        for (int i = 0; i < cht_tot; i++) {
            if (odroid_settings_ActiveGameGenieCodes_is_enabled(file->id, i)) cht_act++;
        }
#endif
        rom_title_meta_t meta;
        char dummy[8];
        njemu_clean_rom_title(file->name, dummy, sizeof(dummy), &meta);

        if (has_save) {
            char ts[20];
            fmt_short_save_time(odroid_settings_rom_save_time_get(file->id), ts, sizeof(ts));
            if (cht_tot > 0) {
                snprintf(info, sizeof(info), "Save %s  |  Cht %d/%d  |  P:Deck", ts, cht_act, cht_tot);
            } else {
                snprintf(info, sizeof(info), "Save %s  |  A:Resume  |  P:Deck", ts);
            }
        } else if (cht_tot > 0) {
            if (cht_act > 0) {
                snprintf(info, sizeof(info), "Cheats %d/%d ON  |  B:Opt  |  P:Deck", cht_act, cht_tot);
            } else {
                snprintf(info, sizeof(info), "Cheats: %d  |  A:Play  B:Opt  P:Deck", cht_tot);
            }
        } else if (meta.is_invincible) {
            snprintf(info, sizeof(info), "Invincible Mod  |  A:Play  B:Opt  P:Deck");
        } else {
            snprintf(info, sizeof(info), "A:Play   B:Opt   P:Deck   T:Keys");
            info_c = dis_c;
        }
    } else {
        snprintf(info, sizeof(info), "L/R:System   P:Quick Deck   T:Keys");
        info_c = dis_c;
    }

    int counter_w = 0;
    if (tab && !tab->is_empty && tab->listbox.length > 0) {
        char pos[24];
        snprintf(pos, sizeof(pos), "%d/%d", tab->listbox.cursor + 1, tab->listbox.length);
        counter_w = i18n_get_text_width(pos, curr_lang) + 12;
        njemu_ui_draw_text_r(ODROID_SCREEN_WIDTH - 6, fy + 5, pos, sel_c, main_c, true);
    }

    i18n_draw_text_line(6, fy + 5, (uint16_t)(ODROID_SCREEN_WIDTH - 12 - counter_w),
                        info, info_c, main_c, 1, curr_lang);
}

/* Zone 2: Middle 186px ChronoDeck Card-Focus 10-Row ROM List + Proportional Scrollbar */
void gui_draw_list_offset(tab_t *tab, int x_off)
{
    uint16_t bg_c      = curr_colors->bg_c;
    uint16_t alt_bg    = curr_colors->alt_c;
    uint16_t surface_c = curr_colors->surface_c;
    uint16_t sel_c     = curr_colors->sel_c;
    uint16_t sel_bg_c  = curr_colors->sel_bg_c;
    uint16_t sel_fg_c  = curr_colors->sel_fg_c;
    uint16_t text_c    = curr_colors->text_c;
    uint16_t dis_c     = curr_colors->dis_c;
    uint16_t border_c  = curr_colors->border_c;

    emu_id_t tab_eid  = tab_to_emu_id(tab);
    uint16_t sys_c    = njemu_emu_accent_color(tab_eid);
    bool is_fav_tab   = (tab && strcmp(tab->name, "*") == 0);

    njemu_ui_fill_rect(0, BROWSER_LIST_Y, ODROID_SCREEN_WIDTH, BROWSER_LIST_H, bg_c);

    if (!tab || tab->is_empty || tab->listbox.length <= 0) {
        int cx = 28 + x_off, cy = BROWSER_LIST_Y + 52, cw = 264, ch = 78;
        if (cx >= -cw && cx < ODROID_SCREEN_WIDTH) {
            njemu_ui_draw_card(cx, cy, cw, ch, surface_c, border_c, true);
            njemu_ui_draw_icon16x12(cx + (cw - 16) / 2, cy + 12,
                                    is_fav_tab ? UI_ICON_FAV : njemu_emu_icon_id(tab_eid), sys_c);
            const char *h1 = is_fav_tab ? "No Favorites Yet" : "No Games Found";
            const char *h2 = is_fav_tab ? "Press B on any game to star (*)" : "Add ROMs to this system";
            int w1 = i18n_get_text_width(h1, curr_lang);
            int w2 = i18n_get_text_width(h2, curr_lang);
            int x1 = cx + (cw - w1) / 2; if (x1 < 4) x1 = 4;
            int x2 = cx + (cw - w2) / 2; if (x2 < 4) x2 = 4;
            if (x1 < ODROID_SCREEN_WIDTH - 16)
                i18n_draw_text_line((uint16_t)x1, (uint16_t)(cy + 34), (uint16_t)(cw - 16), h1, sel_fg_c, surface_c, 1, curr_lang);
            if (x2 < ODROID_SCREEN_WIDTH - 16)
                i18n_draw_text_line((uint16_t)x2, (uint16_t)(cy + 52), (uint16_t)(cw - 16), h2, dis_c, surface_c, 1, curr_lang);
        }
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
    int card_w = (total > BROWSER_ROWS_VIS) ? (ODROID_SCREEN_WIDTH - 14) : (ODROID_SCREEN_WIDTH - 8);

    for (int r = 0; r < show_n; r++) {
        int idx = top + r;
        int ry  = BROWSER_LIST_Y + 3 + r * BROWSER_ROW_H;
        int rx  = 4 + x_off;
        bool is_sel = (idx == cur);
        uint16_t rbg = is_sel ? sel_bg_c : ((r & 1) ? alt_bg : bg_c);
        uint16_t rfg = is_sel ? sel_fg_c : text_c;

        if (is_sel) {
            njemu_ui_draw_card(rx, ry, card_w, BROWSER_ROW_H - 2, sel_bg_c, sel_c, false);
            njemu_ui_fill_rect(rx + 1, ry + 1, 3, BROWSER_ROW_H - 4, sys_c);
        } else if (r & 1) {
            njemu_ui_fill_rect(rx, ry, card_w, BROWSER_ROW_H - 2, alt_bg);
        }

        const retro_emulator_file_t *file = (const retro_emulator_file_t *)list->items[idx].arg;
        char clean[64];
        rom_title_meta_t meta;
        njemu_clean_rom_title(list->items[idx].text, clean, sizeof(clean), &meta);

        badge_tok_t toks[6];
        int n_toks = collect_rom_badges(file, is_fav_tab, &meta, toks);
        int bw = 0;
        if (n_toks > 0 && x_off == 0) {
            bw = draw_rom_badges(rx + card_w - 5, ry, toks, n_toks, rbg) + 6;
        }

        int name_x = rx + 10;
        int name_w = card_w - 14 - bw;
        if (name_x < 0) {
            name_w += name_x;
            name_x = 0;
        }
        if (name_x < ODROID_SCREEN_WIDTH - 8 && name_w > 12) {
            if (name_x + name_w > ODROID_SCREEN_WIDTH - 2) {
                name_w = ODROID_SCREEN_WIDTH - 2 - name_x;
            }
            i18n_draw_text_line((uint16_t)name_x, (uint16_t)(ry + 2), (uint16_t)name_w,
                                clean, rfg, rbg, 1, curr_lang);
        }
    }

    if (total > BROWSER_ROWS_VIS && x_off == 0) {
        njemu_ui_draw_scrollbar(ODROID_SCREEN_WIDTH - 6, BROWSER_LIST_Y + 3,
                                BROWSER_ROWS_VIS * BROWSER_ROW_H - 2,
                                total, BROWSER_ROWS_VIS, top);
    }
}

void gui_draw_list(tab_t *tab)
{
    gui_draw_list_offset(tab, 0);
}

void gui_redraw_callback(void)
{
    tab_t *tab = gui_get_current_tab();
    gui_draw_status(tab);
    gui_draw_list_offset(tab, 0);
    gui_draw_header(tab);
}

void gui_redraw(void)
{
    lcd_sleep_while_swap_pending();
    gui_redraw_callback();
    lcd_swap();
}

/* Snappy 4-frame (~66ms) interruptible horizontal slide on system switch */
void gui_animate_tab_switch(int dir)
{
    static const int offsets[3] = { 56, 26, 9 };
    tab_t *tab = gui_get_current_tab();
    if (!tab) return;

    odroid_gamepad_state_t prev_js;
    odroid_input_read_gamepad(&prev_js);

    for (int f = 0; f < 3; f++) {
        odroid_gamepad_state_t cur_js;
        odroid_input_read_gamepad(&cur_js);
        /* Abort immediately if user taps any other key so input stays 0-latency */
        if ((cur_js.bitmask & ~prev_js.bitmask) != 0) {
            break;
        }
        wdog_refresh();
        lcd_sleep_while_swap_pending();
        gui_draw_status(tab);
        gui_draw_list_offset(tab, dir * offsets[f]);
        gui_draw_header(tab);
        lcd_swap();
    }
}

void gui_draw_notice(const char *text, uint16_t color)
{
    njemu_ui_draw_chamfer_pill(90, 108, 140, 24, curr_colors->surface_c, color, color, text);
}

void gui_draw_cover(retro_emulator_file_t *file)
{
    (void)file;
}
