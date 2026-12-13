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
#include "emu_interface.h"
#include "gw_input.h"
#include "bitmaps.h"

static bool main_menu_timeout_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    const int TIMEOUT_STEP = 60;
    const int TIMEOUT_MIN = 0;
    const int TIMEOUT_MAX = 3600;

    uint16_t timeout = odroid_settings_MainMenuTimeoutS_get();
    if (event == ODROID_DIALOG_PREV)
    {
        timeout = MAX(timeout - TIMEOUT_STEP, TIMEOUT_MIN);
        odroid_settings_MainMenuTimeoutS_set(timeout);
    }
    else if (event == ODROID_DIALOG_NEXT)
    {
        timeout = MIN(timeout + TIMEOUT_STEP, TIMEOUT_MAX);
        odroid_settings_MainMenuTimeoutS_set(timeout);
    }
    sprintf(option->value, "%d %s", odroid_settings_MainMenuTimeoutS_get() / TIMEOUT_STEP, curr_lang->s_Minute);
    return event == ODROID_DIALOG_ENTER;
}

static bool colors_update_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    int8_t colors = odroid_settings_colors_get();

    if (event == ODROID_DIALOG_PREV)
    {
        if (colors > 0)
            colors--;
        else
            colors = gui_colors_count - 1;
        odroid_settings_colors_set(colors);
    }
    else if (event == ODROID_DIALOG_NEXT)
    {
        if (colors < gui_colors_count - 1)
            colors++;
        else
            colors = 0;
        odroid_settings_colors_set(colors);
    }
    curr_colors = (colors_t *)(&gui_colors[colors]);
    snprintf(option->value, 24, "%s", curr_colors->name);
    return event == ODROID_DIALOG_ENTER;
}

static bool font_update_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    int8_t font = odroid_settings_font_get();

    if (event == ODROID_DIALOG_PREV)
    {
        if (font > 0)
            font--;
        else
            font = gui_font_count - 1;
        odroid_settings_font_set(font);
    }
    else if (event == ODROID_DIALOG_NEXT)
    {
        if (font < gui_font_count - 1)
            font++;
        else
            font = 0;
        odroid_settings_font_set(font);
    }
    curr_font = font;
    sprintf(option->value, "%d/%d", font + 1, gui_font_count);
    return event == ODROID_DIALOG_ENTER;
}

bool hour_update_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    if (event == ODROID_DIALOG_PREV) {
        GW_AddToCurrentHour(-1);
    }
    else if (event == ODROID_DIALOG_NEXT) {
        GW_AddToCurrentHour(1);
    }

    sprintf(option->value, "%02d", GW_GetCurrentHour());
    return event == ODROID_DIALOG_ENTER;
}

bool minute_update_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    if (event == ODROID_DIALOG_PREV) {
        GW_AddToCurrentMinute(-1);
    }
    else if (event == ODROID_DIALOG_NEXT) {
        GW_AddToCurrentMinute(1);
    }

    sprintf(option->value, "%02d", GW_GetCurrentMinute());
    return event == ODROID_DIALOG_ENTER;
}

bool second_update_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    if (event == ODROID_DIALOG_PREV) {
        GW_AddToCurrentSecond(-1);
    }
    else if (event == ODROID_DIALOG_NEXT) {
        GW_AddToCurrentSecond(1);
    }

    sprintf(option->value, "%02d", GW_GetCurrentSecond());
    return event == ODROID_DIALOG_ENTER;
}

bool day_update_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    if (event == ODROID_DIALOG_PREV) {
        GW_AddToCurrentDay(-1);
    }
    else if (event == ODROID_DIALOG_NEXT) {
        GW_AddToCurrentDay(1);
    }

    sprintf(option->value, "%02d", GW_GetCurrentDay());
    return event == ODROID_DIALOG_ENTER;
}

bool weekday_update_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    const char * GW_RTC_Weekday[] = {curr_lang->s_Weekday_Mon, curr_lang->s_Weekday_Tue, curr_lang->s_Weekday_Wed, curr_lang->s_Weekday_Thu, curr_lang->s_Weekday_Fri, curr_lang->s_Weekday_Sat, curr_lang->s_Weekday_Sun};
    sprintf(option->value, "%s", (char *) GW_RTC_Weekday[GW_GetCurrentWeekday() - 1]);
    return event == ODROID_DIALOG_ENTER;
}

bool month_update_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    if (event == ODROID_DIALOG_PREV) {
        GW_AddToCurrentMonth(-1);
    }
    else if (event == ODROID_DIALOG_NEXT) {
        GW_AddToCurrentMonth(1);
    }

    sprintf(option->value, "%02d", GW_GetCurrentMonth());
    return event == ODROID_DIALOG_ENTER;
}

bool year_update_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    if (event == ODROID_DIALOG_PREV) {
        GW_AddToCurrentYear(-1);
    }
    else if (event == ODROID_DIALOG_NEXT) {
        GW_AddToCurrentYear(1);
    }

    sprintf(option->value, "20%02d", GW_GetCurrentYear());
    return event == ODROID_DIALOG_ENTER;

}

bool time_display_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    curr_lang->fmtTime(option->value, curr_lang->s_Time_Format, GW_GetCurrentHour(), GW_GetCurrentMinute(), GW_GetCurrentSecond());
    return event == ODROID_DIALOG_ENTER;
}

bool date_display_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    const char * GW_RTC_Weekday[] = {curr_lang->s_Weekday_Mon, curr_lang->s_Weekday_Tue, curr_lang->s_Weekday_Wed, curr_lang->s_Weekday_Thu, curr_lang->s_Weekday_Fri, curr_lang->s_Weekday_Sat, curr_lang->s_Weekday_Sun};
    curr_lang->fmtDate(option->value, curr_lang->s_Date_Format, GW_GetCurrentDay(), GW_GetCurrentMonth(), GW_GetCurrentYear(), (char *) GW_RTC_Weekday[GW_GetCurrentWeekday() - 1]);
    return event == ODROID_DIALOG_ENTER;
}

#if INTFLASH_BANK == 2
void soft_reset_do(void)
{
    gw_reboot_to_bank(0x08000000U);
}
#endif

static void enable_full_debug_clock()
{
    DBGMCU->CR = DBGMCU_CR_DBG_SLEEPCD |
                    DBGMCU_CR_DBG_STOPCD |
                    DBGMCU_CR_DBG_STANDBYCD |
                    DBGMCU_CR_DBG_TRACECKEN |
                    DBGMCU_CR_DBG_CKCDEN |
                    DBGMCU_CR_DBG_CKSRDEN;
}

// This ensures that we are able to catch the cpu while it is waiting for interrupts aka __WFI
static void enable_minimal_debug_clock()
{
    DBGMCU->CR = DBGMCU_CR_DBG_SLEEPCD;
}

static void sleep_hook_callback()
{
    if (!odroid_settings_DebugMenuDebugClockAlwaysOn_get())
    {
        // Disable any debug clock
        DBGMCU->CR = 0;
    }
}

static void update_debug_clock()
{
    odroid_settings_DebugMenuDebugClockAlwaysOn_get() ? enable_full_debug_clock() : enable_minimal_debug_clock();
}

static bool debug_menu_debug_clock_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    bool always_on = odroid_settings_DebugMenuDebugClockAlwaysOn_get();
    if (event == ODROID_DIALOG_PREV || event == ODROID_DIALOG_NEXT) {
        always_on = !always_on;
        odroid_settings_DebugMenuDebugClockAlwaysOn_set(always_on);
        update_debug_clock();
    }

    sprintf(option->value, "%s", always_on ? curr_lang->s_DBGMCU_clock_on : curr_lang->s_DBGMCU_clock_auto);

    return event == ODROID_DIALOG_ENTER;
}

static bool debug_menu_multisync_debug_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    bool on = odroid_settings_DebugMenuMultisyncDebug_get();
    if (event == ODROID_DIALOG_PREV || event == ODROID_DIALOG_NEXT) {
        on = !on;
        odroid_settings_DebugMenuMultisyncDebug_set(on);
    }

    sprintf(option->value, "%s", on ? curr_lang->s_Multisync_debug_on : curr_lang->s_Multisync_debug_off);

    return event == ODROID_DIALOG_ENTER;
}

static bool debug_menu_debug_cr_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    sprintf(option->value, "0x%08lX", DBGMCU->CR);

    return event == ODROID_DIALOG_ENTER;
}

static bool debug_menu_batt_adc_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    (void)repeat;
    bq24072_request_poll();
    snprintf(option->value, 24, "%u/%u", (unsigned)bq24072_get_raw_adc(), (unsigned)bq24072_get_ema_adc());
    return event == ODROID_DIALOG_ENTER;
}

static bool debug_menu_batt_mv_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    (void)repeat;
    snprintf(option->value, 24, "%lumV %d/%d%%",
             (unsigned long)bq24072_get_millivolts(),
             bq24072_get_percent(),
             bq24072_get_percent_filtered());
    return event == ODROID_DIALOG_ENTER;
}

static bool debug_menu_batt_state_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    (void)repeat;
    static const char * const st_names[] = { "MISS", "CHG", "DIS", "FULL" };
    bq24072_state_t st = bq24072_get_state();
    const char *s = (st <= BQ24072_STATE_FULL) ? st_names[st] : "?";
    snprintf(option->value, 24, "%s #%lu", s, (unsigned long)bq24072_get_poll_count());
    return event == ODROID_DIALOG_ENTER;
}

static void handle_debug_menu()
{
    uint8_t jedec_id[3];
    char jedec_id_str[16];
    uint8_t status;
    char status_str[8];
    uint8_t config;
    char config_str[8];
    char erase_size_str[32];
    char dbgmcu_id_str[16];
    char dbgmcu_cr_str[16];
    char dbgmcu_clock_str[16];
    char multisync_debug_str[16];
    char batt_adc_str[24];
    char batt_mv_str[24];
    char batt_st_str[24];

    bq24072_request_poll();

    // Read jedec id and status register from the external flash
    OSPI_DisableMemoryMappedMode();
    OSPI_ReadJedecId(&jedec_id[0]);
    OSPI_ReadSR(&status);
    OSPI_ReadCR(&config);
    OSPI_EnableMemoryMappedMode();

    snprintf(jedec_id_str, sizeof(jedec_id_str), "%02X %02X %02X", jedec_id[0], jedec_id[1], jedec_id[2]);
    snprintf(status_str, sizeof(status_str), "0x%02X", status);
    snprintf(config_str, sizeof(config_str), "0x%02X", config);
    snprintf(erase_size_str, sizeof(erase_size_str), "%ld kB", OSPI_GetSmallestEraseSize() / 1024);
    snprintf(dbgmcu_id_str, sizeof(dbgmcu_id_str), "0x%08lX", DBGMCU->IDCODE);

    odroid_dialog_choice_t debuginfo[] = {
            {-1, curr_lang->s_Flash_JEDEC_ID, (char *)jedec_id_str, 0, NULL},
            {-1, curr_lang->s_Flash_Name, (char *)OSPI_GetFlashName(), 0, NULL},
            {-1, curr_lang->s_Flash_SR, (char *)status_str, 0, NULL},
            {-1, curr_lang->s_Flash_CR, (char *)config_str, 0, NULL},
            {-1, curr_lang->s_Smallest_erase, erase_size_str, 0, NULL},
            ODROID_DIALOG_CHOICE_SEPARATOR,
            {-1, "Batt Raw/EMA", batt_adc_str, 0, debug_menu_batt_adc_cb},
            {-1, "Batt PC4/Pct", batt_mv_str, 0, debug_menu_batt_mv_cb},
            {-1, "Batt State", batt_st_str, 0, debug_menu_batt_state_cb},
            ODROID_DIALOG_CHOICE_SEPARATOR,
            {-1, curr_lang->s_DBGMCU_IDCODE, dbgmcu_id_str, 0, NULL},
            {-1, curr_lang->s_DBGMCU_CR, dbgmcu_cr_str, 0, debug_menu_debug_cr_cb},
            {1, curr_lang->s_DBGMCU_clock, dbgmcu_clock_str, 1, debug_menu_debug_clock_cb},
            {1, curr_lang->s_Multisync_debug, multisync_debug_str, 1, debug_menu_multisync_debug_cb},
            ODROID_DIALOG_CHOICE_SEPARATOR,
            {0, curr_lang->s_Close, "", 1, NULL},
            ODROID_DIALOG_CHOICE_LAST};

    odroid_overlay_dialog(curr_lang->s_Debug_Title, debuginfo, -1, &gui_redraw_callback);
    odroid_settings_commit();
}

static void handle_about_menu(void)
{
    odroid_dialog_choice_t choices[] = {
            {-1, curr_lang->s_Version, GIT_HASH, 0, NULL},
            {-1, curr_lang->s_Author, "ducalex", 0, NULL},
            {-1, curr_lang->s_Author_, "kbeckmann", 0, NULL},
            {-1, curr_lang->s_Author_, "stacksmashing", 0, NULL},
            {-1, curr_lang->s_Author_, "Sylver Bruneau", 0, NULL},
            {-1, curr_lang->s_Author_, "bzhxx", 0, NULL},
            {-1, curr_lang->s_UI_Mod, "orzeus", 0, NULL},
            {-1, curr_lang->s_Author_, "Benjamin S\xf8lberg", 0, NULL},
            ODROID_DIALOG_CHOICE_SEPARATOR,
            {-1, curr_lang->s_Lang, (char *)curr_lang->s_LangAuthor, 0, NULL},
            ODROID_DIALOG_CHOICE_SEPARATOR,
            {2, curr_lang->s_Debug_menu, "", 1, NULL},
            {1, curr_lang->s_Reset_settings, "", 1, NULL},
            ODROID_DIALOG_CHOICE_SEPARATOR,
            {0, curr_lang->s_Close, "", 1, NULL},
            ODROID_DIALOG_CHOICE_LAST};

    int sel = odroid_overlay_dialog(curr_lang->s_Retro_Go, choices, -1, &gui_redraw_callback);
    if (sel == 1)
    {
        // Reset settings
        if (odroid_overlay_confirm(curr_lang->s_Confirm_Reset_settings, false, &gui_redraw_callback) == 1)
        {
            odroid_settings_reset();
            odroid_system_switch_app(0); // reset
        }
    }
    else if (sel == 2)
    {
        handle_debug_menu();
    }
}

static bool main_menu_auto_dim_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    static const char * const labels[3] = { "Off", "30s", "60s" };
    (void)repeat;
    uint8_t m = odroid_settings_auto_dim_get();
    if (event == ODROID_DIALOG_NEXT)      m = (uint8_t)((m + 1u) % 3u);
    else if (event == ODROID_DIALOG_PREV) m = (uint8_t)((m + 2u) % 3u);
    odroid_settings_auto_dim_set(m);
    strcpy(option->value, labels[m]);
    return event == ODROID_DIALOG_ENTER;
}

static bool main_menu_ingame_sleep_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    static const char * const labels[3] = { "Off", "5m", "10m" };
    (void)repeat;
    uint8_t m = odroid_settings_ingame_sleep_get();
    if (event == ODROID_DIALOG_NEXT)      m = (uint8_t)((m + 1u) % 3u);
    else if (event == ODROID_DIALOG_PREV) m = (uint8_t)((m + 2u) % 3u);
    odroid_settings_ingame_sleep_set(m);
    strcpy(option->value, labels[m]);
    return event == ODROID_DIALOG_ENTER;
}

static bool main_menu_battery_hud_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    (void)repeat;
    bool on = odroid_settings_battery_hud_get();
    if (event == ODROID_DIALOG_NEXT || event == ODROID_DIALOG_PREV) {
        on = !on;
        odroid_settings_battery_hud_set(on);
    }
    strcpy(option->value, on ? "On" : "Off");
    return event == ODROID_DIALOG_ENTER;
}

static void handle_options_menu(void);
static void handle_time_menu(void);

static void handle_system_menu(void)
{
    odroid_dialog_choice_t choices[] = {
        {1, "Display & Power Settings", "", 1, NULL},
        {2, "Date & Time Setup",        "", 1, NULL},
        {3, "About & Hardware Debug",   "", 1, NULL},
#if INTFLASH_BANK == 2
        ODROID_DIALOG_CHOICE_SEPARATOR,
        {9, "Reboot to Zelda Stock OS", "", 1, NULL},
#endif
        ODROID_DIALOG_CHOICE_LAST
    };
    int r = odroid_overlay_dialog("System Menu", choices, 0, &gui_redraw_callback);
    if (r == 1)      handle_options_menu();
    else if (r == 2) handle_time_menu();
    else if (r == 3) handle_about_menu();
#if INTFLASH_BANK == 2
    else if (r == 9) soft_reset_do();
#endif
}

static void handle_options_menu()
{
    char font_value[16];
    char timeout_value[16];
    char colors_value[24];
    char power_value[16];
    char batt_hud_value[8];
    char dim_value[8];
    char isleep_value[8];

    odroid_dialog_choice_t choices[] = {
        ODROID_DIALOG_CHOICE_SEPARATOR,
        {0, curr_lang->s_Font, font_value, 1, &font_update_cb},
        {0x0F0F0E0E, curr_lang->s_Colors, colors_value, 1, &colors_update_cb},
        {0, "Battery HUD", batt_hud_value, 1, &main_menu_battery_hud_cb},
        ODROID_DIALOG_CHOICE_SEPARATOR,
        {0, "Power Mode", power_value, 1, &common_emu_power_profile_cb},
        {0, "Auto Dim", dim_value, 1, &main_menu_auto_dim_cb},
        {0, "Game Sleep", isleep_value, 1, &main_menu_ingame_sleep_cb},
        {0, curr_lang->s_Idle_power_off, timeout_value, 1, &main_menu_timeout_cb},
#if INTFLASH_BANK == 2
        {9, curr_lang->s_Reboot, (char *)curr_lang->s_Original_system, 1, NULL},
#endif
        ODROID_DIALOG_CHOICE_LAST};
#if INTFLASH_BANK == 2
    int r = odroid_overlay_settings_menu(choices, &gui_redraw_callback);
    if (r == 9)
        soft_reset_do();
#else
    odroid_overlay_settings_menu(choices, &gui_redraw_callback);
#endif
}

static void handle_time_menu()
{
    char time_str[14];
    char date_str[24];

    odroid_dialog_choice_t rtcinfo[] = {
            {0, curr_lang->s_Time, time_str, 1, &time_display_cb},
            {1, curr_lang->s_Date, date_str, 1, &date_display_cb},
            ODROID_DIALOG_CHOICE_LAST};
    int sel = odroid_overlay_dialog(curr_lang->s_Time_Title, rtcinfo, 0, &gui_redraw_callback);

    if (sel == 0)
    {
        static char hour_value[8];
        static char minute_value[8];
        static char second_value[8];

        // Time setup
        odroid_dialog_choice_t timeoptions[8] = {
                {0, curr_lang->s_Hour, hour_value, 1, &hour_update_cb},
                {1, curr_lang->s_Minute, minute_value, 1, &minute_update_cb},
                {2, curr_lang->s_Second, second_value, 1, &second_update_cb},
                ODROID_DIALOG_CHOICE_LAST};
        sel = odroid_overlay_dialog(curr_lang->s_Time_setup, timeoptions, 0, &gui_redraw_callback);
    }
    else if (sel == 1)
    {

        static char day_value[8];
        static char month_value[8];
        static char year_value[8];
        static char weekday_value[8];

        // Date setup
        odroid_dialog_choice_t dateoptions[8] = {
                {2, curr_lang->s_Year, year_value, 1, &year_update_cb},
                {1, curr_lang->s_Month, month_value, 1, &month_update_cb},
                {0, curr_lang->s_Day, day_value, 1, &day_update_cb},
                {-1, curr_lang->s_Weekday, weekday_value, 0, &weekday_update_cb},
                ODROID_DIALOG_CHOICE_LAST};
        sel = odroid_overlay_dialog(curr_lang->s_Date_setup, dateoptions, 0, &gui_redraw_callback);
    }
}

void retro_loop()
{
    tab_t *tab = NULL;
    int selected_tab_last = -1;
    uint32_t idle_s;

    /* Initialize all tabs upfront so top header pill counts [NES 16] [CPS1 2] [* n] are always live */
    for (int i = 0; i < gui.tabcount; i++) {
        gui_init_tab(gui.tabs[i]);
    }

    gui.selected = odroid_settings_MainMenuSelectedTab_get();
    if (gui.selected < 0 || gui.selected >= gui.tabcount) {
        gui.selected = 0;
    }

    odroid_system_set_sleep_hook(&sleep_hook_callback);
    update_debug_clock();

    /* Main menu runs at P0 (64 MHz HSI, VOS3, PLL1 OFF) with PLL2 & speaker amp OFF */
    power_set_tier(POWER_TIER_P0_64M);
    common_power_note_activity();

    njemu_input_t in;
    njemu_input_init(&in, true);
    bool dirty = true;
    uint32_t last_menu_redraw_s = uptime_get();
    gui.idle_start = uptime_get();

    while (true)
    {
        wdog_refresh();

        if (gui.selected != selected_tab_last) {
            tab = gui_set_current_tab(gui.selected);
            if (!tab->initialized) gui_init_tab(tab);
            selected_tab_last = gui.selected;
            dirty = true;
        }

        uint32_t now_s = uptime_get();
        if (now_s != last_menu_redraw_s) {
            last_menu_redraw_s = now_s;
            dirty = true;
        }

        if (dirty) {
            gui_redraw();
            dirty = false;
        } else {
            lcd_wait_for_vblank();
        }

        int k = njemu_input_poll(&in, &gui.joystick);

        if (common_power_check_idle(gui.joystick.bitmask != 0, false)) {
            /* First keypress after auto-dim restores backlight cleanly */
            njemu_input_init(&in, true);
            gui.idle_start = uptime_get();
            dirty = true;
            continue;
        }

        if (k >= 0) {
            gui.idle_start = uptime_get();
            dirty = true;

            if (k == GW_BTN_UP) {
                gui_scroll_list(tab, LINE_UP);
            } else if (k == GW_BTN_DOWN) {
                gui_scroll_list(tab, LINE_DOWN);
            } else if (k == GW_BTN_SELECT) {
                gui_scroll_list(tab, PAGE_UP);
            } else if (k == GW_BTN_START) {
                gui_scroll_list(tab, PAGE_DOWN);
            } else if (k == GW_BTN_LEFT) {
                gui.selected = (gui.selected + gui.tabcount - 1) % gui.tabcount;
            } else if (k == GW_BTN_RIGHT) {
                gui.selected = (gui.selected + 1) % gui.tabcount;
            } else if (k == GW_BTN_A) {
                gui_event(KEY_PRESS_A, tab);
                njemu_input_init(&in, true);
            } else if (k == GW_BTN_B) {
                gui_event(KEY_PRESS_B, tab);
                njemu_input_init(&in, true);
            } else if (k == GW_BTN_GAME) {
                handle_system_menu();
                njemu_input_init(&in, true);
            } else if (k == GW_BTN_TIME) {
                njemu_show_help_overlay(false, EMU_ID_UNKNOWN, &gui_redraw_callback);
                njemu_input_init(&in, true);
            } else if (k == GW_BTN_PAUSE) {
                /* NJEMU 1-Tap Quick-Resume last played game! */
                retro_emulator_file_t *last = emulator_find_by_id(odroid_settings_last_played_rom_id_get());
                if (last) {
                    gui_save_current_tab();
                    emulator_start(last, emu_file_has_save(last), false, 0);
                } else {
                    handle_system_menu();
                    njemu_input_init(&in, true);
                }
            } else if (k == GW_BTN_POWER) {
                if (gui.joystick.values[GW_BTN_UP] || gui.joystick.values[GW_BTN_DOWN] ||
                    gui.joystick.values[GW_BTN_LEFT] || gui.joystick.values[GW_BTN_RIGHT]) {
                    odroid_system_switch_app(0);
                    return;
                }
                odroid_system_sleep();
            }
        }

        idle_s = uptime_get() - gui.idle_start;
        if (odroid_settings_MainMenuTimeoutS_get() != 0 &&
            (idle_s > odroid_settings_MainMenuTimeoutS_get())) {
            printf("Idle timeout expired\n");
            odroid_system_sleep();
        }
    }
}

#define ODROID_APPID_LAUNCHER 0

void app_check_data_loop()
{
    static const uint8_t img_error[] = {
        0x0F, 0xFC, 0x12, 0x4A, 0x12, 0x4A,
        0x20, 0x02, 0x24, 0x22, 0x4E, 0x72,
        0x40, 0x02, 0x43, 0xC2, 0x47, 0xE2,
        0x4C, 0x32, 0x40, 0x02, 0x40, 0x02,
        0x40, 0x02, 0x3F, 0xFC,
    };

    char s[22];
    int idle_s = uptime_get();

    printf("Flash Magic Check: %x at %p & %x at %p; \n", extflash_magic_sign, &extflash_magic_sign, intflash_magic_sign, &intflash_magic_sign);
    if (extflash_magic_sign != intflash_magic_sign)
    {
        //flash is not compare read;
        lcd_set_buffers(framebuffer1, framebuffer2);
        odroid_overlay_draw_fill_rect(0, 0, ODROID_SCREEN_WIDTH, ODROID_SCREEN_HEIGHT, curr_colors->bg_c);
        for (int y = 0; y < 14; y++)
        {
            uint8_t pt = img_error[2 * y];
            for (int x = 0; x < 8; x++)
                if (pt & (0x80 >> x))
                    odroid_overlay_draw_fill_rect((12 + x) * 8, (9 + y) * 8, 8, 8, curr_colors->main_c);
            pt = img_error[2 * y + 1];
            for (int x = 0; x < 8; x++)
                if (pt & (0x80 >> x))
                    odroid_overlay_draw_fill_rect((20 + x) * 8, (9 + y) * 8, 8, 8, curr_colors->main_c);
        }
        
        odroid_overlay_draw_logo((ODROID_SCREEN_WIDTH - logo_rgo.width) / 2, 42, (retro_logo_image *)(&logo_rgo), curr_colors->sel_c);
        odroid_overlay_draw_text_line(15 * 8, 20 * 8, 10 * 8, "DATA ERROR", C_RED, curr_colors->bg_c);
        odroid_overlay_draw_text_line(9 * 8, 24 * 8 - 4, 23 * 8, "It's seemed you need to", curr_colors->dis_c, curr_colors->bg_c);
        odroid_overlay_draw_text_line(9 * 8, 25 * 8, 23 * 8, "programs external flash", curr_colors->dis_c, curr_colors->bg_c);
        odroid_overlay_draw_text_line(ODROID_SCREEN_WIDTH - strlen(GIT_HASH) * 8 - 4, 29 * 8 - 4, strlen(GIT_HASH) * 8, GIT_HASH, curr_colors->sel_c, curr_colors->bg_c);
        odroid_gamepad_state_t joystick;
        while (1)
        {
            wdog_refresh();
            int steps = uptime_get() - idle_s;
            sprintf(s, "%ds to sleep", 600 - steps);
            odroid_overlay_draw_text_line(4, 29 * 8 - 4, strlen(s) * 8, s, C_RED, curr_colors->bg_c);

            lcd_sync();
            lcd_swap();
            //lcd_wait_for_vblank();
            HAL_Delay(10);
            if (steps >= 600)
                break;
            odroid_input_read_gamepad(&joystick);
            if (joystick.values[ODROID_INPUT_POWER])
                break;
        }
        for (int i=0; i<10; i++){
            wdog_refresh();
            HAL_Delay(10);
        }
        app_sleep_logo();
        GW_EnterDeepSleep();
    }
}


#if DISABLE_SPLASH_SCREEN == 0
void app_start_logo()
{
    const retro_logo_image* logos[] =   {&logo_nitendo, &logo_capcom};
    const retro_logo_image* headers[] = {&header_nes,   &header_cps1};
    odroid_overlay_draw_fill_rect(0, 0, ODROID_SCREEN_WIDTH, ODROID_SCREEN_HEIGHT, curr_colors->bg_c);
    for (int i = 0; i < 2; i++)
    {
        odroid_overlay_draw_fill_rect(0, 0, ODROID_SCREEN_WIDTH, ODROID_SCREEN_HEIGHT, curr_colors->bg_c);
        odroid_overlay_draw_logo((ODROID_SCREEN_WIDTH - ((retro_logo_image *)(headers[i]))->width) / 2, 90, (retro_logo_image *)(headers[i]), curr_colors->sel_c);
        odroid_overlay_draw_logo((ODROID_SCREEN_WIDTH - ((retro_logo_image *)(logos[i]))->width) / 2, 160 + (40 - ((retro_logo_image *)(logos[i]))->height) / 2, (retro_logo_image *)(logos[i]), curr_colors->dis_c);
        lcd_sync();
        lcd_swap();
        for (int j = 0; j < 5; j++)
        {
            wdog_refresh();
            HAL_Delay(10);
        }
    }
}
#endif

void app_logo()
{
    odroid_overlay_draw_fill_rect(0, 0, ODROID_SCREEN_WIDTH, ODROID_SCREEN_HEIGHT, curr_colors->bg_c);
    for (int i = 1; i <= 10; i++)
    {
        odroid_overlay_draw_logo((ODROID_SCREEN_WIDTH - logo_gnw.width) / 2, 90,(retro_logo_image *)(&logo_gnw), 
            get_darken_pixel_d(curr_colors->sel_c, curr_colors->bg_c, i * 10));

        odroid_overlay_draw_logo((ODROID_SCREEN_WIDTH - logo_rgo.width) / 2, 174, (retro_logo_image *)(&logo_rgo), 
           get_darken_pixel_d(curr_colors->dis_c,curr_colors->bg_c, i * 10));

        lcd_sync();
        lcd_swap();
        wdog_refresh();
        HAL_Delay(i * 2);
    }
    for (int i = 0; i < 20; i++)
    {
        wdog_refresh();
        HAL_Delay(10);
    }
}

void app_sleep_logo()
{
    for (int i = 10; i <= 100; i += 4)
    {
        lcd_sleep_while_swap_pending();
        odroid_overlay_draw_fill_rect(0, 0, ODROID_SCREEN_WIDTH, ODROID_SCREEN_HEIGHT, curr_colors->bg_c);
        odroid_overlay_draw_logo((ODROID_SCREEN_WIDTH - logo_gnw.width) / 2, 90,(retro_logo_image *)(&logo_gnw),
            get_darken_pixel_d(curr_colors->sel_c, curr_colors->bg_c, 110 - i));

        odroid_overlay_draw_logo((ODROID_SCREEN_WIDTH - logo_rgo.width) / 2, 174, (retro_logo_image *)(&logo_rgo), 
           get_darken_pixel_d(curr_colors->dis_c,curr_colors->bg_c, 110 - i));

        lcd_swap();
        wdog_refresh();
        uint32_t wait_ms = (uint32_t)(i / 10);
        uint32_t t0 = HAL_GetTick();
        while ((HAL_GetTick() - t0) < wait_ms) {
            __WFI();
        }
    }
}

void app_main(uint8_t boot_mode)
{
    lcd_set_buffers(framebuffer1, framebuffer2);
    odroid_system_init(ODROID_APPID_LAUNCHER, 32000);
    odroid_overlay_draw_fill_rect(0, 0, ODROID_SCREEN_WIDTH, ODROID_SCREEN_HEIGHT, curr_colors->bg_c);

    //check data;
    app_check_data_loop();
    emulators_init();

    /* Register sleep hook & debug clock BEFORE standby wake-to-game path */
    odroid_system_set_sleep_hook(&sleep_hook_callback);
    update_debug_clock();

    if (boot_mode != 2) {
        app_logo();
#if DISABLE_SPLASH_SCREEN == 0
        app_start_logo();
#endif
    }

    // Start the previously running emulator directly if it's a valid pointer.
    // If the user holds down the TIME button during startup, start the retro-go
    // gui instead of the last ROM as a fallback.
    retro_emulator_file_t *file = odroid_settings_StartupFile_get();
    if (emulator_is_file_valid(file) && ((GW_GetBootButtons() & B_TIME) == 0)) {
        emulator_start(file, emu_file_has_save(file), true, 0);
    }
    else
    {
        retro_loop();
    }
}
