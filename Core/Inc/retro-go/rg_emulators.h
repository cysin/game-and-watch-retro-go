#pragma once

#include <stdint.h>
#include <stdbool.h>

#if !defined (CHEAT_CODES)
#define CHEAT_CODES 0
#endif

typedef enum
{
    REGION_NTSC = 0,
    REGION_PAL
} rom_region_t;

typedef struct rom_system_t rom_system_t;

typedef struct {
#if CHEAT_CODES == 1
    uint32_t id;
#endif
    const char *name;
    const char *ext;
    // char folder[32];
    const uint8_t *address;
    uint32_t size;
    const uint8_t *save_address;
    uint32_t save_size;
    //size_t crc_offset;
    //uint32_t checksum;
    //bool missing_cover;
    uint16_t mapper;
    rom_region_t region;
    const rom_system_t *system;
    uint16_t game_config;
#if CHEAT_CODES == 1
    const char* const *cheat_codes; // Cheat codes to choose from
    const char* const *cheat_descs; // Cheat codes descriptions
    int cheat_count;
#endif
} retro_emulator_file_t;

typedef struct {
    char system_name[48];
    //char dirname[16];
    char ext[8];
    uint16_t crc_offset;
    uint16_t partition;
    struct {
        const retro_emulator_file_t *files;
        int count;
    } roms;
    bool initialized;
    const rom_system_t *system;
} retro_emulator_t;


extern const unsigned int extflash_magic_sign;
extern const unsigned int intflash_magic_sign;

void emulators_init(void);
void emulator_init(retro_emulator_t *emu);
void emulator_start(retro_emulator_file_t *file, bool load_state, bool start_paused, uint8_t save_slot);
bool emulator_show_file_menu(retro_emulator_file_t *file);
bool emulator_show_file_options(retro_emulator_file_t *file);
void emulator_show_file_info(retro_emulator_file_t *file);
void emulator_show_file_info_ex(retro_emulator_file_t *file, void (*repaint)(void));
void emulator_show_cheats_dialog(retro_emulator_file_t *file, void (*repaint)(void));
void emulator_refresh_favorites(void);
retro_emulator_file_t *emulator_find_by_id(uint16_t rom_id);
int emulator_get_recent_files(retro_emulator_file_t **out, int max_count);
retro_emulator_t *file_to_emu(retro_emulator_file_t *file);
bool emulator_is_file_valid(retro_emulator_file_t *file);
