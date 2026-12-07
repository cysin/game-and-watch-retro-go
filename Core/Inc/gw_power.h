#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    POWER_TIER_P0_64M  = 0, /*  64 MHz HSI, VOS3 (~1.0V), PLL1 OFF, OSPI 64 MHz */
    POWER_TIER_P1_84M  = 1, /*  88 MHz,     VOS3 (~1.0V), OSPI 64 MHz */
    POWER_TIER_P2_144M = 2, /* 160 MHz,     VOS2 (~1.1V), OSPI 80 MHz */
    POWER_TIER_P3_224M = 3, /* 224 MHz,     VOS1 (~1.2V), OSPI 89.6 MHz */
    POWER_TIER_P4_280M = 4, /* 280 MHz,     VOS0 (~1.3V), OSPI 93.33 MHz */
    POWER_TIER_COUNT   = 5,
} power_tier_t;

void power_enter_emu_mode(void);
void power_set_tier(power_tier_t tier);
power_tier_t power_get_tier(void);
uint16_t power_get_sysclk_mhz(void);
uint8_t power_get_vos_level(void);
void power_configure_csleep_gating(void);
void power_set_audio_csleep_clocks(bool enable);

void GW_EnterDeepSleep(void) __attribute__((noreturn));
void gw_reboot_to_bank(uint32_t vector_addr) __attribute__((noreturn));
