#include <odroid_system.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "appid.h"
#include "main.h"
#include "rg_emulators.h"
#include "gui.h"
#include "githash.h"
#include "gw_lcd.h"
#include "gw_buttons.h"
#include "gw_flash.h"
#include "bq24072.h"
#include "gw_power.h"
#include "common.h"
#include "rg_rtc.h"
#include "rg_i18n.h"
#include "rg_ui_njemu.h"
#include "chrono_os.h"
#include "emu_interface.h"
#include "gw_input.h"
#include "bitmaps.h"

#if INTFLASH_BANK == 2
void soft_reset_do(void)
{
    gw_reboot_to_bank(0x08000000U);
}
#endif

static void enable_full_debug_clock(void)
{
    DBGMCU->CR = DBGMCU_CR_DBG_SLEEPCD |
                 DBGMCU_CR_DBG_STOPCD |
                 DBGMCU_CR_DBG_STANDBYCD |
                 DBGMCU_CR_DBG_TRACECKEN |
                 DBGMCU_CR_DBG_CKCDEN |
                 DBGMCU_CR_DBG_CKSRDEN;
}

static void enable_minimal_debug_clock(void)
{
    DBGMCU->CR = DBGMCU_CR_DBG_SLEEPCD;
}

static void sleep_hook_callback(void)
{
    if (!odroid_settings_DebugMenuDebugClockAlwaysOn_get()) {
        DBGMCU->CR = 0;
    }
}

void chrono_platform_update_debug_clock(void)
{
    if (odroid_settings_DebugMenuDebugClockAlwaysOn_get()) {
        enable_full_debug_clock();
    } else {
        enable_minimal_debug_clock();
    }
}

void chrono_platform_reboot_stock_os(void)
{
#if INTFLASH_BANK == 2
    soft_reset_do();
#endif
}

void chrono_platform_get_hw_info(chrono_hw_info_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));

    uint8_t jedec_id[3] = { 0 };
    uint8_t status = 0, config = 0;
    bq24072_request_poll();

    OSPI_DisableMemoryMappedMode();
    OSPI_ReadJedecId(&jedec_id[0]);
    OSPI_ReadSR(&status);
    OSPI_ReadCR(&config);
    OSPI_EnableMemoryMappedMode();

    static const char * const st_names[] = { "MISS", "CHG", "DIS", "FULL" };
    bq24072_state_t st = bq24072_get_state();
    const char *st_s = (st <= BQ24072_STATE_FULL) ? st_names[st] : "?";

    snprintf(out->jedec_id,   sizeof(out->jedec_id),   "%02X %02X %02X", jedec_id[0], jedec_id[1], jedec_id[2]);
    snprintf(out->flash_name, sizeof(out->flash_name), "%.31s", OSPI_GetFlashName());
    snprintf(out->flash_sr,   sizeof(out->flash_sr),   "0x%02X/0x%02X", status, config);
    snprintf(out->flash_cr,   sizeof(out->flash_cr),   "0x%02X", config);
    snprintf(out->erase_size, sizeof(out->erase_size), "%ld KB", OSPI_GetSmallestEraseSize() / 1024);
    snprintf(out->dbgmcu_id,  sizeof(out->dbgmcu_id),  "0x%08lX", DBGMCU->IDCODE);
    snprintf(out->dbgmcu_cr,  sizeof(out->dbgmcu_cr),  "0x%08lX", DBGMCU->CR);
    snprintf(out->batt_adc,   sizeof(out->batt_adc),   "%u/%u", (unsigned)bq24072_get_raw_adc(), (unsigned)bq24072_get_ema_adc());
    snprintf(out->batt_mv,    sizeof(out->batt_mv),    "%lumV %d%%",
             (unsigned long)bq24072_get_millivolts(), bq24072_get_percent_filtered());
    snprintf(out->batt_state, sizeof(out->batt_state), "%s #%lu", st_s, (unsigned long)bq24072_get_poll_count());
    snprintf(out->git_hash,   sizeof(out->git_hash),   "%.15s", GIT_HASH);
}

void retro_loop(void)
{
    odroid_system_set_sleep_hook(&sleep_hook_callback);
    chrono_platform_update_debug_clock();
    chrono_os_loop();
}

#define ODROID_APPID_LAUNCHER 0

void app_check_data_loop(void)
{
    char s[24];
    int idle_s = uptime_get();

    printf("Flash Magic Check: %x at %p & %x at %p;\n",
           extflash_magic_sign, &extflash_magic_sign,
           intflash_magic_sign, &intflash_magic_sign);

    if (extflash_magic_sign != intflash_magic_sign) {
        lcd_set_buffers(framebuffer1, framebuffer2);
        njemu_ui_fill_rect(0, 0, ODROID_SCREEN_WIDTH, ODROID_SCREEN_HEIGHT, curr_colors->bg_c);
        chrono_draw_emblem_large(160, 62, 22, -1, C_RED, curr_colors->sel_fg_c, C_RED);
        chrono_draw_wordmark((ODROID_SCREEN_WIDTH - 139) / 2, 98, curr_colors->sel_fg_c, C_RED, curr_colors->bg_c);

        njemu_ui_draw_card(36, 130, 248, 66, curr_colors->surface_c, C_RED, true);
        i18n_draw_text_line(108, 138, 120, "EXTFLASH DATA ERROR", C_RED, curr_colors->surface_c, 1, curr_lang);
        i18n_draw_text_line(52,  156, 220, "External OSPI Flash image does not match", curr_colors->text_c, curr_colors->surface_c, 1, curr_lang);
        i18n_draw_text_line(52,  172, 220, "Bank 2 firmware. Re-flash extflash.bin.", curr_colors->dis_c, curr_colors->surface_c, 1, curr_lang);
        njemu_ui_draw_text_r(ODROID_SCREEN_WIDTH - 8, 222, GIT_HASH, curr_colors->sel_c, curr_colors->bg_c, true);

        odroid_gamepad_state_t joystick;
        while (1) {
            wdog_refresh();
            int steps = uptime_get() - idle_s;
            snprintf(s, sizeof(s), TR(TXT_FMT_SECS_TO_SLEEP), 600 - steps);
            njemu_ui_fill_rect(6, 220, 120, 16, curr_colors->bg_c);
            i18n_draw_text_line(8, 222, 116, s, C_RED, curr_colors->bg_c, 1, curr_lang);

            lcd_sync();
            lcd_swap();
            HAL_Delay(10);
            if (steps >= 600) break;
            odroid_input_read_gamepad(&joystick);
            if (joystick.values[ODROID_INPUT_POWER]) break;
        }
        for (int i = 0; i < 10; i++) {
            wdog_refresh();
            HAL_Delay(10);
        }
        app_sleep_logo();
        GW_EnterDeepSleep();
    }
}

void app_logo(void)
{
    chrono_boot_ceremony();
}

void app_sleep_logo(void)
{
    chrono_sleep_ceremony();
}

void app_main(uint8_t boot_mode)
{
    lcd_set_buffers(framebuffer1, framebuffer2);
    odroid_system_init(ODROID_APPID_LAUNCHER, 32000);
    odroid_overlay_draw_fill_rect(0, 0, ODROID_SCREEN_WIDTH, ODROID_SCREEN_HEIGHT, curr_colors->bg_c);

    app_check_data_loop();
    emulators_init();

    odroid_system_set_sleep_hook(&sleep_hook_callback);
    chrono_platform_update_debug_clock();

    if (boot_mode != 2) {
        app_logo();
    }

    retro_emulator_file_t *file = odroid_settings_StartupFile_get();
    if (emulator_is_file_valid(file) && ((GW_GetBootButtons() & B_TIME) == 0)) {
        emulator_start(file, emu_file_has_save(file), true, 0);
    } else {
        retro_loop();
    }
}
