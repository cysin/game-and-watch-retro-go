#include <assert.h>

#include "odroid_system.h"
#include "rom_manager.h"
#include "gw_linker.h"
#include "gui.h"
#include "main.h"

static rg_app_desc_t currentApp;
static runtime_stats_t statistics;
static runtime_counters_t counters;
static uint skip;

static sleep_hook_t sleep_hook = NULL;

void odroid_system_panic(const char *reason, const char *function, const char *file)
{
    printf("*** PANIC: %s\n  *** FUNCTION: %s\n  *** FILE: %s\n", reason, function, file);
    assert(0);
}

void odroid_system_init(int appId, int sampleRate)
{
    currentApp.id = appId;

    odroid_settings_init();
    odroid_audio_init(sampleRate);
    odroid_display_init();

    counters.resetTime = get_elapsed_time();

    printf("%s: System ready!\n\n", __func__);
}

void odroid_system_emu_init(state_handler_t load, state_handler_t save, void *netplay_cb)
{
    (void)netplay_cb;
    // currentApp.gameId = crc32_le(0, buffer, sizeof(buffer));
    currentApp.gameId = 0;
    currentApp.loadState = load;
    currentApp.saveState = save;

    printf("%s: Init done. GameId=%08lX\n", __func__, currentApp.gameId);
}

rg_app_desc_t *odroid_system_get_app()
{
    return &currentApp;
}


bool odroid_system_emu_load_state(int slot)
{
    if (ACTIVE_FILE->save_address == 0) {
        return false;
    }
    if (currentApp.loadState != NULL) {
        (*currentApp.loadState)("");
    }
    return true;
};

bool odroid_system_emu_save_state(int slot)
{
    (void)slot;
    if (currentApp.saveState != NULL) {
        return (*currentApp.saveState)("0");
    }
    return false;
};

bool odroid_system_emu_save_state_deferred(int slot)
{
    (void)slot;
    if (currentApp.saveState != NULL) {
        return (*currentApp.saveState)("0_defer");
    }
    return false;
};

IRAM_ATTR void odroid_system_tick(uint skippedFrame, uint fullFrame, uint busyTime)
{
    if (skippedFrame) counters.skippedFrames++;
    else if (fullFrame) counters.fullFrames++;
    counters.totalFrames++;

    // Because the emulator may have a different time perception, let's just skip the first report.
    if (skip) {
        skip = 0;
    } else {
        counters.busyTime += busyTime;
    }

    statistics.lastTickTime = get_elapsed_time();
}

void odroid_system_switch_app(int app)
{
    printf("%s: Switching to app %d.\n", __FUNCTION__, app);

    switch (app) {
    case 0:
        odroid_settings_StartupFile_set(0);
        odroid_settings_commit();
        gw_reboot_to_bank((uint32_t)&__INTFLASH__);
        break;
    case 9:
        gw_reboot_to_bank((uint32_t)&__INTFLASH__);
        break;
    default:
        assert(0);
    }
}

runtime_stats_t odroid_system_get_stats()
{
    float tickTime = (get_elapsed_time() - counters.resetTime);

    statistics.battery = odroid_input_read_battery();
    statistics.busyPercent = counters.busyTime / tickTime * 100.f;
    statistics.skippedFPS = counters.skippedFrames / (tickTime / 1000.f);
    statistics.totalFPS = counters.totalFrames / (tickTime / 1000.f);

    skip = 1;
    counters.busyTime = 0;
    counters.totalFrames = 0;
    counters.skippedFrames = 0;
    counters.resetTime = get_elapsed_time();

    return statistics;
}

void odroid_system_set_sleep_hook(sleep_hook_t callback)
{
    sleep_hook = callback;
}

static void odroid_system_sleep_common(retro_emulator_file_t *startup_file)
{
    if (sleep_hook != NULL)
    {
        sleep_hook();
    }
    odroid_settings_StartupFile_set(startup_file);

    /* Only persist browser tab/cursor when sleeping from browser; in-game wake skips retro_loop() */
    if (ACTIVE_FILE == NULL) {
        gui_save_current_tab();
    } else {
        odroid_settings_commit();
    }

    /* Drop CPU to P0 64 MHz (VOS3, PLL1 OFF) before sleep logo fade & deep-sleep delay */
    power_set_tier(POWER_TIER_P0_64M);
    app_sleep_logo();

    GW_EnterDeepSleep();
}

void odroid_system_sleep(void)
{
    odroid_system_sleep_common(ACTIVE_FILE);
}

void odroid_system_sleep_no_resume(void)
{
    odroid_system_sleep_common(NULL);
}
