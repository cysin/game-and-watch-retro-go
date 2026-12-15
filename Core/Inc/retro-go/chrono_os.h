#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "odroid_overlay.h"
#include "emu_interface.h"
#include "rg_emulators.h"
#include "gui.h"

/* Hardware telemetry snapshot populated by platform layer (rg_main.c / host preview) */
typedef struct {
    char jedec_id[16];
    char flash_name[32];
    char flash_sr[16];
    char flash_cr[8];
    char erase_size[20];
    char dbgmcu_id[16];
    char dbgmcu_cr[16];
    char batt_adc[24];
    char batt_mv[24];
    char batt_state[24];
    char git_hash[16];
} chrono_hw_info_t;

/* Platform hooks implemented in rg_main.c */
void chrono_platform_get_hw_info(chrono_hw_info_t *out);
void chrono_platform_update_debug_clock(void);
void chrono_platform_reboot_stock_os(void);

/* CHRONO OS Brand Emblem & Wordmark Primitives (0 ExtFlash cost) */
void chrono_draw_mini_emblem(int x, int y, uint16_t color);
void chrono_draw_emblem_large(int cx, int cy, int radius, int sand_phase,
                              uint16_t ring_c, uint16_t glass_c, uint16_t sand_c);
void chrono_draw_wordmark(int x, int y, uint16_t fg, uint16_t accent, uint16_t bg);
void chrono_draw_boot_frame(int step);
void chrono_draw_sleep_frame(int collapse_px);
void chrono_boot_ceremony(void);
void chrono_sleep_ceremony(void);

/* Procedural Physical Cartridge / Arcade PCB Artwork */
void chrono_draw_cartridge_large(int x, int y, emu_id_t eid, const char *clean_title,
                                 bool has_save, int cht_act, int cht_tot,
                                 bool is_fav, bool is_inv, bool is_vert, bool is_qsound);
void chrono_draw_cartridge_mini(int x, int y, emu_id_t eid, bool has_save);

/* Pure Frame Renderers (used directly by firmware & 1:1 host visual verifier) */
void chrono_draw_home_frame(int zone, int hero_idx, int dock_idx,
                            retro_emulator_file_t **recent, int recent_n);
void chrono_draw_library_frame(tab_t *tab, int x_off);
void chrono_draw_control_hub_frame(int cat_idx, int row_idx, const chrono_hw_info_t *hw);

/* Interactive CHRONO OS Flows */
void chrono_show_control_hub(void_callback_t bg_repaint);
void chrono_os_loop(void);
