#pragma once

#include "odroid_input.h"

/*
 * Zelda Game & Watch native logical button indices over odroid_gamepad_state_t.
 * Eliminates legacy Mario-era ODROID_INPUT_X/Y/VOLUME mental remapping across UI & emulators:
 *   Hardware SELECT -> ODROID_INPUT_Y       (NJEMU L trigger / Page Up / Prev Tab)
 *   Hardware START  -> ODROID_INPUT_X       (NJEMU R trigger / Page Down / Next Tab)
 *   Hardware GAME   -> ODROID_INPUT_START
 *   Hardware TIME   -> ODROID_INPUT_SELECT
 *   Hardware PAUSE  -> ODROID_INPUT_VOLUME
 */
#define GW_BTN_UP     ODROID_INPUT_UP
#define GW_BTN_RIGHT  ODROID_INPUT_RIGHT
#define GW_BTN_DOWN   ODROID_INPUT_DOWN
#define GW_BTN_LEFT   ODROID_INPUT_LEFT
#define GW_BTN_A      ODROID_INPUT_A
#define GW_BTN_B      ODROID_INPUT_B
#define GW_BTN_SELECT ODROID_INPUT_Y
#define GW_BTN_START  ODROID_INPUT_X
#define GW_BTN_GAME   ODROID_INPUT_START
#define GW_BTN_TIME   ODROID_INPUT_SELECT
#define GW_BTN_PAUSE  ODROID_INPUT_VOLUME
#define GW_BTN_POWER  ODROID_INPUT_POWER
