#include <odroid_system.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>

#include "gw_linker.h"
#include "gw_malloc.h"
#include "emu_interface.h"
#include "rg_emulators.h"
#include "rg_i18n.h"
#include "bitmaps.h"
#include "gui.h"
#include "rom_manager.h"
#include "gw_lcd.h"
#include "main.h"
#include "main_nes_fceu.h"
#include "main_cps1.h"
#include "main_mvs.h"
#include "main_snes.h"
#include "main_gen.h"
#include "rg_rtc.h"
#include "rg_ui_njemu.h"
#include "common.h"

#define MAX_EMULATORS 5
static retro_emulator_t emulators[MAX_EMULATORS];
static int emulators_count = 0;
static tab_t *favorites_tab = NULL;

const unsigned int intflash_magic_sign = 0xABAB;
const unsigned int extflash_magic_sign __attribute__((section(".extflash_emu_data"))) = intflash_magic_sign;

static retro_emulator_file_t *CHOSEN_FILE = NULL;

#ifdef ENABLE_EMULATOR_NES
static void nes_driver_start(bool load_state, bool start_paused, uint8_t save_slot)
{
    if ((size_t)&_OVERLAY_NES_FCEU_ITCM_SIZE > 0) {
        memcpy(__itcram_end__, &_OVERLAY_NES_FCEU_ITCM_LOAD_START, (size_t)&_OVERLAY_NES_FCEU_ITCM_SIZE);
    }
    memcpy(&__RAM_EMU_START__, &_OVERLAY_NES_FCEU_LOAD_START, (size_t)&_OVERLAY_NES_FCEU_SIZE);
    memset(&_OVERLAY_NES_FCEU_BSS_START, 0x0, (size_t)&_OVERLAY_NES_FCEU_BSS_SIZE);
    SCB_CleanDCache_by_Addr((uint32_t *)&__RAM_EMU_START__, (size_t)&_OVERLAY_NES_FCEU_SIZE);
    SCB_InvalidateICache();
    __DSB();
    __ISB();
    app_main_nes_fceu(load_state, start_paused, save_slot);
}

static bool nes_has_valid_save(const uint8_t *save_addr, uint32_t save_size)
{
    if (!save_addr || save_size < 16u) return false;
    return save_addr[0] == 'F' && save_addr[1] == 'C' && save_addr[2] == 'S';
}
#endif

#ifdef ENABLE_EMULATOR_CPS1
static void cps1_driver_start(bool load_state, bool start_paused, uint8_t save_slot)
{
    if ((size_t)&_OVERLAY_CPS1_ITCM_SIZE > 0) {
        memcpy(__itcram_end__, &_OVERLAY_CPS1_ITCM_LOAD_START, (size_t)&_OVERLAY_CPS1_ITCM_SIZE);
    }
    memcpy(&__RAM_EMU_START__, &_OVERLAY_CPS1_LOAD_START, (size_t)&_OVERLAY_CPS1_SIZE);
    memset(&_OVERLAY_CPS1_BSS_START, 0x0, (size_t)&_OVERLAY_CPS1_BSS_SIZE);
    SCB_CleanDCache_by_Addr((uint32_t *)&__RAM_EMU_START__, (size_t)&_OVERLAY_CPS1_SIZE);
    SCB_InvalidateICache();
    __DSB();
    __ISB();
    app_main_cps1(load_state, start_paused, save_slot);
}

static bool cps1_has_valid_save(const uint8_t *save_addr, uint32_t save_size)
{
    if (!save_addr || save_size < 64u) return false;
    return save_addr[0] == 'C' && save_addr[1] == 'P' &&
           save_addr[2] == 'S' && save_addr[3] == 'S';
}
#endif

#ifdef ENABLE_EMULATOR_MVS
static void mvs_driver_start(bool load_state, bool start_paused, uint8_t save_slot)
{
    if ((size_t)&_OVERLAY_MVS_ITCM_SIZE > 0) {
        memcpy(__itcram_end__, &_OVERLAY_MVS_ITCM_LOAD_START, (size_t)&_OVERLAY_MVS_ITCM_SIZE);
    }
    memcpy(&__RAM_EMU_START__, &_OVERLAY_MVS_LOAD_START, (size_t)&_OVERLAY_MVS_SIZE);
    memset(&_OVERLAY_MVS_BSS_START, 0x0, (size_t)&_OVERLAY_MVS_BSS_SIZE);
    SCB_CleanDCache_by_Addr((uint32_t *)&__RAM_EMU_START__, (size_t)&_OVERLAY_MVS_SIZE);
    SCB_InvalidateICache();
    __DSB();
    __ISB();
    app_main_mvs(load_state, start_paused, save_slot);
}

static bool mvs_has_valid_save(const uint8_t *save_addr, uint32_t save_size)
{
    if (!save_addr || save_size < 64u) return false;
    return save_addr[0] == 'M' && save_addr[1] == 'V' &&
           save_addr[2] == 'S' && save_addr[3] == 'S';
}
#endif

#ifdef ENABLE_EMULATOR_SNES
static void snes_driver_start(bool load_state, bool start_paused, uint8_t save_slot)
{
    if ((size_t)&_OVERLAY_SNES_ITCM_SIZE > 0) {
        memcpy(__itcram_end__, &_OVERLAY_SNES_ITCM_LOAD_START, (size_t)&_OVERLAY_SNES_ITCM_SIZE);
    }
    memcpy(&__RAM_EMU_START__, &_OVERLAY_SNES_LOAD_START, (size_t)&_OVERLAY_SNES_SIZE);
    memset(&_OVERLAY_SNES_BSS_START, 0x0, (size_t)&_OVERLAY_SNES_BSS_SIZE);
    SCB_CleanDCache_by_Addr((uint32_t *)&__RAM_EMU_START__, (size_t)&_OVERLAY_SNES_SIZE);
    SCB_InvalidateICache();
    __DSB();
    __ISB();
    app_main_snes(load_state, start_paused, save_slot);
}

static bool snes_has_valid_save(const uint8_t *save_addr, uint32_t save_size)
{
    if (!save_addr || save_size < 32u) return false;
    return save_addr[0] == 'S' && save_addr[1] == 'N' &&
           save_addr[2] == 'S' && save_addr[3] == 'S';
}
#endif

#ifdef ENABLE_EMULATOR_GEN
static void gen_driver_start(bool load_state, bool start_paused, uint8_t save_slot)
{
    if ((size_t)&_OVERLAY_GEN_ITCM_SIZE > 0) {
        memcpy(__itcram_end__, &_OVERLAY_GEN_ITCM_LOAD_START, (size_t)&_OVERLAY_GEN_ITCM_SIZE);
    }
    memcpy(&__RAM_EMU_START__, &_OVERLAY_GEN_LOAD_START, (size_t)&_OVERLAY_GEN_SIZE);
    memset(&_OVERLAY_GEN_BSS_START, 0x0, (size_t)&_OVERLAY_GEN_BSS_SIZE);
    SCB_CleanDCache_by_Addr((uint32_t *)&__RAM_EMU_START__, (size_t)&_OVERLAY_GEN_SIZE);
    SCB_InvalidateICache();
    __DSB();
    __ISB();
    app_main_gen(load_state, start_paused, save_slot);
}

static bool gen_has_valid_save(const uint8_t *save_addr, uint32_t save_size)
{
    if (!save_addr || save_size < 32u) return false;
    return save_addr[0] == 'M' && save_addr[1] == 'D' &&
           save_addr[2] == 'S' && save_addr[3] == 'S';
}
#endif

static const emu_driver_t emu_drivers[] = {
#ifdef ENABLE_EMULATOR_NES
    {
        .id             = EMU_ID_NES,
        .short_name     = "NES",
        .system_name    = "Nintendo Entertainment System",
        .start          = nes_driver_start,
        .apply_cheats   = update_cheats_nes_fceu,
        .has_valid_save = nes_has_valid_save,
    },
#endif
#ifdef ENABLE_EMULATOR_CPS1
    {
        .id             = EMU_ID_CPS1,
        .short_name     = "CPS1",
        .system_name    = "Capcom CPS-1",
        .start          = cps1_driver_start,
        .apply_cheats   = update_cheats_cps1,
        .has_valid_save = cps1_has_valid_save,
    },
#endif
#ifdef ENABLE_EMULATOR_MVS
    {
        .id             = EMU_ID_MVS,
        .short_name     = "MVS",
        .system_name    = "SNK Neo Geo MVS",
        .start          = mvs_driver_start,
        .apply_cheats   = update_cheats_mvs,
        .has_valid_save = mvs_has_valid_save,
    },
#endif
#ifdef ENABLE_EMULATOR_SNES
    {
        .id             = EMU_ID_SNES,
        .short_name     = "SNES",
        .system_name    = "Super Nintendo Entertainment System",
        .start          = snes_driver_start,
        .apply_cheats   = update_cheats_snes,
        .has_valid_save = snes_has_valid_save,
    },
#endif
#ifdef ENABLE_EMULATOR_GEN
    {
        .id             = EMU_ID_GEN,
        .short_name     = "GENESIS",
        .system_name    = "Sega Genesis",
        .start          = gen_driver_start,
        .apply_cheats   = update_cheats_gen,
        .has_valid_save = gen_has_valid_save,
    },
#endif
};

const emu_driver_t *emu_driver_for_file(const retro_emulator_file_t *file)
{
    if (!file || !file->system || !file->system->system_name) return NULL;
    for (size_t i = 0; i < sizeof(emu_drivers) / sizeof(emu_drivers[0]); i++) {
        if (strcmp(file->system->system_name, emu_drivers[i].system_name) == 0) {
            return &emu_drivers[i];
        }
    }
    return NULL;
}

emu_id_t emu_id_for_file(const retro_emulator_file_t *file)
{
    const emu_driver_t *drv = emu_driver_for_file(file);
    return drv ? drv->id : EMU_ID_UNKNOWN;
}

bool emu_file_has_save(const retro_emulator_file_t *file)
{
    if (!file || !file->save_address || file->save_size == 0u) return false;
    const emu_driver_t *drv = emu_driver_for_file(file);
    return (drv && drv->has_valid_save) ? drv->has_valid_save(file->save_address, file->save_size) : false;
}

void emu_apply_live_cheats(const retro_emulator_file_t *file)
{
    const emu_driver_t *drv = emu_driver_for_file(file);
    if (drv && drv->apply_cheats) {
        drv->apply_cheats();
    }
}

retro_emulator_t *file_to_emu(retro_emulator_file_t *file)
{
    if (!file) return NULL;
    for (int i = 0; i < emulators_count; i++)
        if (emulators[i].system == file->system)
            return &emulators[i];
    return NULL;
}

retro_emulator_file_t *emulator_find_by_id(uint16_t rom_id)
{
    if (rom_id == 0xFFFFu) return NULL;
    for (int i = 0; i < emulators_count; i++) {
        for (int j = 0; j < emulators[i].roms.count; j++) {
            if (emulators[i].roms.files[j].id == rom_id) {
                return (retro_emulator_file_t *)&emulators[i].roms.files[j];
            }
        }
    }
    return NULL;
}

int emulator_get_recent_files(retro_emulator_file_t **out, int max_count)
{
    if (!out || max_count <= 0) return 0;
    uint16_t best_seq[8];
    if (max_count > 8) max_count = 8;
    int count = 0;

    for (int i = 0; i < emulators_count; i++) {
        for (int j = 0; j < emulators[i].roms.count; j++) {
            const retro_emulator_file_t *f = &emulators[i].roms.files[j];
            rom_config_t *rc = odroid_settings_rom_get(f->id);
            uint16_t seq = rc ? rc->recent_seq : 0u;
            if (seq == 0u) continue;

            int pos = count;
            while (pos > 0 && seq > best_seq[pos - 1]) {
                if (pos < max_count) {
                    out[pos]      = out[pos - 1];
                    best_seq[pos] = best_seq[pos - 1];
                }
                pos--;
            }
            if (pos < max_count) {
                out[pos]      = (retro_emulator_file_t *)f;
                best_seq[pos] = seq;
                if (count < max_count) count++;
            }
        }
    }

    /* Fallback: if last_played_rom_id is valid but recent_seq was 0, include it */
    if (count == 0) {
        retro_emulator_file_t *last = emulator_find_by_id(odroid_settings_last_played_rom_id_get());
        if (last) {
            out[0] = last;
            count = 1;
        }
    }
    return count;
}

void emulator_refresh_favorites(void)
{
    if (!favorites_tab) return;
    int fav_cnt = 0;
    for (int i = 0; i < emulators_count; i++) {
        for (int j = 0; j < emulators[i].roms.count; j++) {
            if (odroid_settings_rom_is_favorite(emulators[i].roms.files[j].id)) {
                fav_cnt++;
            }
        }
    }

    gui_resize_list(favorites_tab, fav_cnt);
    if (fav_cnt > 0) {
        int idx = 0;
        for (int i = 0; i < emulators_count; i++) {
            for (int j = 0; j < emulators[i].roms.count; j++) {
                if (odroid_settings_rom_is_favorite(emulators[i].roms.files[j].id)) {
                    favorites_tab->listbox.items[idx].text = emulators[i].roms.files[j].name;
                    favorites_tab->listbox.items[idx].arg  = (void *)&emulators[i].roms.files[j];
                    idx++;
                }
            }
        }
        gui_sort_list(favorites_tab, 0);
        favorites_tab->is_empty = false;
    } else {
        favorites_tab->is_empty = true;
    }
}

static void favorites_event_handler(gui_event_t event, tab_t *tab)
{
    if (event == TAB_INIT) {
        emulator_refresh_favorites();
        return;
    }
    listbox_item_t *item = gui_get_selected_item(tab);
    retro_emulator_file_t *file = (retro_emulator_file_t *)(item ? item->arg : NULL);
    if (!file) return;

    if (event == KEY_PRESS_A) {
        emulator_show_file_menu(file);
    } else if (event == KEY_PRESS_B) {
        emulator_show_file_options(file);
    }
}

static void event_handler(gui_event_t event, tab_t *tab)
{
    retro_emulator_t *emu = (retro_emulator_t *)tab->arg;
    listbox_item_t *item = gui_get_selected_item(tab);
    retro_emulator_file_t *file = (retro_emulator_file_t *)(item ? item->arg : NULL);

    if (event == TAB_INIT) {
        emulator_init(emu);

        if (emu->roms.count > 0) {
            snprintf(tab->status, sizeof(tab->status), "%s", emu->system_name);
            gui_resize_list(tab, emu->roms.count);
            for (int i = 0; i < emu->roms.count; i++) {
                tab->listbox.items[i].text = emu->roms.files[i].name;
                tab->listbox.items[i].arg  = (void *)&emu->roms.files[i];
            }
            gui_sort_list(tab, 0);
            tab->is_empty = false;
        } else {
            snprintf(tab->status, sizeof(tab->status), "%s", TR(TXT_NO_GAMES));
            gui_resize_list(tab, 0);
            tab->is_empty = true;
        }
        return;
    }

    if (!file) return;

    if (event == KEY_PRESS_A) {
        emulator_show_file_menu(file);
    } else if (event == KEY_PRESS_B) {
        emulator_show_file_options(file);
    }
}

static void add_emulator(const char *system, const char *tab_label, const char *ext,
                         uint16_t crc_offset, const void *logo, const void *header)
{
    assert(emulators_count < MAX_EMULATORS);
    retro_emulator_t *p = &emulators[emulators_count++];
    snprintf(p->system_name, sizeof(p->system_name), "%s", system);
    snprintf(p->ext, sizeof(p->ext), "%s", ext);
    p->partition   = 0;
    p->roms.count  = 0;
    p->roms.files  = NULL;
    p->initialized = false;
    p->crc_offset  = crc_offset;

    gui_add_tab(tab_label, logo, header, p, event_handler);
    emulator_init(p);
}

void emulator_init(retro_emulator_t *emu)
{
    if (emu->initialized) return;
    emu->initialized = true;

    const rom_system_t *system = rom_manager_system(&rom_mgr, emu->system_name);
    if (system) {
        emu->system     = system;
        emu->roms.files = system->roms;
        emu->roms.count = system->roms_count;
    } else {
        while (1) {
            lcd_backlight_on();
            HAL_Delay(100);
            lcd_backlight_off();
            HAL_Delay(100);
        }
    }
}

void emulator_show_file_info_ex(retro_emulator_file_t *file, void (*repaint)(void))
{
    char filename_value[64];
    char sys_value[24];
    char size_value[24];
    char save_value[28];

    const emu_driver_t *drv = emu_driver_for_file(file);
    emu_id_t eid = emu_id_for_file(file);
    snprintf(filename_value, sizeof(filename_value), "%.63s", file->name);
    snprintf(sys_value, sizeof(sys_value), "%s (.%s)",
             (eid != EMU_ID_UNKNOWN) ? njemu_emu_short_tag(eid) : (drv ? drv->short_name : "?"),
             file->ext);
    snprintf(size_value, sizeof(size_value), "%lu KB", (unsigned long)(file->size / 1024u));
    if (emu_file_has_save(file)) {
        rg_rtc_format_packed(odroid_settings_rom_save_time_get(file->id), save_value, sizeof(save_value));
    } else {
        snprintf(save_value, sizeof(save_value), "%s", TR(TXT_NONE));
    }

    odroid_dialog_choice_t choices[] = {
        {-1, TR(TXT_INFO_NAME),   filename_value, 0, NULL},
        {-1, TR(TXT_INFO_SYSTEM), sys_value,      0, NULL},
        {-1, TR(TXT_INFO_SIZE),   size_value,     0, NULL},
        {-1, TR(TXT_INFO_SAVE),   save_value,     0, NULL},
        ODROID_DIALOG_CHOICE_SEPARATOR,
        {1,  TR(TXT_CLOSE),  "",             1, NULL},
        ODROID_DIALOG_CHOICE_LAST
    };

    odroid_overlay_dialog(TR(TXT_CARTRIDGE_INFO), choices, -1, repaint ? repaint : &gui_redraw_callback);
}

void emulator_show_file_info(retro_emulator_file_t *file)
{
    emulator_show_file_info_ex(file, &gui_redraw_callback);
}

#if CHEAT_CODES == 1
static bool cheat_update_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    (void)repeat;
    bool is_on = odroid_settings_ActiveGameGenieCodes_is_enabled(CHOSEN_FILE->id, option->id);
    if (event == ODROID_DIALOG_PREV || event == ODROID_DIALOG_NEXT || event == ODROID_DIALOG_ENTER) {
        is_on = !is_on;
        odroid_settings_ActiveGameGenieCodes_set(CHOSEN_FILE->id, option->id, is_on);
    }
    strcpy(option->value, is_on ? TR(TXT_CHEAT_ON) : TR(TXT_CHEAT_OFF));
    return false;
}

void emulator_show_cheats_dialog(retro_emulator_file_t *file, void (*repaint)(void))
{
    if (!file || file->cheat_count <= 0) return;
    CHOSEN_FILE = file;
    static const odroid_dialog_choice_t last = ODROID_DIALOG_CHOICE_LAST;
    int count = file->cheat_count;
    if (count > MAX_CHEAT_CODES) count = MAX_CHEAT_CODES;

    odroid_dialog_choice_t *choices = rg_alloc((size_t)(count + 1) * sizeof(odroid_dialog_choice_t), MEM_ANY);
    char svalues[MAX_CHEAT_CODES][8];
    for (int i = 0; i < count; i++) {
        const char *label = file->cheat_descs[i] ? file->cheat_descs[i] : file->cheat_codes[i];
        choices[i].id        = i;
        choices[i].label     = label;
        choices[i].value     = svalues[i];
        choices[i].enabled   = 1;
        choices[i].update_cb = cheat_update_cb;
    }
    choices[count] = last;
    odroid_overlay_dialog(TR(TXT_CHEATS), choices, 0, repaint ? repaint : &gui_redraw_callback);
    rg_free(choices);
    odroid_settings_commit();
    CHOSEN_FILE = NULL;
}

static void show_cheat_dialog(void)
{
    emulator_show_cheats_dialog(CHOSEN_FILE, &gui_redraw_callback);
}
#else
void emulator_show_cheats_dialog(retro_emulator_file_t *file, void (*repaint)(void))
{
    (void)file;
    (void)repaint;
}
#endif

/* A button: 1-tap instant launch if no save; sleek Resume/New card if save exists! */
bool emulator_show_file_menu(retro_emulator_file_t *file)
{
    if (!file) return false;
    bool has_save = emu_file_has_save(file);

    /* NJEMU 1-tap instant launch when no savestate is present! */
    if (!has_save) {
        gui_save_current_tab();
        emulator_start(file, false, false, 0);
        return false;
    }

    char ts[24];
    rg_rtc_format_packed(odroid_settings_rom_save_time_get(file->id), ts, sizeof(ts));

    odroid_dialog_choice_t choices[] = {
        {0, TR(TXT_RESUME_STATE), ts,  1, NULL},
        {1, TR(TXT_NEW_GAME),     "",  1, NULL},
        ODROID_DIALOG_CHOICE_LAST
    };

    char clean_title[48];
    njemu_clean_rom_title(file->name, clean_title, sizeof(clean_title), NULL);
    int sel = odroid_overlay_dialog(clean_title, choices, 0, &gui_redraw_callback);
    if (sel == 0 || sel == 1) {
        gui_save_current_tab();
        emulator_start(file, sel == 0, false, 0);
    }
    return true;
}

/* B button: Game Options card (Play, Favorite toggle, Cheats, Delete State, Info) */
bool emulator_show_file_options(retro_emulator_file_t *file)
{
    if (!file) return false;
    CHOSEN_FILE = file;

    bool has_save = emu_file_has_save(file);
    bool is_fav   = odroid_settings_rom_is_favorite(file->id);
    char cheat_val[24] = "";
    char ts[24] = "";

    odroid_dialog_choice_t choices[10];
    int idx = 0;

    if (has_save) {
        rg_rtc_format_packed(odroid_settings_rom_save_time_get(file->id), ts, sizeof(ts));
        choices[idx++] = (odroid_dialog_choice_t){ 0, TR(TXT_RESUME_STATE), ts, 1, NULL };
        choices[idx++] = (odroid_dialog_choice_t){ 1, TR(TXT_NEW_GAME),     "", 1, NULL };
    } else {
        choices[idx++] = (odroid_dialog_choice_t){ 1, TR(TXT_START_GAME),   "", 1, NULL };
    }
    choices[idx++] = (odroid_dialog_choice_t)ODROID_DIALOG_CHOICE_SEPARATOR;
    choices[idx++] = (odroid_dialog_choice_t){ 3, is_fav ? TR(TXT_FAV_REMOVE) : TR(TXT_FAV_ADD), "", 1, NULL };

#if CHEAT_CODES == 1
    if (file->cheat_count > 0) {
        int n = (file->cheat_count < MAX_CHEAT_CODES) ? file->cheat_count : MAX_CHEAT_CODES;
        int act = 0;
        for (int i = 0; i < n; i++) {
            if (odroid_settings_ActiveGameGenieCodes_is_enabled(file->id, i)) act++;
        }
        snprintf(cheat_val, sizeof(cheat_val), "%d/%d", act, n);
        choices[idx++] = (odroid_dialog_choice_t){ 4, TR(TXT_CHEATS), cheat_val, 1, NULL };
    }
#endif
    if (has_save) {
        choices[idx++] = (odroid_dialog_choice_t){ 2, TR(TXT_DELETE_STATE), "", 1, NULL };
    }
    choices[idx++] = (odroid_dialog_choice_t){ 5, TR(TXT_GAME_INFO), "", 1, NULL };
    choices[idx++] = (odroid_dialog_choice_t)ODROID_DIALOG_CHOICE_LAST;

    char clean_title[48];
    njemu_clean_rom_title(file->name, clean_title, sizeof(clean_title), NULL);
    int sel = odroid_overlay_dialog(clean_title, choices, 0, &gui_redraw_callback);
    if (sel == 0 || sel == 1) {
        gui_save_current_tab();
        emulator_start(file, sel == 0, false, 0);
    } else if (sel == 2) {
        if (odroid_overlay_confirm(TR(TXT_CONFIRM_DELETE_STATE), false, &gui_redraw_callback) == 1) {
            store_erase(file->save_address, file->save_size);
            odroid_settings_rom_save_time_set(file->id, 0u);
            odroid_settings_commit();
        }
    } else if (sel == 3) {
        odroid_settings_rom_toggle_favorite(file->id);
        odroid_settings_commit();
        emulator_refresh_favorites();
    } else if (sel == 4) {
#if CHEAT_CODES == 1
        if (file->cheat_count > 0) show_cheat_dialog();
#endif
    } else if (sel == 5) {
        emulator_show_file_info(file);
    }

    CHOSEN_FILE = NULL;
    return true;
}

void emulator_start(retro_emulator_file_t *file, bool load_state, bool start_paused, uint8_t save_slot)
{
    printf("Retro-Go: Starting game: %s\n", file->name);
    common_emu_input_reset_for_launch();
    rom_manager_set_active_file(file);
    odroid_settings_rom_note_played(file->id);
    odroid_settings_commit();

    power_set_tier(POWER_TIER_P4_280M);
    power_enter_emu_mode();

    ahb_init();
    itc_init();
    memset(__dtcm_emu_start__, 0x0, (size_t)(__dtcm_emu_end__ - __dtcm_emu_start__));

    const emu_driver_t *drv = emu_driver_for_file(file);
    if (drv && drv->start) {
        drv->start(load_state, start_paused, save_slot);
    }
}

void emulators_init(void)
{
#if !(defined(ENABLE_EMULATOR_NES) || defined(ENABLE_EMULATOR_CPS1) || defined(ENABLE_EMULATOR_MVS) || defined(ENABLE_EMULATOR_SNES) || defined(ENABLE_EMULATOR_GEN))
    add_emulator("Nintendo Entertainment System", "NES", "nes", 16, &pad_nes, &header_nes);
#endif
#ifdef ENABLE_EMULATOR_NES
    add_emulator("Nintendo Entertainment System", "NES", "nes", 16, &pad_nes, &header_nes);
#endif
#ifdef ENABLE_EMULATOR_CPS1
    add_emulator("Capcom CPS-1", "CPS1", "cps1x", 0, &pad_cps1, &header_cps1);
#endif
#ifdef ENABLE_EMULATOR_MVS
    add_emulator("SNK Neo Geo MVS", "MVS", "mvsx", 0, NULL, NULL);
#endif
#ifdef ENABLE_EMULATOR_SNES
    add_emulator("Super Nintendo Entertainment System", "SNES", "snesx", 0, NULL, NULL);
#endif
#ifdef ENABLE_EMULATOR_GEN
    add_emulator("Sega Genesis", "GENESIS", "mdx", 0, NULL, NULL);
#endif
    favorites_tab = gui_add_tab("*", NULL, NULL, NULL, favorites_event_handler);
}

bool emulator_is_file_valid(retro_emulator_file_t *file)
{
    for (int i = 0; i < emulators_count; i++) {
        for (int j = 0; j < emulators[i].roms.count; j++) {
            if (&emulators[i].roms.files[j] == file) {
                return true;
            }
        }
    }
    return false;
}
