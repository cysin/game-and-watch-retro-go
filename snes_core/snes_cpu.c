#include "snes_internal.h"

/*
 * Compact ITCM-Resident WDC 65C816 CPU + Hardware I/O + Event Scheduler
 *
 * Designed for 280 MHz ARM Cortex-M7 (64 KB ITCM):
 *   - Event-driven per-scanline timing (DRAM refresh, H/V-IRQ, HDMA, HBlank)
 *   - Inline fast 4 KB MemMap lookups; out-of-line slow I/O
 *   - Full Emulation (E=1) & Native (E=0) modes, 8/16-bit M/X, 8/16-bit BCD
 *   - Instant WAI fast-forward to next_event
 */

/* DTCM 4 KB per-page bus speed table (6=FastROM/IO, 8=SlowROM/WRAM) & packed PC page cache */
SNES_DTCM uint8_t        g_page_cyc[4096];
SNES_DTCM snes_pc_cache_t g_pc = { 0xFFFFFFFFu, NULL, 8 };

/* Provable pure-poll idle-loop detector (DTCM, reset per scanline for SaveState determinism) */
static SNES_DTCM uint32_t g_poll_sig0, g_poll_sig1, g_poll_sig2, g_poll_sig3;
static SNES_DTCM uint8_t  g_poll_dirty, g_poll_armed;

void snes_cpu_rebuild_page_cyc(void)
{
    uint8_t fast = g_cpu.memsel ? 6u : 8u;
    for (uint32_t bank = 0; bank < 0x100u; bank++) {
        uint32_t p0 = bank << 4;
        if ((bank & 0x7Fu) < 0x40u) {
            uint8_t hi_cyc = (bank >= 0x80u) ? fast : 8u;
            g_page_cyc[p0 + 0u] = 8u; /* $0000-$0FFF WRAM */
            g_page_cyc[p0 + 1u] = 8u; /* $1000-$1FFF WRAM */
            g_page_cyc[p0 + 2u] = 6u; /* $2000-$2FFF PPU/APU */
            g_page_cyc[p0 + 3u] = 6u; /* $3000-$3FFF PPU/APU */
            g_page_cyc[p0 + 4u] = 6u; /* $4000-$4FFF CPU/DMA ($4016/$4017 adds +6) */
            g_page_cyc[p0 + 5u] = 6u; /* $5000-$5FFF IO */
            g_page_cyc[p0 + 6u] = 8u; /* $6000-$6FFF SRAM/Exp */
            g_page_cyc[p0 + 7u] = 8u; /* $7000-$7FFF SRAM/Exp */
            for (uint32_t k = 8u; k < 16u; k++) g_page_cyc[p0 + k] = hi_cyc;
        } else {
            uint8_t bcyc = (bank >= 0xC0u) ? fast : 8u;
            for (uint32_t k = 0u; k < 16u; k++) g_page_cyc[p0 + k] = bcyc;
        }
    }
    g_pc.page    = 0xFFFFFFFFu;
    g_poll_dirty = 1u;
    g_poll_armed = 0u;
}

/* Fast ITCM bus access helpers (Direct WRAM < $2000 + 0-wait DTCM g_map + g_page_cyc) */
SNES_ITCM SNES_NOINLINE static uint8_t cpu_read8(uint32_t addr)
{
    if (__builtin_expect(addr < 0x2000u, 1)) {
        g_cpu.cycles += 8;
        uint8_t v = g_wram[addr];
        g_cpu.mdr = v;
        return v;
    }
    uint32_t page = (addr >> 12) & 0xFFFu;
    g_cpu.cycles += g_page_cyc[page];
    uint8_t *p = g_map[page];
    if (__builtin_expect(!SNES_MAP_IS_SPECIAL(p), 1)) {
        uint8_t v = p[addr & 0x0FFFu];
        g_cpu.mdr = v;
        return v;
    }
    g_poll_dirty = 1u;
    return snes_read8_slow(addr, p);
}

SNES_ITCM SNES_NOINLINE static void cpu_write8(uint32_t addr, uint8_t v)
{
    g_cpu.mdr = v;
    if (__builtin_expect(addr < 0x2000u, 1)) {
        /* Direct Page / Stack / Bank 0 WRAM fast-path (skips AXI g_write_map!) */
        if (g_wram[addr] != v) g_poll_dirty = 1u;
        g_cpu.cycles += 8;
        g_wram[addr] = v;
        return;
    }
    g_poll_dirty = 1u;
    uint32_t page = (addr >> 12) & 0xFFFu;
    g_cpu.cycles += g_page_cyc[page];
    uint8_t *p = g_write_map[page];
    if (__builtin_expect(!SNES_MAP_IS_SPECIAL(p), 1)) {
        p[addr & 0x0FFFu] = v;
        return;
    }
    snes_write8_slow(addr, v, p);
}

SNES_ITCM SNES_NOINLINE static uint16_t cpu_read16(uint32_t addr)
{
    if (__builtin_expect(addr < 0x1FFFu, 1)) {
        g_cpu.cycles += 16;
        uint16_t v;
        memcpy(&v, &g_wram[addr], 2u);
        g_cpu.mdr = (uint8_t)(v >> 8);
        return v;
    }
    uint32_t off = addr & 0x0FFFu;
    if (__builtin_expect(off < 0x0FFFu, 1)) {
        uint32_t page = (addr >> 12) & 0xFFFu;
        uint8_t *p = g_map[page];
        if (__builtin_expect(!SNES_MAP_IS_SPECIAL(p), 1)) {
            g_cpu.cycles += (int32_t)g_page_cyc[page] << 1;
            uint8_t lo = p[off];
            uint8_t hi = p[off + 1u];
            g_cpu.mdr = hi;
            return (uint16_t)(lo | ((uint16_t)hi << 8));
        }
    }
    uint8_t lo = cpu_read8(addr);
    uint8_t hi = cpu_read8((addr + 1u) & 0xFFFFFFu);
    return (uint16_t)(lo | ((uint16_t)hi << 8));
}

SNES_ITCM SNES_NOINLINE static void cpu_write16(uint32_t addr, uint16_t v)
{
    if (__builtin_expect(addr < 0x1FFFu, 1)) {
        uint8_t lo = (uint8_t)(v & 0xFFu);
        uint8_t hi = (uint8_t)(v >> 8);
        if (g_wram[addr] != lo || g_wram[addr + 1u] != hi) g_poll_dirty = 1u;
        g_cpu.cycles += 16;
        g_cpu.mdr = hi;
        g_wram[addr]      = lo;
        g_wram[addr + 1u] = hi;
        return;
    }
    g_poll_dirty = 1u;
    uint32_t off = addr & 0x0FFFu;
    if (__builtin_expect(off < 0x0FFFu, 1)) {
        uint32_t page = (addr >> 12) & 0xFFFu;
        uint8_t *p = g_write_map[page];
        if (__builtin_expect(!SNES_MAP_IS_SPECIAL(p), 1)) {
            g_cpu.cycles += (int32_t)g_page_cyc[page] << 1;
            g_cpu.mdr = (uint8_t)(v >> 8);
            p[off]      = (uint8_t)(v & 0xFFu);
            p[off + 1u] = (uint8_t)(v >> 8);
            return;
        }
    }
    cpu_write8(addr, (uint8_t)(v & 0xFFu));
    cpu_write8((addr + 1u) & 0xFFFFFFu, (uint8_t)(v >> 8));
}

static inline uint16_t cpu_read16_bank0(uint16_t addr)
{
    if (__builtin_expect(addr != 0xFFFFu, 1)) return cpu_read16(addr);
    uint8_t lo = cpu_read8(addr);
    uint8_t hi = cpu_read8(0u);
    return (uint16_t)(lo | ((uint16_t)hi << 8));
}

static inline uint32_t cpu_read24_bank0(uint16_t addr)
{
    uint8_t b0 = cpu_read8(addr);
    uint8_t b1 = cpu_read8((uint16_t)(addr + 1u));
    uint8_t b2 = cpu_read8((uint16_t)(addr + 2u));
    return (uint32_t)b0 | ((uint32_t)b1 << 8) | ((uint32_t)b2 << 16);
}

static inline uint16_t cpu_read16_dp(uint16_t addr)
{
    if (__builtin_expect(!g_cpu.e && addr != 0xFFFFu, 1)) return cpu_read16(addr);
    uint8_t lo = cpu_read8(addr);
    uint16_t a2 = (g_cpu.e && (g_cpu.d & 0xFFu) == 0u)
                  ? (uint16_t)((addr & 0xFF00u) | ((addr + 1u) & 0xFFu))
                  : (uint16_t)(addr + 1u);
    uint8_t hi = cpu_read8(a2);
    return (uint16_t)(lo | ((uint16_t)hi << 8));
}

static inline void cpu_write16_dp(uint16_t addr, uint16_t v)
{
    if (__builtin_expect(!g_cpu.e && addr != 0xFFFFu, 1)) { cpu_write16(addr, v); return; }
    cpu_write8(addr, (uint8_t)(v & 0xFFu));
    uint16_t a2 = (g_cpu.e && (g_cpu.d & 0xFFu) == 0u)
                  ? (uint16_t)((addr & 0xFF00u) | ((addr + 1u) & 0xFFu))
                  : (uint16_t)(addr + 1u);
    cpu_write8(a2, (uint8_t)(v >> 8));
}

SNES_ITCM SNES_NOINLINE static uint8_t fetch8_reload(void)
{
    uint32_t addr = ((uint32_t)g_cpu.pbr << 16) | g_cpu.pc;
    uint32_t page = addr >> 12;
    uint8_t *p = g_map[page];
    g_cpu.pc++;
    g_cpu.cycles += g_page_cyc[page];
    if (__builtin_expect(!SNES_MAP_IS_SPECIAL(p), 1)) {
        g_pc.base = p;
        g_pc.page = page;
        g_pc.cyc  = g_page_cyc[page];
        uint8_t v = p[addr & 0x0FFFu];
        g_cpu.mdr = v;
        return v;
    }
    g_poll_dirty = 1u;
    uint8_t v = snes_read8_slow(addr, p);
    p = g_map[page];
    if (!SNES_MAP_IS_SPECIAL(p)) {
        g_pc.base = p;
        g_pc.page = page;
        g_pc.cyc  = g_page_cyc[page];
    }
    return v;
}

SNES_ITCM SNES_NOINLINE static uint8_t fetch8(void)
{
    uint32_t pc = g_cpu.pc;
    uint32_t page = ((uint32_t)g_cpu.pbr << 4) | (pc >> 12);
    if (__builtin_expect(page == g_pc.page, 1)) {
        g_cpu.pc = (uint16_t)(pc + 1u);
        g_cpu.cycles += g_pc.cyc;
        uint8_t v = g_pc.base[pc & 0x0FFFu];
        g_cpu.mdr = v;
        return v;
    }
    return fetch8_reload();
}

SNES_ITCM SNES_NOINLINE static uint16_t fetch16(void)
{
    uint32_t pc = g_cpu.pc;
    uint32_t page = ((uint32_t)g_cpu.pbr << 4) | (pc >> 12);
    uint32_t off = pc & 0x0FFFu;
    if (__builtin_expect(page == g_pc.page && off < 0x0FFFu, 1)) {
        g_cpu.pc = (uint16_t)(pc + 2u);
        g_cpu.cycles += (g_pc.cyc << 1);
        uint8_t lo = g_pc.base[off];
        uint8_t hi = g_pc.base[off + 1u];
        g_cpu.mdr = hi;
        return (uint16_t)(lo | ((uint16_t)hi << 8));
    }
    uint8_t lo = fetch8();
    uint8_t hi = fetch8();
    return (uint16_t)(lo | ((uint16_t)hi << 8));
}

static inline uint32_t fetch24(void)
{
    uint16_t lo16 = fetch16();
    uint8_t  b2   = fetch8();
    return (uint32_t)lo16 | ((uint32_t)b2 << 16);
}

/* Stack operations (direct WRAM fast-path when S < $2000 — 99.99% of all SNES code!) */
static inline void push8(uint8_t v)
{
    uint16_t s = g_cpu.s;
    if (__builtin_expect(s < 0x2000u, 1)) {
        if (g_wram[s] != v) g_poll_dirty = 1u;
        g_wram[s] = v;
        g_cpu.mdr = v;
        g_cpu.cycles += 8;
    } else {
        cpu_write8(s, v);
    }
    if (g_cpu.e) g_cpu.s = (uint16_t)(0x0100u | ((s - 1u) & 0xFFu));
    else         g_cpu.s = (uint16_t)(s - 1u);
}

static inline uint8_t pull8(void)
{
    uint16_t s = g_cpu.e ? (uint16_t)(0x0100u | ((g_cpu.s + 1u) & 0xFFu))
                         : (uint16_t)(g_cpu.s + 1u);
    g_cpu.s = s;
    if (__builtin_expect(s < 0x2000u, 1)) {
        uint8_t v = g_wram[s];
        g_cpu.mdr = v;
        g_cpu.cycles += 8;
        return v;
    }
    return cpu_read8(s);
}

/* 65C816 new stack ops (PEA/PEI/PER/PHD/PLD/JSL/RTL) do not wrap page 1 even in E=1 on real hardware */
SNES_ITCM SNES_NOINLINE static void push8_n(uint8_t v)
{
    uint16_t s = g_cpu.s;
    if (__builtin_expect(s < 0x2000u, 1)) {
        if (g_wram[s] != v) g_poll_dirty = 1u;
        g_wram[s] = v;
        g_cpu.mdr = v;
        g_cpu.cycles += 8;
    } else {
        cpu_write8(s, v);
    }
    g_cpu.s = (uint16_t)(s - 1u);
    if (g_cpu.e) g_cpu.s = (uint16_t)(0x0100u | (g_cpu.s & 0xFFu));
}

SNES_ITCM SNES_NOINLINE static uint8_t pull8_n(void)
{
    uint16_t s = (uint16_t)(g_cpu.s + 1u);
    g_cpu.s = s;
    uint8_t v;
    if (__builtin_expect(s < 0x2000u, 1)) {
        v = g_wram[s];
        g_cpu.mdr = v;
        g_cpu.cycles += 8;
    } else {
        v = cpu_read8(s);
    }
    if (g_cpu.e) g_cpu.s = (uint16_t)(0x0100u | (g_cpu.s & 0xFFu));
    return v;
}

static inline void push16(uint16_t v)
{
    push8((uint8_t)(v >> 8));
    push8((uint8_t)(v & 0xFFu));
}

static inline uint16_t pull16(void)
{
    uint8_t lo = pull8();
    uint8_t hi = pull8();
    return (uint16_t)(lo | ((uint16_t)hi << 8));
}

/* Status flag helpers */
static inline void set_nz8(uint8_t v)
{
    g_cpu.p = (uint8_t)((g_cpu.p & ~(CPU_FLAG_N | CPU_FLAG_Z)) |
                        (v & 0x80u) | (v == 0u ? CPU_FLAG_Z : 0u));
}

static inline void set_nz16(uint16_t v)
{
    g_cpu.p = (uint8_t)((g_cpu.p & ~(CPU_FLAG_N | CPU_FLAG_Z)) |
                        ((v >> 8) & 0x80u) | (v == 0u ? CPU_FLAG_Z : 0u));
}

/* Addressing mode helpers */
static inline uint16_t addr_dp(void)
{
    uint8_t off = fetch8();
    if (g_cpu.d & 0xFFu) g_cpu.cycles += 6;
    return (uint16_t)(g_cpu.d + off);
}

static inline uint16_t addr_dpx(void)
{
    uint8_t off = fetch8();
    g_cpu.cycles += 6;
    if (g_cpu.d & 0xFFu) g_cpu.cycles += 6;
    if (g_cpu.e && (g_cpu.d & 0xFFu) == 0u) {
        return (uint16_t)((g_cpu.d & 0xFF00u) | ((off + g_cpu.x) & 0xFFu));
    }
    return (uint16_t)(g_cpu.d + off + g_cpu.x);
}

static inline uint16_t addr_dpy(void)
{
    uint8_t off = fetch8();
    g_cpu.cycles += 6;
    if (g_cpu.d & 0xFFu) g_cpu.cycles += 6;
    if (g_cpu.e && (g_cpu.d & 0xFFu) == 0u) {
        return (uint16_t)((g_cpu.d & 0xFF00u) | ((off + g_cpu.y) & 0xFFu));
    }
    return (uint16_t)(g_cpu.d + off + g_cpu.y);
}

static inline uint32_t addr_abs(void)
{
    return ((uint32_t)g_cpu.dbr << 16) | fetch16();
}

static inline uint32_t addr_absx(void)
{
    uint32_t base = ((uint32_t)g_cpu.dbr << 16) | fetch16();
    return (base + g_cpu.x) & 0xFFFFFFu;
}

static inline uint32_t addr_absy(void)
{
    uint32_t base = ((uint32_t)g_cpu.dbr << 16) | fetch16();
    return (base + g_cpu.y) & 0xFFFFFFu;
}

static inline uint32_t addr_long(void)
{
    return fetch24();
}

static inline uint32_t addr_longx(void)
{
    return (fetch24() + g_cpu.x) & 0xFFFFFFu;
}

static inline uint32_t addr_ind_dp(void)
{
    uint16_t dp = addr_dp();
    return ((uint32_t)g_cpu.dbr << 16) | cpu_read16_dp(dp);
}

static inline uint32_t addr_ind_dpx(void)
{
    uint16_t dp = addr_dpx();
    return ((uint32_t)g_cpu.dbr << 16) | cpu_read16_dp(dp);
}

static inline uint32_t addr_ind_dpy(void)
{
    uint16_t dp = addr_dp();
    uint32_t base = ((uint32_t)g_cpu.dbr << 16) | cpu_read16_dp(dp);
    return (base + g_cpu.y) & 0xFFFFFFu;
}

static inline uint32_t addr_ind_long(void)
{
    uint16_t dp = addr_dp();
    return cpu_read24_bank0(dp);
}

static inline uint32_t addr_ind_longy(void)
{
    uint16_t dp = addr_dp();
    return (cpu_read24_bank0(dp) + g_cpu.y) & 0xFFFFFFu;
}

static inline uint16_t addr_sr(void)
{
    uint8_t off = fetch8();
    g_cpu.cycles += 6;
    return (uint16_t)(g_cpu.s + off);
}

static inline uint32_t addr_sry(void)
{
    uint16_t sp = addr_sr();
    uint32_t base = ((uint32_t)g_cpu.dbr << 16) | cpu_read16_bank0(sp);
    g_cpu.cycles += 6;
    return (base + g_cpu.y) & 0xFFFFFFu;
}

/* ALU Operations (8-bit & 16-bit, Binary & Decimal BCD — kept out-of-line in ITCM to save ~14 KB) */
SNES_ITCM SNES_NOINLINE static void op_adc8(uint8_t v)
{
    uint8_t a = (uint8_t)(g_cpu.a & 0xFFu);
    uint32_t c = g_cpu.p & CPU_FLAG_C;
    uint32_t res;
    if (g_cpu.p & CPU_FLAG_D) {
        int lo = (a & 0x0Fu) + (v & 0x0Fu) + (int)c;
        if (lo > 9) lo += 6;
        int hi = (a & 0xF0u) + (v & 0xF0u) + (lo > 0x0F ? 0x10 : 0) + (lo & 0x0F);
        uint8_t vflag = (~(a ^ v) & (a ^ (uint8_t)hi) & 0x80u) ? CPU_FLAG_V : 0u;
        if (hi > 0x9F) hi += 0x60;
        g_cpu.p = (uint8_t)((g_cpu.p & ~(CPU_FLAG_C | CPU_FLAG_V)) |
                            (hi > 0xFF ? CPU_FLAG_C : 0u) | vflag);
        res = (uint32_t)hi & 0xFFu;
    } else {
        res = (uint32_t)a + (uint32_t)v + c;
        uint8_t vflag = (~(a ^ v) & (a ^ (uint8_t)res) & 0x80u) ? CPU_FLAG_V : 0u;
        g_cpu.p = (uint8_t)((g_cpu.p & ~(CPU_FLAG_C | CPU_FLAG_V)) |
                            (res > 0xFFu ? CPU_FLAG_C : 0u) | vflag);
    }
    g_cpu.a = (uint16_t)((g_cpu.a & 0xFF00u) | (res & 0xFFu));
    set_nz8((uint8_t)res);
}

SNES_ITCM SNES_NOINLINE static void op_adc16(uint16_t v)
{
    uint16_t a = g_cpu.a;
    uint32_t c = g_cpu.p & CPU_FLAG_C;
    uint32_t res;
    if (g_cpu.p & CPU_FLAG_D) {
        uint32_t r = (a & 0x000Fu) + (v & 0x000Fu) + c;
        if (r > 0x0009u) r += 0x0006u;
        r = (a & 0x00F0u) + (v & 0x00F0u) + (r > 0x000Fu ? 0x0010u : 0u) + (r & 0x000Fu);
        if (r > 0x009Fu) r += 0x0060u;
        r = (a & 0x0F00u) + (v & 0x0F00u) + (r > 0x00FFu ? 0x0100u : 0u) + (r & 0x00FFu);
        if (r > 0x09FFu) r += 0x0600u;
        r = (a & 0xF000u) + (v & 0xF000u) + (r > 0x0FFFu ? 0x1000u : 0u) + (r & 0x0FFFu);
        uint8_t vflag = (~(a ^ v) & (a ^ (uint16_t)r) & 0x8000u) ? CPU_FLAG_V : 0u;
        if (r > 0x9FFFu) r += 0x6000u;
        g_cpu.p = (uint8_t)((g_cpu.p & ~(CPU_FLAG_C | CPU_FLAG_V)) |
                            (r > 0xFFFFu ? CPU_FLAG_C : 0u) | vflag);
        res = r & 0xFFFFu;
    } else {
        res = (uint32_t)a + (uint32_t)v + c;
        uint8_t vflag = (~(a ^ v) & (a ^ (uint16_t)res) & 0x8000u) ? CPU_FLAG_V : 0u;
        g_cpu.p = (uint8_t)((g_cpu.p & ~(CPU_FLAG_C | CPU_FLAG_V)) |
                            (res > 0xFFFFu ? CPU_FLAG_C : 0u) | vflag);
    }
    g_cpu.a = (uint16_t)res;
    set_nz16(g_cpu.a);
}

SNES_ITCM SNES_NOINLINE static void op_sbc8(uint8_t v)
{
    uint8_t a = (uint8_t)(g_cpu.a & 0xFFu);
    uint8_t nv = (uint8_t)(v ^ 0xFFu);
    uint32_t c = g_cpu.p & CPU_FLAG_C;
    uint32_t res;
    if (g_cpu.p & CPU_FLAG_D) {
        int lo = (a & 0x0Fu) + (nv & 0x0Fu) + (int)c;
        if (lo <= 0x0F) lo -= 6;
        int hi = (a & 0xF0u) + (nv & 0xF0u) + (lo > 0x0F ? 0x10 : 0) + (lo & 0x0F);
        uint8_t vflag = (~(a ^ nv) & (a ^ (uint8_t)hi) & 0x80u) ? CPU_FLAG_V : 0u;
        if (hi <= 0xFF) hi -= 0x60;
        g_cpu.p = (uint8_t)((g_cpu.p & ~(CPU_FLAG_C | CPU_FLAG_V)) |
                            (hi > 0xFF ? CPU_FLAG_C : 0u) | vflag);
        res = (uint32_t)hi & 0xFFu;
    } else {
        res = (uint32_t)a + (uint32_t)nv + c;
        uint8_t vflag = (~(a ^ nv) & (a ^ (uint8_t)res) & 0x80u) ? CPU_FLAG_V : 0u;
        g_cpu.p = (uint8_t)((g_cpu.p & ~(CPU_FLAG_C | CPU_FLAG_V)) |
                            (res > 0xFFu ? CPU_FLAG_C : 0u) | vflag);
    }
    g_cpu.a = (uint16_t)((g_cpu.a & 0xFF00u) | (res & 0xFFu));
    set_nz8((uint8_t)res);
}

SNES_ITCM SNES_NOINLINE static void op_sbc16(uint16_t v)
{
    uint16_t a = g_cpu.a;
    uint16_t nv = (uint16_t)(v ^ 0xFFFFu);
    uint32_t c = g_cpu.p & CPU_FLAG_C;
    uint32_t res;
    if (g_cpu.p & CPU_FLAG_D) {
        int32_t r = (int32_t)(a & 0x000Fu) + (int32_t)(nv & 0x000Fu) + (int32_t)c;
        if (r <= 0x000F) r -= 0x0006;
        r = (int32_t)(a & 0x00F0u) + (int32_t)(nv & 0x00F0u) + (r > 0x000F ? 0x0010 : 0) + (r & 0x000F);
        if (r <= 0x00FF) r -= 0x0060;
        r = (int32_t)(a & 0x0F00u) + (int32_t)(nv & 0x0F00u) + (r > 0x00FF ? 0x0100 : 0) + (r & 0x00FF);
        if (r <= 0x0FFF) r -= 0x0600;
        r = (int32_t)(a & 0xF000u) + (int32_t)(nv & 0xF000u) + (r > 0x0FFF ? 0x1000 : 0) + (r & 0x0FFF);
        uint8_t vflag = (~(a ^ nv) & (a ^ (uint16_t)r) & 0x8000u) ? CPU_FLAG_V : 0u;
        if (r <= 0xFFFF) r -= 0x6000;
        g_cpu.p = (uint8_t)((g_cpu.p & ~(CPU_FLAG_C | CPU_FLAG_V)) |
                            (r > 0xFFFF ? CPU_FLAG_C : 0u) | vflag);
        res = (uint32_t)r & 0xFFFFu;
    } else {
        res = (uint32_t)a + (uint32_t)nv + c;
        uint8_t vflag = (~(a ^ nv) & (a ^ (uint16_t)res) & 0x8000u) ? CPU_FLAG_V : 0u;
        g_cpu.p = (uint8_t)((g_cpu.p & ~(CPU_FLAG_C | CPU_FLAG_V)) |
                            (res > 0xFFFFu ? CPU_FLAG_C : 0u) | vflag);
    }
    g_cpu.a = (uint16_t)res;
    set_nz16(g_cpu.a);
}

static inline void op_cmp8(uint8_t reg, uint8_t v)
{
    uint16_t r = (uint16_t)reg - (uint16_t)v;
    g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_C) | (reg >= v ? CPU_FLAG_C : 0u));
    set_nz8((uint8_t)r);
}

static inline void op_cmp16(uint16_t reg, uint16_t v)
{
    uint32_t r = (uint32_t)reg - (uint32_t)v;
    g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_C) | (reg >= v ? CPU_FLAG_C : 0u));
    set_nz16((uint16_t)r);
}

/* Cycle-exact VBlank/HBlank + provably hardware-exact pure-poll backward-branch fast-forward.
 * Single NOINLINE ITCM helper keeps all 9 branch opcodes in cpu_exec_until ultra-compact! */
SNES_ITCM SNES_NOINLINE static void try_branch_ff(int8_t rel, int32_t target)
{
    if (g_cpu.nmi_pending || (g_cpu.irq_line && !(g_cpu.p & CPU_FLAG_I))) {
        g_poll_armed = 0u;
        g_poll_dirty = 1u;
        return;
    }

    if (rel >= -6) {
        uint32_t pc   = g_cpu.pc;
        uint32_t page = ((uint32_t)g_cpu.pbr << 4) | (pc >> 12);
        uint32_t off  = pc & 0x0FFFu;
        if (page == g_pc.page && off <= 0x0FF9u) {
            const uint8_t *code = g_pc.base + off;
            if (rel == -4 && g_cpu.d == 0u && code[0] == 0xA5u) {
                g_cpu.cycles = target;
                return;
            }
            if (rel == -5 && (code[0] == 0xADu || code[0] == 0x2Cu)) {
                uint16_t a = (uint16_t)(code[1] | ((uint16_t)code[2] << 8));
                if (a == 0x4212u) {
                    int32_t ff = (g_cpu.cycles < SNES_HBLANK_START && target > SNES_HBLANK_START)
                                 ? SNES_HBLANK_START : target;
                    if (ff > g_cpu.cycles) g_cpu.cycles = ff;
                    return;
                }
                if (a == 0x4210u || (a < 0x2000u && (g_cpu.dbr & 0x7Fu) < 0x40u)) {
                    g_cpu.cycles = target;
                    return;
                }
            }
            if (rel == -6 && g_cpu.d == 0u && code[0] == 0xA5u && code[2] == 0xC5u) {
                g_cpu.cycles = target;
                return;
            }
        }
    }

    /* Provable pure-poll detector: if ZERO WRAM/SRAM/IO state changed and ZERO I/O reads
     * occurred since the previous pass and all 10 registers match, snap to next event! */
    uint32_t s0 = ((uint32_t)g_cpu.e << 24) | ((uint32_t)g_cpu.pbr << 16) | g_cpu.pc;
    uint32_t s1 = ((uint32_t)g_cpu.a << 16) | g_cpu.x;
    uint32_t s2 = ((uint32_t)g_cpu.y << 16) | g_cpu.s;
    uint32_t s3 = ((uint32_t)g_cpu.d << 16) | ((uint32_t)g_cpu.dbr << 8) | g_cpu.p;
    if (!g_poll_dirty && g_poll_armed &&
        s0 == g_poll_sig0 && s1 == g_poll_sig1 && s2 == g_poll_sig2 && s3 == g_poll_sig3) {
        g_cpu.cycles = target;
        return;
    }
    g_poll_sig0  = s0;
    g_poll_sig1  = s1;
    g_poll_sig2  = s2;
    g_poll_sig3  = s3;
    g_poll_dirty = 0u;
    g_poll_armed = 1u;
}

static inline void op_branch(bool cond, int32_t target)
{
    int8_t rel = (int8_t)fetch8();
    if (cond) {
        uint16_t old_pc = g_cpu.pc;
        g_cpu.pc = (uint16_t)(old_pc + rel);
        g_cpu.cycles += 6;
        if (g_cpu.e && ((old_pc ^ g_cpu.pc) & 0xFF00u)) g_cpu.cycles += 6;
        if (__builtin_expect(rel < 0 && g_cpu.cycles < target, 0)) {
            try_branch_ff(rel, target);
        }
    }
}

static void cpu_interrupt(uint16_t vec_native, uint16_t vec_emu, bool is_brk)
{
    g_poll_dirty = 1u;
    g_poll_armed = 0u;
    g_cpu.waiting = 0u;
    if (!g_cpu.e) {
        push8(g_cpu.pbr);
        push16(g_cpu.pc);
        push8(g_cpu.p);
        g_cpu.p = (uint8_t)((g_cpu.p | CPU_FLAG_I) & ~CPU_FLAG_D);
        g_cpu.pbr = 0u;
        g_cpu.pc = cpu_read16_bank0(vec_native);
    } else {
        push16(g_cpu.pc);
        push8((uint8_t)(is_brk ? (g_cpu.p | 0x10u) : (g_cpu.p & ~0x10u)));
        g_cpu.p = (uint8_t)((g_cpu.p | CPU_FLAG_I) & ~CPU_FLAG_D);
        g_cpu.pbr = 0u;
        g_cpu.pc = cpu_read16_bank0(vec_emu);
    }
    g_cpu.cycles += 12;
}

void snes_cpu_trigger_nmi(void)
{
    cpu_interrupt(0xFFEAu, 0xFFFAu, false);
}

void snes_cpu_trigger_irq(void)
{
    cpu_interrupt(0xFFEEu, 0xFFFEu, false);
}

void snes_cpu_reset(void)
{
    memset(&g_cpu, 0, sizeof(g_cpu));
    g_poll_dirty = 1u;
    g_poll_armed = 0u;
    g_cpu.s         = 0x01FFu;
    g_cpu.p         = CPU_FLAG_M | CPU_FLAG_X | CPU_FLAG_I;
    g_cpu.e         = 1u;
    g_cpu.wrio      = 0xFFu;
    g_cpu.wrmpya    = 0xFFu;
    g_cpu.wrdiva    = 0xFFFFu;
    g_cpu.htime     = 0x1FFu;
    g_cpu.vtime     = 0x1FFu;
    g_cpu.v_total   = g_snes.is_pal ? SNES_PAL_LINES : SNES_NTSC_LINES;
    g_cpu.spc_ratio = g_snes.is_pal ? SNES_SPC_RATIO_PAL : SNES_SPC_RATIO_NTSC;
    snes_cpu_rebuild_page_cyc();
    g_cpu.pc        = (uint16_t)(snes_read8(0x00FFFCu) | ((uint16_t)snes_read8(0x00FFFDu) << 8));
    g_cpu.next_event = SNES_DRAM_REFRESH;
}

void snes_cpu_update_next_event(void)
{
    int32_t ne = SNES_LINE_CYCLES;
    if (!g_cpu.dram_refreshed && SNES_DRAM_REFRESH < ne) ne = SNES_DRAM_REFRESH;
    if (!g_cpu.hdma_done && g_cpu.v_counter < g_ppu.vdisp && SNES_HDMA_CYCLE < ne) ne = SNES_HDMA_CYCLE;

    uint8_t irq_mode = (g_cpu.nmitimen >> 4) & 3u;
    if (irq_mode != 0u && !g_cpu.hirq_fired) {
        bool v_match = (irq_mode == 1u) || (g_cpu.v_counter == g_cpu.vtime);
        if (v_match) {
            int32_t target_cyc = (irq_mode == 2u) ? 4 : ((int32_t)g_cpu.htime * 4 + 14);
            if (target_cyc >= SNES_LINE_CYCLES) target_cyc = SNES_LINE_CYCLES - 4;
            if (target_cyc < ne) ne = target_cyc;
        }
    }
    g_cpu.next_event = ne;
}

uint8_t snes_cpu_io_read(uint16_t addr)
{
    switch (addr) {
        case 0x4016u: {
            g_cpu.cycles += 6; /* Legacy joypad port is 12 master cycles total */
            uint8_t bit = (uint8_t)((g_cpu.joy_shift[0] >> 31) & 1u);
            if (!g_cpu.joy_strobe) g_cpu.joy_shift[0] = (g_cpu.joy_shift[0] << 1) | 1u;
            return (g_cpu.mdr & 0xFCu) | bit;
        }
        case 0x4017u: {
            g_cpu.cycles += 6;
            uint8_t bit = (uint8_t)((g_cpu.joy_shift[1] >> 31) & 1u);
            if (!g_cpu.joy_strobe) g_cpu.joy_shift[1] = (g_cpu.joy_shift[1] << 1) | 1u;
            return (g_cpu.mdr & 0xE0u) | 0x1Cu | bit;
        }
        case 0x4210u: {
            uint8_t v = (g_cpu.nmi_flag ? 0x80u : 0x00u) | (g_cpu.mdr & 0x70u) | 0x02u;
            g_cpu.nmi_flag = 0u;
            return v;
        }
        case 0x4211u: {
            uint8_t v = (g_cpu.irq_flag ? 0x80u : 0x00u) | (g_cpu.mdr & 0x7Fu);
            g_cpu.irq_flag = 0u;
            g_cpu.irq_line = 0u;
            return v;
        }
        case 0x4212u: {
            uint8_t v = (g_cpu.mdr & 0x3Eu);
            if (g_cpu.in_vblank) v |= 0x80u;
            if (g_cpu.cycles >= SNES_HBLANK_START) v |= 0x40u;
            if (g_cpu.auto_joy_busy) v |= 0x01u;
            return v;
        }
        case 0x4213u: return g_cpu.wrio;
        case 0x4214u: return (uint8_t)(g_cpu.rddiv & 0xFFu);
        case 0x4215u: return (uint8_t)(g_cpu.rddiv >> 8);
        case 0x4216u: return (uint8_t)(g_cpu.rdmpy & 0xFFu);
        case 0x4217u: return (uint8_t)(g_cpu.rdmpy >> 8);
        case 0x4218u: return (uint8_t)(g_cpu.joy_latch[0] & 0xFFu);
        case 0x4219u: return (uint8_t)(g_cpu.joy_latch[0] >> 8);
        case 0x421Au: return (uint8_t)(g_cpu.joy_latch[1] & 0xFFu);
        case 0x421Bu: return (uint8_t)(g_cpu.joy_latch[1] >> 8);
        case 0x421Cu:
        case 0x421Du:
        case 0x421Eu:
        case 0x421Fu: return 0x00u;
        default:      return g_cpu.mdr;
    }
}

void snes_cpu_io_write(uint16_t addr, uint8_t val)
{
    switch (addr) {
        case 0x4016u: {
            uint8_t prev = g_cpu.joy_strobe;
            g_cpu.joy_strobe = val & 1u;
            if (prev && !g_cpu.joy_strobe) {
                g_cpu.joy_shift[0] = ((uint32_t)g_cpu.joy_in[0] << 16) | 0x0000FFFFu;
                g_cpu.joy_shift[1] = ((uint32_t)g_cpu.joy_in[1] << 16) | 0x0000FFFFu;
            }
            break;
        }
        case 0x4200u: {
            uint8_t old_nmi = g_cpu.nmitimen & 0x80u;
            g_cpu.nmitimen = val;
            if (!old_nmi && (val & 0x80u) && g_cpu.nmi_flag) {
                g_cpu.nmi_pending = 1u;
            }
            if ((val & 0x30u) == 0u) {
                g_cpu.irq_flag = 0u;
                g_cpu.irq_line = 0u;
            }
            snes_cpu_update_next_event();
            break;
        }
        case 0x4201u:
            if ((g_cpu.wrio & 0x80u) && !(val & 0x80u)) {
                /* Latch PPU H/V counters */
                g_ppu.ophct = (uint16_t)((g_cpu.cycles >> 2) % 340);
                g_ppu.opvct = g_cpu.v_counter;
                g_ppu.stat78 |= 0x40u;
            }
            g_cpu.wrio = val;
            break;
        case 0x4202u: g_cpu.wrmpya = val; break;
        case 0x4203u:
            g_cpu.wrmpyb = val;
            g_cpu.rdmpy  = (uint16_t)((uint32_t)g_cpu.wrmpya * (uint32_t)val);
            break;
        case 0x4204u: g_cpu.wrdiva = (uint16_t)((g_cpu.wrdiva & 0xFF00u) | val); break;
        case 0x4205u: g_cpu.wrdiva = (uint16_t)((g_cpu.wrdiva & 0x00FFu) | ((uint16_t)val << 8)); break;
        case 0x4206u:
            g_cpu.wrdivb = val;
            if (val == 0u) {
                g_cpu.rddiv = 0xFFFFu;
                g_cpu.rdmpy = g_cpu.wrdiva;
            } else {
                g_cpu.rddiv = (uint16_t)(g_cpu.wrdiva / val);
                g_cpu.rdmpy = (uint16_t)(g_cpu.wrdiva % val);
            }
            break;
        case 0x4207u: g_cpu.htime = (uint16_t)((g_cpu.htime & 0x0100u) | val); snes_cpu_update_next_event(); break;
        case 0x4208u: g_cpu.htime = (uint16_t)((g_cpu.htime & 0x00FFu) | (((uint16_t)val & 1u) << 8)); snes_cpu_update_next_event(); break;
        case 0x4209u: g_cpu.vtime = (uint16_t)((g_cpu.vtime & 0x0100u) | val); snes_cpu_update_next_event(); break;
        case 0x420Au: g_cpu.vtime = (uint16_t)((g_cpu.vtime & 0x00FFu) | (((uint16_t)val & 1u) << 8)); snes_cpu_update_next_event(); break;
        case 0x420Bu: snes_dma_run(val); break;
        case 0x420Cu: g_cpu.hdmaen = val; break;
        case 0x420Du:
            if (g_cpu.memsel != (val & 1u)) {
                g_cpu.memsel = val & 1u;
                snes_cpu_rebuild_page_cyc();
            }
            break;
        default: break;
    }
}

/* Macros for clean, compact 8/16-bit read/modify/write ops */
#define M_IS_8() ((g_cpu.p & CPU_FLAG_M) != 0u)
#define X_IS_8() ((g_cpu.p & CPU_FLAG_X) != 0u)

#define DO_ORA(ea) do { uint32_t _a = (ea); \
    if (M_IS_8()) { g_cpu.a = (uint16_t)((g_cpu.a & 0xFF00u) | ((g_cpu.a | cpu_read8(_a)) & 0xFFu)); set_nz8((uint8_t)g_cpu.a); } \
    else          { g_cpu.a |= cpu_read16(_a); set_nz16(g_cpu.a); } } while (0)

#define DO_AND(ea) do { uint32_t _a = (ea); \
    if (M_IS_8()) { g_cpu.a = (uint16_t)((g_cpu.a & 0xFF00u) | ((g_cpu.a & cpu_read8(_a)) & 0xFFu)); set_nz8((uint8_t)g_cpu.a); } \
    else          { g_cpu.a &= cpu_read16(_a); set_nz16(g_cpu.a); } } while (0)

#define DO_EOR(ea) do { uint32_t _a = (ea); \
    if (M_IS_8()) { g_cpu.a = (uint16_t)((g_cpu.a & 0xFF00u) | ((g_cpu.a ^ cpu_read8(_a)) & 0xFFu)); set_nz8((uint8_t)g_cpu.a); } \
    else          { g_cpu.a ^= cpu_read16(_a); set_nz16(g_cpu.a); } } while (0)

#define DO_ADC(ea) do { uint32_t _a = (ea); \
    if (M_IS_8()) op_adc8(cpu_read8(_a)); else op_adc16(cpu_read16(_a)); } while (0)

#define DO_SBC(ea) do { uint32_t _a = (ea); \
    if (M_IS_8()) op_sbc8(cpu_read8(_a)); else op_sbc16(cpu_read16(_a)); } while (0)

#define DO_CMP(ea) do { uint32_t _a = (ea); \
    if (M_IS_8()) op_cmp8((uint8_t)g_cpu.a, cpu_read8(_a)); else op_cmp16(g_cpu.a, cpu_read16(_a)); } while (0)

#define DO_LDA(ea) do { uint32_t _a = (ea); \
    if (M_IS_8()) { uint8_t _v = cpu_read8(_a); g_cpu.a = (uint16_t)((g_cpu.a & 0xFF00u) | _v); set_nz8(_v); } \
    else          { g_cpu.a = cpu_read16(_a); set_nz16(g_cpu.a); } } while (0)

#define DO_STA(ea) do { uint32_t _a = (ea); \
    if (M_IS_8()) cpu_write8(_a, (uint8_t)g_cpu.a); else cpu_write16(_a, g_cpu.a); } while (0)

#define DO_LDX(ea) do { uint32_t _a = (ea); \
    if (X_IS_8()) { g_cpu.x = cpu_read8(_a); set_nz8((uint8_t)g_cpu.x); } \
    else          { g_cpu.x = cpu_read16(_a); set_nz16(g_cpu.x); } } while (0)

#define DO_LDY(ea) do { uint32_t _a = (ea); \
    if (X_IS_8()) { g_cpu.y = cpu_read8(_a); set_nz8((uint8_t)g_cpu.y); } \
    else          { g_cpu.y = cpu_read16(_a); set_nz16(g_cpu.y); } } while (0)

#define DO_STX(ea) do { uint32_t _a = (ea); \
    if (X_IS_8()) cpu_write8(_a, (uint8_t)g_cpu.x); else cpu_write16(_a, g_cpu.x); } while (0)

#define DO_STY(ea) do { uint32_t _a = (ea); \
    if (X_IS_8()) cpu_write8(_a, (uint8_t)g_cpu.y); else cpu_write16(_a, g_cpu.y); } while (0)

#define DO_STZ(ea) do { uint32_t _a = (ea); \
    if (M_IS_8()) cpu_write8(_a, 0u); else cpu_write16(_a, 0u); } while (0)

#define DO_CPX(ea) do { uint32_t _a = (ea); \
    if (X_IS_8()) op_cmp8((uint8_t)g_cpu.x, cpu_read8(_a)); else op_cmp16(g_cpu.x, cpu_read16(_a)); } while (0)

#define DO_CPY(ea) do { uint32_t _a = (ea); \
    if (X_IS_8()) op_cmp8((uint8_t)g_cpu.y, cpu_read8(_a)); else op_cmp16(g_cpu.y, cpu_read16(_a)); } while (0)

#define DO_BIT(ea) do { uint32_t _a = (ea); \
    if (M_IS_8()) { uint8_t _v = cpu_read8(_a); \
        g_cpu.p = (uint8_t)((g_cpu.p & ~(CPU_FLAG_N | CPU_FLAG_V | CPU_FLAG_Z)) | (_v & 0xC0u) | (((_v & (uint8_t)g_cpu.a) == 0u) ? CPU_FLAG_Z : 0u)); } \
    else { uint16_t _v = cpu_read16(_a); \
        g_cpu.p = (uint8_t)((g_cpu.p & ~(CPU_FLAG_N | CPU_FLAG_V | CPU_FLAG_Z)) | ((_v >> 8) & 0xC0u) | (((_v & g_cpu.a) == 0u) ? CPU_FLAG_Z : 0u)); } } while (0)

#define DO_ASL(ea) do { uint32_t _a = (ea); g_cpu.cycles += 6; \
    if (M_IS_8()) { uint8_t _v = cpu_read8(_a); g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_C) | (_v >> 7)); _v <<= 1; cpu_write8(_a, _v); set_nz8(_v); } \
    else { uint16_t _v = cpu_read16(_a); g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_C) | (_v >> 15)); _v <<= 1; cpu_write16(_a, _v); set_nz16(_v); } } while (0)

#define DO_LSR(ea) do { uint32_t _a = (ea); g_cpu.cycles += 6; \
    if (M_IS_8()) { uint8_t _v = cpu_read8(_a); g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_C) | (_v & 1u)); _v >>= 1; cpu_write8(_a, _v); set_nz8(_v); } \
    else { uint16_t _v = cpu_read16(_a); g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_C) | (_v & 1u)); _v >>= 1; cpu_write16(_a, _v); set_nz16(_v); } } while (0)

#define DO_ROL(ea) do { uint32_t _a = (ea); uint8_t _c = g_cpu.p & 1u; g_cpu.cycles += 6; \
    if (M_IS_8()) { uint8_t _v = cpu_read8(_a); g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_C) | (_v >> 7)); _v = (uint8_t)((_v << 1) | _c); cpu_write8(_a, _v); set_nz8(_v); } \
    else { uint16_t _v = cpu_read16(_a); g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_C) | (_v >> 15)); _v = (uint16_t)((_v << 1) | _c); cpu_write16(_a, _v); set_nz16(_v); } } while (0)

#define DO_ROR(ea) do { uint32_t _a = (ea); uint8_t _c = g_cpu.p & 1u; g_cpu.cycles += 6; \
    if (M_IS_8()) { uint8_t _v = cpu_read8(_a); g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_C) | (_v & 1u)); _v = (uint8_t)((_v >> 1) | (_c << 7)); cpu_write8(_a, _v); set_nz8(_v); } \
    else { uint16_t _v = cpu_read16(_a); g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_C) | (_v & 1u)); _v = (uint16_t)((_v >> 1) | ((uint16_t)_c << 15)); cpu_write16(_a, _v); set_nz16(_v); } } while (0)

#define DO_INC(ea) do { uint32_t _a = (ea); g_cpu.cycles += 6; \
    if (M_IS_8()) { uint8_t _v = (uint8_t)(cpu_read8(_a) + 1u); cpu_write8(_a, _v); set_nz8(_v); } \
    else { uint16_t _v = (uint16_t)(cpu_read16(_a) + 1u); cpu_write16(_a, _v); set_nz16(_v); } } while (0)

#define DO_DEC(ea) do { uint32_t _a = (ea); g_cpu.cycles += 6; \
    if (M_IS_8()) { uint8_t _v = (uint8_t)(cpu_read8(_a) - 1u); cpu_write8(_a, _v); set_nz8(_v); } \
    else { uint16_t _v = (uint16_t)(cpu_read16(_a) - 1u); cpu_write16(_a, _v); set_nz16(_v); } } while (0)

#define DO_TSB(ea) do { uint32_t _a = (ea); g_cpu.cycles += 6; \
    if (M_IS_8()) { uint8_t _v = cpu_read8(_a); g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_Z) | (((_v & (uint8_t)g_cpu.a) == 0u) ? CPU_FLAG_Z : 0u)); cpu_write8(_a, (uint8_t)(_v | g_cpu.a)); } \
    else { uint16_t _v = cpu_read16(_a); g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_Z) | (((_v & g_cpu.a) == 0u) ? CPU_FLAG_Z : 0u)); cpu_write16(_a, (uint16_t)(_v | g_cpu.a)); } } while (0)

#define DO_TRB(ea) do { uint32_t _a = (ea); g_cpu.cycles += 6; \
    if (M_IS_8()) { uint8_t _v = cpu_read8(_a); g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_Z) | (((_v & (uint8_t)g_cpu.a) == 0u) ? CPU_FLAG_Z : 0u)); cpu_write8(_a, (uint8_t)(_v & ~(uint8_t)g_cpu.a)); } \
    else { uint16_t _v = cpu_read16(_a); g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_Z) | (((_v & g_cpu.a) == 0u) ? CPU_FLAG_Z : 0u)); cpu_write16(_a, (uint16_t)(_v & ~g_cpu.a)); } } while (0)

/* Execute 65C816 instructions until g_cpu.cycles >= target_cycles */
SNES_ITCM static void cpu_exec_until(int32_t target)
{
    while (g_cpu.cycles < target) {
        if (__builtin_expect((g_cpu.nmi_pending | g_cpu.irq_line | g_cpu.waiting) != 0u, 0)) {
            if (g_cpu.nmi_pending) {
                g_cpu.nmi_pending = 0u;
                snes_cpu_trigger_nmi();
                continue;
            }
            if (g_cpu.irq_line) {
                if (g_cpu.waiting == 1u) g_cpu.waiting = 0u;
                if (!(g_cpu.p & CPU_FLAG_I)) {
                    snes_cpu_trigger_irq();
                    continue;
                }
            }
            if (g_cpu.waiting) {
                /* WAI or STP: jump straight to next event! */
                g_cpu.cycles = target;
                return;
            }
        }

        /* Inline fast opcode fetch via DTCM PC page cache */
        uint8_t op;
        uint32_t pc = g_cpu.pc;
        uint32_t page = ((uint32_t)g_cpu.pbr << 4) | (pc >> 12);
        if (__builtin_expect(page == g_pc.page, 1)) {
            g_cpu.pc = (uint16_t)(pc + 1u);
            g_cpu.cycles += g_pc.cyc;
            op = g_pc.base[pc & 0x0FFFu];
            g_cpu.mdr = op;
        } else {
            op = fetch8_reload();
        }
        switch (op) {
            /* ---- BRK / COP / WDM / NOP / WAI / STP ---- */
            case 0x00: fetch8(); cpu_interrupt(0xFFE6u, 0xFFFEu, true); break;
            case 0x02: fetch8(); cpu_interrupt(0xFFE4u, 0xFFF4u, false); break;
            case 0x42: fetch8(); break; /* WDM */
            case 0xEA: g_cpu.cycles += 6; break; /* NOP */
            case 0xCB: g_cpu.waiting = 1u; g_cpu.cycles += 6; break; /* WAI */
            case 0xDB: g_cpu.waiting = 2u; g_cpu.cycles += 6; break; /* STP */

            /* ---- ORA ---- */
            case 0x01: DO_ORA(addr_ind_dpx()); break;
            case 0x03: DO_ORA(addr_sr()); break;
            case 0x05: DO_ORA(addr_dp()); break;
            case 0x07: DO_ORA(addr_ind_long()); break;
            case 0x09:
                if (M_IS_8()) { g_cpu.a = (uint16_t)((g_cpu.a & 0xFF00u) | ((g_cpu.a | fetch8()) & 0xFFu)); set_nz8((uint8_t)g_cpu.a); }
                else          { g_cpu.a |= fetch16(); set_nz16(g_cpu.a); }
                break;
            case 0x0D: DO_ORA(addr_abs()); break;
            case 0x0F: DO_ORA(addr_long()); break;
            case 0x11: DO_ORA(addr_ind_dpy()); break;
            case 0x12: DO_ORA(addr_ind_dp()); break;
            case 0x13: DO_ORA(addr_sry()); break;
            case 0x15: DO_ORA(addr_dpx()); break;
            case 0x17: DO_ORA(addr_ind_longy()); break;
            case 0x19: DO_ORA(addr_absy()); break;
            case 0x1D: DO_ORA(addr_absx()); break;
            case 0x1F: DO_ORA(addr_longx()); break;

            /* ---- AND ---- */
            case 0x21: DO_AND(addr_ind_dpx()); break;
            case 0x23: DO_AND(addr_sr()); break;
            case 0x25: DO_AND(addr_dp()); break;
            case 0x27: DO_AND(addr_ind_long()); break;
            case 0x29:
                if (M_IS_8()) { g_cpu.a = (uint16_t)((g_cpu.a & 0xFF00u) | ((g_cpu.a & fetch8()) & 0xFFu)); set_nz8((uint8_t)g_cpu.a); }
                else          { g_cpu.a &= fetch16(); set_nz16(g_cpu.a); }
                break;
            case 0x2D: DO_AND(addr_abs()); break;
            case 0x2F: DO_AND(addr_long()); break;
            case 0x31: DO_AND(addr_ind_dpy()); break;
            case 0x32: DO_AND(addr_ind_dp()); break;
            case 0x33: DO_AND(addr_sry()); break;
            case 0x35: DO_AND(addr_dpx()); break;
            case 0x37: DO_AND(addr_ind_longy()); break;
            case 0x39: DO_AND(addr_absy()); break;
            case 0x3D: DO_AND(addr_absx()); break;
            case 0x3F: DO_AND(addr_longx()); break;

            /* ---- EOR ---- */
            case 0x41: DO_EOR(addr_ind_dpx()); break;
            case 0x43: DO_EOR(addr_sr()); break;
            case 0x45: DO_EOR(addr_dp()); break;
            case 0x47: DO_EOR(addr_ind_long()); break;
            case 0x49:
                if (M_IS_8()) { g_cpu.a = (uint16_t)((g_cpu.a & 0xFF00u) | ((g_cpu.a ^ fetch8()) & 0xFFu)); set_nz8((uint8_t)g_cpu.a); }
                else          { g_cpu.a ^= fetch16(); set_nz16(g_cpu.a); }
                break;
            case 0x4D: DO_EOR(addr_abs()); break;
            case 0x4F: DO_EOR(addr_long()); break;
            case 0x51: DO_EOR(addr_ind_dpy()); break;
            case 0x52: DO_EOR(addr_ind_dp()); break;
            case 0x53: DO_EOR(addr_sry()); break;
            case 0x55: DO_EOR(addr_dpx()); break;
            case 0x57: DO_EOR(addr_ind_longy()); break;
            case 0x59: DO_EOR(addr_absy()); break;
            case 0x5D: DO_EOR(addr_absx()); break;
            case 0x5F: DO_EOR(addr_longx()); break;

            /* ---- ADC ---- */
            case 0x61: DO_ADC(addr_ind_dpx()); break;
            case 0x63: DO_ADC(addr_sr()); break;
            case 0x65: DO_ADC(addr_dp()); break;
            case 0x67: DO_ADC(addr_ind_long()); break;
            case 0x69: if (M_IS_8()) op_adc8(fetch8()); else op_adc16(fetch16()); break;
            case 0x6D: DO_ADC(addr_abs()); break;
            case 0x6F: DO_ADC(addr_long()); break;
            case 0x71: DO_ADC(addr_ind_dpy()); break;
            case 0x72: DO_ADC(addr_ind_dp()); break;
            case 0x73: DO_ADC(addr_sry()); break;
            case 0x75: DO_ADC(addr_dpx()); break;
            case 0x77: DO_ADC(addr_ind_longy()); break;
            case 0x79: DO_ADC(addr_absy()); break;
            case 0x7D: DO_ADC(addr_absx()); break;
            case 0x7F: DO_ADC(addr_longx()); break;

            /* ---- STA ---- */
            case 0x81: DO_STA(addr_ind_dpx()); break;
            case 0x83: DO_STA(addr_sr()); break;
            case 0x85: DO_STA(addr_dp()); break;
            case 0x87: DO_STA(addr_ind_long()); break;
            case 0x8D: DO_STA(addr_abs()); break;
            case 0x8F: DO_STA(addr_long()); break;
            case 0x91: DO_STA(addr_ind_dpy()); break;
            case 0x92: DO_STA(addr_ind_dp()); break;
            case 0x93: DO_STA(addr_sry()); break;
            case 0x95: DO_STA(addr_dpx()); break;
            case 0x97: DO_STA(addr_ind_longy()); break;
            case 0x99: DO_STA(addr_absy()); break;
            case 0x9D: DO_STA(addr_absx()); break;
            case 0x9F: DO_STA(addr_longx()); break;

            /* ---- LDA ---- */
            case 0xA1: DO_LDA(addr_ind_dpx()); break;
            case 0xA3: DO_LDA(addr_sr()); break;
            case 0xA5: DO_LDA(addr_dp()); break;
            case 0xA7: DO_LDA(addr_ind_long()); break;
            case 0xA9:
                if (M_IS_8()) { uint8_t v = fetch8(); g_cpu.a = (uint16_t)((g_cpu.a & 0xFF00u) | v); set_nz8(v); }
                else          { g_cpu.a = fetch16(); set_nz16(g_cpu.a); }
                break;
            case 0xAD: DO_LDA(addr_abs()); break;
            case 0xAF: DO_LDA(addr_long()); break;
            case 0xB1: DO_LDA(addr_ind_dpy()); break;
            case 0xB2: DO_LDA(addr_ind_dp()); break;
            case 0xB3: DO_LDA(addr_sry()); break;
            case 0xB5: DO_LDA(addr_dpx()); break;
            case 0xB7: DO_LDA(addr_ind_longy()); break;
            case 0xB9: DO_LDA(addr_absy()); break;
            case 0xBD: DO_LDA(addr_absx()); break;
            case 0xBF: DO_LDA(addr_longx()); break;

            /* ---- CMP ---- */
            case 0xC1: DO_CMP(addr_ind_dpx()); break;
            case 0xC3: DO_CMP(addr_sr()); break;
            case 0xC5: DO_CMP(addr_dp()); break;
            case 0xC7: DO_CMP(addr_ind_long()); break;
            case 0xC9: if (M_IS_8()) op_cmp8((uint8_t)g_cpu.a, fetch8()); else op_cmp16(g_cpu.a, fetch16()); break;
            case 0xCD: DO_CMP(addr_abs()); break;
            case 0xCF: DO_CMP(addr_long()); break;
            case 0xD1: DO_CMP(addr_ind_dpy()); break;
            case 0xD2: DO_CMP(addr_ind_dp()); break;
            case 0xD3: DO_CMP(addr_sry()); break;
            case 0xD5: DO_CMP(addr_dpx()); break;
            case 0xD7: DO_CMP(addr_ind_longy()); break;
            case 0xD9: DO_CMP(addr_absy()); break;
            case 0xDD: DO_CMP(addr_absx()); break;
            case 0xDF: DO_CMP(addr_longx()); break;

            /* ---- SBC ---- */
            case 0xE1: DO_SBC(addr_ind_dpx()); break;
            case 0xE3: DO_SBC(addr_sr()); break;
            case 0xE5: DO_SBC(addr_dp()); break;
            case 0xE7: DO_SBC(addr_ind_long()); break;
            case 0xE9: if (M_IS_8()) op_sbc8(fetch8()); else op_sbc16(fetch16()); break;
            case 0xED: DO_SBC(addr_abs()); break;
            case 0xEF: DO_SBC(addr_long()); break;
            case 0xF1: DO_SBC(addr_ind_dpy()); break;
            case 0xF2: DO_SBC(addr_ind_dp()); break;
            case 0xF3: DO_SBC(addr_sry()); break;
            case 0xF5: DO_SBC(addr_dpx()); break;
            case 0xF7: DO_SBC(addr_ind_longy()); break;
            case 0xF9: DO_SBC(addr_absy()); break;
            case 0xFD: DO_SBC(addr_absx()); break;
            case 0xFF: DO_SBC(addr_longx()); break;

            /* ---- LDX / LDY / STX / STY / STZ ---- */
            case 0xA2: if (X_IS_8()) { g_cpu.x = fetch8(); set_nz8((uint8_t)g_cpu.x); } else { g_cpu.x = fetch16(); set_nz16(g_cpu.x); } break;
            case 0xA6: DO_LDX(addr_dp()); break;
            case 0xB6: DO_LDX(addr_dpy()); break;
            case 0xAE: DO_LDX(addr_abs()); break;
            case 0xBE: DO_LDX(addr_absy()); break;

            case 0xA0: if (X_IS_8()) { g_cpu.y = fetch8(); set_nz8((uint8_t)g_cpu.y); } else { g_cpu.y = fetch16(); set_nz16(g_cpu.y); } break;
            case 0xA4: DO_LDY(addr_dp()); break;
            case 0xB4: DO_LDY(addr_dpx()); break;
            case 0xAC: DO_LDY(addr_abs()); break;
            case 0xBC: DO_LDY(addr_absx()); break;

            case 0x86: DO_STX(addr_dp()); break;
            case 0x96: DO_STX(addr_dpy()); break;
            case 0x8E: DO_STX(addr_abs()); break;

            case 0x84: DO_STY(addr_dp()); break;
            case 0x94: DO_STY(addr_dpx()); break;
            case 0x8C: DO_STY(addr_abs()); break;

            case 0x64: DO_STZ(addr_dp()); break;
            case 0x74: DO_STZ(addr_dpx()); break;
            case 0x9C: DO_STZ(addr_abs()); break;
            case 0x9E: DO_STZ(addr_absx()); break;

            /* ---- CPX / CPY / BIT / TSB / TRB ---- */
            case 0xE0: if (X_IS_8()) op_cmp8((uint8_t)g_cpu.x, fetch8()); else op_cmp16(g_cpu.x, fetch16()); break;
            case 0xE4: DO_CPX(addr_dp()); break;
            case 0xEC: DO_CPX(addr_abs()); break;

            case 0xC0: if (X_IS_8()) op_cmp8((uint8_t)g_cpu.y, fetch8()); else op_cmp16(g_cpu.y, fetch16()); break;
            case 0xC4: DO_CPY(addr_dp()); break;
            case 0xCC: DO_CPY(addr_abs()); break;

            case 0x89: /* BIT #imm: ONLY affects Z! */
                if (M_IS_8()) { uint8_t v = fetch8(); g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_Z) | (((v & (uint8_t)g_cpu.a) == 0u) ? CPU_FLAG_Z : 0u)); }
                else          { uint16_t v = fetch16(); g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_Z) | (((v & g_cpu.a) == 0u) ? CPU_FLAG_Z : 0u)); }
                break;
            case 0x24: DO_BIT(addr_dp()); break;
            case 0x2C: DO_BIT(addr_abs()); break;
            case 0x34: DO_BIT(addr_dpx()); break;
            case 0x3C: DO_BIT(addr_absx()); break;

            case 0x04: DO_TSB(addr_dp()); break;
            case 0x0C: DO_TSB(addr_abs()); break;
            case 0x14: DO_TRB(addr_dp()); break;
            case 0x1C: DO_TRB(addr_abs()); break;

            /* ---- Shifts / Rotates / Inc / Dec ---- */
            case 0x0A: g_cpu.cycles += 6;
                if (M_IS_8()) { uint8_t v = (uint8_t)g_cpu.a; g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_C) | (v >> 7)); v <<= 1; g_cpu.a = (uint16_t)((g_cpu.a & 0xFF00u) | v); set_nz8(v); }
                else          { g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_C) | (g_cpu.a >> 15)); g_cpu.a <<= 1; set_nz16(g_cpu.a); }
                break;
            case 0x06: DO_ASL(addr_dp()); break;
            case 0x16: DO_ASL(addr_dpx()); break;
            case 0x0E: DO_ASL(addr_abs()); break;
            case 0x1E: DO_ASL(addr_absx()); break;

            case 0x4A: g_cpu.cycles += 6;
                if (M_IS_8()) { uint8_t v = (uint8_t)g_cpu.a; g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_C) | (v & 1u)); v >>= 1; g_cpu.a = (uint16_t)((g_cpu.a & 0xFF00u) | v); set_nz8(v); }
                else          { g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_C) | (g_cpu.a & 1u)); g_cpu.a >>= 1; set_nz16(g_cpu.a); }
                break;
            case 0x46: DO_LSR(addr_dp()); break;
            case 0x56: DO_LSR(addr_dpx()); break;
            case 0x4E: DO_LSR(addr_abs()); break;
            case 0x5E: DO_LSR(addr_absx()); break;

            case 0x2A: g_cpu.cycles += 6; {
                uint8_t c = g_cpu.p & 1u;
                if (M_IS_8()) { uint8_t v = (uint8_t)g_cpu.a; g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_C) | (v >> 7)); v = (uint8_t)((v << 1) | c); g_cpu.a = (uint16_t)((g_cpu.a & 0xFF00u) | v); set_nz8(v); }
                else          { g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_C) | (g_cpu.a >> 15)); g_cpu.a = (uint16_t)((g_cpu.a << 1) | c); set_nz16(g_cpu.a); }
                break;
            }
            case 0x26: DO_ROL(addr_dp()); break;
            case 0x36: DO_ROL(addr_dpx()); break;
            case 0x2E: DO_ROL(addr_abs()); break;
            case 0x3E: DO_ROL(addr_absx()); break;

            case 0x6A: g_cpu.cycles += 6; {
                uint8_t c = g_cpu.p & 1u;
                if (M_IS_8()) { uint8_t v = (uint8_t)g_cpu.a; g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_C) | (v & 1u)); v = (uint8_t)((v >> 1) | (c << 7)); g_cpu.a = (uint16_t)((g_cpu.a & 0xFF00u) | v); set_nz8(v); }
                else          { g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_C) | (g_cpu.a & 1u)); g_cpu.a = (uint16_t)((g_cpu.a >> 1) | ((uint16_t)c << 15)); set_nz16(g_cpu.a); }
                break;
            }
            case 0x66: DO_ROR(addr_dp()); break;
            case 0x76: DO_ROR(addr_dpx()); break;
            case 0x6E: DO_ROR(addr_abs()); break;
            case 0x7E: DO_ROR(addr_absx()); break;

            case 0x1A: g_cpu.cycles += 6; /* INC A */
                if (M_IS_8()) { uint8_t v = (uint8_t)(g_cpu.a + 1u); g_cpu.a = (uint16_t)((g_cpu.a & 0xFF00u) | v); set_nz8(v); }
                else          { g_cpu.a++; set_nz16(g_cpu.a); }
                break;
            case 0xE6: DO_INC(addr_dp()); break;
            case 0xF6: DO_INC(addr_dpx()); break;
            case 0xEE: DO_INC(addr_abs()); break;
            case 0xFE: DO_INC(addr_absx()); break;

            case 0x3A: g_cpu.cycles += 6; /* DEC A */
                if (M_IS_8()) { uint8_t v = (uint8_t)(g_cpu.a - 1u); g_cpu.a = (uint16_t)((g_cpu.a & 0xFF00u) | v); set_nz8(v); }
                else          { g_cpu.a--; set_nz16(g_cpu.a); }
                break;
            case 0xC6: DO_DEC(addr_dp()); break;
            case 0xD6: DO_DEC(addr_dpx()); break;
            case 0xCE: DO_DEC(addr_abs()); break;
            case 0xDE: DO_DEC(addr_absx()); break;

            case 0xE8: g_cpu.cycles += 6; if (X_IS_8()) { g_cpu.x = (g_cpu.x + 1u) & 0xFFu; set_nz8((uint8_t)g_cpu.x); } else { g_cpu.x++; set_nz16(g_cpu.x); } break;
            case 0xCA: g_cpu.cycles += 6; if (X_IS_8()) { g_cpu.x = (g_cpu.x - 1u) & 0xFFu; set_nz8((uint8_t)g_cpu.x); } else { g_cpu.x--; set_nz16(g_cpu.x); } break;
            case 0xC8: g_cpu.cycles += 6; if (X_IS_8()) { g_cpu.y = (g_cpu.y + 1u) & 0xFFu; set_nz8((uint8_t)g_cpu.y); } else { g_cpu.y++; set_nz16(g_cpu.y); } break;
            case 0x88: g_cpu.cycles += 6; if (X_IS_8()) { g_cpu.y = (g_cpu.y - 1u) & 0xFFu; set_nz8((uint8_t)g_cpu.y); } else { g_cpu.y--; set_nz16(g_cpu.y); } break;

            /* ---- Branches ---- */
            case 0x10: op_branch((g_cpu.p & CPU_FLAG_N) == 0u, target); break;
            case 0x30: op_branch((g_cpu.p & CPU_FLAG_N) != 0u, target); break;
            case 0x50: op_branch((g_cpu.p & CPU_FLAG_V) == 0u, target); break;
            case 0x70: op_branch((g_cpu.p & CPU_FLAG_V) != 0u, target); break;
            case 0x90: op_branch((g_cpu.p & CPU_FLAG_C) == 0u, target); break;
            case 0xB0: op_branch((g_cpu.p & CPU_FLAG_C) != 0u, target); break;
            case 0xD0: op_branch((g_cpu.p & CPU_FLAG_Z) == 0u, target); break;
            case 0xF0: op_branch((g_cpu.p & CPU_FLAG_Z) != 0u, target); break;
            case 0x80: op_branch(true, target); break; /* BRA */
            case 0x82: { int16_t rel = (int16_t)fetch16(); g_cpu.pc = (uint16_t)(g_cpu.pc + rel); g_cpu.cycles += 6; break; } /* BRL */

            /* ---- Jumps / Calls / Returns ---- */
            case 0x4C: g_cpu.pc = fetch16(); break; /* JMP abs */
            case 0x5C: { uint32_t t = fetch24(); g_cpu.pc = (uint16_t)t; g_cpu.pbr = (uint8_t)(t >> 16); break; } /* JML long */
            case 0x6C: { uint16_t a = fetch16(); g_cpu.pc = cpu_read16_bank0(a); break; } /* JMP (abs) */
            case 0x7C: { uint16_t a = (uint16_t)(fetch16() + g_cpu.x); g_cpu.cycles += 6;
                g_cpu.pc = (uint16_t)(cpu_read8(((uint32_t)g_cpu.pbr << 16) | a) |
                                      ((uint16_t)cpu_read8(((uint32_t)g_cpu.pbr << 16) | (uint16_t)(a + 1u)) << 8));
                break; } /* JMP (abs,X) */
            case 0xDC: { uint16_t a = fetch16(); uint32_t t = cpu_read24_bank0(a); g_cpu.pc = (uint16_t)t; g_cpu.pbr = (uint8_t)(t >> 16); break; } /* JML [abs] */

            case 0x20: { uint16_t t = fetch16(); push16((uint16_t)(g_cpu.pc - 1u)); g_cpu.pc = t; g_cpu.cycles += 6; break; } /* JSR abs */
            case 0xFC: { uint16_t a = (uint16_t)(fetch16() + g_cpu.x);
                push8_n((uint8_t)((g_cpu.pc - 1u) >> 8)); push8_n((uint8_t)((g_cpu.pc - 1u) & 0xFFu));
                g_cpu.pc = (uint16_t)(cpu_read8(((uint32_t)g_cpu.pbr << 16) | a) |
                                      ((uint16_t)cpu_read8(((uint32_t)g_cpu.pbr << 16) | (uint16_t)(a + 1u)) << 8));
                g_cpu.cycles += 6; break; } /* JSR (abs,X) */
            case 0x22: { uint32_t t = fetch24(); push8_n(g_cpu.pbr);
                uint16_t ret = (uint16_t)(g_cpu.pc - 1u);
                push8_n((uint8_t)(ret >> 8)); push8_n((uint8_t)(ret & 0xFFu));
                g_cpu.pc = (uint16_t)t; g_cpu.pbr = (uint8_t)(t >> 16); g_cpu.cycles += 6; break; } /* JSL long */

            case 0x60: g_cpu.pc = (uint16_t)(pull16() + 1u); g_cpu.cycles += 18; break; /* RTS */
            case 0x6B: { uint8_t lo = pull8_n(); uint8_t hi = pull8_n(); g_cpu.pbr = pull8_n();
                g_cpu.pc = (uint16_t)(((uint16_t)lo | ((uint16_t)hi << 8)) + 1u); g_cpu.cycles += 12; break; } /* RTL */
            case 0x40: /* RTI */
                if (!g_cpu.e) {
                    g_cpu.p = pull8();
                    if (X_IS_8()) { g_cpu.x &= 0xFFu; g_cpu.y &= 0xFFu; }
                    g_cpu.pc = pull16();
                    g_cpu.pbr = pull8();
                } else {
                    g_cpu.p = (uint8_t)(pull8() | 0x30u);
                    g_cpu.pc = pull16();
                }
                g_cpu.cycles += 12;
                break;

            /* ---- Stack Pushes / Pulls ---- */
            case 0x48: g_cpu.cycles += 6; if (M_IS_8()) push8((uint8_t)g_cpu.a); else push16(g_cpu.a); break; /* PHA */
            case 0x68: g_cpu.cycles += 12;
                if (M_IS_8()) { uint8_t v = pull8(); g_cpu.a = (uint16_t)((g_cpu.a & 0xFF00u) | v); set_nz8(v); }
                else          { g_cpu.a = pull16(); set_nz16(g_cpu.a); }
                break; /* PLA */
            case 0xDA: g_cpu.cycles += 6; if (X_IS_8()) push8((uint8_t)g_cpu.x); else push16(g_cpu.x); break; /* PHX */
            case 0xFA: g_cpu.cycles += 12; if (X_IS_8()) { g_cpu.x = pull8(); set_nz8((uint8_t)g_cpu.x); } else { g_cpu.x = pull16(); set_nz16(g_cpu.x); } break; /* PLX */
            case 0x5A: g_cpu.cycles += 6; if (X_IS_8()) push8((uint8_t)g_cpu.y); else push16(g_cpu.y); break; /* PHY */
            case 0x7A: g_cpu.cycles += 12; if (X_IS_8()) { g_cpu.y = pull8(); set_nz8((uint8_t)g_cpu.y); } else { g_cpu.y = pull16(); set_nz16(g_cpu.y); } break; /* PLY */
            case 0x08: g_cpu.cycles += 6; push8(g_cpu.p); break; /* PHP */
            case 0x28: g_cpu.cycles += 12;
                g_cpu.p = pull8();
                if (g_cpu.e) g_cpu.p |= 0x30u;
                if (X_IS_8()) { g_cpu.x &= 0xFFu; g_cpu.y &= 0xFFu; }
                break; /* PLP */
            case 0x8B: g_cpu.cycles += 6; push8(g_cpu.dbr); break; /* PHB */
            case 0xAB: g_cpu.cycles += 12; g_cpu.dbr = pull8(); set_nz8(g_cpu.dbr); break; /* PLB */
            case 0x4B: g_cpu.cycles += 6; push8(g_cpu.pbr); break; /* PHK */
            case 0x0B: g_cpu.cycles += 6; push8_n((uint8_t)(g_cpu.d >> 8)); push8_n((uint8_t)(g_cpu.d & 0xFFu)); break; /* PHD */
            case 0x2B: g_cpu.cycles += 12; { uint8_t lo = pull8_n(); uint8_t hi = pull8_n(); g_cpu.d = (uint16_t)(lo | ((uint16_t)hi << 8)); set_nz16(g_cpu.d); break; } /* PLD */
            case 0xF4: { uint16_t v = fetch16(); push8_n((uint8_t)(v >> 8)); push8_n((uint8_t)(v & 0xFFu)); break; } /* PEA */
            case 0xD4: { uint16_t v = cpu_read16_dp(addr_dp()); push8_n((uint8_t)(v >> 8)); push8_n((uint8_t)(v & 0xFFu)); break; } /* PEI */
            case 0x62: { int16_t rel = (int16_t)fetch16(); uint16_t v = (uint16_t)(g_cpu.pc + rel); push8_n((uint8_t)(v >> 8)); push8_n((uint8_t)(v & 0xFFu)); g_cpu.cycles += 6; break; } /* PER */

            /* ---- Transfers ---- */
            case 0xAA: g_cpu.cycles += 6; if (X_IS_8()) { g_cpu.x = g_cpu.a & 0xFFu; set_nz8((uint8_t)g_cpu.x); } else { g_cpu.x = g_cpu.a; set_nz16(g_cpu.x); } break;
            case 0xA8: g_cpu.cycles += 6; if (X_IS_8()) { g_cpu.y = g_cpu.a & 0xFFu; set_nz8((uint8_t)g_cpu.y); } else { g_cpu.y = g_cpu.a; set_nz16(g_cpu.y); } break;
            case 0x8A: g_cpu.cycles += 6; if (M_IS_8()) { g_cpu.a = (uint16_t)((g_cpu.a & 0xFF00u) | (g_cpu.x & 0xFFu)); set_nz8((uint8_t)g_cpu.a); } else { g_cpu.a = g_cpu.x; set_nz16(g_cpu.a); } break;
            case 0x98: g_cpu.cycles += 6; if (M_IS_8()) { g_cpu.a = (uint16_t)((g_cpu.a & 0xFF00u) | (g_cpu.y & 0xFFu)); set_nz8((uint8_t)g_cpu.a); } else { g_cpu.a = g_cpu.y; set_nz16(g_cpu.a); } break;
            case 0x9B: g_cpu.cycles += 6; if (X_IS_8()) { g_cpu.y = g_cpu.x & 0xFFu; set_nz8((uint8_t)g_cpu.y); } else { g_cpu.y = g_cpu.x; set_nz16(g_cpu.y); } break;
            case 0xBB: g_cpu.cycles += 6; if (X_IS_8()) { g_cpu.x = g_cpu.y & 0xFFu; set_nz8((uint8_t)g_cpu.x); } else { g_cpu.x = g_cpu.y; set_nz16(g_cpu.x); } break;
            case 0xBA: g_cpu.cycles += 6; if (X_IS_8()) { g_cpu.x = g_cpu.s & 0xFFu; set_nz8((uint8_t)g_cpu.x); } else { g_cpu.x = g_cpu.s; set_nz16(g_cpu.x); } break;
            case 0x9A: g_cpu.cycles += 6; g_cpu.s = g_cpu.e ? (uint16_t)(0x0100u | (g_cpu.x & 0xFFu)) : g_cpu.x; break; /* TXS: no flags */
            case 0x1B: g_cpu.cycles += 6; g_cpu.s = g_cpu.e ? (uint16_t)(0x0100u | (g_cpu.a & 0xFFu)) : g_cpu.a; break; /* TCS: no flags */
            case 0x3B: g_cpu.cycles += 6; g_cpu.a = g_cpu.s; set_nz16(g_cpu.a); break; /* TSC: always 16-bit */
            case 0x5B: g_cpu.cycles += 6; g_cpu.d = g_cpu.a; set_nz16(g_cpu.d); break; /* TCD: always 16-bit */
            case 0x7B: g_cpu.cycles += 6; g_cpu.a = g_cpu.d; set_nz16(g_cpu.a); break; /* TDC: always 16-bit */
            case 0xEB: g_cpu.cycles += 12; g_cpu.a = (uint16_t)((g_cpu.a >> 8) | (g_cpu.a << 8)); set_nz8((uint8_t)g_cpu.a); break; /* XBA */

            /* ---- Flags / Mode ---- */
            case 0x18: g_cpu.cycles += 6; g_cpu.p &= (uint8_t)~CPU_FLAG_C; break;
            case 0x38: g_cpu.cycles += 6; g_cpu.p |= CPU_FLAG_C; break;
            case 0x58: g_cpu.cycles += 6; g_cpu.p &= (uint8_t)~CPU_FLAG_I; break;
            case 0x78: g_cpu.cycles += 6; g_cpu.p |= CPU_FLAG_I; break;
            case 0xB8: g_cpu.cycles += 6; g_cpu.p &= (uint8_t)~CPU_FLAG_V; break;
            case 0xD8: g_cpu.cycles += 6; g_cpu.p &= (uint8_t)~CPU_FLAG_D; break;
            case 0xF8: g_cpu.cycles += 6; g_cpu.p |= CPU_FLAG_D; break;
            case 0xC2: { uint8_t m = fetch8(); g_cpu.cycles += 6; if (g_cpu.e) m &= (uint8_t)~0x30u; g_cpu.p &= (uint8_t)~m; break; } /* REP */
            case 0xE2: { uint8_t m = fetch8(); g_cpu.cycles += 6; g_cpu.p |= m; if (X_IS_8()) { g_cpu.x &= 0xFFu; g_cpu.y &= 0xFFu; } break; } /* SEP */
            case 0xFB: { /* XCE */
                g_cpu.cycles += 6;
                uint8_t old_c = g_cpu.p & CPU_FLAG_C;
                g_cpu.p = (uint8_t)((g_cpu.p & ~CPU_FLAG_C) | (g_cpu.e ? CPU_FLAG_C : 0u));
                g_cpu.e = old_c;
                if (g_cpu.e) {
                    g_cpu.p |= 0x30u;
                    g_cpu.s = (uint16_t)(0x0100u | (g_cpu.s & 0xFFu));
                    g_cpu.x &= 0xFFu;
                    g_cpu.y &= 0xFFu;
                }
                break;
            }

            /* ---- Block Moves MVN / MVP ---- */
            case 0x54: /* MVN dst, src */
            case 0x44: { /* MVP dst, src */
                uint8_t dst_b = fetch8();
                uint8_t src_b = fetch8();
                g_cpu.dbr = dst_b;
                int16_t dir = (op == 0x54) ? 1 : -1;
                uint8_t val = cpu_read8(((uint32_t)src_b << 16) | g_cpu.x);
                cpu_write8(((uint32_t)dst_b << 16) | g_cpu.y, val);
                g_cpu.x = (uint16_t)(g_cpu.x + dir);
                g_cpu.y = (uint16_t)(g_cpu.y + dir);
                if (X_IS_8()) { g_cpu.x &= 0xFFu; g_cpu.y &= 0xFFu; }
                g_cpu.a--;
                g_cpu.cycles += 12;
                if (g_cpu.a != 0xFFFFu) {
                    g_cpu.pc = (uint16_t)(g_cpu.pc - 3u);
                }
                break;
            }
        }
    }
}

/* Run one complete scanline with accurate event ordering */
SNES_ITCM void snes_cpu_run_scanline(void)
{
    if (g_cpu.v_counter == 0u || g_cpu.v_counter == g_ppu.vdisp + 1u) {
        g_poll_dirty = 1u;
        g_poll_armed = 0u;
    }
    g_cpu.hirq_fired     = 0u;
    g_cpu.dram_refreshed = 0u;
    g_cpu.hdma_done      = 0u;
    snes_cpu_update_next_event();

    while (g_cpu.cycles < SNES_LINE_CYCLES) {
        int32_t target = g_cpu.next_event;
        if (target > SNES_LINE_CYCLES) target = SNES_LINE_CYCLES;
        cpu_exec_until(target);

        /* Check DRAM refresh */
        if (!g_cpu.dram_refreshed && g_cpu.cycles >= SNES_DRAM_REFRESH) {
            g_cpu.dram_refreshed = 1u;
            g_cpu.cycles += 40;
        }

        /* Check H/V-IRQ */
        uint8_t irq_mode = (g_cpu.nmitimen >> 4) & 3u;
        if (irq_mode != 0u && !g_cpu.hirq_fired) {
            bool v_match = (irq_mode == 1u) || (g_cpu.v_counter == g_cpu.vtime);
            int32_t h_target = (irq_mode == 2u) ? 4 : ((int32_t)g_cpu.htime * 4 + 14);
            if (h_target >= SNES_LINE_CYCLES) h_target = SNES_LINE_CYCLES - 4;
            if (v_match && g_cpu.cycles >= h_target) {
                g_cpu.hirq_fired = 1u;
                g_cpu.irq_flag   = 1u;
                g_cpu.irq_line   = 1u;
                if (g_cpu.waiting == 1u) g_cpu.waiting = 0u;
            }
        }

        /* Check HDMA at HBlank on visible lines 0..vdisp-1 */
        if (!g_cpu.hdma_done && g_cpu.v_counter < g_ppu.vdisp && g_cpu.cycles >= SNES_HDMA_CYCLE) {
            g_cpu.hdma_done = 1u;
            if (g_cpu.hdmaen) {
                for (int ch = 0; ch < 8; ch++) {
                    if ((g_cpu.hdmaen & (1u << ch)) && (g_dma[ch].dmap & 0x80u)) {
                        g_poll_dirty = 1u;
                        g_poll_armed = 0u;
                        break;
                    }
                }
                snes_hdma_run();
            }
        }

        snes_cpu_update_next_event();
    }

    /* Catch up remaining SPC700 cycles for this scanline */
    snes_smp_sync();
    g_cpu.cycles -= SNES_LINE_CYCLES;
    g_cpu.spc_last_cyc -= SNES_LINE_CYCLES;
    if (g_cpu.spc_last_cyc < 0) g_cpu.spc_last_cyc = 0;
}
