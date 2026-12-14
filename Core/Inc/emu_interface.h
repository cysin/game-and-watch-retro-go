#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "rg_emulators.h"

typedef enum {
    EMU_ID_UNKNOWN = 0,
    EMU_ID_NES     = 1,
    EMU_ID_CPS1    = 2,
    EMU_ID_MVS     = 3,
    EMU_ID_SNES    = 4,
    EMU_ID_GEN     = 5,
} emu_id_t;

typedef struct {
    emu_id_t    id;
    const char *short_name;   /* "NES", "CPS1", "MVS" */
    const char *system_name;  /* "Nintendo Entertainment System", "Capcom CPS-1", "SNK Neo Geo MVS" */
    void (*start)(bool load_state, bool start_paused, uint8_t save_slot);
    void (*apply_cheats)(void);
    bool (*has_valid_save)(const uint8_t *save_addr, uint32_t save_size);
} emu_driver_t;

const emu_driver_t *emu_driver_for_file(const retro_emulator_file_t *file);
emu_id_t emu_id_for_file(const retro_emulator_file_t *file);
bool emu_file_has_save(const retro_emulator_file_t *file);
void emu_apply_live_cheats(const retro_emulator_file_t *file);
