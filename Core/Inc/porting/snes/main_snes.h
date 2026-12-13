#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef ENABLE_EMULATOR_SNES
int  app_main_snes(uint8_t load_state, uint8_t start_paused, uint8_t save_slot);
void update_cheats_snes(void);

/* Frontend pause-menu control hooks (only valid while SNES overlay is active) */
uint8_t snes_fe_get_scale_mode(void);
void    snes_fe_set_scale_mode(uint8_t mode);
uint8_t snes_fe_get_preset(void);
void    snes_fe_set_preset(uint8_t preset);
bool    snes_fe_get_perf_hud(void);
void    snes_fe_set_perf_hud(bool on);
void    snes_fe_reset_game(void);
#else
static inline uint8_t snes_fe_get_scale_mode(void)       { return 0; }
static inline void    snes_fe_set_scale_mode(uint8_t m)  { (void)m; }
static inline uint8_t snes_fe_get_preset(void)           { return 0; }
static inline void    snes_fe_set_preset(uint8_t p)      { (void)p; }
static inline bool    snes_fe_get_perf_hud(void)         { return false; }
static inline void    snes_fe_set_perf_hud(bool on)      { (void)on; }
static inline void    snes_fe_reset_game(void)           {}
#endif
