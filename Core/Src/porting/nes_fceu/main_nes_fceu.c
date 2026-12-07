#include "build/config.h"

#ifdef ENABLE_EMULATOR_NES

#include <string.h>
#include <ctype.h>
#include "gw_buttons.h"
#include "gw_lcd.h"
#include "gw_linker.h"
#include "common.h"
#include "rom_manager.h"
#include "rg_i18n.h"
#include "rg_rtc.h"
#include "gui.h"
#include "main_nes_fceu.h"
#include <assert.h>
#include "lzma.h"
#include "appid.h"
#include "fceu.h"
#include "x6502.h"
#include "ppu.h"
#include "input.h"
#include "cheat.h"
#include "fceu-state.h"
#include "fceu-cart.h"
#include "fds.h"
#include "driver.h"
#include "video.h"
#include "gw_malloc.h"
#include "nes_memory_stream.h"

#define NES_WIDTH  256
#define NES_HEIGHT 240

extern uint32_t ram_start;

extern CartInfo iNESCart;

static uint8_t nes_framebuffer[(NES_WIDTH+16)*NES_HEIGHT];
static bool crop_overscan_v;
static bool crop_overscan_h;
static uint8_t palette_index = 0;
static uint8_t overclocking_type = 0;
#if defined(ENABLE_NES_FDS) && (ENABLE_NES_FDS == 1)
static uint8_t allow_swap_disk = 0;
#endif
static bool disable_sprite_limit = false;
static bool nes_perf_hud = false;
static bool nes_swap_ab = false;
static bool nes_is_mapper85 = false;
static bool nes_sound_muted_state = false;
static bool nes_rate_dirty = false;
static uint32_t nes_active_rate = 24000;
static char nes_hud_buf[40];
static uint8_t nes_hud_tick = 0;

uint8_t *UNIFchrrama = 0;

unsigned overclock_enabled = 0;
unsigned overclocked __attribute__((section(".nes_dtcm")));
unsigned skip_7bit_overclocking = 1; /* 7-bit samples have priority over overclocking */
unsigned totalscanlines = 240;
unsigned normal_scanlines = 240;
unsigned extrascanlines = 0;
unsigned vblankscanlines = 0;

#define NES_FREQUENCY_18K 18000 // 18 kHz to limit cpu usage (Mapper 85 FM)
#define NES_FREQUENCY_24K 24000 // 24 kHz Eco (0.00% PLL2 error, half APU load)
#define NES_FREQUENCY_48K 48000
static uint samplesPerFrame;

static int32_t *sound = 0;

static uint32_t fceu_joystick; /* player input data, 1 byte per player (1-4) */

static SFORMAT gnw_save_data[] = {
	{ &crop_overscan_v, 1, "HCRO" },
	{ &crop_overscan_h, 1, "VCRO" },
	{ &overclocking_type, 1, "OCPR" },
	{ &disable_sprite_limit, 1, "SPLI" },
    { &palette_index, 1, "NPAL"},
	{ 0 }
};

/* table for currently loaded palette */
static uint8_t base_palette[192];

/* Compact 8 curated RGB888 palettes (192 B each vs 277 B uint32_t x 20 -> saves ~4.0 KB ExtFlash) */
struct st_palettes {
   const char name[18];
   uint8_t rgb[192];
};

static const struct st_palettes palettes[] __attribute__((section(".extflash_emu_data"))) = {
   { "asqrealc", {
      0x6c,0x6c,0x6c, 0x00,0x26,0x8e, 0x00,0x00,0xa8, 0x40,0x00,0x94,
      0x70,0x00,0x70, 0x78,0x00,0x40, 0x70,0x00,0x00, 0x62,0x16,0x00,
      0x44,0x24,0x00, 0x34,0x34,0x00, 0x00,0x50,0x00, 0x00,0x44,0x44,
      0x00,0x40,0x60, 0x00,0x00,0x00, 0x10,0x10,0x10, 0x10,0x10,0x10,
      0xba,0xba,0xba, 0x20,0x5c,0xdc, 0x38,0x38,0xff, 0x80,0x20,0xf0,
      0xc0,0x00,0xc0, 0xd0,0x14,0x74, 0xd0,0x20,0x20, 0xac,0x40,0x14,
      0x7c,0x54,0x00, 0x58,0x64,0x00, 0x00,0x88,0x00, 0x00,0x74,0x68,
      0x00,0x74,0x9c, 0x20,0x20,0x20, 0x10,0x10,0x10, 0x10,0x10,0x10,
      0xff,0xff,0xff, 0x4c,0xa0,0xff, 0x88,0x88,0xff, 0xc0,0x6c,0xff,
      0xff,0x50,0xff, 0xff,0x64,0xb8, 0xff,0x78,0x78, 0xff,0x96,0x38,
      0xdb,0xab,0x00, 0xa2,0xca,0x20, 0x4a,0xdc,0x4a, 0x2c,0xcc,0xa4,
      0x1c,0xc2,0xea, 0x58,0x58,0x58, 0x10,0x10,0x10, 0x10,0x10,0x10,
      0xff,0xff,0xff, 0xb0,0xd4,0xff, 0xc4,0xc4,0xff, 0xe8,0xb8,0xff,
      0xff,0xb0,0xff, 0xff,0xb8,0xe8, 0xff,0xc4,0xc4, 0xff,0xd4,0xa8,
      0xff,0xe8,0x90, 0xf0,0xf4,0xa4, 0xc0,0xff,0xc0, 0xac,0xf4,0xf0,
      0xa0,0xe8,0xff, 0xc2,0xc2,0xc2, 0x20,0x20,0x20, 0x10,0x10,0x10
   }},
   { "nintendo-vc", {
      0x49,0x49,0x49, 0x00,0x00,0x6a, 0x09,0x00,0x63, 0x29,0x00,0x59,
      0x42,0x00,0x4a, 0x49,0x00,0x00, 0x42,0x00,0x00, 0x29,0x11,0x00,
      0x18,0x27,0x00, 0x00,0x30,0x10, 0x00,0x30,0x00, 0x00,0x29,0x10,
      0x01,0x20,0x43, 0x00,0x00,0x00, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0x74,0x71,0x74, 0x00,0x30,0x84, 0x31,0x01,0xac, 0x4b,0x01,0x94,
      0x64,0x00,0x7b, 0x6b,0x00,0x39, 0x6b,0x21,0x01, 0x5a,0x2f,0x00,
      0x42,0x49,0x00, 0x18,0x59,0x01, 0x10,0x59,0x01, 0x01,0x59,0x32,
      0x01,0x49,0x5a, 0x10,0x10,0x10, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xad,0xad,0xad, 0x4a,0x71,0xb6, 0x64,0x58,0xd5, 0x84,0x50,0xe6,
      0xa4,0x51,0xad, 0xad,0x49,0x84, 0xb5,0x62,0x4a, 0x94,0x71,0x32,
      0x7b,0x72,0x2a, 0x5a,0x86,0x01, 0x38,0x8e,0x31, 0x31,0x8e,0x5a,
      0x39,0x8e,0x8d, 0x38,0x38,0x38, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xb6,0xb6,0xb6, 0x8c,0x9d,0xb5, 0x8d,0x8e,0xae, 0x9c,0x8e,0xbc,
      0xa6,0x87,0xbc, 0xad,0x8d,0x9d, 0xae,0x96,0x8c, 0x9c,0x8f,0x7c,
      0x9c,0x9e,0x72, 0x94,0xa6,0x7c, 0x84,0xa7,0x7b, 0x7c,0x9d,0x84,
      0x73,0x96,0x8d, 0xde,0xde,0xde, 0x00,0x00,0x00, 0x00,0x00,0x00
   }},
   { "rgb", {
      0x6D,0x6D,0x6D, 0x00,0x24,0x92, 0x00,0x00,0xDB, 0x6D,0x49,0xDB,
      0x92,0x00,0x6D, 0xB6,0x00,0x6D, 0xB6,0x24,0x00, 0x92,0x49,0x00,
      0x6D,0x49,0x00, 0x24,0x49,0x00, 0x00,0x6D,0x24, 0x00,0x92,0x00,
      0x00,0x49,0x49, 0x00,0x00,0x00, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xB6,0xB6,0xB6, 0x00,0x6D,0xDB, 0x00,0x49,0xFF, 0x92,0x00,0xFF,
      0xB6,0x00,0xFF, 0xFF,0x00,0x92, 0xFF,0x00,0x00, 0xDB,0x6D,0x00,
      0x92,0x6D,0x00, 0x24,0x92,0x00, 0x00,0x92,0x00, 0x00,0xB6,0x6D,
      0x00,0x92,0x92, 0x24,0x24,0x24, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xFF,0xFF,0xFF, 0x6D,0xB6,0xFF, 0x92,0x92,0xFF, 0xDB,0x6D,0xFF,
      0xFF,0x00,0xFF, 0xFF,0x6D,0xFF, 0xFF,0x92,0x00, 0xFF,0xB6,0x00,
      0xDB,0xDB,0x00, 0x6D,0xDB,0x00, 0x00,0xFF,0x00, 0x49,0xFF,0xDB,
      0x00,0xFF,0xFF, 0x49,0x49,0x49, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xFF,0xFF,0xFF, 0xB6,0xDB,0xFF, 0xDB,0xB6,0xFF, 0xFF,0xB6,0xFF,
      0xFF,0x92,0xFF, 0xFF,0xB6,0xB6, 0xFF,0xDB,0x92, 0xFF,0xFF,0x49,
      0xFF,0xFF,0x6D, 0xB6,0xFF,0x49, 0x92,0xFF,0x6D, 0x49,0xFF,0xDB,
      0x92,0xDB,0xFF, 0x92,0x92,0x92, 0x00,0x00,0x00, 0x00,0x00,0x00
   }},
   { "yuv-v3", {
      0x66,0x66,0x66, 0x00,0x2A,0x88, 0x14,0x12,0xA7, 0x3B,0x00,0xA4,
      0x5C,0x00,0x7E, 0x6E,0x00,0x40, 0x6C,0x07,0x00, 0x56,0x1D,0x00,
      0x33,0x35,0x00, 0x0C,0x48,0x00, 0x00,0x52,0x00, 0x00,0x4C,0x18,
      0x00,0x3E,0x5B, 0x00,0x00,0x00, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xAD,0xAD,0xAD, 0x15,0x5F,0xD9, 0x42,0x40,0xFF, 0x75,0x27,0xFE,
      0xA0,0x1A,0xCC, 0xB7,0x1E,0x7B, 0xB5,0x31,0x20, 0x99,0x4E,0x00,
      0x6B,0x6D,0x00, 0x38,0x87,0x00, 0x0D,0x93,0x00, 0x00,0x8C,0x47,
      0x00,0x7A,0xA0, 0x00,0x00,0x00, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xFF,0xFF,0xFF, 0x64,0xB0,0xFF, 0x92,0x90,0xFF, 0xC6,0x76,0xFF,
      0xF2,0x6A,0xFF, 0xFF,0x6E,0xCC, 0xFF,0x81,0x70, 0xEA,0x9E,0x22,
      0xBC,0xBE,0x00, 0x88,0xD8,0x00, 0x5C,0xE4,0x30, 0x45,0xE0,0x82,
      0x48,0xCD,0xDE, 0x4F,0x4F,0x4F, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xFF,0xFF,0xFF, 0xC0,0xDF,0xFF, 0xD3,0xD2,0xFF, 0xE8,0xC8,0xFF,
      0xFA,0xC2,0xFF, 0xFF,0xC4,0xEA, 0xFF,0xCC,0xC5, 0xF7,0xD8,0xA5,
      0xE4,0xE5,0x94, 0xCF,0xEF,0x96, 0xBD,0xF4,0xAB, 0xB3,0xF3,0xCC,
      0xB5,0xEB,0xF2, 0xB8,0xB8,0xB8, 0x00,0x00,0x00, 0x00,0x00,0x00
   }},
   { "sony-cxa2025as", {
      0x58,0x58,0x58, 0x00,0x23,0x8C, 0x00,0x13,0x9B, 0x2D,0x05,0x85,
      0x5D,0x00,0x52, 0x7A,0x00,0x17, 0x7A,0x08,0x00, 0x5F,0x18,0x00,
      0x35,0x2A,0x00, 0x09,0x39,0x00, 0x00,0x3F,0x00, 0x00,0x3C,0x22,
      0x00,0x32,0x5D, 0x00,0x00,0x00, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xA1,0xA1,0xA1, 0x00,0x53,0xEE, 0x15,0x3C,0xFE, 0x60,0x28,0xE4,
      0xA9,0x1D,0x98, 0xD4,0x1E,0x41, 0xD2,0x2C,0x00, 0xAA,0x44,0x00,
      0x6C,0x5E,0x00, 0x2D,0x73,0x00, 0x00,0x7D,0x06, 0x00,0x78,0x52,
      0x00,0x69,0xA9, 0x00,0x00,0x00, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xFF,0xFF,0xFF, 0x1F,0xA5,0xFE, 0x5E,0x89,0xFE, 0xB5,0x72,0xFE,
      0xFE,0x65,0xF6, 0xFE,0x67,0x90, 0xFE,0x77,0x3C, 0xFE,0x93,0x08,
      0xC4,0xB2,0x00, 0x79,0xCA,0x10, 0x3A,0xD5,0x4A, 0x11,0xD1,0xA4,
      0x06,0xBF,0xFE, 0x42,0x42,0x42, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xFF,0xFF,0xFF, 0xA0,0xD9,0xFE, 0xBD,0xCC,0xFE, 0xE1,0xC2,0xFE,
      0xFE,0xBC,0xFB, 0xFE,0xBD,0xD0, 0xFE,0xC5,0xA9, 0xFE,0xD1,0x8E,
      0xE9,0xDE,0x86, 0xC7,0xE9,0x92, 0xA8,0xEE,0xB0, 0x95,0xEC,0xD9,
      0x91,0xE4,0xFE, 0xAC,0xAC,0xAC, 0x00,0x00,0x00, 0x00,0x00,0x00
   }},
   { "smooth-fbx", {
      0x6A,0x6D,0x6A, 0x00,0x13,0x80, 0x1E,0x00,0x8A, 0x39,0x00,0x7A,
      0x55,0x00,0x56, 0x5A,0x00,0x18, 0x4F,0x10,0x00, 0x3D,0x1C,0x00,
      0x25,0x32,0x00, 0x00,0x3D,0x00, 0x00,0x40,0x00, 0x00,0x39,0x24,
      0x00,0x2E,0x55, 0x00,0x00,0x00, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xB9,0xBC,0xB9, 0x18,0x50,0xC7, 0x4B,0x30,0xE3, 0x73,0x22,0xD6,
      0x95,0x1F,0xA9, 0x9D,0x28,0x5C, 0x98,0x37,0x00, 0x7F,0x4C,0x00,
      0x5E,0x64,0x00, 0x22,0x77,0x00, 0x02,0x7E,0x02, 0x00,0x76,0x45,
      0x00,0x6E,0x8A, 0x00,0x00,0x00, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xFF,0xFF,0xFF, 0x68,0xA6,0xFF, 0x8C,0x9C,0xFF, 0xB5,0x86,0xFF,
      0xD9,0x75,0xFD, 0xE3,0x77,0xB9, 0xE5,0x8D,0x68, 0xD4,0x9D,0x29,
      0xB3,0xAF,0x0C, 0x7B,0xC2,0x11, 0x55,0xCA,0x47, 0x46,0xCB,0x81,
      0x47,0xC1,0xC5, 0x4A,0x4D,0x4A, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xFF,0xFF,0xFF, 0xCC,0xEA,0xFF, 0xDD,0xDE,0xFF, 0xEC,0xDA,0xFF,
      0xF8,0xD7,0xFE, 0xFC,0xD6,0xF5, 0xFD,0xDB,0xCF, 0xF9,0xE7,0xB5,
      0xF1,0xF0,0xAA, 0xDA,0xFA,0xA9, 0xC9,0xFF,0xBC, 0xC3,0xFB,0xD7,
      0xC4,0xF6,0xF6, 0xBE,0xC1,0xBE, 0x00,0x00,0x00, 0x00,0x00,0x00
   }},
   { "nes-classic", {
      0x61,0x61,0x61, 0x00,0x00,0x88, 0x1F,0x0D,0x99, 0x37,0x13,0x79,
      0x56,0x12,0x60, 0x5D,0x00,0x10, 0x52,0x0E,0x00, 0x3A,0x23,0x08,
      0x21,0x35,0x0C, 0x0D,0x41,0x0E, 0x17,0x44,0x17, 0x00,0x3A,0x1F,
      0x00,0x2F,0x57, 0x00,0x00,0x00, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xAA,0xAA,0xAA, 0x0D,0x4D,0xC4, 0x4B,0x24,0xDE, 0x69,0x12,0xCF,
      0x90,0x14,0xAD, 0x9D,0x1C,0x48, 0x92,0x34,0x04, 0x73,0x50,0x05,
      0x5D,0x69,0x13, 0x16,0x7A,0x11, 0x13,0x80,0x08, 0x12,0x76,0x49,
      0x1C,0x66,0x91, 0x00,0x00,0x00, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xFC,0xFC,0xFC, 0x63,0x9A,0xFC, 0x8A,0x7E,0xFC, 0xB0,0x6A,0xFC,
      0xDD,0x6D,0xF2, 0xE7,0x71,0xAB, 0xE3,0x86,0x58, 0xCC,0x9E,0x22,
      0xA8,0xB1,0x00, 0x72,0xC1,0x00, 0x5A,0xCD,0x4E, 0x34,0xC2,0x8E,
      0x4F,0xBE,0xCE, 0x42,0x42,0x42, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xFC,0xFC,0xFC, 0xBE,0xD4,0xFC, 0xCA,0xCA,0xFC, 0xD9,0xC4,0xFC,
      0xEC,0xC1,0xFC, 0xFA,0xC3,0xE7, 0xF7,0xCE,0xC3, 0xE2,0xCD,0xA7,
      0xDA,0xDB,0x9C, 0xC8,0xE3,0x9E, 0xBF,0xE5,0xB8, 0xB2,0xEB,0xC8,
      0xB7,0xE5,0xEB, 0xAC,0xAC,0xAC, 0x00,0x00,0x00, 0x00,0x00,0x00
   }},
   { "wavebeam", {
      0x6B,0x6B,0x6B, 0x00,0x1B,0x88, 0x21,0x00,0x9A, 0x40,0x00,0x8C,
      0x60,0x00,0x67, 0x64,0x00,0x1E, 0x59,0x08,0x00, 0x48,0x16,0x00,
      0x28,0x36,0x00, 0x00,0x45,0x00, 0x00,0x49,0x08, 0x00,0x42,0x1D,
      0x00,0x36,0x59, 0x00,0x00,0x00, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xB4,0xB4,0xB4, 0x15,0x55,0xD3, 0x43,0x37,0xEF, 0x74,0x25,0xDF,
      0x9C,0x19,0xB9, 0xAC,0x0F,0x64, 0xAA,0x2C,0x00, 0x8A,0x4B,0x00,
      0x66,0x6B,0x00, 0x21,0x83,0x00, 0x00,0x8A,0x00, 0x00,0x81,0x44,
      0x00,0x76,0x91, 0x00,0x00,0x00, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xFF,0xFF,0xFF, 0x63,0xB2,0xFF, 0x7C,0x9C,0xFF, 0xC0,0x7D,0xFE,
      0xE9,0x77,0xFF, 0xF5,0x72,0xCD, 0xF4,0x88,0x6B, 0xDD,0xA0,0x29,
      0xBD,0xBD,0x0A, 0x89,0xD2,0x0E, 0x5C,0xDE,0x3E, 0x4B,0xD8,0x86,
      0x4D,0xCF,0xD2, 0x52,0x52,0x52, 0x00,0x00,0x00, 0x00,0x00,0x00,
      0xFF,0xFF,0xFF, 0xBC,0xDF,0xFF, 0xD2,0xD2,0xFF, 0xE1,0xC8,0xFF,
      0xEF,0xC7,0xFF, 0xFF,0xC3,0xE1, 0xFF,0xCA,0xC6, 0xF2,0xDA,0xAD,
      0xEB,0xE3,0xA0, 0xD2,0xED,0xA2, 0xBC,0xF4,0xB4, 0xB5,0xF1,0xCE,
      0xB6,0xEC,0xF1, 0xBF,0xBF,0xBF, 0x00,0x00,0x00, 0x00,0x00,0x00
   }}
};

#define NES_PALETTE_COUNT (sizeof(palettes) / sizeof(palettes[0]))

void setCustomPalette(uint8_t palette_idx) {
      if (palette_idx >= NES_PALETTE_COUNT) palette_idx = 0;
      memcpy(base_palette, palettes[palette_idx].rgb, sizeof(base_palette));
      FCEUI_SetPaletteArray(base_palette);
}

void FCEUD_PrintError(char *c)
{
    printf("%s", c);
}

void FCEUD_DispMessage(enum retro_log_level level, unsigned duration, const char *str)
{
    printf("%s", str);
}

void FCEUD_Message(char *s)
{
    printf("%s", s);
}

static bool SaveState(char *pathName)
{
    if (ACTIVE_FILE->save_size > 0) {
#if OFF_SAVESTATE==1
        if (strcmp(pathName,"1") == 0) {
            // Save in common save slot (during a power off)
            memstream_set_buffer((uint8_t*)&__OFFSAVEFLASH_START__, (uint64_t)ACTIVE_FILE->save_size);
            FCEUSS_Save_Mem();
        } else {
#endif
            memstream_set_buffer((uint8_t*)ACTIVE_FILE->save_address, (uint64_t)ACTIVE_FILE->save_size);
            FCEUSS_Save_Mem();
            odroid_settings_rom_save_time_set(ACTIVE_FILE->id, rg_rtc_pack_now());
            odroid_settings_commit();
#if OFF_SAVESTATE==1
        }
#endif
    }
    return true;
}

// TODO: Expose properly
extern int nes_state_load(uint8_t* flash_ptr, size_t size);

static bool LoadState(char *pathName)
{
    memstream_set_buffer((uint8_t*)ACTIVE_FILE->save_address, ACTIVE_FILE->save_size);
    FCEUSS_Load_Mem();
    return true;
}

unsigned dendy = 0;

static uint16_t palette565[256] __attribute__((section(".nes_dtcm")));

#define RED_SHIFT 11
#define GREEN_SHIFT 5
#define BLUE_SHIFT 0
#define RED_EXPAND 3
#define GREEN_EXPAND 2
#define BLUE_EXPAND 3
#define BUILD_PIXEL_RGB565(R,G,B) (((int) ((R)&0x1f) << RED_SHIFT) | ((int) ((G)&0x3f) << GREEN_SHIFT) | ((int) ((B)&0x1f) << BLUE_SHIFT))

void FCEUD_SetPalette(uint8_t index, uint8_t r, uint8_t g, uint8_t b)
{
    palette565[index] = BUILD_PIXEL_RGB565(r >> RED_EXPAND, g >> GREEN_EXPAND, b >> BLUE_EXPAND);
}

static void nesInputUpdate(odroid_gamepad_state_t *joystick)
{
    uint8_t input_buf  = 0;
    if (joystick->values[ODROID_INPUT_LEFT]) {
        input_buf |= JOY_LEFT;
    }
    if (joystick->values[ODROID_INPUT_RIGHT]) {
        input_buf |= JOY_RIGHT;
    }
    if (joystick->values[ODROID_INPUT_UP]) {
        input_buf |= JOY_UP;
    }
    if (joystick->values[ODROID_INPUT_DOWN]) {
        input_buf |= JOY_DOWN;
    }
    if (!nes_swap_ab) {
        if (joystick->values[ODROID_INPUT_A]) input_buf |= JOY_A;
        if (joystick->values[ODROID_INPUT_B]) input_buf |= JOY_B;
    } else {
        if (joystick->values[ODROID_INPUT_A]) input_buf |= JOY_B;
        if (joystick->values[ODROID_INPUT_B]) input_buf |= JOY_A;
    }
    // Game / Time buttons on Zelda G&W:
    //   mode 1 (default): Dedicated NES Turbo-A / Turbo-B hold buttons!
    //   mode 0          : Classic Start / Select mirror
    if (odroid_settings_nes_gametime_mode_get() != 0) {
        bool pulse = common_turbo_is_active();
        if (joystick->values[ODROID_INPUT_START] && pulse) {
            input_buf |= JOY_A;
        }
        if (joystick->values[ODROID_INPUT_SELECT] && pulse) {
            input_buf |= JOY_B;
        }
    } else {
        if (joystick->values[ODROID_INPUT_START]) {
            input_buf |= JOY_START;
        }
        if (joystick->values[ODROID_INPUT_SELECT]) {
            input_buf |= JOY_SELECT;
        }
    }
    // Start button on Zelda G&W
    if (joystick->values[ODROID_INPUT_X]) {
        input_buf |= JOY_START;
    }
    // Select button on Zelda G&W
    if (joystick->values[ODROID_INPUT_Y]) {
        input_buf |= JOY_SELECT;
    }
    fceu_joystick = input_buf;
}

/* Fast exact 50/50 RGB565 blend (0 LUT masks, 3 ARM ALU ops) */
static inline uint32_t mix50_565(uint32_t a, uint32_t b) {
    return (a & b) + (((a ^ b) & 0xF7DEu) >> 1);
}

/* No scaling: direct 32-bit posted writes to Normal Non-Cacheable RAM_UC */
static void blit_normal(uint8_t *src, uint16_t *framebuffer) {
    const uint16_t *pal = palette565;
    uint32_t width  = NES_WIDTH - (crop_overscan_h ? 16u : 0u);
    uint32_t height = NES_HEIGHT - (crop_overscan_v ? 16u : 0u);
    uint32_t incr   = crop_overscan_h ? 16u : 0u;
    uint32_t offset_x = ((GW_LCD_WIDTH - NES_WIDTH) / 2u) + (crop_overscan_h ? 8u : 0u);
    uint32_t offset_y = crop_overscan_v ? 8u : 0u;
    src += (crop_overscan_v ? (NES_WIDTH * 8u) : 0u) + (crop_overscan_h ? 8u : 0u);

    for (uint32_t y = 0; y < height; y++, src += incr) {
        uint32_t *dst32 = (uint32_t *)&framebuffer[(y + offset_y) * GW_LCD_WIDTH + offset_x];
        for (uint32_t x = 0; x < width; x += 4) {
            uint32_t s = *(const uint32_t *)src;
            src += 4;
            dst32[0] = (uint32_t)pal[s & 0xFFu] | ((uint32_t)pal[(s >> 8) & 0xFFu] << 16);
            dst32[1] = (uint32_t)pal[(s >> 16) & 0xFFu] | ((uint32_t)pal[s >> 24] << 16);
            dst32 += 2;
        }
    }
}

static void screen_blit_nn(uint8_t *src, uint16_t *framebuffer)
{
    const uint16_t *pal = palette565;
    uint32_t w1 = NES_WIDTH - (crop_overscan_h ? 16u : 0u);
    uint32_t h1 = NES_HEIGHT - (crop_overscan_v ? 16u : 0u);
    uint32_t w2 = GW_LCD_WIDTH;
    uint32_t h2 = GW_LCD_HEIGHT;
    uint32_t src_x_offset = crop_overscan_h ? 8u : 0u;
    uint32_t src_y_offset = crop_overscan_v ? 8u : 0u;
    uint32_t x_ratio = ((w1 << 16) / w2) + 1u;
    uint32_t y_ratio = ((h1 << 16) / h2) + 1u;

    for (uint32_t i = 0; i < h2; i++) {
        uint32_t y2 = (i * y_ratio) >> 16;
        const uint8_t *src_row = &src[((y2 + src_y_offset) * NES_WIDTH) + src_x_offset];
        uint32_t *dst32 = (uint32_t *)&framebuffer[i * w2];
        uint32_t xacc = 0;
        for (uint32_t j = 0; j < w2; j += 2) {
            uint32_t p0 = pal[src_row[xacc >> 16]]; xacc += x_ratio;
            uint32_t p1 = pal[src_row[xacc >> 16]]; xacc += x_ratio;
            *dst32++ = p0 | (p1 << 16);
        }
    }
}

static void blit_nearest(uint8_t *src, uint16_t *framebuffer)
{
    const uint16_t *pal = palette565;
    uint32_t w1 = NES_WIDTH - (crop_overscan_h ? 16u : 0u);
    uint32_t h2 = GW_LCD_HEIGHT - (crop_overscan_v ? 16u : 0u);
    uint32_t src_x_offset = crop_overscan_h ? 8u : 0u;
    uint32_t dst_x_offset = crop_overscan_h ? 10u : 0u;
    uint32_t y_offset = crop_overscan_v ? 8u : 0u;

    /* 4 -> 5 nearest (8 input bytes -> 10 pixels = 5 direct 32-bit posted stores) */
    for (uint32_t y = y_offset; y < h2; y++) {
        const uint32_t *src32 = (const uint32_t *)&src[y * NES_WIDTH + src_x_offset];
        uint32_t *dst32 = (uint32_t *)&framebuffer[y * GW_LCD_WIDTH + dst_x_offset];
        for (uint32_t x = 0; x < w1; x += 8) {
            uint32_t s0 = src32[0];
            uint32_t s1 = src32[1];
            src32 += 2;
            uint32_t p0 = pal[s0 & 0xFFu];
            uint32_t p1 = pal[(s0 >> 8) & 0xFFu];
            uint32_t p2 = pal[(s0 >> 16) & 0xFFu];
            uint32_t p3 = pal[s0 >> 24];
            uint32_t p4 = pal[s1 & 0xFFu];
            uint32_t p5 = pal[(s1 >> 8) & 0xFFu];
            uint32_t p6 = pal[(s1 >> 16) & 0xFFu];
            uint32_t p7 = pal[s1 >> 24];
            dst32[0] = p0 | (p1 << 16);
            dst32[1] = p2 | (p3 << 16);
            dst32[2] = p3 | (p4 << 16);
            dst32[3] = p5 | (p6 << 16);
            dst32[4] = p7 | (p7 << 16);
            dst32 += 5;
        }
    }
}

static void blit_4to5(uint8_t *src, uint16_t *framebuffer) {
    const uint16_t *pal = palette565;
    uint32_t w1 = NES_WIDTH - (crop_overscan_h ? 16u : 0u);
    uint32_t h2 = GW_LCD_HEIGHT - (crop_overscan_v ? 16u : 0u);
    uint32_t src_x_offset = crop_overscan_h ? 8u : 0u;
    uint32_t dst_x_offset = crop_overscan_h ? 10u : 0u;
    uint32_t y_offset = crop_overscan_v ? 8u : 0u;

    /* 4 -> 5 filtered (8 input bytes -> 10 pixels = 5 direct 32-bit posted stores) */
    for (uint32_t y = y_offset; y < h2; y++) {
        const uint32_t *src32 = (const uint32_t *)&src[y * NES_WIDTH + src_x_offset];
        uint32_t *dst32 = (uint32_t *)&framebuffer[y * GW_LCD_WIDTH + dst_x_offset];
        for (uint32_t x = 0; x < w1; x += 8) {
            uint32_t s0 = src32[0];
            uint32_t s1 = src32[1];
            src32 += 2;

            uint32_t p0 = pal[s0 & 0xFFu];
            uint32_t p1 = pal[(s0 >> 8) & 0xFFu];
            uint32_t p2 = pal[(s0 >> 16) & 0xFFu];
            uint32_t p3 = pal[s0 >> 24];
            uint32_t o1 = mix50_565(p0, mix50_565(p0, p1));
            uint32_t o2 = mix50_565(p1, p2);
            uint32_t o3 = mix50_565(p2, mix50_565(p2, p3));

            uint32_t p4 = pal[s1 & 0xFFu];
            uint32_t p5 = pal[(s1 >> 8) & 0xFFu];
            uint32_t p6 = pal[(s1 >> 16) & 0xFFu];
            uint32_t p7 = pal[s1 >> 24];
            uint32_t o6 = mix50_565(p4, mix50_565(p4, p5));
            uint32_t o7 = mix50_565(p5, p6);
            uint32_t o8 = mix50_565(p6, mix50_565(p6, p7));

            dst32[0] = p0 | (o1 << 16);
            dst32[1] = o2 | (o3 << 16);
            dst32[2] = p3 | (p4 << 16);
            dst32[3] = o6 | (o7 << 16);
            dst32[4] = o8 | (p7 << 16);
            dst32 += 5;
        }
    }
}

static void blit_5to6(uint8_t *src, uint16_t *framebuffer) {
    const uint16_t *pal = palette565;
    int w1_adjusted = NES_WIDTH - 4 - (crop_overscan_h ? 16 : 0);
    int h2 = GW_LCD_HEIGHT - (crop_overscan_v ? 16 : 0);
    int dst_x_offset = (WIDTH - 307) / 2 + (crop_overscan_h ? 9 : 0);
    int src_x_offset = crop_overscan_h ? 8 : 0;
    uint32_t y_offset = crop_overscan_v ? 8u : 0u;

    /* 5 -> 6 filtered: 3 direct 32-bit posted writes per 5 source pixels */
    for (int y = (int)y_offset; y < h2; y++) {
        const uint8_t *src_row = &src[y * NES_WIDTH + src_x_offset];
        uint16_t *dest_row = &framebuffer[y * WIDTH + dst_x_offset];
        int x_src = 0;
        for (; x_src < w1_adjusted; x_src += 5, dest_row += 6) {
            uint32_t p0 = pal[src_row[x_src]];
            uint32_t p1 = pal[src_row[x_src + 1]];
            uint32_t p2 = pal[src_row[x_src + 2]];
            uint32_t p3 = pal[src_row[x_src + 3]];
            uint32_t p4 = pal[src_row[x_src + 4]];

            uint32_t o1 = mix50_565(p1, mix50_565(p0, p1));
            uint32_t o2 = mix50_565(p1, p2);
            uint32_t o3 = mix50_565(p2, p3);
            uint32_t o4 = mix50_565(p3, mix50_565(p3, p4));

            uint32_t *d32 = (uint32_t *)dest_row;
            d32[0] = p0 | (o1 << 16);
            d32[1] = o2 | (o3 << 16);
            d32[2] = o4 | (p4 << 16);
        }
        dest_row[0] = pal[src_row[x_src]];
    }
}

static void blit(uint8_t *src, uint16_t *framebuffer)
{
    odroid_display_scaling_t scaling = odroid_display_get_scaling_mode();
    odroid_display_filter_t filtering = odroid_display_get_filter_mode();

    switch (scaling) {
    case ODROID_DISPLAY_SCALING_OFF:
        // Full height, borders on the side
        blit_normal(src, framebuffer);
        break;
    case ODROID_DISPLAY_SCALING_FIT:
        // Full height and width, with cropping removal
        screen_blit_nn(src, framebuffer);
        break;
    case ODROID_DISPLAY_SCALING_FULL:
        // full height, full width
        if (filtering == ODROID_DISPLAY_FILTER_OFF) {
            blit_nearest(src, framebuffer);
        } else {
            blit_4to5(src, framebuffer);
        }
        break;
    case ODROID_DISPLAY_SCALING_CUSTOM:
        // full height, almost full width
        blit_5to6(src, framebuffer);
        break;
    default:
        printf("Unknown scaling mode %d\n", scaling);
        assert(!"Unknown scaling mode");
        break;
    }
    common_ingame_overlay();
}

static void update_sound_nes(int32_t *sound, uint16_t size) {
    if (common_emu_sound_loop_is_muted()) {
        return;
    }

    int32_t factor = common_emu_sound_get_volume();
    int16_t* sound_buffer = audio_get_active_buffer();
    uint16_t sound_buffer_length = audio_get_buffer_length();

    // Write to DMA buffer and lower the volume accordingly
    for (int i = 0; i < sound_buffer_length; i++) {
        int32_t sample = sound[i];
        sound_buffer[i] = ((sample * factor) >> 8) & 0xFFFF;
    }
}

static size_t nes_getromdata(unsigned char **data)
{
    /* src pointer to the ROM data in the external flash (raw or LZ4) */
    const unsigned char *src = ROM_DATA;
    unsigned char *dest = (unsigned char *)&_NES_FCEU_ROM_UNPACK_BUFFER;
    uint32_t available_size = (uint32_t)&_NES_FCEU_ROM_UNPACK_BUFFER_SIZE;

    wdog_refresh();
    if(strcmp(ROM_EXT, "lzma") == 0){
        size_t n_decomp_bytes;
        n_decomp_bytes = lzma_inflate(dest, available_size, src, ROM_DATA_LENGTH);
        *data = dest;
        ram_start = (uint32_t)dest + n_decomp_bytes;
        return n_decomp_bytes;
    }
    else
    {
#ifdef FCEU_LOW_RAM
        // FDS disks has to be stored in ram for games
        // that wants to write to the disk
        if (ROM_DATA_LENGTH <= 262000) {
            memcpy(dest, ROM_DATA, ROM_DATA_LENGTH);
            *data = (unsigned char *)dest;
            ram_start = (uint32_t)dest + ROM_DATA_LENGTH;
        } else 
#endif
        {
            *data = (unsigned char *)ROM_DATA;
            ram_start = (uint32_t)dest;
        }

        return ROM_DATA_LENGTH;
    }
}

static void nes_sync_rom_cfg(void)
{
    if (!ACTIVE_FILE) return;
    rom_config_t *rc = odroid_settings_rom_get(ACTIVE_FILE->id);
    if (!rc) return;
    rc->video_cfg = (uint8_t)((rc->video_cfg & ~0x0Fu) | (palette_index & 0x0Fu));
    rc->nes_oc_mode = overclocking_type;
    if (crop_overscan_v)      rc->flags |= ROM_FLAG_OVERSCAN_V;
    else                      rc->flags &= (uint16_t)~ROM_FLAG_OVERSCAN_V;
    if (crop_overscan_h)      rc->flags |= ROM_FLAG_OVERSCAN_H;
    else                      rc->flags &= (uint16_t)~ROM_FLAG_OVERSCAN_H;
    if (disable_sprite_limit) rc->flags |= ROM_FLAG_SPRITE_LIMIT;
    else                      rc->flags &= (uint16_t)~ROM_FLAG_SPRITE_LIMIT;
    if (nes_perf_hud)         rc->flags |= ROM_FLAG_PERF_HUD;
    else                      rc->flags &= (uint16_t)~ROM_FLAG_PERF_HUD;
    if (nes_swap_ab)          rc->flags |= ROM_FLAG_SWAP_AB;
    else                      rc->flags &= (uint16_t)~ROM_FLAG_SWAP_AB;
}

uint8_t nes_fe_get_palette(void) { return palette_index; }
void nes_fe_set_palette(uint8_t idx) {
    if (idx >= NES_PALETTE_COUNT) idx = 0;
    palette_index = idx;
    setCustomPalette(palette_index);
    nes_sync_rom_cfg();
}
uint8_t nes_fe_get_palette_count(void) { return (uint8_t)NES_PALETTE_COUNT; }
const char *nes_fe_get_palette_name(uint8_t idx) {
    return (idx < NES_PALETTE_COUNT) ? palettes[idx].name : palettes[0].name;
}
bool nes_fe_get_overscan_v(void) { return crop_overscan_v; }
void nes_fe_set_overscan_v(bool on) { crop_overscan_v = on; nes_sync_rom_cfg(); }
bool nes_fe_get_overscan_h(void) { return crop_overscan_h; }
void nes_fe_set_overscan_h(bool on) { crop_overscan_h = on; nes_sync_rom_cfg(); }
bool nes_fe_get_sprite_limit(void) { return disable_sprite_limit; }
void nes_fe_set_sprite_limit(bool on) {
    disable_sprite_limit = on;
    FCEUI_DisableSpriteLimitation(disable_sprite_limit);
    nes_sync_rom_cfg();
}
uint8_t nes_fe_get_cpu_oc(void) { return overclocking_type; }
static void update_overclocking(uint8_t oc_profile);
void nes_fe_set_cpu_oc(uint8_t mode) {
    if (mode > 2u) mode = 0u;
    overclocking_type = mode;
    update_overclocking(overclocking_type);
    nes_sync_rom_cfg();
}
bool nes_fe_get_perf_hud(void) { return nes_perf_hud; }
void nes_fe_set_perf_hud(bool on) { nes_perf_hud = on; nes_sync_rom_cfg(); }
bool nes_fe_get_swap_ab(void) { return nes_swap_ab; }
void nes_fe_set_swap_ab(bool swap) { nes_swap_ab = swap; nes_sync_rom_cfg(); }
bool nes_fe_is_mapper85(void) { return nes_is_mapper85; }
void nes_fe_mark_audio_rate_dirty(void) { nes_rate_dirty = true; }
void nes_fe_reset_game(void) {
    FCEUI_ResetNES();
#if CHEAT_CODES == 1
    update_cheats_nes_fceu();
#endif
}

static void update_overclocking(uint8_t oc_profile)
{
    switch (oc_profile) {
        case 0: // No overclocking
            skip_7bit_overclocking = 1;
            extrascanlines         = 0;
            vblankscanlines        = 0;
            overclock_enabled      = 0;
            break;
        case 1: // 2x-Postrender
            skip_7bit_overclocking = 1;
            extrascanlines         = 266;
            vblankscanlines        = 0;
            overclock_enabled      = 1;
            break;
        case 2: // 2x-VBlank
            skip_7bit_overclocking = 1;
            extrascanlines         = 0;
            vblankscanlines        = 266;
            overclock_enabled      = 1;
            break;
    }
}

#if CHEAT_CODES == 1
static int checkGG(char c)
{
   static const char lets[16] = { 'A', 'P', 'Z', 'L', 'G', 'I', 'T', 'Y', 'E', 'O', 'X', 'U', 'K', 'S', 'V', 'N' };
   int x;

   for (x = 0; x < 16; x++)
      if (lets[x] == toupper(c))
         return 1;
   return 0;
}

static int GGisvalid(const char *code)
{
   size_t len = strlen(code);
   uint32 i;

   if (len != 6 && len != 8)
      return 0;

   for (i = 0; i < len; i++)
      if (!checkGG(code[i]))
         return 0;
   return 1;
}

static void apply_cheat_code(const char *cheatcode) {
    if (!cheatcode || !cheatcode[0]) return;
    char temp[256];
    snprintf(temp, sizeof(temp), "%s", cheatcode);
    char *codepart = strtok(temp, "+,;._ ");

    while (codepart) {
        uint16 a = 0;
        uint8  v = 0;
        int    c = -1;
        int    type = 1;
        size_t codepart_len = strlen(codepart);

        if ((codepart_len == 7u) && (codepart[4] == ':')) {
            /* Raw code in xxxx:xx format */
            codepart[4] = '\0';
            a = (uint16)strtoul(codepart, NULL, 16);
            v = (uint8)strtoul(codepart + 5, NULL, 16);
            c = -1;
            /* RAM & WRAM ($0000-$7FFF) use periodic write; ROM ($8000-$FFFF) uses read substitution */
            type = (a < 0x8000u) ? 0 : 1;
            FCEUI_AddCheat(NULL, a, v, c, type);
        } else if ((codepart_len == 10u) && (codepart[4] == '?') && (codepart[7] == ':')) {
            /* Raw code in xxxx?cc:vv format */
            codepart[4] = '\0';
            codepart[7] = '\0';
            a = (uint16)strtoul(codepart, NULL, 16);
            c = (int)strtoul(codepart + 5, NULL, 16);
            v = (uint8)strtoul(codepart + 8, NULL, 16);
            type = (a < 0x8000u) ? 0 : 1;
            FCEUI_AddCheat(NULL, a, v, c, type);
        } else if (GGisvalid(codepart) && FCEUI_DecodeGG(codepart, &a, &v, &c)) {
            FCEUI_AddCheat(NULL, a, v, c, 1);
        } else if (FCEUI_DecodePAR(codepart, &a, &v, &c, &type)) {
            FCEUI_AddCheat(NULL, a, v, c, type);
        }
        codepart = strtok(NULL, "+,;._ ");
    }
}

void update_cheats_nes_fceu(void) {
    FCEU_ResetCheats();
    if (ACTIVE_FILE != NULL) {
        for (int i = 0; i < MAX_CHEAT_CODES && i < ACTIVE_FILE->cheat_count; i++) {
            if (odroid_settings_ActiveGameGenieCodes_is_enabled(ACTIVE_FILE->id, i)) {
                apply_cheat_code(ACTIVE_FILE->cheat_codes[i]);
            }
        }
    }
}
#else
void update_cheats_nes_fceu(void) {}
#endif

static void nes_repaint_menu_bg(void)
{
    blit(nes_framebuffer, lcd_get_active_buffer());
}

int app_main_nes_fceu(uint8_t load_state, uint8_t start_paused, uint8_t save_slot)
{
    uint8_t *rom_data;
    uint32_t rom_size;
    bool drawFrame;
    uint8_t *gfx;
    int32_t ssize = 0;

    uint32_t sndsamplerate = NES_FREQUENCY_24K;
    odroid_gamepad_state_t joystick;

    /* Load per-ROM persistent preferences */
    odroid_settings_rom_ensure_init(ACTIVE_FILE->id, false, 0u);
    rom_config_t *rc = odroid_settings_rom_get(ACTIVE_FILE->id);
    if (rc) {
        palette_index        = (uint8_t)(rc->video_cfg & 0x0Fu);
        if (palette_index >= NES_PALETTE_COUNT) palette_index = 0;
        crop_overscan_v      = (rc->flags & ROM_FLAG_OVERSCAN_V)   != 0u;
        crop_overscan_h      = (rc->flags & ROM_FLAG_OVERSCAN_H)   != 0u;
        disable_sprite_limit = (rc->flags & ROM_FLAG_SPRITE_LIMIT) != 0u;
        nes_perf_hud         = (rc->flags & ROM_FLAG_PERF_HUD)     != 0u;
        nes_swap_ab          = (rc->flags & ROM_FLAG_SWAP_AB)      != 0u;
        overclocking_type    = (rc->nes_oc_mode <= 2u) ? rc->nes_oc_mode : 0u;
    } else {
        palette_index = 0;
        crop_overscan_v = false;
        crop_overscan_h = false;
        disable_sprite_limit = false;
        nes_perf_hud = false;
        nes_swap_ab = false;
        overclocking_type = 0;
    }
    nes_sound_muted_state = false;
    nes_rate_dirty = false;
    nes_hud_tick = 0;
    nes_hud_buf[0] = '\0';

    lcd_clear_buffers();
    common_emu_frame_loop_reset();

    if (start_paused) {
        common_emu_state.pause_after_frames = 2;
    } else {
        common_emu_state.pause_after_frames = 0;
    }

    XBuf = nes_framebuffer;

    FCEUI_Initialize();

    rom_size = nes_getromdata(&rom_data);
    FCEUGI *gameInfo = FCEUI_LoadGame(ACTIVE_FILE->name, rom_data, rom_size,
                                     NULL);

    PowerNES();
    setCustomPalette(palette_index);
    update_overclocking(overclocking_type);
    FCEUI_DisableSpriteLimitation(disable_sprite_limit);

    FCEUI_SetInput(0, SI_GAMEPAD, &fceu_joystick, 0);
    FCEUI_DisableFourScore(1);

    // If mapper is 85 (with YM2413 FM sound), use 18kHz; otherwise honor Eco 24kHz / HQ 48kHz
    nes_is_mapper85 = (gameInfo->type == GIT_CART) && (iNESCart.mapper == 85);
    if (nes_is_mapper85) {
        sndsamplerate = NES_FREQUENCY_18K;
    } else {
        sndsamplerate = odroid_settings_nes_audio_rate_get() ? NES_FREQUENCY_48K : NES_FREQUENCY_24K;
    }
    nes_active_rate = sndsamplerate;

    /* Initialize sound variables at active rate once so soundtsinc is valid before any LoadState */
    FCEUI_Sound(sndsamplerate);
    FCEUI_SetSoundVolume(150);

    odroid_system_init(APPID_NES, sndsamplerate);
    odroid_system_emu_init(&LoadState, &SaveState, NULL);

    if (FSettings.PAL) {
        lcd_set_refresh_rate(50);
        common_emu_state.frame_time_10us = (uint16_t)(100000 / 50 + 0.5f);
        samplesPerFrame = sndsamplerate / 50;
    } else {
        lcd_set_refresh_rate(60);
        common_emu_state.frame_time_10us = (uint16_t)(100000 / 60 + 0.5f);
        samplesPerFrame = sndsamplerate / 60;
    }

    // Init Sound (stays powered down with PLL2 OFF if volume == 0)
    audio_start_playing(samplesPerFrame);
    if (odroid_audio_volume_get() == 0) {
        nes_sound_muted_state = true;
        FCEUI_Sound(0);
    }

    AddExState(&gnw_save_data, ~0, 0, 0);

    if (load_state) {
#if OFF_SAVESTATE==1
        if (save_slot == 1) {
            // Load from common save slot if needed
            memstream_set_buffer((uint8_t*)&__OFFSAVEFLASH_START__, ACTIVE_FILE->save_size);
            FCEUSS_Load_Mem();
        } else {
#endif
        LoadState("");
#if OFF_SAVESTATE==1
        }
#endif
        // Update local settings
        setCustomPalette(palette_index);
        update_overclocking(overclocking_type);
        FCEUI_DisableSpriteLimitation(disable_sprite_limit);
#if defined(ENABLE_NES_FDS) && (ENABLE_NES_FDS == 1)
        bool inserted = FCEU_FDSIsDiskInserted();
        if (inserted) {
            allow_swap_disk = false;
        } else {
            allow_swap_disk = true;
        }
#endif
    }

#if CHEAT_CODES == 1
    update_cheats_nes_fceu();
#endif

    /* Start NES smoothly at P2 160 MHz VOS2; Auto-DVFS settles to P0/P1 (64/88 MHz VOS3) */
    common_emu_dvfs_reset(POWER_TIER_P2_144M);

    while(1) {
        wdog_refresh();

        drawFrame = common_emu_frame_loop();

        odroid_input_read_gamepad(&joystick);
        common_emu_input_loop(&joystick, NULL, &nes_repaint_menu_bg);
        common_emu_input_loop_handle_turbo(&joystick);

        /* Apply runtime 24kHz <-> 48kHz audio rate toggle cleanly */
        if (nes_rate_dirty && !nes_is_mapper85) {
            nes_rate_dirty = false;
            nes_active_rate = odroid_settings_nes_audio_rate_get() ? NES_FREQUENCY_48K : NES_FREQUENCY_24K;
            samplesPerFrame = nes_active_rate / (FSettings.PAL ? 50 : 60);
            audio_set_configured_frequency(nes_active_rate);
            audio_start_playing(samplesPerFrame);
            FCEUI_Sound(nes_sound_muted_state ? 0 : nes_active_rate);
        }

        /* Sync NES zero-decode mute state with hardware volume/mute */
        bool is_muted = common_emu_sound_loop_is_muted();
        if (is_muted != nes_sound_muted_state) {
            nes_sound_muted_state = is_muted;
            FCEUI_Sound(is_muted ? 0 : nes_active_rate);
        }

        common_emu_clear_dwt_cycles();

        nesInputUpdate(&joystick);

        if (nes_sound_muted_state) {
            /* Zero-decode mute: DoSQ1..DoPCM are Dummyfunc, skip FlushEmulateSound/SexyFilter */
            FCEU_UpdateInput();
#if CHEAT_CODES == 1
            FCEU_ApplyPeriodicCheats();
#endif
            FCEUPPU_Loop(!drawFrame);
            timestampbase += timestamp;
            timestamp = 0;
            sound_timestamp = 0;
            gfx = drawFrame ? XBuf : NULL;
            ssize = 0;
        } else {
            FCEUI_Emulate(&gfx, &sound, &ssize, !drawFrame);
        }

        if (drawFrame)
        {
            nes_repaint_menu_bg();
        }

        if (!nes_sound_muted_state) {
            update_sound_nes(sound, ssize);
        }

        /* Capture true emu + blit + audio cycles BEFORE optional Perf HUD overlay so HUD never biases DVFS */
        uint32_t busy_cycles = common_emu_get_dwt_cycles();

        if (drawFrame) {
            if (nes_perf_hud) {
                if ((nes_hud_tick++ & 7u) == 0u || nes_hud_buf[0] == '\0') {
                    const char *aud = nes_sound_muted_state ? "MUTE" :
                                      (nes_active_rate == NES_FREQUENCY_48K ? "48k" :
                                       (nes_active_rate == NES_FREQUENCY_24K ? "24k" : "18k"));
                    snprintf(nes_hud_buf, sizeof(nes_hud_buf), "NES %uM V%u C:%u%% W:%u%% %s",
                             (unsigned)power_get_sysclk_mhz(),
                             (unsigned)power_get_vos_level(),
                             (unsigned)common_emu_dvfs_get_busy_pct(),
                             (unsigned)common_cpumon_get_wfi_pct(), aud);
                }
                odroid_overlay_draw_perf_hud(nes_hud_buf);
            }
            lcd_swap();
        }

        common_emu_sound_sync(false);

        common_emu_dvfs_update(busy_cycles, !drawFrame, POWER_TIER_P0_64M,
                               overclocking_type ? POWER_TIER_P4_280M : POWER_TIER_P3_224M);
    }

    return 0;
}

#endif