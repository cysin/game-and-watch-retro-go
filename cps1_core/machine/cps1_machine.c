/*
 * CPS1 Core Machine, Memory Bus, AXI SRAM Cache Manager, SaveState, & Live Cheats
 */

#include <string.h>
#include <stdlib.h>
#include "cps1.h"
#include "../cpu/m68k_tcm/c68k.h"
#include "../cpu/cz80_lean/cz80.h"
#include "../sound/ym2151_mono.h"
#include "../sound/okim6295_mono.h"
#include "../sound/qsound_mono.h"

/* ============================================================================
 * Main Machine RAM (placed in AXI RAM_EMU overlay BSS)
 * ========================================================================== */

uint8_t                  cps1_ram[0x10000];       /* 64 KB M68K WRAM @ 0xFF0000 */
uint16_t                 cps1_gfxram[0x18000];    /* 192 KB GFXRAM   @ 0x900000 */
uint16_t                 cps1_output[0x80];       /* 256 B CPS-A/B registers    */
static uint8_t           cps1_z80_ram[0x2000];    /* 8 KB: 2KB std Z80 RAM or 2x4KB QSound shared RAM */

const cps1_xip_header_t *cps1_hdr      = NULL;
const uint8_t           *cps1_xip_base = NULL;

/* Cached / XIP region pointers */
static const uint8_t *cpu1_rom;
static uint32_t       cpu1_size;
static const uint8_t *cpu2_rom;       /* Cached in AXI SRAM when free_ram permits! */
static uint32_t       cpu2_size;
static const uint8_t *cpu2_op_rom;    /* 32 KB Kabuki decrypted opcodes (cached in AXI SRAM!) */
static const uint8_t *user1_rom;      /* 32 KB raw Z80 ROM for QSound 68K 0xF00000 check */
static const uint8_t *sound1_rom;     /* OKI ADPCM (cached in AXI SRAM!) or QSound PCM (XIP) */
static uint32_t       sound1_size;
static const uint8_t *z80_bank_ptr;
static uint32_t       z80_bank_off;

/* Hardware state */
static uint16_t port_val[4];
static uint8_t  dips[3];
static uint8_t  sound_latch;
static uint8_t  sound_fade_timer;
static uint8_t  ym_reg_latch;
static uint8_t  is_qsound;
static uint8_t  has_oki;
static uint8_t  is_12mhz;
static int32_t  dial0_cur;
static int32_t  dial0_base;
static uint32_t qsound_irq_acc;
static uint32_t frame_counter;
static uint32_t total_m68k_cycles;
static uint32_t total_z80_cycles;
static uint8_t  cps1_z80_mute_skip = 1;
static uint16_t cps1_vol_scale     = 256u;

void cps1_set_z80_mute_skip(int enable)
{
    cps1_z80_mute_skip = enable ? 1u : 0u;
}

void cps1_set_volume_scale(uint16_t factor)
{
    cps1_vol_scale = factor;
}

void cps1_set_dip(int bank, uint8_t val)
{
    if (bank >= 0 && bank < 3) {
        dips[bank] = val;
    }
}

uint8_t cps1_get_dip(int bank)
{
    return (bank >= 0 && bank < 3) ? dips[bank] : 0xffu;
}

void cps1_get_default_dips(uint8_t out[3])
{
    if (!out) return;
    if (cps1_hdr) {
        out[0] = cps1_hdr->default_dips[0] ? cps1_hdr->default_dips[0] : 0xffu;
        out[1] = cps1_hdr->default_dips[1] ? cps1_hdr->default_dips[1] : 0xffu;
        out[2] = cps1_hdr->default_dips[2] ? cps1_hdr->default_dips[2] : 0xffu;
    } else {
        out[0] = out[1] = out[2] = 0xffu;
    }
}

/* Audio mix scratch for YM2151 + OKI6295 mono output */
static int32_t  snd_mix_buf[512];

/* Live Cheat table */
typedef struct {
    uint32_t addr;
    uint16_t val;
    uint8_t  is_word;
    uint8_t  pad;
} cps1_cheat_entry_t;

static cps1_cheat_entry_t cheats[CPS1_MAX_ACTIVE_CHEATS];
static int                cheat_cnt = 0;

/* ============================================================================
 * Z80 Bankswitching
 * ========================================================================== */

static void z80_apply_bank(uint32_t byte_off)
{
    if (!cpu2_rom || cpu2_size == 0) return;
    if (byte_off + 0x4000u > cpu2_size) {
        byte_off = (cpu2_size >= 0x14000u) ? 0x10000u :
                   (cpu2_size >= 0xc000u)  ? 0x8000u  : 0u;
    }
    z80_bank_off = byte_off;
    z80_bank_ptr = cpu2_rom + byte_off;
    Cz80_Set_Fetch(&CZ80, 0x8000, 0xbfff, (uintptr_t)z80_bank_ptr);
}

static void z80_bankswitch_std(uint8_t data)
{
    if (cpu2_size <= 0x10000u) return;
    uint32_t len = cpu2_size - 0x10000u;
    uint32_t ofs = ((uint32_t)data * 0x4000u) & (len - 1u);
    z80_apply_bank(0x10000u + ofs);
}

static void z80_bankswitch_qsound(uint8_t data)
{
    uint32_t ofs = 0x10000u + (((uint32_t)data & 0x0fu) << 14);
    if (ofs >= cpu2_size) ofs = 0x10000u;
    z80_apply_bank(ofs);
}

/* ============================================================================
 * Z80 Memory Handlers
 * ========================================================================== */

static void ym2151_irq_callback(int irq)
{
    Cz80_Set_IRQ(&CZ80, 0, irq ? ASSERT_LINE : CLEAR_LINE);
}

static UINT8 z80_std_read8(UINT32 addr)
{
    addr &= 0xffffu;
    if (addr < 0x8000u)  return (addr < cpu2_size) ? cpu2_rom[addr] : 0xffu;
    if (addr < 0xc000u)  return z80_bank_ptr ? z80_bank_ptr[addr & 0x3fffu] : 0xffu;
    if (addr >= 0xd000u && addr < 0xd800u) return cps1_z80_ram[addr & 0x07ffu];

    switch (addr) {
    case 0xf001u: return ym2151_read_status();
    case 0xf002u: return has_oki ? okim6295_status_r() : 0u;
    case 0xf008u: return sound_latch;
    case 0xf00au: return sound_fade_timer;
    default:      return 0u;
    }
}

static void z80_std_write8(UINT32 addr, UINT8 data)
{
    addr &= 0xffffu;
    if (addr >= 0xd000u && addr < 0xd800u) {
        cps1_z80_ram[addr & 0x07ffu] = data;
        return;
    }
    switch (addr) {
    case 0xf000u: ym_reg_latch = data; break;
    case 0xf001u: ym2151_write_reg(ym_reg_latch, data); break;
    case 0xf002u: if (has_oki) okim6295_data_w(data); break;
    case 0xf004u: z80_bankswitch_std(data); break;
    case 0xf006u: if (has_oki) okim6295_set_pin7(data & 1u); break;
    default: break;
    }
}

static UINT8 z80_qsound_read8(UINT32 addr)
{
    addr &= 0xffffu;
    if (addr < 0x8000u) return (addr < cpu2_size) ? cpu2_rom[addr] : 0xffu;
    if (addr < 0xc000u) return z80_bank_ptr ? z80_bank_ptr[addr & 0x3fffu] : 0xffu;
    if (addr < 0xd000u) return cps1_z80_ram[addr & 0x0fffu];           /* Shared RAM 1 */
    if (addr == 0xd007u) return qsound_status_r();
    if (addr >= 0xf000u) return cps1_z80_ram[0x1000u + (addr & 0x0fffu)]; /* Shared RAM 2 */
    return 0u;
}

static void z80_qsound_write8(UINT32 addr, UINT8 data)
{
    addr &= 0xffffu;
    if (addr >= 0xc000u && addr < 0xd000u) {
        cps1_z80_ram[addr & 0x0fffu] = data;
        return;
    }
    if (addr >= 0xf000u) {
        cps1_z80_ram[0x1000u + (addr & 0x0fffu)] = data;
        return;
    }
    switch (addr) {
    case 0xd000u: qsound_data_h_w(data); break;
    case 0xd001u: qsound_data_l_w(data); break;
    case 0xd002u: qsound_cmd_w(data); break;
    case 0xd003u: z80_bankswitch_qsound(data); break;
    default: break;
    }
}

/* ============================================================================
 * M68000 Slow I/O Handlers (WRAM / ROM / GFXRAM already inlined in C68K-TCM!)
 * ========================================================================== */

static uint16_t cps1_output_read16(uint32_t byte_off)
{
    uint32_t idx = (byte_off & 0xfeu) >> 1;
    if (idx) {
        if (cps1_hdr->cpsb_addr && byte_off == cps1_hdr->cpsb_addr) {
            return cps1_hdr->cpsb_value;
        }
        if (cps1_hdr->mult_result_lo && byte_off == cps1_hdr->mult_result_lo) {
            uint32_t p = (uint32_t)cps1_output[cps1_hdr->mult_factor1 >> 1] *
                         (uint32_t)cps1_output[cps1_hdr->mult_factor2 >> 1];
            return (uint16_t)(p & 0xffffu);
        }
        if (cps1_hdr->mult_result_hi && byte_off == cps1_hdr->mult_result_hi) {
            uint32_t p = (uint32_t)cps1_output[cps1_hdr->mult_factor1 >> 1] *
                         (uint32_t)cps1_output[cps1_hdr->mult_factor2 >> 1];
            return (uint16_t)(p >> 16);
        }
    }
    return cps1_output[idx];
}

static UINT16 m68k_io_read16(UINT32 offset)
{
    offset &= 0x00fffffeu;
    if (offset < cpu1_size) {
        return *(const uint16_t *)(cpu1_rom + offset);
    }

    switch (offset >> 16) {
    case 0xffu:
        return *(const uint16_t *)(cps1_ram + (offset & 0xffffu));
    case 0x90u: case 0x91u: case 0x92u:
        return cps1_gfxram[(offset - 0x900000u) >> 1];
    case 0xf0u:
        if (user1_rom) return (uint16_t)(user1_rom[(offset >> 1) & 0x7fffu] | 0xff00u);
        return 0xffffu;
    case 0x80u: {
        uint32_t lo = offset & 0xffeu;
        switch (lo) {
        case 0x000u: case 0x010u: return port_val[1];
        case 0x018u: return port_val[0];
        case 0x01au: return (uint16_t)(dips[0] | ((uint16_t)dips[0] << 8));
        case 0x01cu: return (uint16_t)(dips[1] | ((uint16_t)dips[1] << 8));
        case 0x01eu: return (uint16_t)(dips[2] | ((uint16_t)dips[2] << 8));
        case 0x020u: return 0u;
        case 0x052u: return (uint16_t)((dial0_cur - dial0_base) & 0xffu);
        case 0x054u: return (uint16_t)(((dial0_cur - dial0_base) >> 8) & 0xffu);
        case 0x05au: case 0x05cu: return 0u;
        case 0x176u: case 0x1fcu: return port_val[2];
        case 0x178u: return port_val[3];
        default:
            if (lo >= 0x100u && lo <= 0x1feu) {
                return cps1_output_read16(lo - 0x100u);
            }
            return 0xffffu;
        }
    }
    case 0xf1u:
        switch (offset & 0xf000u) {
        case 0x8000u: case 0x9000u:
            return (uint16_t)(cps1_z80_ram[(offset >> 1) & 0x0fffu] | 0xff00u);
        case 0xe000u: case 0xf000u:
            return (uint16_t)(cps1_z80_ram[0x1000u + ((offset >> 1) & 0x0fffu)] | 0xff00u);
        case 0xc000u:
            switch (offset & 0xffeu) {
            case 0x000u: return port_val[2];
            case 0x002u: return port_val[3];
            case 0x006u: return cps1_eeprom_read_bit();
            default: break;
            }
            break;
        default: break;
        }
        break;
    default:
        break;
    }
    return 0xffffu;
}

static UINT8 m68k_io_read8(UINT32 offset)
{
    uint16_t w = m68k_io_read16(offset & ~1u);
    return (offset & 1u) ? (uint8_t)(w & 0xffu) : (uint8_t)(w >> 8);
}

static void m68k_io_write16(UINT32 offset, UINT16 data)
{
    offset &= 0x00fffffeu;
    switch (offset >> 16) {
    case 0xffu:
        *(uint16_t *)(cps1_ram + (offset & 0xffffu)) = data;
        return;
    case 0x90u: case 0x91u: case 0x92u:
        cps1_gfxram[(offset - 0x900000u) >> 1] = data;
        return;
    case 0x80u: {
        uint32_t lo = offset & 0xffeu;
        switch (lo) {
        case 0x030u: return; /* coin counter / lockout */
        case 0x040u: dial0_base = dial0_cur; return;
        case 0x048u: return;
        case 0x180u: sound_latch = (uint8_t)(data & 0xffu); return;
        case 0x188u: sound_fade_timer = (uint8_t)(data & 0xffu); return;
        default:
            if (lo >= 0x100u && lo <= 0x1feu) {
                cps1_output[(lo - 0x100u) >> 1] = data;
            }
            return;
        }
    }
    case 0xf1u:
        switch (offset & 0xf000u) {
        case 0x8000u: case 0x9000u:
            cps1_z80_ram[(offset >> 1) & 0x0fffu] = (uint8_t)(data & 0xffu);
            return;
        case 0xe000u: case 0xf000u:
            cps1_z80_ram[0x1000u + ((offset >> 1) & 0x0fffu)] = (uint8_t)(data & 0xffu);
            return;
        case 0xc000u:
            if ((offset & 0xffeu) == 0x006u) {
                cps1_eeprom_write_port((uint8_t)(data & 0xffu));
            }
            return;
        default:
            return;
        }
    default:
        return;
    }
}

static void m68k_io_write8(UINT32 offset, UINT8 data)
{
    offset &= 0x00ffffffu;
    switch (offset >> 16) {
    case 0xffu:
        cps1_ram[(offset & 0xffffu) ^ 1u] = data;
        return;
    case 0x90u: case 0x91u: case 0x92u:
        ((uint8_t *)cps1_gfxram)[(offset - 0x900000u) ^ 1u] = data;
        return;
    case 0x80u: {
        uint32_t lo = offset & 0xffeu;
        int is_lsb = (offset & 1u) != 0;
        switch (lo) {
        case 0x030u: return;
        case 0x040u: dial0_base = dial0_cur; return;
        case 0x048u: return;
        case 0x180u: if (is_lsb) sound_latch = data; return;
        case 0x188u: if (is_lsb) sound_fade_timer = data; return;
        default:
            if (lo >= 0x100u && lo <= 0x1feu) {
                uint32_t idx = (lo - 0x100u) >> 1;
                if (is_lsb) cps1_output[idx] = (uint16_t)((cps1_output[idx] & 0xff00u) | data);
                else        cps1_output[idx] = (uint16_t)((cps1_output[idx] & 0x00ffu) | ((uint16_t)data << 8));
            }
            return;
        }
    }
    case 0xf1u:
        if (!(offset & 1u)) return; /* QSound bus sits on odd bytes (LSB) */
        switch (offset & 0xf000u) {
        case 0x8000u: case 0x9000u:
            cps1_z80_ram[(offset >> 1) & 0x0fffu] = data;
            return;
        case 0xe000u: case 0xf000u:
            cps1_z80_ram[0x1000u + ((offset >> 1) & 0x0fffu)] = data;
            return;
        case 0xc000u:
            if ((offset & 0xffeu) == 0x006u) cps1_eeprom_write_port(data);
            return;
        default:
            return;
        }
    default:
        return;
    }
}

/* ============================================================================
 * Input Port Mapping (active-low CPS1 hardware ports)
 * ========================================================================== */

static void cps1_update_inputs(const cps1_input_t *inp)
{
    uint16_t p0 = 0xffffu;
    uint16_t p1 = 0xffffu;
    uint16_t b  = inp ? inp->buttons : 0u;

    if (b & CPS1_BTN_COIN)  p0 &= (uint16_t)~0x0101u;
    if (b & CPS1_BTN_START) p0 &= (uint16_t)~0x1010u;
    if (b & CPS1_BTN_SERV)  p0 &= (uint16_t)~0x4040u;

    if (b & CPS1_BTN_RIGHT) p1 &= (uint16_t)~0x0001u;
    if (b & CPS1_BTN_LEFT)  p1 &= (uint16_t)~0x0002u;
    if (b & CPS1_BTN_DOWN)  p1 &= (uint16_t)~0x0004u;
    if (b & CPS1_BTN_UP)    p1 &= (uint16_t)~0x0008u;
    if (b & CPS1_BTN_1)     p1 &= (uint16_t)~0x0010u;
    if (b & CPS1_BTN_2)     p1 &= (uint16_t)~0x0020u;
    if (b & CPS1_BTN_3)     p1 &= (uint16_t)~0x0040u;

    if (inp && (cps1_hdr->flags & CPS1X_FLAG_INPUT_DIAL)) {
        dial0_cur += inp->dial_delta;
    }

    port_val[0] = p0;
    port_val[1] = p1;
    port_val[2] = 0xffffu;
    port_val[3] = 0xffffu;
}

/* ============================================================================
 * Live In-Game Cheats
 * ========================================================================== */

void cps1_cheat_clear(void)
{
    cheat_cnt = 0;
}

int cps1_cheat_count(void)
{
    return cheat_cnt;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int cps1_cheat_add_string(const char *code_str)
{
    if (!code_str) return 0;
    int added = 0;
    const char *p = code_str;

    while (*p && cheat_cnt < CPS1_MAX_ACTIVE_CHEATS) {
        while (*p == ' ' || *p == '+' || *p == ',' || *p == ';' || *p == '\t') p++;
        if (!*p) break;

        uint32_t addr = 0;
        int adig = 0;
        while (hex_digit(*p) >= 0) {
            addr = (addr << 4) | (uint32_t)hex_digit(*p++);
            adig++;
        }
        if (adig == 0 || (*p != ':' && *p != '=')) {
            while (*p && *p != '+' && *p != ',' && *p != ';' && *p != ' ') p++;
            continue;
        }
        p++; /* skip ':' */

        uint32_t val = 0;
        int vdig = 0;
        while (hex_digit(*p) >= 0) {
            val = (val << 4) | (uint32_t)hex_digit(*p++);
            vdig++;
        }
        if (vdig == 0) continue;

        /* Only allow pokes to 68K WRAM 0xFF0000..0xFFFFFF (or short offset 0x0000..0xFFFF) */
        if (addr < 0x10000u) addr |= 0xff0000u;
        if ((addr & 0xff0000u) != 0xff0000u) continue;

        cheats[cheat_cnt].addr    = addr;
        cheats[cheat_cnt].val     = (uint16_t)val;
        cheats[cheat_cnt].is_word = (vdig > 2) ? 1u : 0u;
        cheat_cnt++;
        added++;
    }
    return added;
}

static void cps1_cheat_apply_frame(void)
{
    for (int i = 0; i < cheat_cnt; i++) {
        uint32_t a = cheats[i].addr & 0xffffu;
        if (cheats[i].is_word) {
            *(uint16_t *)(cps1_ram + (a & 0xfffeu)) = cheats[i].val;
        } else {
            cps1_ram[a ^ 1u] = (uint8_t)(cheats[i].val & 0xffu);
        }
    }
}

/* ============================================================================
 * Lifecycle: Init, Reset, Frame Execution
 * ========================================================================== */

static uint8_t *alloc_aligned4(uint8_t **ptr, uint32_t *rem, uint32_t size)
{
    uint32_t aligned = (size + 3u) & ~3u;
    if (!ptr || !*ptr || *rem < aligned) return NULL;
    uint8_t *res = *ptr;
    *ptr += aligned;
    *rem -= aligned;
    return res;
}

int cps1_init(const uint8_t *xip_rom, uint32_t rom_size,
              uint8_t *free_ram, uint32_t free_ram_size)
{
    if (!xip_rom || rom_size < sizeof(cps1_xip_header_t)) return 0;

    const cps1_xip_header_t *hdr = (const cps1_xip_header_t *)xip_rom;
    if (hdr->magic != CPS1X_MAGIC || hdr->version != CPS1X_VERSION) return 0;
    if (hdr->cpu1_offset + hdr->cpu1_size > rom_size) return 0;

    cps1_hdr      = hdr;
    cps1_xip_base = xip_rom;
    is_qsound     = (hdr->flags & CPS1X_FLAG_QSOUND) ? 1u : 0u;
    has_oki       = (!is_qsound && !(hdr->flags & CPS1X_FLAG_NO_OKI) && hdr->sound1_size > 0) ? 1u : 0u;
    is_12mhz      = (hdr->flags & (CPS1X_FLAG_12MHZ | CPS1X_FLAG_QSOUND)) ? 1u : 0u;

    cpu1_rom    = xip_rom + hdr->cpu1_offset;
    cpu1_size   = hdr->cpu1_size;
    cpu2_rom    = hdr->cpu2_size    ? (xip_rom + hdr->cpu2_offset)    : NULL;
    cpu2_size   = hdr->cpu2_size;
    cpu2_op_rom = hdr->cpu2_op_size ? (xip_rom + hdr->cpu2_op_offset) : NULL;
    user1_rom   = hdr->user1_size   ? (xip_rom + hdr->user1_offset)   : NULL;
    sound1_rom  = hdr->sound1_size  ? (xip_rom + hdr->sound1_offset)  : NULL;
    sound1_size = hdr->sound1_size;

    dips[0] = hdr->default_dips[0] ? hdr->default_dips[0] : 0xffu;
    dips[1] = hdr->default_dips[1] ? hdr->default_dips[1] : 0xffu;
    dips[2] = hdr->default_dips[2] ? hdr->default_dips[2] : 0xffu;

    /*
     * AXI SRAM Cache Allocation (zero-malloc, deterministic from _CPS1_FREE_RAM_START):
     *   1. Cache 100% of Z80 ROM (cpu2 + cpu2_op) in AXI SRAM -> zero OSPI stalls for Z80!
     *   2. If Tier-2 RLE is enabled, reserve up to 192 KB for 2-way Tile Cache.
     *   3. Cache OKI6295 ADPCM ROM (128-256 KB on non-QSound boards) if space remains!
     */
    uint8_t *pool     = free_ram;
    uint32_t pool_rem = free_ram_size;
    uint32_t tile_cache_reserve = (hdr->flags & (CPS1X_FLAG_TIER2_RLE | CPS1X_FLAG_TIER2_LZ)) ? (128u * 1024u) : 0u;

    if (cpu2_rom && cpu2_size > 0 && pool_rem >= cpu2_size + tile_cache_reserve) {
        uint8_t *dst = alloc_aligned4(&pool, &pool_rem, cpu2_size);
        if (dst) {
            if (hdr->flags & CPS1X_FLAG_CPU2_LZSS) {
                cps1_lzss4k_decode(cpu2_rom, dst, cpu2_size);
            } else {
                memcpy(dst, cpu2_rom, cpu2_size);
            }
            cpu2_rom = dst;
        }
    }
    if (cpu2_op_rom && hdr->cpu2_op_size > 0 && pool_rem >= hdr->cpu2_op_size + tile_cache_reserve) {
        uint8_t *dst = alloc_aligned4(&pool, &pool_rem, hdr->cpu2_op_size);
        if (dst) {
            if (hdr->flags & CPS1X_FLAG_CPU2_LZSS) {
                cps1_lzss4k_decode(cpu2_op_rom, dst, hdr->cpu2_op_size);
            } else {
                memcpy(dst, cpu2_op_rom, hdr->cpu2_op_size);
            }
            cpu2_op_rom = dst;
        }
    }
    if (has_oki && sound1_rom && sound1_size > 0 && sound1_size <= 262144u &&
        pool_rem >= sound1_size + tile_cache_reserve) {
        uint8_t *dst = alloc_aligned4(&pool, &pool_rem, sound1_size);
        if (dst) { memcpy(dst, sound1_rom, sound1_size); sound1_rom = dst; }
    }

    /* Remaining AXI SRAM goes directly to Tier-2 Tile Cache (or 0 on Tier-1)! */
    cps1_video_init(pool, pool_rem);

    /* Init M68000 (C68K-TCM) */
    C68k_Init(&C68K);
    C68k_Set_ReadB(&C68K,  m68k_io_read8);
    C68k_Set_ReadW(&C68K,  m68k_io_read16);
    C68k_Set_WriteB(&C68K, m68k_io_write8);
    C68k_Set_WriteW(&C68K, m68k_io_write16);
    C68k_Set_Fast_CPS1_Bus(&C68K, cpu1_rom, cpu1_size, cps1_ram, (uint8_t *)cps1_gfxram);
    if (cpu1_size > 0) {
        C68k_Set_Fetch(&C68K, 0x000000u, cpu1_size - 1u, (uintptr_t)cpu1_rom);
    }
    C68k_Set_Fetch(&C68K, 0xff0000u, 0xffffffu, (uintptr_t)cps1_ram);

    /* Init Z80 (CZ80-Lean) */
    Cz80_Init(&CZ80);
    if (is_qsound) {
        Cz80_Set_ReadB(&CZ80,  z80_qsound_read8);
        Cz80_Set_WriteB(&CZ80, z80_qsound_write8);
    } else {
        Cz80_Set_ReadB(&CZ80,  z80_std_read8);
        Cz80_Set_WriteB(&CZ80, z80_std_write8);
    }
    if (cpu2_rom && cpu2_size >= 0x8000u) {
        Cz80_Set_Fetch(&CZ80, 0x0000u, 0x7fffu, (uintptr_t)cpu2_rom);
        if (cpu2_op_rom && hdr->cpu2_op_size >= 0x8000u) {
            Cz80_Set_Encrypt_Range(&CZ80, 0x0000u, 0x7fffu, (uintptr_t)cpu2_op_rom);
        }
    }
    if (is_qsound) {
        Cz80_Set_Fetch(&CZ80, 0xc000u, 0xcfffu, (uintptr_t)&cps1_z80_ram[0]);
        Cz80_Set_Fetch(&CZ80, 0xf000u, 0xffffu, (uintptr_t)&cps1_z80_ram[0x1000]);
    } else {
        Cz80_Set_Fetch(&CZ80, 0xd000u, 0xdfffu, (uintptr_t)&cps1_z80_ram[0]);
    }

    /* Init Audio & EEPROM */
    if (is_qsound) {
        if (hdr->flags & CPS1X_FLAG_QSOUND_4BIT) {
            qsound_init_4bit(sound1_rom, sound1_size);
        } else {
            qsound_init(sound1_rom, sound1_size);
        }
        /* Match NJEMU qsound.c:161 — The Punisher writes 1/4 volume values vs dino/wof */
        if (strncmp(hdr->short_name, "punish", 6) == 0) {
            qsound_set_gain(1024u); /* Exact NJEMU 4.0x (+12 dB) boost to match dino/wof */
        }
    } else {
        ym2151_init(ym2151_irq_callback);
        if (has_oki) {
            int pin7 = (hdr->flags & CPS1X_FLAG_OKI_6061HZ) ? 0 : 1;
            okim6295_init(1000000, pin7, 22050, sound1_rom, sound1_size);
        }
    }
    cps1_eeprom_init();
    cps1_cheat_clear();

    cps1_reset();
    return 1;
}

void cps1_reset(void)
{
    memset(cps1_ram, 0, sizeof(cps1_ram));
    memset(cps1_gfxram, 0, sizeof(cps1_gfxram));
    memset(cps1_output, 0, sizeof(cps1_output));
    memset(cps1_z80_ram, 0, sizeof(cps1_z80_ram));

    port_val[0] = port_val[1] = port_val[2] = port_val[3] = 0xffffu;
    sound_latch      = 0;
    sound_fade_timer = 0;
    ym_reg_latch     = 0;
    dial0_cur        = 0;
    dial0_base       = 0;
    qsound_irq_acc   = 0;
    frame_counter    = 0;
    total_m68k_cycles = 0;
    total_z80_cycles  = 0;

    z80_apply_bank((cpu2_size >= 0x14000u) ? 0x10000u :
                   (cpu2_size >= 0xc000u)  ? 0x8000u  : 0u);

    cps1_video_reset();
    if (is_qsound) {
        qsound_reset();
    } else {
        ym2151_reset();
        if (has_oki) okim6295_reset();
    }

    C68k_Reset(&C68K);
    Cz80_Reset(&CZ80);
}

void cps1_shutdown(void)
{
    cps1_hdr      = NULL;
    cps1_xip_base = NULL;
}

static void cps1_synth_std_audio(int16_t *dst, int32_t count)
{
    int32_t rem = count;
    int32_t vs  = (int32_t)cps1_vol_scale;
    while (rem > 0) {
        int32_t n = rem > 512 ? 512 : rem;
        ym2151_update_mono(snd_mix_buf, n);
        /* 0.75x YM2151 headroom prevents FM+OKI clipping in Final Fight / 1941 / Magic Sword */
        for (int32_t i = 0; i < n; i++) {
            snd_mix_buf[i] = (snd_mix_buf[i] * 3) >> 2;
        }
        if (has_oki) okim6295_update_add_mono(snd_mix_buf, n);
        if (vs == 256) {
            for (int32_t i = 0; i < n; i++) {
                int32_t v = snd_mix_buf[i];
                if (v > 24576)       v = 24576 + ((v - 24576) >> 2);
                else if (v < -24576) v = -24576 - ((-24576 - v) >> 2);
                if (v > 32767)       v = 32767;
                else if (v < -32768) v = -32768;
                dst[i] = (int16_t)v;
            }
        } else {
            for (int32_t i = 0; i < n; i++) {
                int32_t v = snd_mix_buf[i];
                if (v > 24576)       v = 24576 + ((v - 24576) >> 2);
                else if (v < -24576) v = -24576 - ((-24576 - v) >> 2);
                if (v > 32767)       v = 32767;
                else if (v < -32768) v = -32768;
                dst[i] = (int16_t)((v * vs) >> 8);
            }
        }
        dst += n;
        rem -= n;
    }
}

void cps1_run_frame(uint16_t *lcd_fb, int render_video,
                    int16_t *audio_out, int audio_samples,
                    const cps1_input_t *inp, cps1_display_mode_t disp_mode)
{
    if (!cps1_hdr) return;

    cps1_update_inputs(inp);

    /*
     * 16 interleaved slices per 60 Hz frame (~16 scanlines/slice):
     *   - 10 MHz 68K = 166,667 cyc/frame (10,416/slice)
     *   - 12 MHz 68K = 200,000 cyc/frame (12,500/slice)
     *   - 3.579545 MHz Z80 = 59,659 cyc/frame (3,729/slice)
     *   - 8.0 MHz QSound Z80 = 133,333 cyc/frame (8,333/slice) + 252 Hz IRQ
     */
    const int slices = 16;
    const int32_t m68k_per_slice = is_12mhz ? 12500 : 10417;
    const int32_t z80_per_slice  = is_qsound ? 8333 : 3729;
    /* Skip Z80 sound CPU when muted after initial boot handshake (verified bit-exact on dino/wof) */
    const int skip_z80 = (!audio_out && cps1_z80_mute_skip && frame_counter >= 30u);
    const int synth_std_inline = (!is_qsound && audio_out && audio_samples > 0);
    int32_t   aud_pos = 0;

    for (int s = 0; s < slices; s++) {
        total_m68k_cycles += (uint32_t)C68k_Exec(&C68K, m68k_per_slice);

        if (cpu2_rom && !skip_z80) {
            int32_t zc = Cz80_Exec(&CZ80, z80_per_slice);
            total_z80_cycles += (uint32_t)zc;

            if (is_qsound) {
                qsound_irq_acc += 252u;
                if (qsound_irq_acc >= 960u) { /* 60 Hz * 16 slices */
                    qsound_irq_acc -= 960u;
                    Cz80_Set_IRQ(&CZ80, 0, HOLD_LINE);
                }
            } else {
                ym2151_tick_timers(z80_per_slice);
            }
        }

        /* Synthesize YM2151+OKI6295 at 480 Hz (every 2 slices) for ultra-clean mid-frame SFX updates */
        if (synth_std_inline && ((s & 1) == 1)) {
            int32_t target = (s == slices - 1) ? audio_samples : ((audio_samples * (s + 1)) >> 4);
            int32_t chunk  = target - aud_pos;
            if (chunk > 0) {
                cps1_synth_std_audio(audio_out + aud_pos, chunk);
                aud_pos += chunk;
            }
        }
    }

    /* VBlank IRQ2 + render + 1-frame OBJ/Palette latch (exact NJEMU/CPS1 order) */
    C68k_Set_IRQ(&C68K, 2, HOLD_LINE);

    if (render_video && lcd_fb) {
        cps1_video_render_frame(lcd_fb, disp_mode, frame_counter);
    }
    cps1_video_objram_latch();

    /* Apply live in-game cheats cleanly every frame */
    if (cheat_cnt > 0) {
        cps1_cheat_apply_frame();
    }

    /* QSound mono audio synthesis (completely skipped when muted for max battery WFI!) */
    if (audio_out && audio_samples > 0 && is_qsound) {
        qsound_update_mono_scaled(audio_out, audio_samples, cps1_vol_scale);
    }

    frame_counter++;
}

/* ============================================================================
 * Queries & Diagnostics
 * ========================================================================== */

int cps1_audio_rate(void)   { return is_qsound ? 24000 : 22050; }
int cps1_is_vertical(void)  { return cps1_hdr && (cps1_hdr->flags & CPS1X_FLAG_VERTICAL) ? 1 : 0; }
int cps1_is_qsound(void)    { return is_qsound; }
int cps1_is_dial(void)      { return cps1_hdr && (cps1_hdr->flags & CPS1X_FLAG_INPUT_DIAL) ? 1 : 0; }
int cps1_has_3btn(void)     { return cps1_hdr && (cps1_hdr->flags & CPS1X_FLAG_INPUT_3BTN) ? 1 : 0; }
int cps1_has_eeprom(void)   { return cps1_hdr && (cps1_hdr->flags & CPS1X_FLAG_EEPROM) ? 1 : 0; }
const char *cps1_short_name(void) { return cps1_hdr ? cps1_hdr->short_name : ""; }

void cps1_get_stats(cps1_stats_t *out)
{
    if (!out) return;
    out->m68k_cycles = total_m68k_cycles;
    out->z80_cycles  = total_z80_cycles;
    out->frame_count = frame_counter;
    cps1_video_get_cache_stats(&out->tile_cache_hits, &out->tile_cache_misses);
}

uint8_t cps1_debug_read_wram8(uint32_t offset)
{
    return cps1_ram[(offset & 0xffffu) ^ 1u];
}

uint16_t cps1_debug_read_wram16(uint32_t offset)
{
    return *(const uint16_t *)(cps1_ram + (offset & 0xfffeu));
}

/* ============================================================================
 * Streaming SaveState (LZSS4K + RLE v3, ~20-60 KB typical, zero extra RAM)
 * ========================================================================== */

#define CPS1_STATE_MAGIC      0x53535043u /* "CPSS" */
#define CPS1_STATE_VERSION_V1 1u
#define CPS1_STATE_VERSION_V2 2u
#define CPS1_STATE_VERSION    3u

typedef struct {
    const cps1_stream_io_t *base;
    uint8_t  buf[256];
    uint32_t pos;
    int      err;
} rle_state_writer_t;

static int rle_w_flush(rle_state_writer_t *w)
{
    if (w->err) return 0;
    if (w->pos > 0) {
        if (!w->base->write(w->base->ctx, w->buf, w->pos)) {
            w->err = 1;
            return 0;
        }
        w->pos = 0;
    }
    return 1;
}

static int rle_w_put(rle_state_writer_t *w, uint8_t b)
{
    if (w->err) return 0;
    w->buf[w->pos++] = b;
    if (w->pos == sizeof(w->buf)) return rle_w_flush(w);
    return 1;
}

/* Direct RAM -> stream LZSS4K encoder (zero extra RAM beyond 256B stack buffer!) */
static int lzss4k_stream_write_buf(rle_state_writer_t *w, const uint8_t *in, uint32_t len)
{
    uint8_t lit[64];
    uint32_t lit_n = 0;
    uint32_t i = 0;

    while (i < len) {
        uint32_t r = 1;
        while (i + r < len && in[i + r] == in[i] && r < 66u) r++;

        uint32_t best_l = 0, best_d = 0;
        /* Fast bounded lookback (512B catches almost all CPS1 tilemap/WRAM patterns in <2ms on M7!) */
        uint32_t max_d = i < 512u ? i : 512u;
        if (r < 66u) {
            for (uint32_t d = 1; d <= max_d; d++) {
                if (in[i - d] != in[i]) continue;
                if (i + 2u < len && in[i - d + 2u] != in[i + 2u]) continue;
                uint32_t l = 1;
                while (i + l < len && in[i + l] == in[i + l - d] && l < 264u) l++;
                if (l > best_l) { best_l = l; best_d = d; if (l >= 32u) break; }
            }
        }

        if (r >= 3u && r >= best_l) {
            if (lit_n > 0) {
                if (!rle_w_put(w, (uint8_t)(lit_n - 1u))) return 0;
                for (uint32_t k = 0; k < lit_n; k++) if (!rle_w_put(w, lit[k])) return 0;
                lit_n = 0;
            }
            if (!rle_w_put(w, (uint8_t)(0x40u + r - 3u))) return 0;
            if (!rle_w_put(w, in[i])) return 0;
            i += r;
        } else if (best_l >= 3u) {
            if (lit_n > 0) {
                if (!rle_w_put(w, (uint8_t)(lit_n - 1u))) return 0;
                for (uint32_t k = 0; k < lit_n; k++) if (!rle_w_put(w, lit[k])) return 0;
                lit_n = 0;
            }
            if (best_l <= 9u) {
                if (!rle_w_put(w, (uint8_t)(0x80u | ((best_l - 3u) << 4) | (best_d >> 8)))) return 0;
                if (!rle_w_put(w, (uint8_t)(best_d & 0xffu))) return 0;
            } else {
                if (!rle_w_put(w, (uint8_t)(0x80u | (7u << 4) | (best_d >> 8)))) return 0;
                if (!rle_w_put(w, (uint8_t)(best_d & 0xffu))) return 0;
                if (!rle_w_put(w, (uint8_t)(best_l - 10u))) return 0;
            }
            i += best_l;
        } else {
            lit[lit_n++] = in[i++];
            if (lit_n == 64u) {
                if (!rle_w_put(w, (uint8_t)(lit_n - 1u))) return 0;
                for (uint32_t k = 0; k < lit_n; k++) if (!rle_w_put(w, lit[k])) return 0;
                lit_n = 0;
            }
        }
    }
    if (lit_n > 0) {
        if (!rle_w_put(w, (uint8_t)(lit_n - 1u))) return 0;
        for (uint32_t k = 0; k < lit_n; k++) if (!rle_w_put(w, lit[k])) return 0;
    }
    return 1;
}

static int lzss4k_stream_read_buf(const cps1_stream_io_t *io, uint8_t *dst, uint32_t target_len)
{
    uint32_t out = 0;
    while (out < target_len) {
        uint8_t tok = 0;
        if (!io->read(io->ctx, &tok, 1u)) return 0;
        if (tok < 0x40u) {
            uint32_t n = (uint32_t)tok + 1u;
            if (out + n > target_len) return 0;
            if (!io->read(io->ctx, dst + out, n)) return 0;
            out += n;
        } else if (tok < 0x80u) {
            uint32_t n = (uint32_t)(tok - 0x40u) + 3u;
            uint8_t v = 0;
            if (!io->read(io->ctx, &v, 1u)) return 0;
            if (out + n > target_len) return 0;
            memset(dst + out, v, n);
            out += n;
        } else {
            uint32_t lcode = (uint32_t)(tok >> 4) & 7u;
            uint8_t dlo = 0;
            if (!io->read(io->ctx, &dlo, 1u)) return 0;
            uint32_t d = (((uint32_t)tok & 0x0fu) << 8) | (uint32_t)dlo;
            uint32_t n = lcode + 3u;
            if (lcode == 7u) {
                uint8_t ex = 0;
                if (!io->read(io->ctx, &ex, 1u)) return 0;
                n = (uint32_t)ex + 10u;
            }
            if (d == 0u || d > out || out + n > target_len) return 0;
            while (n--) {
                dst[out] = dst[out - d];
                out++;
            }
        }
    }
    return 1;
}

/* Streaming 1B/2B-Pattern RLE codec (version 2) for CPS1 savestates:
 *   0x00..0x3F: repeat next 1 byte  (tok + 2) times         [2..65 bytes]
 *   0x40..0x7F: repeat next 2 bytes (tok - 0x40 + 2) times  [4..130 bytes]
 *   0x80..0xFF: literal run of (tok - 0x7F) bytes           [1..128 bytes]
 */
static int rle_stream_write(void *ctx, const void *data, uint32_t len)
{
    rle_state_writer_t *w = (rle_state_writer_t *)ctx;
    const uint8_t *s = (const uint8_t *)data;
    uint32_t i = 0;
    while (i < len) {
        uint32_t run1 = 1;
        while (i + run1 < len && s[i + run1] == s[i] && run1 < 65u) run1++;

        uint32_t run2 = 0;
        if (i + 3u < len && s[i] != s[i + 1u]) {
            run2 = 1;
            while (i + (run2 + 1u) * 2u <= len &&
                   s[i + run2 * 2u] == s[i] && s[i + run2 * 2u + 1u] == s[i + 1u] &&
                   run2 < 65u) {
                run2++;
            }
        }

        if (run1 >= 3u && run1 >= run2 * 2u) {
            if (!rle_w_put(w, (uint8_t)(run1 - 2u))) return 0;
            if (!rle_w_put(w, s[i])) return 0;
            i += run1;
        } else if (run2 >= 3u) {
            if (!rle_w_put(w, (uint8_t)(0x40u + run2 - 2u))) return 0;
            if (!rle_w_put(w, s[i])) return 0;
            if (!rle_w_put(w, s[i + 1u])) return 0;
            i += run2 * 2u;
        } else {
            uint32_t lit_start = i;
            uint32_t lit_len   = 0;
            while (i < len && lit_len < 128u) {
                if (i + 2u < len && s[i] == s[i + 1u] && s[i] == s[i + 2u]) break;
                if (i + 5u < len && s[i] != s[i + 1u] &&
                    s[i] == s[i + 2u] && s[i + 1u] == s[i + 3u] &&
                    s[i] == s[i + 4u] && s[i + 1u] == s[i + 5u]) break;
                i++;
                lit_len++;
            }
            if (!rle_w_put(w, (uint8_t)(0x7fu + lit_len))) return 0;
            for (uint32_t k = 0; k < lit_len; k++) {
                if (!rle_w_put(w, s[lit_start + k])) return 0;
            }
        }
    }
    return 1;
}

typedef struct {
    const cps1_stream_io_t *base;
    uint32_t rem_count;
    uint8_t  rem_val[2];
    uint8_t  rem_mode; /* 0=1B repeat, 1=2B repeat, 2=literal */
    uint8_t  rem_phase;
} rle_state_reader_t;

static int rle_stream_read(void *ctx, void *data, uint32_t len)
{
    rle_state_reader_t *r = (rle_state_reader_t *)ctx;
    uint8_t *d = (uint8_t *)data;
    while (len > 0) {
        if (r->rem_count == 0) {
            uint8_t tok = 0;
            if (!r->base->read(r->base->ctx, &tok, 1u)) return 0;
            if (tok < 0x40u) {
                r->rem_mode  = 0;
                r->rem_count = (uint32_t)tok + 2u;
                if (!r->base->read(r->base->ctx, &r->rem_val[0], 1u)) return 0;
            } else if (tok < 0x80u) {
                r->rem_mode  = 1;
                r->rem_phase = 0;
                r->rem_count = ((uint32_t)(tok - 0x40u) + 2u) * 2u;
                if (!r->base->read(r->base->ctx, r->rem_val, 2u)) return 0;
            } else {
                r->rem_mode  = 2;
                r->rem_count = (uint32_t)(tok - 0x7fu);
            }
        }
        uint32_t take = len < r->rem_count ? len : r->rem_count;
        if (r->rem_mode == 2) {
            if (!r->base->read(r->base->ctx, d, take)) return 0;
        } else if (r->rem_mode == 0) {
            memset(d, r->rem_val[0], take);
        } else {
            for (uint32_t k = 0; k < take; k++) {
                d[k] = r->rem_val[r->rem_phase];
                r->rem_phase ^= 1u;
            }
        }
        d            += take;
        len          -= take;
        r->rem_count -= take;
    }
    return 1;
}

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t flags;
    uint32_t frame_counter;

    /* M68000 registers */
    uint32_t m68k_d[8];
    uint32_t m68k_a[8];
    uint32_t m68k_pc;
    uint32_t m68k_sr;
    uint32_t m68k_usp;
    uint32_t m68k_halt;
    int32_t  m68k_irq_line;
    int32_t  m68k_irq_state;

    /* Z80 registers */
    uint16_t z80_bc, z80_de, z80_hl, z80_af;
    uint16_t z80_ix, z80_iy, z80_sp, z80_pc;
    uint16_t z80_bc2, z80_de2, z80_hl2, z80_af2;
    uint16_t z80_r, z80_iff;
    uint8_t  z80_i, z80_im, z80_halt, pad0;
    int32_t  z80_irq_line, z80_irq_state, z80_extra_cycles;

    /* Machine state */
    uint32_t z80_bank_off;
    uint32_t qsound_irq_acc;
    int32_t  dial0_cur, dial0_base;
    uint8_t  sound_latch, sound_fade_timer, ym_reg_latch, pad1;
} cps1_core_state_t;

int cps1_state_save(const cps1_stream_io_t *io)
{
    if (!io || !io->write || !cps1_hdr) return 0;

    cps1_core_state_t st;
    memset(&st, 0, sizeof(st));
    st.magic         = CPS1_STATE_MAGIC;
    st.version       = CPS1_STATE_VERSION;
    st.flags         = cps1_hdr->flags;
    st.frame_counter = frame_counter;

    for (int i = 0; i < 8; i++) {
        st.m68k_d[i] = C68K.D[i];
        st.m68k_a[i] = C68K.A[i];
    }
    st.m68k_pc        = C68k_Get_Reg(&C68K, C68K_PC);
    st.m68k_sr        = C68k_Get_Reg(&C68K, C68K_SR);
    st.m68k_usp       = C68K.USP;
    st.m68k_halt      = C68K.HaltState;
    st.m68k_irq_line  = C68K.IRQLine;
    st.m68k_irq_state = C68K.IRQState;

    st.z80_bc        = CZ80.BC.W;
    st.z80_de        = CZ80.DE.W;
    st.z80_hl        = CZ80.HL.W;
    st.z80_af        = CZ80.AF.W;
    st.z80_ix        = CZ80.IX.W;
    st.z80_iy        = CZ80.IY.W;
    st.z80_sp        = CZ80.SP.W;
    st.z80_pc        = (uint16_t)Cz80_Get_Reg(&CZ80, CZ80_PC);
    st.z80_bc2       = CZ80.BC2.W;
    st.z80_de2       = CZ80.DE2.W;
    st.z80_hl2       = CZ80.HL2.W;
    st.z80_af2       = CZ80.AF2.W;
    st.z80_r         = CZ80.R.W;
    st.z80_iff       = CZ80.IFF.W;
    st.z80_i         = CZ80.I;
    st.z80_im        = CZ80.IM;
    st.z80_halt      = CZ80.HaltState;
    st.z80_irq_line     = CZ80.IRQLine;
    st.z80_irq_state    = CZ80.IRQState;
    st.z80_extra_cycles = CZ80.ExtraCycles;

    st.z80_bank_off     = z80_bank_off;
    st.qsound_irq_acc   = qsound_irq_acc;
    st.dial0_cur        = dial0_cur;
    st.dial0_base       = dial0_base;
    st.sound_latch      = sound_latch;
    st.sound_fade_timer = sound_fade_timer;
    st.ym_reg_latch     = ym_reg_latch;

    if (!io->write(io->ctx, &st, sizeof(st))) return 0;

    rle_state_writer_t rw;
    memset(&rw, 0, sizeof(rw));
    rw.base = io;

    /* Compress the 256KB RAM + GFXRAM with zero-RAM streaming LZSS4K, then RLE the small tail */
    if (!lzss4k_stream_write_buf(&rw, cps1_ram, sizeof(cps1_ram)))                 return 0;
    if (!lzss4k_stream_write_buf(&rw, (const uint8_t *)cps1_gfxram, sizeof(cps1_gfxram))) return 0;
    if (!rle_w_flush(&rw))                                                         return 0;

    cps1_stream_io_t zio = { NULL, rle_stream_write, &rw };
    if (!zio.write(zio.ctx, cps1_output, sizeof(cps1_output)))   return 0;
    if (!zio.write(zio.ctx, cps1_z80_ram, sizeof(cps1_z80_ram))) return 0;
    if (!cps1_video_save_state(&zio))                            return 0;
    if (!cps1_eeprom_save_state(&zio))                           return 0;

    if (is_qsound) {
        qsound_state_t qs;
        qsound_get_state(&qs);
        if (!zio.write(zio.ctx, &qs, sizeof(qs))) return 0;
    } else {
        uint8_t ym_buf[4608];
        uint32_t ym_sz = ym2151_state_size();
        if (ym_sz > sizeof(ym_buf)) return 0;
        ym2151_get_state(ym_buf);
        if (!zio.write(zio.ctx, ym_buf, ym_sz)) return 0;
        okim6295_state_t ok;
        okim6295_get_state(&ok);
        if (!zio.write(zio.ctx, &ok, sizeof(ok))) return 0;
    }
    return rle_w_flush(&rw);
}

int cps1_state_load(const cps1_stream_io_t *io)
{
    if (!io || !io->read || !cps1_hdr) return 0;

    cps1_core_state_t st;
    if (!io->read(io->ctx, &st, sizeof(st))) return 0;
    if (st.magic != CPS1_STATE_MAGIC ||
        (st.version != CPS1_STATE_VERSION && st.version != CPS1_STATE_VERSION_V2 &&
         st.version != CPS1_STATE_VERSION_V1)) {
        return 0;
    }

    rle_state_reader_t rr;
    memset(&rr, 0, sizeof(rr));
    rr.base = io;
    cps1_stream_io_t zio = { rle_stream_read, NULL, &rr };
    const cps1_stream_io_t *rio = (st.version >= CPS1_STATE_VERSION_V2) ? &zio : io;

    if (st.version == CPS1_STATE_VERSION) {
        if (!lzss4k_stream_read_buf(io, cps1_ram, sizeof(cps1_ram)))                 return 0;
        if (!lzss4k_stream_read_buf(io, (uint8_t *)cps1_gfxram, sizeof(cps1_gfxram))) return 0;
    } else {
        if (!rio->read(rio->ctx, cps1_ram, sizeof(cps1_ram)))                        return 0;
        if (!rio->read(rio->ctx, cps1_gfxram, sizeof(cps1_gfxram)))                  return 0;
    }
    if (!rio->read(rio->ctx, cps1_output, sizeof(cps1_output)))   return 0;
    if (!rio->read(rio->ctx, cps1_z80_ram, sizeof(cps1_z80_ram))) return 0;
    if (!cps1_video_load_state(rio))                              return 0;
    if (!cps1_eeprom_load_state(rio))                             return 0;

    if (is_qsound) {
        qsound_state_t qs;
        if (!rio->read(rio->ctx, &qs, sizeof(qs))) return 0;
        qsound_set_state(&qs);
    } else {
        uint8_t ym_buf[4608];
        uint32_t ym_sz = ym2151_state_size();
        if (ym_sz > sizeof(ym_buf)) return 0;
        if (!rio->read(rio->ctx, ym_buf, ym_sz)) return 0;
        ym2151_set_state(ym_buf);
        okim6295_state_t ok;
        if (!rio->read(rio->ctx, &ok, sizeof(ok))) return 0;
        okim6295_set_state(&ok);
    }

    frame_counter    = st.frame_counter;
    qsound_irq_acc   = st.qsound_irq_acc;
    dial0_cur        = st.dial0_cur;
    dial0_base       = st.dial0_base;
    sound_latch      = st.sound_latch;
    sound_fade_timer = st.sound_fade_timer;
    ym_reg_latch     = st.ym_reg_latch;
    z80_apply_bank(st.z80_bank_off);

    /* Restore SR FIRST so SET_SR() does not swap A[7] with USP after we load A[7]/USP! */
    C68k_Set_Reg(&C68K, C68K_SR, st.m68k_sr);
    for (int i = 0; i < 8; i++) {
        C68K.D[i] = st.m68k_d[i];
        C68K.A[i] = st.m68k_a[i];
    }
    C68K.USP       = st.m68k_usp;
    C68K.HaltState = st.m68k_halt;
    C68K.IRQLine   = st.m68k_irq_line;
    C68K.IRQState  = st.m68k_irq_state;
    C68K.ICount    = 0;
    C68k_Set_Reg(&C68K, C68K_PC, st.m68k_pc);

    CZ80.BC.W        = st.z80_bc;
    CZ80.DE.W        = st.z80_de;
    CZ80.HL.W        = st.z80_hl;
    CZ80.AF.W        = st.z80_af;
    CZ80.IX.W        = st.z80_ix;
    CZ80.IY.W        = st.z80_iy;
    CZ80.SP.W        = st.z80_sp;
    CZ80.BC2.W       = st.z80_bc2;
    CZ80.DE2.W       = st.z80_de2;
    CZ80.HL2.W       = st.z80_hl2;
    CZ80.AF2.W       = st.z80_af2;
    CZ80.R.W         = st.z80_r;
    CZ80.IFF.W       = st.z80_iff;
    CZ80.I           = st.z80_i;
    CZ80.IM          = st.z80_im;
    CZ80.HaltState   = st.z80_halt;
    CZ80.IRQLine     = st.z80_irq_line;
    CZ80.IRQState    = st.z80_irq_state;
    CZ80.ExtraCycles = st.z80_extra_cycles;
    CZ80.ICount      = 0;
    Cz80_Set_Reg(&CZ80, CZ80_PC, st.z80_pc);

    return 1;
}
