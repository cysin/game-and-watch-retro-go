#pragma once

#include <stdbool.h>
#include <stdint.h>

int  app_main_cps1(uint8_t load_state, uint8_t start_paused, uint8_t save_slot);
void update_cheats_cps1(void);

/* Frontend pause-menu control hooks (only valid while CPS1 overlay is active) */
uint8_t cps1_fe_get_disp_mode(void);
void    cps1_fe_set_disp_mode(uint8_t mode);
uint8_t cps1_fe_get_dial_mode(void);
void    cps1_fe_set_dial_mode(uint8_t mode);
bool    cps1_fe_get_perf_hud(void);
void    cps1_fe_set_perf_hud(bool on);
bool    cps1_fe_get_swap_ab(void);
void    cps1_fe_set_swap_ab(bool swap);
bool    cps1_fe_is_vertical(void);
bool    cps1_fe_is_qsound(void);
bool    cps1_fe_is_dial(void);
void    cps1_fe_get_dips(uint8_t out[3]);
void    cps1_fe_set_dip(int bank, uint8_t val);
void    cps1_fe_reset_dips(void);
void    cps1_fe_trigger_service_menu(void);
void    cps1_fe_set_z80_mute_skip(uint8_t en);
void    cps1_fe_reset_game(void);
