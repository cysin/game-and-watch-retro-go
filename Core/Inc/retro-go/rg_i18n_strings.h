#pragma once

/*
 * CHRONO OS translation table: string IDs + English defaults (X-macro).
 *
 * To add a string : append X(TXT_NEW_ID, "English text") below, use TR(TXT_NEW_ID).
 * To add a language: create Core/Src/retro-go/i18n/rg_i18n_<code>.c with
 *   const char * const <code>_strings[TXT_COUNT] = { [TXT_ID] = "...", ... };
 *   (missing entries automatically fall back to English), register it in
 *   gui_lang[] inside rg_i18n.c, then run tools/i18n/gen_cjk_font.py if the
 *   language needs new non-ASCII glyphs.
 * printf-style specifiers (%s, %d, %u ...) must match the English text exactly.
 */

#define I18N_STRING_TABLE(X) \
    X(TXT_ON, "On") \
    X(TXT_OFF, "Off") \
    X(TXT_ON_UP, "ON") \
    X(TXT_OFF_UP, "OFF") \
    X(TXT_VAL_ON, "< On >") \
    X(TXT_VAL_OFF, "< Off >") \
    X(TXT_VAL_ON_UP, "< ON >") \
    X(TXT_VAL_ALWAYS, "< Always >") \
    X(TXT_VAL_AUTO, "< Auto >") \
    X(TXT_FMT_VAL_MIN, "< %u min >") \
    X(TXT_CHEAT_ON, "[ON]") \
    X(TXT_CHEAT_OFF, "off") \
    X(TXT_YES, "Yes") \
    X(TXT_NO, "No") \
    X(TXT_OK, "OK") \
    X(TXT_CONFIRM, "Confirm") \
    X(TXT_NONE, "None") \
    X(TXT_AUTO, "Auto") \
    X(TXT_MUTE, "MUTE") \
    X(TXT_SAVED, "Saved") \
    X(TXT_CLOSE, "Close") \
    X(TXT_BACK, "Back") \
    X(TXT_SCROLL, "Scroll") \
    X(TXT_RETURN, "Return") \
    X(TXT_SLEEP, "Sleep") \
    X(TXT_STANDBY, "STANDBY") \
    X(TXT_LANGUAGE, "Language") \
    X(TXT_K_CONSOLES, "Consoles") \
    X(TXT_K_CONSOLE, "Console") \
    X(TXT_K_RECENT, "Recent") \
    X(TXT_K_PLAY, "Play") \
    X(TXT_K_RESUME_PLAY, "Play") \
    X(TXT_K_OPTIONS, "Options") \
    X(TXT_K_WATCH, "Watch") \
    X(TXT_K_HUB, "Hub") \
    X(TXT_K_OPEN, "Open") \
    X(TXT_K_HOME, "Home") \
    X(TXT_K_TAB, "Tab") \
    X(TXT_K_ROW, "Row") \
    X(TXT_K_ADJUST, "Adjust") \
    X(TXT_K_DECK, "Deck") \
    X(TXT_K_KEYMAP, "Keymap") \
    X(TXT_K_COL, "Col") \
    X(TXT_K_SET, "Set") \
    X(TXT_K_MORE, "More") \
    X(TXT_K_KEYS, "Keys") \
    X(TXT_K_ACTIONS, "Actions") \
    X(TXT_K_SELECT, "Select") \
    X(TXT_K_START, "Start") \
    X(TXT_K_TOGGLE, "Toggle") \
    X(TXT_K_BIT, "Bit") \
    X(TXT_K_VIDEO, "Video") \
    X(TXT_CONTINUE_PLAYING, "CONTINUE PLAYING") \
    X(TXT_FMT_SAVE_CHT, "Save %s | Cht %d/%d") \
    X(TXT_FMT_SAVED_TS, "Saved %s") \
    X(TXT_FMT_READY_CHEATS, "Ready  |  Cheats %d/%d") \
    X(TXT_READY_TO_PLAY, "Ready to Play") \
    X(TXT_CTA_RESUME, "A: RESUME") \
    X(TXT_CTA_LAUNCH, "A: LAUNCH") \
    X(TXT_B_DETAILS, "B: Details") \
    X(TXT_WELCOME, "WELCOME TO CHRONO OS") \
    X(TXT_WELCOME_L2, "Select any console below to open") \
    X(TXT_WELCOME_L3, "your 64MB pocket cartridge archive.") \
    X(TXT_CONSOLES_HDR, "CONSOLES") \
    X(TXT_FAV_SHORT, "FAV") \
    X(TXT_FAVORITES, "FAVORITES") \
    X(TXT_NO_FAV_YET, "No Favorite Cartridges Yet") \
    X(TXT_NO_GAMES_SLOT, "No Games in This Slot") \
    X(TXT_HINT_ADD_FAV, "Press SELECT on a game to add Favorites") \
    X(TXT_HINT_B_HOME, "Press B to return to Home") \
    X(TXT_HINT_LR_CONSOLE, "Press LEFT / RIGHT to switch console") \
    X(TXT_FMT_SAV, "SAV %s") \
    X(TXT_NO_SAVE_STATE, "No Save State") \
    X(TXT_FMT_CHEATS_LINE, "Cheats: %d/%d %s") \
    X(TXT_INVINCIBLE_MOD, "Invincible Mod") \
    X(TXT_ORIGINAL_ROM, "Original ROM") \
    X(TXT_A_RESUME_STATE, "A: Resume State") \
    X(TXT_A_START_GAME, "A: Start Game") \
    X(TXT_NO_GAMES, "No games") \
    X(TXT_CONTROL_HUB, "CONTROL HUB") \
    X(TXT_HUB_DISPLAY, "DISPLAY") \
    X(TXT_HUB_POWER, "POWER") \
    X(TXT_HUB_CLOCK, "CLOCK") \
    X(TXT_HUB_SYSTEM, "SYSTEM") \
    X(TXT_HUB_SUB_DISPLAY, "Look & Sound") \
    X(TXT_HUB_SUB_POWER, "Eco & Batt") \
    X(TXT_HUB_SUB_CLOCK, "Date & Time") \
    X(TXT_HUB_SUB_SYSTEM, "OS & Device") \
    X(TXT_PWR_GLOBAL, "Global") \
    X(TXT_PWR_AUTO_ECO, "Auto Eco") \
    X(TXT_PWR_MAX_BATT, "Max Batt") \
    X(TXT_PWR_PERF, "Perf 280M") \
    X(TXT_5_MIN, "5 min") \
    X(TXT_10_MIN, "10 min") \
    X(TXT_WD_MON, "MON") \
    X(TXT_WD_TUE, "TUE") \
    X(TXT_WD_WED, "WED") \
    X(TXT_WD_THU, "THU") \
    X(TXT_WD_FRI, "FRI") \
    X(TXT_WD_SAT, "SAT") \
    X(TXT_WD_SUN, "SUN") \
    X(TXT_FMT_BATT_HW, "Batt: %s  (%s)") \
    X(TXT_FMT_BATT_MV, "Battery: %dmV  %u%%") \
    X(TXT_BRIGHTNESS, "Brightness") \
    X(TXT_VOLUME, "Volume") \
    X(TXT_THEME, "Theme") \
    X(TXT_CONSOLE_NAMES, "Console Names") \
    X(TXT_BATTERY_HUD, "Battery HUD") \
    X(TXT_TURBO_SPEED, "Turbo Speed") \
    X(TXT_POWER_MODE, "Power Mode") \
    X(TXT_AUTO_DIM, "Auto Dim") \
    X(TXT_GAME_SLEEP, "Game Sleep") \
    X(TXT_IDLE_SLEEP, "Idle Sleep") \
    X(TXT_DEEP_SLEEP_NOW, "Deep Sleep Now") \
    X(TXT_POWER_OFF_GO, "Power Off >") \
    X(TXT_HOUR, "Hour") \
    X(TXT_MINUTE, "Minute") \
    X(TXT_SECOND, "Second") \
    X(TXT_YEAR, "Year") \
    X(TXT_MONTH, "Month") \
    X(TXT_DAY, "Day") \
    X(TXT_OPEN_WATCH_MODE, "Open Watch Mode") \
    X(TXT_LAUNCH_GO, "Launch >") \
    X(TXT_CONTROLLER_KEYMAP, "Controller Keymap") \
    X(TXT_REBOOT_STOCK, "Reboot Zelda Stock OS") \
    X(TXT_ABOUT_CHRONO, "About CHRONO OS") \
    X(TXT_HW_FLASH_INFO, "Hardware & Flash Info") \
    X(TXT_INSPECT_GO, "Inspect >") \
    X(TXT_DEBUG_CLOCK, "Debug Clock") \
    X(TXT_MULTISYNC_BORDER, "Multisync Border") \
    X(TXT_RESET_ALL, "Reset All Settings") \
    X(TXT_FACTORY_GO, "Factory >") \
    X(TXT_HW_TITLE, "Hardware & Flash") \
    X(TXT_OS_BUILD, "OS Build") \
    X(TXT_FLASH_CHIP, "Flash Chip") \
    X(TXT_ERASE_BLOCK, "Erase Block") \
    X(TXT_BATT_STATE, "Batt State") \
    X(TXT_CONFIRM_RESET_ALL, "Reset all CHRONO OS settings?") \
    X(TXT_RESUME_STATE, "Resume State") \
    X(TXT_NEW_GAME_FRESH, "New Game (Fresh)") \
    X(TXT_NEW_GAME, "New Game") \
    X(TXT_START_GAME, "Start Game") \
    X(TXT_LAUNCH_CART, "Launch Cartridge") \
    X(TXT_FAV_REMOVE, "Remove Favorite (*)") \
    X(TXT_FAV_ADD, "Add Favorite (*)") \
    X(TXT_CHEATS, "Cheats") \
    X(TXT_CHEAT, "Cheat") \
    X(TXT_DELETE_SAVED_STATE, "Delete Saved State") \
    X(TXT_DELETE_STATE, "Delete State") \
    X(TXT_CARTRIDGE_INFO, "Cartridge Info") \
    X(TXT_GAME_INFO, "Game Info") \
    X(TXT_CONFIRM_DELETE_STATE, "Delete saved state?") \
    X(TXT_INFO_NAME, "Name") \
    X(TXT_INFO_SYSTEM, "System") \
    X(TXT_INFO_SIZE, "Size") \
    X(TXT_INFO_SAVE, "Save") \
    X(TXT_KM_TITLE_OS, "CHRONO OS  -  Zelda G&W Controls") \
    X(TXT_KM_MOVE, "Move") \
    X(TXT_KM_MENU, "Menu") \
    X(TXT_KM_NAV, "Nav/Sys") \
    X(TXT_KM_DPAD, "D-PAD") \
    X(TXT_KM_SAVE_SLP, "Save&Slp") \
    X(TXT_KM_LEGEND_G1, "P+A/B:Save/Load   P+U/D:Bri   P+L/R:Vol") \
    X(TXT_KM_LEGEND_G2, "P+SEL/STA:Turbo A/B     P+PWR:Sleep(NoSav)") \
    X(TXT_KM_LEGEND_O1, "A/STA:Start  SEL:Options  B/G:Home") \
    X(TXT_KM_LEGEND_O2, "TIME:Watch Mode   PAUSE:Control Hub") \
    X(TXT_TURBO_ACTIVE, "Turbo Active") \
    X(TXT_FMT_LAST, "LAST: %s") \
    X(TXT_GAME_PAUSED, "Game Paused") \
    X(TXT_NO_SAVE, "No Save") \
    X(TXT_ACTIONS, "ACTIONS") \
    X(TXT_RESUME_GAME, "Resume Game") \
    X(TXT_SAVE_CONTINUE, "Save & Continue") \
    X(TXT_LOAD_STATE, "Load State") \
    X(TXT_SAVE_SLEEP, "Save & Sleep") \
    X(TXT_SAVE_HOME, "Save & Home") \
    X(TXT_RESET_GAME, "Reset Game") \
    X(TXT_EXIT_NO_SAVE, "Exit (No Save)") \
    X(TXT_QUICK_DECK, "QUICK DECK") \
    X(TXT_INPUT, "Input") \
    X(TXT_CORE_VIDEO, "Core & Video") \
    X(TXT_SETUP_GO, "Setup >") \
    X(TXT_SWAPPED, "Swapped") \
    X(TXT_NORMAL, "Normal") \
    X(TXT_SH_INPUT_TURBO, "INPUT & TURBO") \
    X(TXT_SH_CORE_VIDEO, "CORE & VIDEO") \
    X(TXT_SH_CPS1_DIP, "CPS-1 DIP SWITCHES") \
    X(TXT_SH_LIVE_CHEATS, "LIVE CHEATS") \
    X(TXT_FMT_DIP_HDR, "DIP Switches (L/R:bit  A:toggle)%s") \
    X(TXT_BUTTON_PRESET, "Button Preset") \
    X(TXT_FMT_TURBO_ROLE, "Turbo %s [%s]") \
    X(TXT_DISABLE_ALL_TURBO, "Disable All Turbo") \
    X(TXT_CLEAR, "Clear") \
    X(TXT_ALL_OFF, "All Off") \
    X(TXT_SWAP_BA, "Swap B / A") \
    X(TXT_FMT_TURBO_B_ROLE, "Turbo B [%s]") \
    X(TXT_FMT_TURBO_A_ROLE, "Turbo A [%s]") \
    X(TXT_TURBO_SEL_MVS, "Turbo SEL [MVS C]") \
    X(TXT_TURBO_STA_MVS, "Turbo STA [MVS D]") \
    X(TXT_BUTTON_LAYOUT, "Button Layout") \
    X(TXT_VAL_AB_SWAPPED, "< A/B Swapped >") \
    X(TXT_VAL_BA_NORMAL, "< B/A Normal >") \
    X(TXT_TURBO_A, "Turbo A") \
    X(TXT_TURBO_B, "Turbo B") \
    X(TXT_ROTARY_DIAL, "Rotary Dial") \
    X(TXT_AUTO_AIM, "Auto-Aim") \
    X(TXT_H32_SCALING, "H32 Scaling") \
    X(TXT_CONTROLLER_PAD, "Controller Pad") \
    X(TXT_6_BUTTON, "6-Button") \
    X(TXT_3_BUTTON, "3-Button") \
    X(TXT_REGION, "Region") \
    X(TXT_PERF_HUD, "Perf HUD") \
    X(TXT_DISPLAY_SCALING, "Display Scaling") \
    X(TXT_DISPLAY_MODE, "Display Mode") \
    X(TXT_UNIBIOS_MENU, "UniBIOS In-Game Menu") \
    X(TXT_MVS_HW_TEST, "MVS Hardware Test") \
    X(TXT_CABINET, "Cabinet") \
    X(TXT_MUTE_Z80_SKIP, "Mute Z80 Skip") \
    X(TXT_ARCADE_SERVICE, "Arcade Test / Service Menu") \
    X(TXT_CPS1_DIP, "CPS-1 DIP Switches") \
    X(TXT_EDIT_GO, "Edit >") \
    X(TXT_SHARP, "Sharp") \
    X(TXT_SOFT, "Soft") \
    X(TXT_PALETTE, "Palette") \
    X(TXT_SCALING, "Scaling") \
    X(TXT_FILTERING, "Filtering") \
    X(TXT_CROP_V_OVERSCAN, "Crop V Overscan") \
    X(TXT_CROP_H_OVERSCAN, "Crop H Overscan") \
    X(TXT_NO_SPRITE_LIMIT, "No Sprite Limit") \
    X(TXT_CPU_OVERCLOCK, "CPU Overclock") \
    X(TXT_AUDIO_RATE, "Audio Rate") \
    X(TXT_RESET_DIPS, "Reset DIPs to Default") \
    X(TXT_APPLY_DIPS, "Apply DIPs & Reset Game") \
    X(TXT_DISABLE_ALL_CHEATS, "Disable All Cheats") \
    X(TXT_HINT_DIP, "Active-low: 1=OFF 0=ON. Reset to apply") \
    X(TXT_HINT_CHEATS_LIVE, "Cheats apply live immediately") \
    X(TXT_HINT_PER_GAME, "Per-game settings auto-saved on exit") \
    X(TXT_CONFIRM_RESET_GAME, "Reset game?") \
    X(TXT_CONFIRM_EXIT_NOSAVE, "Exit without saving?") \
    X(TXT_TOAST_TURBO_CLEARED, "All physical Turbo cleared.") \
    X(TXT_TOAST_DIPS_DEFAULT, "DIPs restored to default.") \
    X(TXT_TOAST_CHEATS_OFF, "All cheats disabled.") \
    X(TXT_CONFIRM_DIP_RESET, "DIP changed. Reset game now?") \
    X(TXT_PAUSE_LEGEND, "A:Save  B:Load  U/D:Bri  L/R:Vol  S/S:Turbo") \
    X(TXT_TOAST_VOL, "VOL") \
    X(TXT_TOAST_BRI, "BRI") \
    X(TXT_STATE_LOADED, "State Loaded") \
    X(TXT_STATE_SAVED, "State Saved") \
    X(TXT_SCREENSHOT_SAVED, "Screenshot Saved") \
    X(TXT_NO_SAVED_STATE, "No Saved State") \
    X(TXT_FMT_SECS_TO_SLEEP, "%ds to sleep") \
    X(TXT_OPTIONS_TITLE, "Options") \
    X(TXT_TURBO, "Turbo") \
    X(TXT_TURBO_AB, "A & B") \

typedef enum {
#define I18N_X_ENUM(id, en) id,
    I18N_STRING_TABLE(I18N_X_ENUM)
#undef I18N_X_ENUM
    TXT_COUNT
} txt_id_t;
