/*
 * Neo Geo MVS Machine Core: 68K + Z80 + LSPC2 + YM2610 + uPD4990A + SaveState + Cheats
 *
 * Zero-wait XIP architecture for STM32H7B0 (64 MB OSPI Flash):
 *   - Shares single 128 KB ExtFlash c68k_op_index[] with CPS1 via C68K_BUS_MVS
 *   - Zero-memcpy 4-window Z80 banking via CZ80_FETCH_BITS=5 (32 x 2 KB pages)
 *   - Exact 64 KB Backup SRAM (passes both UniBIOS 3.2 & sp-s2.sp1 full SRAM self-test)
 *   - Dynamic cycle-accurate $3C0006 raster counter + event-driven IRQ2 raster slicing (sengoku2)
 *   - Safe Zero-Decode Mute (Z80 + YM2610 timers + O(1) ADPCM EOS stay live; 0 synth, 0 V-ROM reads)
 */

#ifndef C68K_BUS_MVS
#define C68K_BUS_MVS
#endif
#ifndef CZ80_PREFIX_MVS
#define CZ80_PREFIX_MVS
#endif
#ifndef CZ80_FETCH_BITS
#define CZ80_FETCH_BITS 5
#endif
#ifndef CZ80_ENCRYPTED_ROM
#define CZ80_ENCRYPTED_ROM 0
#endif

#include <string.h>
#include "mvs_machine.h"
#include "mvs_video.h"
#include "mvs_upd4990a.h"
#include "../sound/ym2610_mono.h"
#include "../../cps1_core/cpu/m68k_tcm/c68k.h"
#include "../../cps1_core/cpu/cz80_lean/cz80.h"

/* Exact Neo Geo MVS timing constants (12 MHz 68K, 4 MHz Z80, 264 lines @ 59.1856 Hz) */
#define MVS_RASTER_LINES          264
#define MVS_CYCLES_PER_LINE       768     /* 384 pixel clocks * 2 (12 MHz / 6 MHz) */
#define MVS_M68K_CYCLES_PER_FRAME (MVS_RASTER_LINES * MVS_CYCLES_PER_LINE) /* 202,752 */
#define MVS_Z80_CYCLES_PER_FRAME  (MVS_M68K_CYCLES_PER_FRAME / 3)          /*  67,584 */
#define MVS_RASTER_COUNTER_START  0x1f0u
#define MVS_RASTER_COUNTER_RELOAD 0x0f8u
#define MVS_RASTER_LINE_RELOAD    (0x200u - MVS_RASTER_COUNTER_START)      /* 16 */

#define IRQ2CTRL_ENABLE           0x10u
#define IRQ2CTRL_LOAD_RELATIVE    0x20u
#define IRQ2CTRL_AUTOLOAD_VBLANK  0x40u
#define IRQ2CTRL_AUTOLOAD_REPEAT  0x80u

#ifdef TARGET_GNW
#define MVS_AHB_VAR __attribute__((section(".ahb_mvs")))
#else
#define MVS_AHB_VAR
#endif

/* ============================================================================
 * Main Machine RAM:
 *   - AXI RAM_EMU: mvs_wram (64 KB), mvs_z80_ram (2 KB), mvs_vram_lo (64 KB), tc_meta (16 KB)
 *   - AHBRAM (cold, non-cacheable): mvs_sram (64 KB), mvs_memcard (2 KB), mvs_pal_ram (16 KB)
 * Leaves ~540 KB of fast AXI RAM_EMU -> M1 (128 KB) + 3-way 384 KB Sprite Tile Cache (3,072 tiles)!
 * ========================================================================== */

static uint8_t  mvs_wram[0x10000];                  /* 64 KB M68K WRAM @ 0x100000 (AXI SRAM) */
static uint8_t  mvs_sram[0x10000] MVS_AHB_VAR;      /* 64 KB Backup SRAM @ 0xD00000 (AHBRAM) */
static uint8_t  mvs_z80_ram[0x0800];                /*  2 KB Z80 RAM @ 0xF800..0xFFFF (AXI SRAM) */
static uint8_t  mvs_memcard[0x0800] MVS_AHB_VAR;    /*  2 KB Memory Card @ 0x800000 (AHBRAM) */

/* XIP pointers */
static const mvs_bios_header_t *bios_hdr;
static const mvs_xip_header_t  *rom_hdr;
static const uint8_t *bios68k_rom;
static const uint8_t *sm1_rom;
static uint32_t       sm1_size;
static const uint8_t *prom_rom;
static uint32_t       prom_size;
static uint32_t       prom_logical_size;
static uint8_t        prom_pad_byte;
static const uint8_t *m1_rom;          /* Unpacked in AXI SRAM or XIP */
static uint32_t       m1_size;

/* Machine state (serialized in SaveState) */
typedef struct {
    uint32_t prom_bank_off;
    uint32_t z80_bank_off[4];   /* [0]=16K@8000, [1]=8K@C000, [2]=4K@E000, [3]=2K@F000 */
    uint32_t display_counter;   /* 32-bit LSPC2 reload value ($3C0008/$3C000A) */
    int32_t  irq2_cyc_rem;      /* Remaining 68K cycles until next IRQ2 (<=0 inactive) */

    uint8_t  irq2_ctrl;         /* LSPCMODE bits 7..4 */
    uint8_t  irq1_pending;
    uint8_t  irq2_pending;
    uint8_t  auto_anim_speed;
    uint8_t  auto_anim_disabled;
    uint8_t  auto_anim_counter;
    uint8_t  auto_anim_frame_cnt;

    uint8_t  vec_use_bios;
    uint8_t  z80_use_bios;
    uint8_t  sram_unlocked;
    uint8_t  controller_select;
    uint8_t  hard_dip;          /* Active-low HW DIP ($300001) */

    uint8_t  sound_latch;
    uint8_t  result_code;
    uint8_t  pending_command;
    uint8_t  z80_nmi_enable;
    uint8_t  z80_nmi_pending;
    uint8_t  pad[3];
} mvs_hw_state_t;

static mvs_hw_state_t hw;

/* Active-low input registers */
static uint8_t  port_p1;        /* $300000 */
static uint8_t  port_p2;        /* $340000 */
static uint8_t  port_start;     /* $380000 */
static uint8_t  port_coin;      /* $320001 bits 0..5 */
static uint8_t  port_test;      /* $300081 */

/* Timing & stats */
static uint32_t frame_counter;
static uint32_t total_m68k_cycles;
static uint32_t total_z80_cycles;
static uint32_t total_irq2_count;
static uint32_t rtc_last_68k_cyc;
static int32_t  frame_m68k_base;
static int32_t  cur_slice_budget;
static int      in_m68k_exec;
static uint16_t mvs_vol_scale = 256u;

/* Live Cheat table */
typedef struct {
    uint32_t addr;
    uint16_t val;
    uint8_t  is_word;
    uint8_t  pad;
} mvs_cheat_entry_t;

static mvs_cheat_entry_t cheats[MVS_MAX_ACTIVE_CHEATS];
static int               cheat_cnt = 0;

/* ============================================================================
 * Live Cycle & Interrupt Helpers
 * ========================================================================== */

static inline uint32_t current_68k_total_cycles(void)
{
    if (in_m68k_exec) {
        int32_t spent = cur_slice_budget - C68K_MVS.ICount;
        if (spent < 0) spent = 0;
        return total_m68k_cycles + (uint32_t)spent;
    }
    return total_m68k_cycles;
}

static inline int32_t current_frame_68k_cycles(void)
{
    int32_t c = frame_m68k_base;
    if (in_m68k_exec) {
        int32_t spent = cur_slice_budget - C68K_MVS.ICount;
        if (spent > 0) c += spent;
    }
    if (c < 0) c = 0;
    if (c >= MVS_M68K_CYCLES_PER_FRAME) c = MVS_M68K_CYCLES_PER_FRAME - 1;
    return c;
}

static void mvs_sync_rtc(void)
{
    uint32_t now = current_68k_total_cycles();
    uint32_t delta = now - rtc_last_68k_cyc;
    if (delta) {
        rtc_last_68k_cyc = now;
        mvs_upd4990a_tick(delta);
    }
}

static void mvs_update_68k_irqs(void)
{
    /* Priority: IRQ2 (raster) > IRQ1 (VBlank) */
    if (hw.irq2_pending)      C68k_MVS_Set_IRQ(&C68K_MVS, 2, ASSERT_LINE);
    else if (hw.irq1_pending) C68k_MVS_Set_IRQ(&C68K_MVS, 1, ASSERT_LINE);
    else                      C68k_MVS_Set_IRQ(&C68K_MVS, 7, CLEAR_LINE);
}

static void mvs_reload_irq2_counter(void)
{
    /* display_counter counts 6 MHz pixel clocks (+1); 1 pixel clock = 2 68K cycles! */
    uint64_t cyc = ((uint64_t)hw.display_counter + 1ULL) << 1;
    if (cyc > 0x3fffffffULL) cyc = 0x3fffffffULL;
    hw.irq2_cyc_rem = (int32_t)cyc;
}

static uint16_t mvs_read_lspc_status(void)
{
    int32_t line = current_frame_68k_cycles() / MVS_CYCLES_PER_LINE;
    if (line >= MVS_RASTER_LINES) line = 0;
    uint32_t rc = (line < (int32_t)MVS_RASTER_LINE_RELOAD)
                  ? (MVS_RASTER_COUNTER_START + (uint32_t)line)
                  : (MVS_RASTER_COUNTER_RELOAD + (uint32_t)line - MVS_RASTER_LINE_RELOAD);
    return (uint16_t)((rc << 7) | (hw.auto_anim_counter & 7u));
}

/* ============================================================================
 * 68K & Z80 Banking Helpers
 * ========================================================================== */

static void mvs_apply_prom_bank(uint32_t bank_off)
{
    if (prom_logical_size <= 0x100000u) bank_off = 0u;
    else if (bank_off >= prom_logical_size) bank_off = 0x100000u;

    hw.prom_bank_off = bank_off;
    const uint8_t *bptr = NULL;
    uint32_t bsz = 0;
    if (bank_off < prom_size) {
        bptr = prom_rom + bank_off;
        bsz  = prom_size - bank_off;
        if (bsz > 0x100000u) bsz = 0x100000u;
    }
    C68K_MVS.fast_bank      = bptr;
    C68K_MVS.fast_bank_size = bsz;
    if (bptr && bsz > 0) {
        C68k_MVS_Set_Fetch(&C68K_MVS, 0x200000u, 0x2fffffu, (uintptr_t)bptr);
    }
}

static void mvs_apply_z80_maps(void)
{
    /* Low 32 KB: SM1 BIOS vs Cart M1 */
    const uint8_t *low = hw.z80_use_bios ? sm1_rom : m1_rom;
    uint32_t low_sz    = hw.z80_use_bios ? sm1_size : m1_size;
    if (low && low_sz >= 0x8000u) {
        Cz80_MVS_Set_Fetch(&CZ80_MVS, 0x0000u, 0x7fffu, (uintptr_t)low);
    }

    if (hw.z80_use_bios && sm1_rom && sm1_size >= 0x10000u) {
        /* When SM1 BIOS is mapped, map upper SM1 linearly at 0x8000..0xF7FF */
        Cz80_MVS_Set_Fetch(&CZ80_MVS, 0x8000u, 0xf7ffu, (uintptr_t)(sm1_rom + 0x8000u));
    } else if (m1_rom && m1_size > 0) {
        static const uint16_t lo_a[4] = { 0x8000u, 0xc000u, 0xe000u, 0xf000u };
        static const uint16_t hi_a[4] = { 0xbfffu, 0xdfffu, 0xefffu, 0xf7ffu };
        static const uint32_t w_sz[4] = { 0x4000u, 0x2000u, 0x1000u, 0x0800u };
        for (int b = 0; b < 4; b++) {
            uint32_t off = hw.z80_bank_off[b] & (m1_size - 1u);
            if (off + w_sz[b] > m1_size) off = 0;
            Cz80_MVS_Set_Fetch(&CZ80_MVS, lo_a[b], hi_a[b], (uintptr_t)(m1_rom + off));
        }
    }
    Cz80_MVS_Set_Fetch(&CZ80_MVS, 0xf800u, 0xffffu, (uintptr_t)mvs_z80_ram);
}

static void mvs_set_z80_bank(int bank, uint32_t offset)
{
    if (m1_size == 0) return;
    offset &= (m1_size - 1u);
    hw.z80_bank_off[bank] = offset;
    if (!hw.z80_use_bios) {
        static const uint16_t lo_a[4] = { 0x8000u, 0xc000u, 0xe000u, 0xf000u };
        static const uint16_t hi_a[4] = { 0xbfffu, 0xdfffu, 0xefffu, 0xf7ffu };
        Cz80_MVS_Set_Fetch(&CZ80_MVS, lo_a[bank], hi_a[bank], (uintptr_t)(m1_rom + offset));
    }
}

/* ============================================================================
 * Z80 Memory & Port Handlers
 * ========================================================================== */

static void ym2610_irq_cb(int irq)
{
    Cz80_MVS_Set_IRQ(&CZ80_MVS, 0, irq ? ASSERT_LINE : CLEAR_LINE);
}

static UINT8 z80_read8(UINT32 addr)
{
    addr &= 0xffffu;
    if (addr >= 0xf800u) return mvs_z80_ram[addr & 0x07ffu];
    if (hw.z80_use_bios) {
        return (sm1_rom && addr < sm1_size) ? sm1_rom[addr] : 0xffu;
    }
    if (!m1_rom || !m1_size) return 0xffu;
    if (addr < 0x8000u) return m1_rom[addr & (m1_size - 1u)];
    if (addr < 0xc000u) return m1_rom[(hw.z80_bank_off[0] + (addr & 0x3fffu)) & (m1_size - 1u)];
    if (addr < 0xe000u) return m1_rom[(hw.z80_bank_off[1] + (addr & 0x1fffu)) & (m1_size - 1u)];
    if (addr < 0xf000u) return m1_rom[(hw.z80_bank_off[2] + (addr & 0x0fffu)) & (m1_size - 1u)];
    return m1_rom[(hw.z80_bank_off[3] + (addr & 0x07ffu)) & (m1_size - 1u)];
}

static void z80_write8(UINT32 addr, UINT8 data)
{
    addr &= 0xffffu;
    if (addr >= 0xf800u) mvs_z80_ram[addr & 0x07ffu] = data;
}

static UINT8 z80_in_port(UINT16 port)
{
    switch (port & 0xffu) {
    case 0x00:
        hw.pending_command = 0;
        return hw.sound_latch;
    case 0x04: return ym2610_read(0);
    case 0x05: return ym2610_read(1);
    case 0x06: return ym2610_read(2);
    case 0x08: mvs_set_z80_bank(3, ((uint32_t)(port >> 8) & 0x7fu) << 11); break;
    case 0x09: mvs_set_z80_bank(2, ((uint32_t)(port >> 8) & 0x3fu) << 12); break;
    case 0x0a: mvs_set_z80_bank(1, ((uint32_t)(port >> 8) & 0x1fu) << 13); break;
    case 0x0b: mvs_set_z80_bank(0, ((uint32_t)(port >> 8) & 0x0fu) << 14); break;
    default: break;
    }
    return 0u;
}

static void z80_out_port(UINT16 port, UINT8 data)
{
    switch (port & 0xffu) {
    case 0x00:
        hw.sound_latch = 0;
        break;
    case 0x04: case 0x05: case 0x06: case 0x07:
        ym2610_write(port & 3, data);
        break;
    case 0x08:
        hw.z80_nmi_enable = 1;
        if (hw.z80_nmi_pending) {
            hw.z80_nmi_pending = 0;
            Cz80_MVS_Set_IRQ(&CZ80_MVS, IRQ_LINE_NMI, PULSE_LINE);
        }
        break;
    case 0x18:
        hw.z80_nmi_enable = 0;
        break;
    case 0x0c:
        hw.result_code = data;
        break;
    default:
        break;
    }
}

/* ============================================================================
 * 68K Slow-Path Memory & I/O Handlers (WRAM / P-ROM / BIOS handled in ITCM fast bus!)
 * ========================================================================== */

static inline uint8_t prom_read8_slow(uint32_t off)
{
    if (prom_logical_size == 0) return 0xffu;
    if (off >= prom_logical_size) off &= (prom_logical_size - 1u);
    if (off < prom_size) return prom_rom[off ^ 1u];
    return prom_pad_byte;
}

static inline uint16_t prom_read16_slow(uint32_t off)
{
    off &= ~1u;
    if (prom_logical_size == 0) return 0xffffu;
    if (off >= prom_logical_size) off &= (prom_logical_size - 1u);
    if (off + 1u < prom_size) return *(const uint16_t *)(prom_rom + off);
    return (uint16_t)(((uint16_t)prom_pad_byte << 8) | prom_pad_byte);
}

static uint16_t mvs_lspc_read16(uint32_t addr)
{
    switch (addr & 6u) {
    case 0x00:
    case 0x02: return mvs_vram_read_data();
    case 0x04: return mvs_vram_get_modulo();
    case 0x06: return mvs_read_lspc_status();
    default:   return 0xffffu;
    }
}

static void mvs_lspc_write16(uint32_t addr, uint16_t data)
{
    switch (addr & 0x0eu) {
    case 0x00: mvs_vram_set_offset(data); break;
    case 0x02: mvs_vram_write_data(data); break;
    case 0x04: mvs_vram_set_modulo(data); break;
    case 0x06:
        hw.auto_anim_speed    = (uint8_t)(data >> 8);
        hw.auto_anim_disabled = (data & 0x0008u) ? 1u : 0u;
        hw.irq2_ctrl          = (uint8_t)(data & 0x00f0u);
        break;
    case 0x08:
        hw.display_counter = (hw.display_counter & 0x0000ffffu) | ((uint32_t)data << 16);
        break;
    case 0x0a:
        hw.display_counter = (hw.display_counter & 0xffff0000u) | (uint32_t)data;
        if (hw.irq2_ctrl & IRQ2CTRL_LOAD_RELATIVE) {
            mvs_reload_irq2_counter();
        }
        break;
    case 0x0c:
        if (data & 0x0002u) hw.irq2_pending = 0;
        if (data & 0x0004u) hw.irq1_pending = 0;
        mvs_update_68k_irqs();
        break;
    default:
        break;
    }
}

static void mvs_sys_ctrl_write(uint32_t off, uint8_t val)
{
    (void)val;
    switch (off & 0x1fu) {
    case 0x01: mvs_video_set_dark_mode(0); break;
    case 0x11: mvs_video_set_dark_mode(1); break;
    case 0x03:
        hw.vec_use_bios       = 1;
        C68K_MVS.fast_vec_rom = bios68k_rom;
        break;
    case 0x13:
        hw.vec_use_bios       = 0;
        C68K_MVS.fast_vec_rom = prom_rom;
        break;
    case 0x0b:
        mvs_video_set_fix_bios(1);
        if (!hw.z80_use_bios) { hw.z80_use_bios = 1; mvs_apply_z80_maps(); }
        break;
    case 0x1b:
        mvs_video_set_fix_bios(0);
        if (hw.z80_use_bios)  { hw.z80_use_bios = 0; mvs_apply_z80_maps(); }
        break;
    case 0x0d: hw.sram_unlocked = 0; break;
    case 0x1d: hw.sram_unlocked = 1; break;
    case 0x0f: mvs_video_set_pal_bank(1); break;
    case 0x1f: mvs_video_set_pal_bank(0); break;
    default: break;
    }
}

static void mvs_send_sound_cmd(uint8_t cmd)
{
    hw.sound_latch     = cmd;
    hw.pending_command = 1;
    if (hw.z80_nmi_enable) {
        Cz80_MVS_Set_IRQ(&CZ80_MVS, IRQ_LINE_NMI, PULSE_LINE);
    } else {
        hw.z80_nmi_pending = 1;
    }
}

static UINT8 m68k_io_read8(UINT32 addr)
{
    addr &= 0x00ffffffu;
    switch (addr >> 20) {
    case 0x0:
        if (addr < 0x80u) return (hw.vec_use_bios ? bios68k_rom : prom_rom)[addr ^ 1u];
        return prom_read8_slow(addr);
    case 0x1: return mvs_wram[(addr & 0xffffu) ^ 1u];
    case 0x2: return prom_read8_slow(hw.prom_bank_off + (addr & 0xfffffu));
    case 0xc: return bios68k_rom[(addr & 0x1ffffu) ^ 1u];
    case 0xd: return mvs_sram[(addr & 0xffffu) ^ 1u];
    case 0x4: {
        uint16_t w = mvs_pal_read16((addr >> 1) & 0x0fffu);
        return (addr & 1u) ? (uint8_t)(w & 0xffu) : (uint8_t)(w >> 8);
    }
    case 0x8:
        return (addr & 1u) ? mvs_memcard[(addr >> 1) & 0x07ffu] : 0xffu;
    case 0x3:
        switch ((addr >> 16) & 0xffu) {
        case 0x30:
            if ((addr & 0x81u) == 0x81u) return port_test;
            return (addr & 1u) ? hw.hard_dip : port_p1;
        case 0x32:
            if ((addr & 1u) == 0u) {
                return hw.pending_command ? (uint8_t)(hw.result_code & 0x7fu) : hw.result_code;
            }
            mvs_sync_rtc();
            return (uint8_t)((port_coin & 0x3fu) | ((uint32_t)mvs_upd4990a_read() << 6));
        case 0x34:
            return (addr & 1u) ? 0xffu : port_p2;
        case 0x38:
            return (addr & 1u) ? 0xffu : port_start;
        case 0x3c:
            return (addr & 1u) ? 0xffu : (uint8_t)(mvs_lspc_read16(addr) >> 8);
        }
        break;
    default:
        break;
    }
    return 0xffu;
}

static UINT16 m68k_io_read16(UINT32 addr)
{
    addr &= 0x00fffffeu;
    if (__builtin_expect((addr & 0x00fff004u) == 0x003c0000u, 1)) {
        return mvs_vram_read_data();
    }
    switch (addr >> 20) {
    case 0x0:
        if (addr < 0x80u) return *(const uint16_t *)((hw.vec_use_bios ? bios68k_rom : prom_rom) + addr);
        return prom_read16_slow(addr);
    case 0x1: return *(const uint16_t *)(mvs_wram + (addr & 0xffffu));
    case 0x2: return prom_read16_slow(hw.prom_bank_off + (addr & 0xfffffu));
    case 0xc: return *(const uint16_t *)(bios68k_rom + (addr & 0x1ffffu));
    case 0xd: return *(const uint16_t *)(mvs_sram + (addr & 0xffffu));
    case 0x4: return mvs_pal_read16((addr >> 1) & 0x0fffu);
    case 0x8: return (uint16_t)(0xff00u | mvs_memcard[(addr >> 1) & 0x07ffu]);
    case 0x3:
        if (((addr >> 16) & 0xffu) == 0x3cu) return mvs_lspc_read16(addr);
        return (uint16_t)(((uint16_t)m68k_io_read8(addr) << 8) | m68k_io_read8(addr + 1u));
    default:
        break;
    }
    return 0xffffu;
}

static void m68k_io_write8(UINT32 addr, UINT8 data)
{
    addr &= 0x00ffffffu;
    switch (addr >> 20) {
    case 0x1:
        mvs_wram[(addr & 0xffffu) ^ 1u] = data;
        return;
    case 0x2:
        if ((addr & 0x0ffff0u) == 0x0ffff0u && prom_logical_size > 0x100000u) {
            mvs_apply_prom_bank(((uint32_t)(data & 7u) + 1u) << 20);
        }
        return;
    case 0x4:
        mvs_pal_write8(addr & 0x1fffu, data);
        return;
    case 0x8:
        if (addr & 1u) mvs_memcard[(addr >> 1) & 0x07ffu] = data;
        return;
    case 0xd:
        if (hw.sram_unlocked) mvs_sram[(addr & 0xffffu) ^ 1u] = data;
        return;
    case 0x3:
        switch ((addr >> 16) & 0xffu) {
        case 0x30: /* Watchdog kick */
            return;
        case 0x32:
            if ((addr & 1u) == 0u) mvs_send_sound_cmd(data);
            return;
        case 0x38: {
            uint8_t low = (uint8_t)(addr & 0xffu);
            if (low == 0x01u) {
                hw.controller_select = data & 1u;
            } else if (low == 0x51u || low == 0xd1u) {
                mvs_sync_rtc();
                mvs_upd4990a_write(data & 2u, data & 4u, data & 1u);
            }
            return;
        }
        case 0x3a:
            if (addr & 1u) mvs_sys_ctrl_write(addr & 0x1fu, data);
            return;
        case 0x3c:
            /* Writing MSB byte mirrors MSB into both halves; LSB-only is unmapped */
            if ((addr & 1u) == 0u) {
                mvs_lspc_write16(addr, (uint16_t)(((uint16_t)data << 8) | data));
            }
            return;
        }
        break;
    default:
        break;
    }
}

static void m68k_io_write16(UINT32 addr, UINT16 data)
{
    addr &= 0x00fffffeu;
    /* Ultra-hot LSPC2 VRAM data ($3C0002) & address ($3C0000) fast path */
    if (__builtin_expect(addr == 0x003c0002u, 1)) {
        mvs_vram_write_data(data);
        return;
    }
    if (__builtin_expect(addr == 0x003c0000u, 0)) {
        mvs_vram_set_offset(data);
        return;
    }
    switch (addr >> 20) {
    case 0x1:
        *(uint16_t *)(mvs_wram + (addr & 0xffffu)) = data;
        return;
    case 0x2:
        if ((addr & 0x0ffff0u) == 0x0ffff0u && prom_logical_size > 0x100000u) {
            mvs_apply_prom_bank(((uint32_t)(data & 7u) + 1u) << 20);
        }
        return;
    case 0x4:
        mvs_pal_write16((addr >> 1) & 0x0fffu, data);
        return;
    case 0x8:
        mvs_memcard[(addr >> 1) & 0x07ffu] = (uint8_t)(data & 0xffu);
        return;
    case 0xd:
        if (hw.sram_unlocked) *(uint16_t *)(mvs_sram + (addr & 0xffffu)) = data;
        return;
    case 0x3:
        switch ((addr >> 16) & 0xffu) {
        case 0x30: return;
        case 0x32: mvs_send_sound_cmd((uint8_t)(data >> 8)); return;
        case 0x38: m68k_io_write8(addr | 1u, (uint8_t)(data & 0xffu)); return;
        case 0x3a: mvs_sys_ctrl_write((addr | 1u) & 0x1fu, (uint8_t)(data & 0xffu)); return;
        case 0x3c: mvs_lspc_write16(addr, data); return;
        }
        break;
    default:
        break;
    }
}

/* ============================================================================
 * Live 68K WRAM Cheat Engine (0x100000..0x10FFFF)
 * ========================================================================== */

void mvs_cheat_clear(void) { cheat_cnt = 0; }
int  mvs_cheat_count(void) { return cheat_cnt; }

static int hex_dig(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int mvs_cheat_add_string(const char *code_str)
{
    if (!code_str) return 0;
    int added = 0;
    const char *p = code_str;
    while (*p && cheat_cnt < MVS_MAX_ACTIVE_CHEATS) {
        while (*p == ' ' || *p == '+' || *p == ',' || *p == ';' || *p == '\t') p++;
        if (!*p) break;

        uint32_t addr = 0;
        int adig = 0;
        while (hex_dig(*p) >= 0) { addr = (addr << 4) | (uint32_t)hex_dig(*p++); adig++; }
        if (adig == 0 || (*p != ':' && *p != '=')) {
            while (*p && *p != '+' && *p != ',' && *p != ';' && *p != ' ') p++;
            continue;
        }
        p++;

        uint32_t val = 0;
        int vdig = 0;
        while (hex_dig(*p) >= 0) { val = (val << 4) | (uint32_t)hex_dig(*p++); vdig++; }
        if (vdig == 0) continue;

        if (addr < 0x10000u) addr |= 0x100000u;
        if ((addr & 0xff0000u) != 0x100000u) continue;

        cheats[cheat_cnt].addr    = addr;
        cheats[cheat_cnt].val     = (uint16_t)val;
        cheats[cheat_cnt].is_word = (vdig > 2) ? 1u : 0u;
        cheat_cnt++;
        added++;
    }
    return added;
}

static void mvs_cheat_apply_frame(void)
{
    for (int i = 0; i < cheat_cnt; i++) {
        uint32_t a = cheats[i].addr & 0xffffu;
        if (cheats[i].is_word) {
            *(uint16_t *)(mvs_wram + (a & 0xfffeu)) = cheats[i].val;
        } else {
            mvs_wram[a ^ 1u] = (uint8_t)(cheats[i].val & 0xffu);
        }
    }
}

/* ============================================================================
 * Lifecycle: Init, Reset, Frame Execution
 * ========================================================================== */

static uint8_t *alloc_aligned16(uint8_t **ptr, uint32_t *rem, uint32_t size)
{
    uint32_t aligned = (size + 15u) & ~15u;
    if (!ptr || !*ptr || *rem < aligned) return NULL;
    uint8_t *res = *ptr;
    *ptr += aligned;
    *rem -= aligned;
    return res;
}

int mvs_init(const uint8_t *bios_xip, uint32_t bios_size,
             const uint8_t *rom_xip, uint32_t rom_size,
             uint8_t *free_ram, uint32_t free_ram_size,
             uint32_t rtc_year, uint32_t rtc_month, uint32_t rtc_day,
             uint32_t rtc_wday, uint32_t rtc_hour, uint32_t rtc_min, uint32_t rtc_sec)
{
    if (!bios_xip || bios_size < sizeof(mvs_bios_header_t)) return 0;
    if (!rom_xip  || rom_size  < sizeof(mvs_xip_header_t))  return 0;

    const mvs_bios_header_t *bh = (const mvs_bios_header_t *)bios_xip;
    const mvs_xip_header_t  *rh = (const mvs_xip_header_t *)rom_xip;
    if (bh->magic != MVSB_MAGIC || bh->version != MVSB_VERSION) return 0;
    if (rh->magic != MVSX_MAGIC || rh->version != MVSX_VERSION) return 0;

    bios_hdr          = bh;
    rom_hdr           = rh;
    bios68k_rom       = bios_xip + bh->bios68k_offset;
    sm1_rom           = bios_xip + bh->sm1_offset;
    sm1_size          = bh->sm1_size;
    prom_rom          = rom_xip + rh->prom_offset;
    prom_size         = rh->prom_size;
    prom_logical_size = rh->prom_logical_size;
    prom_pad_byte     = rh->prom_pad_byte;

    uint8_t *pool     = free_ram;
    uint32_t pool_rem = free_ram_size;

    /*
     * AXI SRAM Allocation (deterministic zero-malloc from _MVS_FREE_RAM_START ~525 KB):
     *   1. Reserve up to 512 KB for 2-way Sprite Tile Cache FIRST (critical for 60fps C-ROM XIP!),
     *      OR if M1 is LZSS-compressed, unpack M1 (128 KB) into AXI SRAM and give remaining ~384 KB
     *      (256 KB power-of-2 = 2,048 tiles) to Sprite Tile Cache!
     *   Note: If M1 is raw (uncompressed), keep M1 in XIP Flash (0 B RAM!) and give FULL 512 KB
     *      (4,096 tiles) to Sprite Tile Cache! Let's check free_ram_size dynamically!
     */
    m1_size = rh->m1_size;
    if (rh->flags & MVSX_FLAG_M1_LZSS) {
        uint8_t *dst = alloc_aligned16(&pool, &pool_rem, m1_size);
        if (!dst) return 0;
        mvs_lzss4k_decode(rom_xip + rh->m1_offset, dst, m1_size);
        m1_rom = dst;
    } else {
        /* Uncompressed M1: cache in AXI SRAM only if > 512 KB remains after reserving 512 KB tile cache */
        if (pool_rem >= 512u * 1024u + m1_size) {
            uint8_t *dst = alloc_aligned16(&pool, &pool_rem, m1_size);
            memcpy(dst, rom_xip + rh->m1_offset, m1_size);
            m1_rom = dst;
        } else {
            m1_rom = rom_xip + rh->m1_offset;
        }
    }

    mvs_video_init(bh, bios_xip, rh, rom_xip, pool, pool_rem);

    const uint8_t *vrom_a = rom_xip + rh->vrom_offset;
    const uint8_t *vrom_b = (rh->flags & MVSX_FLAG_VROM_SPLIT_B) && rh->vromb_size
                            ? (rom_xip + rh->vromb_offset) : NULL;
    ym2610_init(vrom_a, rh->vrom_size, rh->vrom_logical_size, rh->vrom_pad_byte,
                vrom_b, rh->vromb_size, rh->vromb_size, 0u, ym2610_irq_cb);

    mvs_upd4990a_init(12000000u, rtc_year, rtc_month, rtc_day, rtc_wday, rtc_hour, rtc_min, rtc_sec);

    /* Init C68K-MVS */
    C68k_MVS_Init(&C68K_MVS);
    C68k_MVS_Set_ReadB(&C68K_MVS,  m68k_io_read8);
    C68k_MVS_Set_ReadW(&C68K_MVS,  m68k_io_read16);
    C68k_MVS_Set_WriteB(&C68K_MVS, m68k_io_write8);
    C68k_MVS_Set_WriteW(&C68K_MVS, m68k_io_write16);
    uint32_t fixed_sz = (prom_size < 0x100000u) ? prom_size : 0x100000u;
    C68k_MVS_Set_Fast_MVS_Bus(&C68K_MVS, prom_rom, fixed_sz, NULL, 0, mvs_wram, bios68k_rom, bios68k_rom);
    if (fixed_sz > 0) {
        C68k_MVS_Set_Fetch(&C68K_MVS, 0x000000u, fixed_sz - 1u, (uintptr_t)prom_rom);
    }
    C68k_MVS_Set_Fetch(&C68K_MVS, 0x100000u, 0x1fffffu, (uintptr_t)mvs_wram);
    C68k_MVS_Set_Fetch(&C68K_MVS, 0xc00000u, 0xc1ffffu, (uintptr_t)bios68k_rom);

    /* Init CZ80-MVS */
    Cz80_MVS_Init(&CZ80_MVS);
    Cz80_MVS_Set_ReadB(&CZ80_MVS,   z80_read8);
    Cz80_MVS_Set_WriteB(&CZ80_MVS,  z80_write8);
    Cz80_MVS_Set_INPort(&CZ80_MVS,  z80_in_port);
    Cz80_MVS_Set_OUTPort(&CZ80_MVS, z80_out_port);

    /* Clear Backup SRAM & Memory Card once at init (preserved across soft reset!) */
    memset(mvs_sram, 0, sizeof(mvs_sram));
    memset(mvs_memcard, 0, sizeof(mvs_memcard));
    hw.hard_dip = 0xffu; /* All DIPs OFF = Normal MVS cabinet */

    mvs_cheat_clear();
    mvs_reset();
    return 1;
}

void mvs_reset(void)
{
    uint8_t saved_dip = hw.hard_dip;
    memset(mvs_wram, 0, sizeof(mvs_wram));
    memset(mvs_z80_ram, 0, sizeof(mvs_z80_ram));
    memset(&hw, 0, sizeof(hw));

    hw.hard_dip         = saved_dip;
    hw.vec_use_bios     = 1;
    hw.z80_use_bios     = 1;
    hw.z80_nmi_enable   = 1;
    hw.z80_bank_off[0]  = 0x8000u;
    hw.z80_bank_off[1]  = 0xc000u;
    hw.z80_bank_off[2]  = 0xe000u;
    hw.z80_bank_off[3]  = 0xf000u;

    port_p1    = 0xffu;
    port_p2    = 0xffu;
    port_start = 0x8fu; /* Memory card not inserted (bits 4..5=0 -> wait: 0x8F matches NJEMU!) */
    port_coin  = 0x3fu;
    port_test  = 0xc0u;

    frame_counter     = 0;
    total_m68k_cycles = 0;
    total_z80_cycles  = 0;
    total_irq2_count  = 0;
    rtc_last_68k_cyc  = 0;
    frame_m68k_base   = 0;
    cur_slice_budget  = 0;
    in_m68k_exec      = 0;

    C68K_MVS.fast_vec_rom = bios68k_rom;
    mvs_apply_prom_bank((prom_logical_size > 0x100000u) ? 0x100000u : 0u);
    mvs_apply_z80_maps();

    mvs_video_reset();
    ym2610_reset();

    C68k_MVS_Reset(&C68K_MVS);
    Cz80_MVS_Reset(&CZ80_MVS);
}

void mvs_shutdown(void)
{
    bios_hdr = NULL;
    rom_hdr  = NULL;
}

void mvs_set_volume_scale(uint16_t factor) { mvs_vol_scale = factor; }
void mvs_set_dip(uint8_t dip)              { hw.hard_dip = dip; }
uint8_t mvs_get_dip(void)                  { return hw.hard_dip; }

void mvs_video_render_snapshot(uint16_t *lcd_fb, mvs_display_mode_t disp_mode)
{
    if (!lcd_fb || !rom_hdr || !bios_hdr) return;
    mvs_video_clear_letterbox(lcd_fb);
    mvs_video_render_lines(lcd_fb, 16, 239, disp_mode,
                           hw.auto_anim_counter, hw.auto_anim_disabled);
}

static void mvs_update_inputs(const mvs_input_t *inp)
{
    uint16_t b = inp ? inp->buttons : 0u;

    uint8_t p1 = 0xffu;
    if (b & MVS_BTN_UP)    p1 &= (uint8_t)~0x01u;
    if (b & MVS_BTN_DOWN)  p1 &= (uint8_t)~0x02u;
    if (b & MVS_BTN_LEFT)  p1 &= (uint8_t)~0x04u;
    if (b & MVS_BTN_RIGHT) p1 &= (uint8_t)~0x08u;
    if (b & MVS_BTN_A)     p1 &= (uint8_t)~0x10u;
    if (b & MVS_BTN_B)     p1 &= (uint8_t)~0x20u;
    if (b & MVS_BTN_C)     p1 &= (uint8_t)~0x40u;
    if (b & MVS_BTN_D)     p1 &= (uint8_t)~0x80u;
    port_p1 = p1;

    uint8_t st = 0x8fu;
    if (b & MVS_BTN_START)  st &= (uint8_t)~0x01u;
    if (b & MVS_BTN_SELECT) st &= (uint8_t)~0x02u;
    port_start = st;

    uint8_t cn = 0x3fu;
    if (b & MVS_BTN_COIN)    cn &= (uint8_t)~0x01u;
    if (b & MVS_BTN_SERVICE) cn &= (uint8_t)~0x04u;
    port_coin = cn;

    uint8_t ts = 0xc0u;
    if (b & MVS_BTN_TEST) ts &= (uint8_t)~0x80u;
    port_test = ts;
}

void mvs_run_frame(uint16_t *lcd_fb, int render_video,
                   int16_t *audio_out, int audio_samples,
                   const mvs_input_t *inp, mvs_display_mode_t disp_mode)
{
    if (!rom_hdr || !bios_hdr) return;

    mvs_update_inputs(inp);

    int32_t m68k_done = 0;
    int32_t z80_done  = 0;
    int32_t aud_done  = 0;
    int     last_rendered_y = 15; /* Last Neo Geo scanline rendered (visible 16..239) */
    const int32_t max_quantum = MVS_M68K_CYCLES_PER_FRAME / 16; /* 12,672 68K cyc = 16 slices */

    if (render_video && lcd_fb) {
        mvs_video_clear_letterbox(lcd_fb);
    }

    while (m68k_done < MVS_M68K_CYCLES_PER_FRAME) {
        int32_t step = MVS_M68K_CYCLES_PER_FRAME - m68k_done;
        if (step > max_quantum) step = max_quantum;

        /* Event-driven IRQ2 raster slicing: break right at IRQ2 deadline if enabled! */
        int hit_irq2 = 0;
        if ((hw.irq2_ctrl & IRQ2CTRL_ENABLE) && hw.irq2_cyc_rem > 0 && hw.irq2_cyc_rem <= step) {
            step = hw.irq2_cyc_rem;
            if (step < 1) step = 1;
            hit_irq2 = 1;
        }

        frame_m68k_base  = m68k_done;
        cur_slice_budget = step;
        in_m68k_exec     = 1;
        int32_t ran68k   = C68k_MVS_Exec(&C68K_MVS, step);
        in_m68k_exec     = 0;

        total_m68k_cycles += (uint32_t)ran68k;
        m68k_done         += ran68k;

        /* Advance IRQ2 counter if active */
        if (hw.irq2_cyc_rem > 0) {
            hw.irq2_cyc_rem -= ran68k;
            if (hw.irq2_cyc_rem <= 0) {
                if (hw.irq2_ctrl & IRQ2CTRL_ENABLE) {
                    /* Flush partial scanlines up to current beam position BEFORE IRQ2 modifies VRAM! */
                    if (render_video && lcd_fb) {
                        int cur_line = m68k_done / MVS_CYCLES_PER_LINE;
                        int vis_end  = cur_line - 1;
                        if (vis_end > 239) vis_end = 239;
                        if (vis_end > last_rendered_y) {
                            mvs_video_render_lines(lcd_fb, last_rendered_y + 1, vis_end, disp_mode,
                                                   hw.auto_anim_counter, hw.auto_anim_disabled);
                            last_rendered_y = vis_end;
                        }
                    }
                    hw.irq2_pending = 1;
                    total_irq2_count++;
                    mvs_update_68k_irqs();
                }
                if (hw.irq2_ctrl & IRQ2CTRL_AUTOLOAD_REPEAT) {
                    mvs_reload_irq2_counter();
                } else {
                    hw.irq2_cyc_rem = 0;
                }
            }
        }
        (void)hit_irq2;

        /* Sync Z80 to 1/3 of 68K progress (always kept live even on mute for BIOS/EOS handshakes!) */
        int32_t z80_target = m68k_done / 3;
        int32_t z80_need   = z80_target - z80_done;
        if (z80_need > 0) {
            int32_t ranz = Cz80_MVS_Exec(&CZ80_MVS, z80_need);
            total_z80_cycles += (uint32_t)ranz;
            z80_done         += ranz;
            ym2610_tick_timers(ranz);
        }

        /* Quarter-frame (~240 Hz, ~75 samples/chunk) YM2610 synthesis: 4x less call overhead, crisp SFX/EOS! */
        if (audio_samples > 0) {
            int32_t aud_target = (int32_t)(((int64_t)m68k_done * (int64_t)audio_samples)
                                           / (int64_t)MVS_M68K_CYCLES_PER_FRAME);
            if (aud_target > audio_samples) aud_target = audio_samples;
            int32_t aud_need = aud_target - aud_done;
            if (aud_need >= 64 || (m68k_done >= MVS_M68K_CYCLES_PER_FRAME && aud_need > 0)) {
                if (audio_out) {
                    ym2610_update_mono_scaled(audio_out + aud_done, aud_need, mvs_vol_scale);
                } else {
                    ym2610_advance_muted(aud_need);
                }
                aud_done += aud_need;
            }
        }
    }

    /* Render any remaining visible scanlines (full frame 16..239 when no IRQ2 splits occurred!) */
    if (render_video && lcd_fb && last_rendered_y < 239) {
        mvs_video_render_lines(lcd_fb, last_rendered_y + 1, 239, disp_mode,
                               hw.auto_anim_counter, hw.auto_anim_disabled);
    }

    /* End-of-frame VBlank: sync RTC, reload VBlank IRQ2, advance auto-anim, assert IRQ1 */
    mvs_sync_rtc();

    if (hw.irq2_ctrl & IRQ2CTRL_AUTOLOAD_VBLANK) {
        mvs_reload_irq2_counter();
    }
    if (!hw.auto_anim_disabled) {
        if (hw.auto_anim_frame_cnt == 0) {
            hw.auto_anim_frame_cnt = hw.auto_anim_speed;
            hw.auto_anim_counter++;
        } else {
            hw.auto_anim_frame_cnt--;
        }
    }

    hw.irq1_pending = 1;
    mvs_update_68k_irqs();

    /* Apply live 68K WRAM cheats every frame */
    if (cheat_cnt > 0) {
        mvs_cheat_apply_frame();
    }

    /* Flush any remaining fractional audio samples for this frame */
    if (audio_samples > aud_done) {
        int32_t rem = audio_samples - aud_done;
        if (audio_out) {
            ym2610_update_mono_scaled(audio_out + aud_done, rem, mvs_vol_scale);
        } else {
            ym2610_advance_muted(rem);
        }
    }

    frame_counter++;
}

/* ============================================================================
 * Queries & Diagnostics
 * ========================================================================== */

int         mvs_audio_rate(void)          { return 18000; }
uint8_t     mvs_default_ctrl_preset(void) { return rom_hdr ? rom_hdr->default_ctrl_preset : MVS_CTRL_3BTN_ACTION; }
const char *mvs_short_name(void)          { return rom_hdr ? rom_hdr->short_name : ""; }

void mvs_get_stats(mvs_stats_t *out)
{
    if (!out) return;
    out->m68k_cycles = total_m68k_cycles;
    out->z80_cycles  = total_z80_cycles;
    out->frame_count = frame_counter;
    out->irq2_count  = total_irq2_count;
    mvs_video_get_cache_stats(&out->tile_cache_hits, &out->tile_cache_misses);
}

uint8_t  mvs_debug_read_wram8(uint32_t offset)  { return mvs_wram[(offset & 0xffffu) ^ 1u]; }
uint16_t mvs_debug_read_wram16(uint32_t offset) { return *(const uint16_t *)(mvs_wram + (offset & 0xfffeu)); }
uint8_t  mvs_debug_read_sram8(uint32_t offset)  { return mvs_sram[(offset & 0xffffu) ^ 1u]; }
uint32_t mvs_debug_get_68k_pc(void)             { return C68k_MVS_Get_Reg(&C68K_MVS, C68K_PC); }
uint8_t  mvs_debug_get_z80_reply(void)          { return hw.result_code; }

/* ============================================================================
 * Streaming LZSS4K+RLE SaveState ("MVSS", ~55-75 KB compressed -> fits 128 KB Flash slot!)
 * ========================================================================== */

#define MVS_STATE_MAGIC   0x5353564Du /* "MVSS" */
#define MVS_STATE_VERSION 1u

typedef struct {
    const mvs_stream_io_t *base;
    uint8_t  buf[256];
    uint32_t pos;
    int      err;
} mvs_swriter_t;

static int sw_flush(mvs_swriter_t *w)
{
    if (w->err) return 0;
    if (w->pos > 0) {
        if (!w->base->write(w->base->ctx, w->buf, w->pos)) { w->err = 1; return 0; }
        w->pos = 0;
    }
    return 1;
}

static int sw_put(mvs_swriter_t *w, uint8_t b)
{
    if (w->err) return 0;
    w->buf[w->pos++] = b;
    if (w->pos == sizeof(w->buf)) return sw_flush(w);
    return 1;
}

static int sw_write_lzss(mvs_swriter_t *w, const uint8_t *in, uint32_t len)
{
    uint8_t lit[64];
    uint32_t lit_n = 0, i = 0;
    while (i < len) {
        uint32_t r = 1;
        while (i + r < len && in[i + r] == in[i] && r < 66u) r++;

        uint32_t best_l = 0, best_d = 0;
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
            if (lit_n) {
                if (!sw_put(w, (uint8_t)(lit_n - 1u))) return 0;
                for (uint32_t k = 0; k < lit_n; k++) if (!sw_put(w, lit[k])) return 0;
                lit_n = 0;
            }
            if (!sw_put(w, (uint8_t)(0x40u + r - 3u))) return 0;
            if (!sw_put(w, in[i])) return 0;
            i += r;
        } else if (best_l >= 3u) {
            if (lit_n) {
                if (!sw_put(w, (uint8_t)(lit_n - 1u))) return 0;
                for (uint32_t k = 0; k < lit_n; k++) if (!sw_put(w, lit[k])) return 0;
                lit_n = 0;
            }
            if (best_l <= 9u) {
                if (!sw_put(w, (uint8_t)(0x80u | ((best_l - 3u) << 4) | (best_d >> 8)))) return 0;
                if (!sw_put(w, (uint8_t)(best_d & 0xffu))) return 0;
            } else {
                if (!sw_put(w, (uint8_t)(0x80u | (7u << 4) | (best_d >> 8)))) return 0;
                if (!sw_put(w, (uint8_t)(best_d & 0xffu))) return 0;
                if (!sw_put(w, (uint8_t)(best_l - 10u))) return 0;
            }
            i += best_l;
        } else {
            lit[lit_n++] = in[i++];
            if (lit_n == 64u) {
                if (!sw_put(w, (uint8_t)(lit_n - 1u))) return 0;
                for (uint32_t k = 0; k < lit_n; k++) if (!sw_put(w, lit[k])) return 0;
                lit_n = 0;
            }
        }
    }
    if (lit_n) {
        if (!sw_put(w, (uint8_t)(lit_n - 1u))) return 0;
        for (uint32_t k = 0; k < lit_n; k++) if (!sw_put(w, lit[k])) return 0;
    }
    return 1;
}

static int sr_read_lzss(const mvs_stream_io_t *io, uint8_t *dst, uint32_t target_len)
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
            uint8_t b1 = 0;
            if (!io->read(io->ctx, &b1, 1u)) return 0;
            uint32_t lcode = (uint32_t)(tok >> 4) & 7u;
            uint32_t d     = (((uint32_t)tok & 0x0fu) << 8) | (uint32_t)b1;
            uint32_t n;
            if (lcode < 7u) {
                n = lcode + 3u;
            } else {
                uint8_t b2 = 0;
                if (!io->read(io->ctx, &b2, 1u)) return 0;
                n = (uint32_t)b2 + 10u;
            }
            if (d == 0u || d > out || out + n > target_len) return 0;
            for (uint32_t k = 0; k < n; k++) dst[out + k] = dst[out + k - d];
            out += n;
        }
    }
    return 1;
}

typedef struct {
    uint32_t magic;
    uint32_t version;
    char     short_name[16];
    uint32_t frame_counter;
    uint32_t total_m68k_cycles;
    uint32_t total_z80_cycles;
    uint32_t ym_size;
} mvs_state_hdr_t;

typedef struct {
    uint32_t D[8], A[8], USP, PC, SR, HaltState;
    int32_t  IRQLine, IRQState;
} mvs_c68k_snap_t;

typedef struct {
    uint16_t BC, DE, HL, AF, IX, IY, SP, PC;
    uint16_t BC2, DE2, HL2, AF2, R, IFF;
    uint8_t  I, IM, HaltState, pad;
    int32_t  IRQLine, IRQState;
} mvs_cz80_snap_t;

int mvs_state_save(const mvs_stream_io_t *io)
{
    if (!io || !io->write || !rom_hdr) return 0;

    mvs_state_hdr_t sh;
    memset(&sh, 0, sizeof(sh));
    sh.magic             = MVS_STATE_MAGIC;
    sh.version           = MVS_STATE_VERSION;
    memcpy(sh.short_name, rom_hdr->short_name, sizeof(sh.short_name));
    sh.frame_counter     = frame_counter;
    sh.total_m68k_cycles = total_m68k_cycles;
    sh.total_z80_cycles  = total_z80_cycles;
    sh.ym_size           = ym2610_state_size();
    if (!io->write(io->ctx, &sh, sizeof(sh))) return 0;

    mvs_c68k_snap_t s68;
    for (int i = 0; i < 8; i++) { s68.D[i] = C68K_MVS.D[i]; s68.A[i] = C68K_MVS.A[i]; }
    s68.USP       = C68K_MVS.USP;
    s68.PC        = C68k_MVS_Get_Reg(&C68K_MVS, C68K_PC);
    s68.SR        = C68k_MVS_Get_Reg(&C68K_MVS, C68K_SR);
    s68.HaltState = C68K_MVS.HaltState;
    s68.IRQLine   = C68K_MVS.IRQLine;
    s68.IRQState  = C68K_MVS.IRQState;
    if (!io->write(io->ctx, &s68, sizeof(s68))) return 0;

    mvs_cz80_snap_t sz80;
    sz80.BC        = CZ80_MVS.BC.W;
    sz80.DE        = CZ80_MVS.DE.W;
    sz80.HL        = CZ80_MVS.HL.W;
    sz80.AF        = CZ80_MVS.AF.W;
    sz80.IX        = CZ80_MVS.IX.W;
    sz80.IY        = CZ80_MVS.IY.W;
    sz80.SP        = CZ80_MVS.SP.W;
    sz80.PC        = (uint16_t)Cz80_MVS_Get_Reg(&CZ80_MVS, CZ80_PC);
    sz80.BC2       = CZ80_MVS.BC2.W;
    sz80.DE2       = CZ80_MVS.DE2.W;
    sz80.HL2       = CZ80_MVS.HL2.W;
    sz80.AF2       = CZ80_MVS.AF2.W;
    sz80.R         = CZ80_MVS.R.W;
    sz80.IFF       = CZ80_MVS.IFF.W;
    sz80.I         = CZ80_MVS.I;
    sz80.IM        = CZ80_MVS.IM;
    sz80.HaltState = CZ80_MVS.HaltState;
    sz80.pad       = 0;
    sz80.IRQLine   = CZ80_MVS.IRQLine;
    sz80.IRQState  = CZ80_MVS.IRQState;
    if (!io->write(io->ctx, &sz80, sizeof(sz80))) return 0;

    mvs_video_regs_t vregs;
    mvs_video_get_regs(&vregs);
    mvs_upd4990a_t rsnap;
    mvs_upd4990a_get_state(&rsnap);
    if (!io->write(io->ctx, &hw,    sizeof(hw)))    return 0;
    if (!io->write(io->ctx, &vregs, sizeof(vregs))) return 0;
    if (!io->write(io->ctx, &rsnap, sizeof(rsnap))) return 0;

    uint8_t ym_buf[4096];
    if (sh.ym_size > sizeof(ym_buf)) return 0;
    ym2610_get_state(ym_buf);

    mvs_swriter_t sw = { io, {0}, 0, 0 };
    if (!sw_write_lzss(&sw, ym_buf, sh.ym_size))                               return 0;
    if (!sw_write_lzss(&sw, mvs_wram, sizeof(mvs_wram)))                       return 0;
    if (!sw_write_lzss(&sw, mvs_sram, sizeof(mvs_sram)))                       return 0;
    if (!sw_write_lzss(&sw, mvs_z80_ram, sizeof(mvs_z80_ram)))                 return 0;
    if (!sw_write_lzss(&sw, mvs_memcard, sizeof(mvs_memcard)))                 return 0;
    if (!sw_write_lzss(&sw, (const uint8_t *)mvs_vram_lo, sizeof(mvs_vram_lo))) return 0;
    if (!sw_write_lzss(&sw, (const uint8_t *)mvs_vram_hi, sizeof(mvs_vram_hi))) return 0;
    if (!sw_write_lzss(&sw, (const uint8_t *)mvs_pal_ram, sizeof(mvs_pal_ram))) return 0;
    return sw_flush(&sw);
}

int mvs_state_load(const mvs_stream_io_t *io)
{
    if (!io || !io->read || !rom_hdr) return 0;

    mvs_state_hdr_t sh;
    if (!io->read(io->ctx, &sh, sizeof(sh))) return 0;
    if (sh.magic != MVS_STATE_MAGIC || sh.version != MVS_STATE_VERSION) return 0;
    if (memcmp(sh.short_name, rom_hdr->short_name, sizeof(sh.short_name)) != 0) return 0;
    if (sh.ym_size != ym2610_state_size()) return 0;

    mvs_c68k_snap_t s68;
    mvs_cz80_snap_t sz80;
    mvs_video_regs_t vregs;
    mvs_upd4990a_t rsnap;
    if (!io->read(io->ctx, &s68,   sizeof(s68)))   return 0;
    if (!io->read(io->ctx, &sz80,  sizeof(sz80)))  return 0;
    if (!io->read(io->ctx, &hw,    sizeof(hw)))    return 0;
    if (!io->read(io->ctx, &vregs, sizeof(vregs))) return 0;
    if (!io->read(io->ctx, &rsnap, sizeof(rsnap))) return 0;

    uint8_t ym_buf[4096];
    if (sh.ym_size > sizeof(ym_buf)) return 0;
    if (!sr_read_lzss(io, ym_buf, sh.ym_size))                         return 0;
    if (!sr_read_lzss(io, mvs_wram, sizeof(mvs_wram)))                 return 0;
    if (!sr_read_lzss(io, mvs_sram, sizeof(mvs_sram)))                 return 0;
    if (!sr_read_lzss(io, mvs_z80_ram, sizeof(mvs_z80_ram)))           return 0;
    if (!sr_read_lzss(io, mvs_memcard, sizeof(mvs_memcard)))           return 0;
    if (!sr_read_lzss(io, (uint8_t *)mvs_vram_lo, sizeof(mvs_vram_lo))) return 0;
    if (!sr_read_lzss(io, (uint8_t *)mvs_vram_hi, sizeof(mvs_vram_hi))) return 0;
    if (!sr_read_lzss(io, (uint8_t *)mvs_pal_ram, sizeof(mvs_pal_ram))) return 0;

    frame_counter     = sh.frame_counter;
    total_m68k_cycles = sh.total_m68k_cycles;
    total_z80_cycles  = sh.total_z80_cycles;
    rtc_last_68k_cyc  = total_m68k_cycles;

    /* Restore memory maps BEFORE restoring PC! */
    C68K_MVS.fast_vec_rom = hw.vec_use_bios ? bios68k_rom : prom_rom;
    mvs_apply_prom_bank(hw.prom_bank_off);
    mvs_apply_z80_maps();

    for (int i = 0; i < 8; i++) { C68K_MVS.D[i] = s68.D[i]; C68K_MVS.A[i] = s68.A[i]; }
    C68K_MVS.USP       = s68.USP;
    C68k_MVS_Set_Reg(&C68K_MVS, C68K_SR, s68.SR);
    C68k_MVS_Set_Reg(&C68K_MVS, C68K_PC, s68.PC);
    C68K_MVS.HaltState = s68.HaltState;
    C68K_MVS.IRQLine   = s68.IRQLine;
    C68K_MVS.IRQState  = s68.IRQState;

    CZ80_MVS.BC.W      = sz80.BC;
    CZ80_MVS.DE.W      = sz80.DE;
    CZ80_MVS.HL.W      = sz80.HL;
    CZ80_MVS.AF.W      = sz80.AF;
    CZ80_MVS.IX.W      = sz80.IX;
    CZ80_MVS.IY.W      = sz80.IY;
    CZ80_MVS.SP.W      = sz80.SP;
    Cz80_MVS_Set_Reg(&CZ80_MVS, CZ80_PC, sz80.PC);
    CZ80_MVS.BC2.W     = sz80.BC2;
    CZ80_MVS.DE2.W     = sz80.DE2;
    CZ80_MVS.HL2.W     = sz80.HL2;
    CZ80_MVS.AF2.W     = sz80.AF2;
    CZ80_MVS.R.W       = sz80.R;
    CZ80_MVS.IFF.W     = sz80.IFF;
    CZ80_MVS.I         = sz80.I;
    CZ80_MVS.IM        = sz80.IM;
    CZ80_MVS.HaltState = sz80.HaltState;
    CZ80_MVS.IRQLine   = sz80.IRQLine;
    CZ80_MVS.IRQState  = sz80.IRQState;

    mvs_video_set_regs(&vregs);
    mvs_upd4990a_set_state(&rsnap);
    ym2610_set_state(ym_buf);
    return 1;
}
