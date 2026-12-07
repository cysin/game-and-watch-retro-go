#pragma once

#include <stdbool.h>
#include <stdint.h>

int  app_main_nes_fceu(uint8_t load_state, uint8_t start_paused, uint8_t save_slot);
void update_cheats_nes_fceu(void);

/* Frontend pause-menu control hooks (only valid while NES overlay is active) */
uint8_t     nes_fe_get_palette(void);
void        nes_fe_set_palette(uint8_t idx);
uint8_t     nes_fe_get_palette_count(void);
const char *nes_fe_get_palette_name(uint8_t idx);
bool        nes_fe_get_overscan_v(void);
void        nes_fe_set_overscan_v(bool on);
bool        nes_fe_get_overscan_h(void);
void        nes_fe_set_overscan_h(bool on);
bool        nes_fe_get_sprite_limit(void);
void        nes_fe_set_sprite_limit(bool on);
uint8_t     nes_fe_get_cpu_oc(void);
void        nes_fe_set_cpu_oc(uint8_t mode);
bool        nes_fe_get_perf_hud(void);
void        nes_fe_set_perf_hud(bool on);
bool        nes_fe_get_swap_ab(void);
void        nes_fe_set_swap_ab(bool swap);
bool        nes_fe_is_mapper85(void);
void        nes_fe_mark_audio_rate_dirty(void);
void        nes_fe_reset_game(void);
