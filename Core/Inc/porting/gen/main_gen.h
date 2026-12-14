#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef ENABLE_EMULATOR_GEN
int  app_main_gen(uint8_t load_state, uint8_t start_paused, uint8_t save_slot);
void update_cheats_gen(void);

/* Frontend pause-menu control hooks (only valid while Genesis overlay is active) */
uint8_t gen_fe_get_scale_mode(void);
void    gen_fe_set_scale_mode(uint8_t mode);
uint8_t gen_fe_get_pad_type(void);
void    gen_fe_set_pad_type(uint8_t pad_type);
uint8_t gen_fe_get_preset(void);
void    gen_fe_set_preset(uint8_t preset);
uint8_t gen_fe_get_region(void);
void    gen_fe_set_region(uint8_t region);
bool    gen_fe_get_perf_hud(void);
void    gen_fe_set_perf_hud(bool on);
void    gen_fe_reset_game(void);
#else
static inline uint8_t gen_fe_get_scale_mode(void)       { return 0; }
static inline void    gen_fe_set_scale_mode(uint8_t m)  { (void)m; }
static inline uint8_t gen_fe_get_pad_type(void)         { return 1; }
static inline void    gen_fe_set_pad_type(uint8_t p)    { (void)p; }
static inline uint8_t gen_fe_get_preset(void)           { return 0; }
static inline void    gen_fe_set_preset(uint8_t p)      { (void)p; }
static inline uint8_t gen_fe_get_region(void)           { return 0; }
static inline void    gen_fe_set_region(uint8_t r)      { (void)r; }
static inline bool    gen_fe_get_perf_hud(void)         { return false; }
static inline void    gen_fe_set_perf_hud(bool on)      { (void)on; }
static inline void    gen_fe_reset_game(void)           {}
#endif
