#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef ENABLE_EMULATOR_MVS
int  app_main_mvs(uint8_t load_state, uint8_t start_paused, uint8_t save_slot);
void update_cheats_mvs(void);

/* Frontend pause-menu control hooks (only valid while MVS overlay is active) */
uint8_t mvs_fe_get_disp_mode(void);
void    mvs_fe_set_disp_mode(uint8_t mode);
bool    mvs_fe_get_swap_ab(void);
void    mvs_fe_set_swap_ab(bool swap);
bool    mvs_fe_get_perf_hud(void);
void    mvs_fe_set_perf_hud(bool on);
void    mvs_fe_trigger_unibios_menu(void);
void    mvs_fe_trigger_test_menu(void);
void    mvs_fe_reset_game(void);
#else
static inline uint8_t mvs_fe_get_disp_mode(void)        { return 0; }
static inline void    mvs_fe_set_disp_mode(uint8_t m)   { (void)m; }
static inline bool    mvs_fe_get_swap_ab(void)          { return false; }
static inline void    mvs_fe_set_swap_ab(bool s)        { (void)s; }
static inline bool    mvs_fe_get_perf_hud(void)         { return false; }
static inline void    mvs_fe_set_perf_hud(bool on)      { (void)on; }
static inline void    mvs_fe_trigger_unibios_menu(void) {}
static inline void    mvs_fe_trigger_test_menu(void)    {}
static inline void    mvs_fe_reset_game(void)           {}
#endif
