#include "snes_internal.h"

/*
 * Instruction-Batched Sony SPC700 SMP Core (ITCM-Resident)
 *
 * Optimizations for 280 MHz STM32H7B0:
 *   - Batches Timer 0/1 (8 kHz / 128 cyc) and Timer 2 (64 kHz / 16 cyc) once per
 *     instruction instead of 1.024 MHz per-cycle calls -> cuts SMP CPU to ~4-6%
 *   - Catch-up sync on 65C816 $2140-$2143 port accesses + scanline end (0 libco)
 *   - Complete 256-opcode SPC700 ISA + 64-byte Sony IPL ROM
 */

#define SPC_N 0x80u
#define SPC_V 0x40u
#define SPC_P 0x20u
#define SPC_B 0x10u
#define SPC_H 0x08u
#define SPC_I 0x04u
#define SPC_Z 0x02u
#define SPC_C 0x01u

/* Official 64-byte Sony SPC700 IPL Boot ROM ($FFC0-$FFFF) */
static const uint8_t spc_ipl_rom[64] = {
    0xCD, 0xEF, 0xBD, 0xE8, 0x00, 0xC6, 0x1D, 0xD0,
    0xFC, 0x8F, 0xAA, 0xF4, 0x8F, 0xBB, 0xF5, 0x78,
    0xCC, 0xF4, 0xD0, 0xFB, 0x2F, 0x19, 0xEB, 0xF4,
    0xD0, 0xFC, 0x7E, 0xF4, 0xD0, 0x0B, 0xE4, 0xF5,
    0xCB, 0xF4, 0xD7, 0x00, 0xFC, 0xD0, 0xF3, 0xAB,
    0x01, 0x10, 0xEF, 0x7E, 0xF4, 0x10, 0xEB, 0xBA,
    0xF6, 0xDA, 0x00, 0xBA, 0xF4, 0xC4, 0xF4, 0xDD,
    0x5D, 0xD0, 0xDB, 0x1F, 0x00, 0x00, 0xC0, 0xFF
};

/* Base cycle count per SPC700 opcode (branch-taken adds +2) */
static const uint8_t spc_cycles[256] = {
    2,8,4,5,3,4,3,6,2,6,5,4,5,4,6,8,
    2,8,4,5,4,5,5,6,5,5,6,5,2,2,4,6,
    2,8,4,5,3,4,3,6,2,6,5,4,5,4,5,4,
    2,8,4,5,4,5,5,6,5,5,6,5,2,2,3,8,
    2,8,4,5,3,4,3,6,2,6,4,4,5,4,6,6,
    2,8,4,5,4,5,5,6,5,5,4,5,2,2,4,3,
    2,8,4,5,3,4,3,6,2,6,4,4,5,4,5,5,
    2,8,4,5,4,5,5,6,5,5,5,5,2,2,3,6,
    2,8,4,5,3,4,3,6,2,6,5,4,5,2,4,5,
    2,8,4,5,4,5,5,6,5,5,5,5,2,2,12,5,
    3,8,4,5,3,4,3,6,2,6,4,4,5,2,4,4,
    2,8,4,5,4,5,5,6,5,5,5,5,2,2,3,4,
    3,8,4,5,4,5,4,7,2,5,6,4,5,2,4,9,
    2,8,4,5,5,6,6,7,4,5,4,5,2,2,6,3,
    2,8,4,5,3,4,3,6,2,4,5,3,4,3,4,3,
    2,8,4,5,4,5,5,6,3,4,5,4,2,2,4,3
};

static SNES_DTCM uint32_t g_smp_timer_acc = 0u;

/* Exact batched timer advance (called ONLY on $F0-$FF I/O or end of smp_run_debt -> 20x faster!) */
SNES_ITCM static void smp_flush_timers(void)
{
    uint32_t cyc = g_smp_timer_acc;
    if (cyc == 0u) return;
    g_smp_timer_acc = 0u;

    uint32_t d8 = (uint32_t)g_smp.t_div_8k + cyc;
    if (d8 >= 128u) {
        uint32_t ticks = d8 >> 7;
        g_smp.t_div_8k = (uint16_t)(d8 & 127u);
        if (g_smp.control & 1u) {
            uint8_t s2 = g_smp.t_stage2[0], tgt = g_smp.t_target[0], out = g_smp.t_out[0];
            for (uint32_t k = 0; k < ticks; k++) {
                if (++s2 == tgt) { s2 = 0u; out = (out + 1u) & 0x0Fu; }
            }
            g_smp.t_stage2[0] = s2;
            g_smp.t_out[0]    = out;
        }
        if (g_smp.control & 2u) {
            uint8_t s2 = g_smp.t_stage2[1], tgt = g_smp.t_target[1], out = g_smp.t_out[1];
            for (uint32_t k = 0; k < ticks; k++) {
                if (++s2 == tgt) { s2 = 0u; out = (out + 1u) & 0x0Fu; }
            }
            g_smp.t_stage2[1] = s2;
            g_smp.t_out[1]    = out;
        }
    } else {
        g_smp.t_div_8k = (uint16_t)d8;
    }

    uint32_t d64 = (uint32_t)g_smp.t_div_64k + cyc;
    if (d64 >= 16u) {
        uint32_t ticks = d64 >> 4;
        g_smp.t_div_64k = (uint16_t)(d64 & 15u);
        if (g_smp.control & 4u) {
            uint8_t s2 = g_smp.t_stage2[2], tgt = g_smp.t_target[2], out = g_smp.t_out[2];
            for (uint32_t k = 0; k < ticks; k++) {
                if (++s2 == tgt) { s2 = 0u; out = (out + 1u) & 0x0Fu; }
            }
            g_smp.t_stage2[2] = s2;
            g_smp.t_out[2]    = out;
        }
    } else {
        g_smp.t_div_64k = (uint16_t)d64;
    }
}

void snes_smp_reset(void)
{
    memset(&g_smp, 0, sizeof(g_smp));
    g_smp.sp      = 0xEFu;
    g_smp.control = 0x80u; /* IPL ROM enabled */
    g_smp.pc      = 0xFFC0u;
    g_smp_timer_acc    = 0u;
    g_cpu.spc_frac     = 0u;
    g_cpu.spc_debt     = 0;
    g_cpu.spc_last_cyc = 0;
}

SNES_ITCM SNES_NOINLINE static uint8_t smp_read_slow(uint16_t addr)
{
    if (addr >= 0x00F0u && addr <= 0x00FFu) {
        if (addr >= 0x00FDu) smp_flush_timers();
        switch (addr) {
            case 0x00F0u:
            case 0x00F1u: return 0x00u; /* Write-only */
            case 0x00F2u: return g_smp.dsp_addr;
            case 0x00F3u: return snes_dsp_read(g_smp.dsp_addr);
            case 0x00F4u: return g_smp.cpu_to_smp[0];
            case 0x00F5u: return g_smp.cpu_to_smp[1];
            case 0x00F6u: return g_smp.cpu_to_smp[2];
            case 0x00F7u: return g_smp.cpu_to_smp[3];
            case 0x00F8u: return g_smp.aux_io[0];
            case 0x00F9u: return g_smp.aux_io[1];
            case 0x00FAu:
            case 0x00FBu:
            case 0x00FCu: return 0x00u; /* Write-only timer targets */
            case 0x00FDu: { uint8_t v = g_smp.t_out[0] & 0x0Fu; g_smp.t_out[0] = 0u; return v; }
            case 0x00FEu: { uint8_t v = g_smp.t_out[1] & 0x0Fu; g_smp.t_out[1] = 0u; return v; }
            case 0x00FFu: { uint8_t v = g_smp.t_out[2] & 0x0Fu; g_smp.t_out[2] = 0u; return v; }
        }
    }
    if (addr >= 0xFFC0u && (g_smp.control & 0x80u)) {
        return spc_ipl_rom[addr - 0xFFC0u];
    }
    return g_aram[addr];
}

SNES_ITCM SNES_NOINLINE static void smp_write_io(uint16_t addr, uint8_t val)
{
    if (addr == 0x00F1u || (addr >= 0x00FAu && addr <= 0x00FCu)) {
        smp_flush_timers();
    }
    switch (addr) {
        case 0x00F1u: {
            uint8_t prev = g_smp.control;
            for (int i = 0; i < 3; i++) {
                if (!(prev & (1u << i)) && (val & (1u << i))) {
                    g_smp.t_stage2[i] = 0u;
                    g_smp.t_out[i]    = 0u;
                }
            }
            if (val & 0x10u) { g_smp.cpu_to_smp[0] = 0u; g_smp.cpu_to_smp[1] = 0u; }
            if (val & 0x20u) { g_smp.cpu_to_smp[2] = 0u; g_smp.cpu_to_smp[3] = 0u; }
            g_smp.control = val;
            break;
        }
        case 0x00F2u: g_smp.dsp_addr = val; break;
        case 0x00F3u: snes_dsp_write(g_smp.dsp_addr, val); break;
        case 0x00F4u: g_smp.smp_to_cpu[0] = val; break;
        case 0x00F5u: g_smp.smp_to_cpu[1] = val; break;
        case 0x00F6u: g_smp.smp_to_cpu[2] = val; break;
        case 0x00F7u: g_smp.smp_to_cpu[3] = val; break;
        case 0x00F8u: g_smp.aux_io[0] = val; break;
        case 0x00F9u: g_smp.aux_io[1] = val; break;
        case 0x00FAu: g_smp.t_target[0] = val; break;
        case 0x00FBu: g_smp.t_target[1] = val; break;
        case 0x00FCu: g_smp.t_target[2] = val; break;
        default: break;
    }
}

static inline uint8_t smp_read(uint16_t addr)
{
    if (__builtin_expect((uint16_t)(addr - 0x00F0u) < 0x10u || addr >= 0xFFC0u, 0)) {
        return smp_read_slow(addr);
    }
    return g_aram[addr];
}

static inline void smp_write(uint16_t addr, uint8_t val)
{
    g_aram[addr] = val; /* Real SPC always writes through to ARAM */
    if (__builtin_expect((uint16_t)(addr - 0x00F0u) < 0x10u, 0)) {
        smp_write_io(addr, val);
    }
}

static inline uint16_t smp_dp(uint8_t off)
{
    return (uint16_t)(((g_smp.psw & SPC_P) ? 0x0100u : 0x0000u) | off);
}

/* Fast fetch: ARAM directly whenever pc < $FFC0 (100% of game audio code after IPL boot!) */
static inline uint8_t smp_fetch8(void)
{
    uint16_t pc = g_smp.pc++;
    if (__builtin_expect(pc < 0xFFC0u, 1)) return g_aram[pc];
    return smp_read_slow(pc);
}

static inline uint16_t smp_fetch16(void)
{
    uint8_t lo = smp_fetch8();
    uint8_t hi = smp_fetch8();
    return (uint16_t)(lo | ((uint16_t)hi << 8));
}

static inline uint16_t smp_read16_dp(uint8_t dp)
{
    uint16_t base = (g_smp.psw & SPC_P) ? 0x0100u : 0x0000u;
    uint8_t lo = smp_read((uint16_t)(base | dp));
    uint8_t hi = smp_read((uint16_t)(base | (uint8_t)(dp + 1u)));
    return (uint16_t)(lo | ((uint16_t)hi << 8));
}

static inline void smp_push(uint8_t v)
{
    g_aram[0x0100u | g_smp.sp] = v;
    g_smp.sp--;
}

static inline uint8_t smp_pull(void)
{
    g_smp.sp++;
    return g_aram[0x0100u | g_smp.sp];
}

static inline void smp_nz(uint8_t v)
{
    g_smp.psw = (uint8_t)((g_smp.psw & ~(SPC_N | SPC_Z)) | (v & 0x80u) | (v == 0u ? SPC_Z : 0u));
}

SNES_ITCM SNES_NOINLINE static uint8_t smp_adc(uint8_t a, uint8_t b)
{
    int c = g_smp.psw & SPC_C;
    int r = (int)a + (int)b + c;
    uint8_t p = (uint8_t)(g_smp.psw & ~(SPC_N | SPC_V | SPC_H | SPC_Z | SPC_C));
    if (r > 0xFF) p |= SPC_C;
    if ((~(a ^ b) & (a ^ r)) & 0x80) p |= SPC_V;
    if (((a & 0x0F) + (b & 0x0F) + c) > 0x0F) p |= SPC_H;
    uint8_t out = (uint8_t)r;
    p |= (out & 0x80u) | (out == 0u ? SPC_Z : 0u);
    g_smp.psw = p;
    return out;
}

static inline uint8_t smp_sbc(uint8_t a, uint8_t b)
{
    return smp_adc(a, (uint8_t)(b ^ 0xFFu));
}

SNES_ITCM SNES_NOINLINE static void smp_cmp(uint8_t a, uint8_t b)
{
    uint16_t r = (uint16_t)a - (uint16_t)b;
    g_smp.psw = (uint8_t)((g_smp.psw & ~(SPC_N | SPC_Z | SPC_C)) |
                          (a >= b ? SPC_C : 0u) |
                          ((uint8_t)r & 0x80u) |
                          (((uint8_t)r == 0u) ? SPC_Z : 0u));
}

static inline uint8_t smp_asl(uint8_t v)
{
    g_smp.psw = (uint8_t)((g_smp.psw & ~SPC_C) | (v >> 7));
    v <<= 1;
    smp_nz(v);
    return v;
}

static inline uint8_t smp_lsr(uint8_t v)
{
    g_smp.psw = (uint8_t)((g_smp.psw & ~SPC_C) | (v & 1u));
    v >>= 1;
    smp_nz(v);
    return v;
}

static inline uint8_t smp_rol(uint8_t v)
{
    uint8_t c = g_smp.psw & 1u;
    g_smp.psw = (uint8_t)((g_smp.psw & ~SPC_C) | (v >> 7));
    v = (uint8_t)((v << 1) | c);
    smp_nz(v);
    return v;
}

static inline uint8_t smp_ror(uint8_t v)
{
    uint8_t c = g_smp.psw & 1u;
    g_smp.psw = (uint8_t)((g_smp.psw & ~SPC_C) | (v & 1u));
    v = (uint8_t)((v >> 1) | (c << 7));
    smp_nz(v);
    return v;
}

static inline void smp_skip_to_timer(uint32_t ti, int32_t avail)
{
    smp_flush_timers();
    if (g_smp.t_out[ti] == 0u) {
        int32_t skip;
        if (!(g_smp.control & (1u << ti))) {
            skip = avail;
        } else {
            uint32_t p    = (ti == 2u) ? 16u : 128u;
            uint32_t rem1 = p - ((ti == 2u) ? g_smp.t_div_64k : g_smp.t_div_8k);
            uint32_t rem2 = (uint32_t)(uint8_t)(g_smp.t_target[ti] - g_smp.t_stage2[ti]);
            if (rem2 == 0u) rem2 = 256u;
            uint32_t need = rem1 + (rem2 - 1u) * p;
            skip = ((int32_t)need < avail) ? (int32_t)need : avail;
        }
        if (skip > 0) {
            g_smp_timer_acc += (uint32_t)skip;
            g_cpu.spc_debt  -= skip;
        }
    }
}

/* Cycle-exact SPC700 idle-loop fast-forward on backward timer/port wait branches (cached Flash) */
SNES_NOINLINE static void smp_try_idle_skip(int8_t rel, uint32_t cur_c)
{
    int32_t avail = g_cpu.spc_debt - (int32_t)cur_c;
    if (avail <= 8 || g_smp.pc >= 0xFFA0u) return;
    uint16_t pc = g_smp.pc;
    const uint8_t *code = &g_aram[pc];

    /* 3-byte absolute timer/port poll (independent of Direct Page P flag):
     *   EC/E5/E9 FD..FF 00 F0 FB -> MOV Y/A/X, !$00FD..$00FF; BEQ -5 (Konami Contra III!) */
    if (rel == -5 && (code[0] == 0xECu || code[0] == 0xE5u || code[0] == 0xE9u) &&
        code[2] == 0x00u && code[4] == 0xFBu) {
        uint8_t lo = code[1];
        if (lo >= 0xFDu && code[3] == 0xF0u) {
            smp_skip_to_timer((uint32_t)(lo - 0xFDu), avail);
            return;
        }
        if (lo >= 0xF4u && lo <= 0xF7u && (code[3] == 0xF0u || code[3] == 0xD0u)) {
            g_smp_timer_acc += (uint32_t)avail;
            g_cpu.spc_debt  -= avail;
            return;
        }
        return;
    }

    /* Konami Gradius III 21-byte Timer + CPUIO port poll loop ($049F..$04B3):
     *   MOV Y,!$00FD; BNE +xx; MOV X,!$00F7; CMP X,!$00F7; BNE -8;
     *   CMP X,dp1; BEQ +yy; CMP X,dp2; BEQ -21 */
    if (rel == -21 && code[0] == 0xECu && code[1] >= 0xFDu && code[2] == 0x00u &&
        code[3] == 0xD0u && code[5] == 0xE9u && code[6] >= 0xF4u && code[6] <= 0xF7u &&
        code[7] == 0x00u && code[8] == 0x1Eu && code[9] == code[6] && code[10] == 0x00u &&
        code[11] == 0xD0u && code[13] == 0x3Eu && code[15] == 0xF0u &&
        code[17] == 0x3Eu && code[19] == 0xF0u && code[20] == 0xEBu) {
        if ((g_smp.psw & SPC_P) || (code[14] < 0xF0u && code[18] < 0xF0u)) {
            smp_skip_to_timer((uint32_t)(code[1] - 0xFDu), avail);
        }
        return;
    }

    if (g_smp.psw & SPC_P) return; /* Direct page 1 doesn't access $00F0-$00FF I/O */

    if (rel == -4 && (code[0] == 0xE4u || code[0] == 0xF8u || code[0] == 0xEBu) &&
        code[2] == 0xF0u && code[3] == 0xFCu) {
        /* MOV A/X/Y, $FD/$FE/$FF; BEQ -4 (N-SPC / Capcom timer wait) */
        uint8_t dp = code[1];
        if (dp >= 0xFDu) {
            smp_skip_to_timer((uint32_t)(dp - 0xFDu), avail);
            return;
        }
        if (dp >= 0xF4u && dp <= 0xF7u) {
            g_smp_timer_acc += (uint32_t)avail;
            g_cpu.spc_debt  -= avail;
            return;
        }
    } else if (rel == -3 && code[0] == 0x2Eu && code[1] >= 0xF4u && code[1] <= 0xF7u && code[2] == 0xFDu) {
        g_smp_timer_acc += (uint32_t)avail;
        g_cpu.spc_debt  -= avail;
        return;
    } else if (rel == -4 && code[0] == 0x64u && code[1] >= 0xF4u && code[1] <= 0xF7u &&
               (code[2] == 0xF0u || code[2] == 0xD0u) && code[3] == 0xFCu) {
        g_smp_timer_acc += (uint32_t)avail;
        g_cpu.spc_debt  -= avail;
        return;
    }
}

SNES_ITCM static void smp_run_debt(void)
{
    while (g_cpu.spc_debt > 0) {
        if (__builtin_expect(g_smp.halted != 0u, 0)) {
            g_smp_timer_acc += (uint32_t)g_cpu.spc_debt;
            g_cpu.spc_debt = 0;
            break;
        }

        uint8_t op = smp_fetch8();
        uint32_t c = spc_cycles[op];

        switch (op) {
            case 0x00: break; /* NOP */
            case 0xEF: case 0xFF: g_smp.halted = 1u; break; /* SLEEP / STOP */

            /* TCALL 0..15 */
            case 0x01: case 0x11: case 0x21: case 0x31:
            case 0x41: case 0x51: case 0x61: case 0x71:
            case 0x81: case 0x91: case 0xA1: case 0xB1:
            case 0xC1: case 0xD1: case 0xE1: case 0xF1: {
                uint16_t vec = (uint16_t)(0xFFDEu - ((op >> 4) << 1));
                smp_push((uint8_t)(g_smp.pc >> 8));
                smp_push((uint8_t)(g_smp.pc & 0xFFu));
                g_smp.pc = (uint16_t)(smp_read(vec) | ((uint16_t)smp_read((uint16_t)(vec + 1u)) << 8));
                break;
            }

            /* SET1 / CLR1 dp.b */
            case 0x02: case 0x22: case 0x42: case 0x62:
            case 0x82: case 0xA2: case 0xC2: case 0xE2: {
                uint16_t a = smp_dp(smp_fetch8());
                smp_write(a, (uint8_t)(smp_read(a) | (1u << (op >> 5))));
                break;
            }
            case 0x12: case 0x32: case 0x52: case 0x72:
            case 0x92: case 0xB2: case 0xD2: case 0xF2: {
                uint16_t a = smp_dp(smp_fetch8());
                smp_write(a, (uint8_t)(smp_read(a) & ~(1u << (op >> 5))));
                break;
            }

            /* BBS / BBC dp.b, rel */
            case 0x03: case 0x23: case 0x43: case 0x63:
            case 0x83: case 0xA3: case 0xC3: case 0xE3: {
                uint8_t v = smp_read(smp_dp(smp_fetch8()));
                int8_t rel = (int8_t)smp_fetch8();
                if (v & (1u << (op >> 5))) { g_smp.pc = (uint16_t)(g_smp.pc + rel); c += 2; }
                break;
            }
            case 0x13: case 0x33: case 0x53: case 0x73:
            case 0x93: case 0xB3: case 0xD3: case 0xF3: {
                uint8_t v = smp_read(smp_dp(smp_fetch8()));
                int8_t rel = (int8_t)smp_fetch8();
                if (!(v & (1u << (op >> 5)))) { g_smp.pc = (uint16_t)(g_smp.pc + rel); c += 2; }
                break;
            }

            /* Branches */
            case 0x10: { int8_t r = (int8_t)smp_fetch8(); if (!(g_smp.psw & SPC_N)) { g_smp.pc = (uint16_t)(g_smp.pc + r); c += 2; } break; }
            case 0x30: { int8_t r = (int8_t)smp_fetch8(); if (  g_smp.psw & SPC_N)  { g_smp.pc = (uint16_t)(g_smp.pc + r); c += 2; } break; }
            case 0x50: { int8_t r = (int8_t)smp_fetch8(); if (!(g_smp.psw & SPC_V)) { g_smp.pc = (uint16_t)(g_smp.pc + r); c += 2; } break; }
            case 0x70: { int8_t r = (int8_t)smp_fetch8(); if (  g_smp.psw & SPC_V)  { g_smp.pc = (uint16_t)(g_smp.pc + r); c += 2; } break; }
            case 0x90: { int8_t r = (int8_t)smp_fetch8(); if (!(g_smp.psw & SPC_C)) { g_smp.pc = (uint16_t)(g_smp.pc + r); c += 2; } break; }
            case 0xB0: { int8_t r = (int8_t)smp_fetch8(); if (  g_smp.psw & SPC_C)  { g_smp.pc = (uint16_t)(g_smp.pc + r); c += 2; } break; }
            case 0xD0: { int8_t r = (int8_t)smp_fetch8(); if (!(g_smp.psw & SPC_Z)) { g_smp.pc = (uint16_t)(g_smp.pc + r); c += 2; if (r < 0 && r >= -5) smp_try_idle_skip(r, c); } break; }
            case 0xF0: { int8_t r = (int8_t)smp_fetch8(); if (  g_smp.psw & SPC_Z)  { g_smp.pc = (uint16_t)(g_smp.pc + r); c += 2; if (r < 0 && r >= -32) smp_try_idle_skip(r, c); } break; }
            case 0x2F: { int8_t r = (int8_t)smp_fetch8(); g_smp.pc = (uint16_t)(g_smp.pc + r); break; } /* BRA */

            /* OR */
            case 0x04: g_smp.a |= smp_read(smp_dp(smp_fetch8())); smp_nz(g_smp.a); break;
            case 0x05: g_smp.a |= smp_read(smp_fetch16()); smp_nz(g_smp.a); break;
            case 0x06: g_smp.a |= smp_read(smp_dp(g_smp.x)); smp_nz(g_smp.a); break;
            case 0x07: g_smp.a |= smp_read(smp_read16_dp((uint8_t)(smp_fetch8() + g_smp.x))); smp_nz(g_smp.a); break;
            case 0x08: g_smp.a |= smp_fetch8(); smp_nz(g_smp.a); break;
            case 0x09: { uint8_t s = smp_read(smp_dp(smp_fetch8())); uint16_t da = smp_dp(smp_fetch8()); uint8_t r = smp_read(da) | s; smp_write(da, r); smp_nz(r); break; }
            case 0x14: g_smp.a |= smp_read(smp_dp((uint8_t)(smp_fetch8() + g_smp.x))); smp_nz(g_smp.a); break;
            case 0x15: g_smp.a |= smp_read((uint16_t)(smp_fetch16() + g_smp.x)); smp_nz(g_smp.a); break;
            case 0x16: g_smp.a |= smp_read((uint16_t)(smp_fetch16() + g_smp.y)); smp_nz(g_smp.a); break;
            case 0x17: g_smp.a |= smp_read((uint16_t)(smp_read16_dp(smp_fetch8()) + g_smp.y)); smp_nz(g_smp.a); break;
            case 0x18: { uint8_t imm = smp_fetch8(); uint16_t da = smp_dp(smp_fetch8()); uint8_t r = smp_read(da) | imm; smp_write(da, r); smp_nz(r); break; }
            case 0x19: { uint16_t dx = smp_dp(g_smp.x); uint8_t r = smp_read(dx) | smp_read(smp_dp(g_smp.y)); smp_write(dx, r); smp_nz(r); break; }

            /* AND */
            case 0x24: g_smp.a &= smp_read(smp_dp(smp_fetch8())); smp_nz(g_smp.a); break;
            case 0x25: g_smp.a &= smp_read(smp_fetch16()); smp_nz(g_smp.a); break;
            case 0x26: g_smp.a &= smp_read(smp_dp(g_smp.x)); smp_nz(g_smp.a); break;
            case 0x27: g_smp.a &= smp_read(smp_read16_dp((uint8_t)(smp_fetch8() + g_smp.x))); smp_nz(g_smp.a); break;
            case 0x28: g_smp.a &= smp_fetch8(); smp_nz(g_smp.a); break;
            case 0x29: { uint8_t s = smp_read(smp_dp(smp_fetch8())); uint16_t da = smp_dp(smp_fetch8()); uint8_t r = smp_read(da) & s; smp_write(da, r); smp_nz(r); break; }
            case 0x34: g_smp.a &= smp_read(smp_dp((uint8_t)(smp_fetch8() + g_smp.x))); smp_nz(g_smp.a); break;
            case 0x35: g_smp.a &= smp_read((uint16_t)(smp_fetch16() + g_smp.x)); smp_nz(g_smp.a); break;
            case 0x36: g_smp.a &= smp_read((uint16_t)(smp_fetch16() + g_smp.y)); smp_nz(g_smp.a); break;
            case 0x37: g_smp.a &= smp_read((uint16_t)(smp_read16_dp(smp_fetch8()) + g_smp.y)); smp_nz(g_smp.a); break;
            case 0x38: { uint8_t imm = smp_fetch8(); uint16_t da = smp_dp(smp_fetch8()); uint8_t r = smp_read(da) & imm; smp_write(da, r); smp_nz(r); break; }
            case 0x39: { uint16_t dx = smp_dp(g_smp.x); uint8_t r = smp_read(dx) & smp_read(smp_dp(g_smp.y)); smp_write(dx, r); smp_nz(r); break; }

            /* EOR */
            case 0x44: g_smp.a ^= smp_read(smp_dp(smp_fetch8())); smp_nz(g_smp.a); break;
            case 0x45: g_smp.a ^= smp_read(smp_fetch16()); smp_nz(g_smp.a); break;
            case 0x46: g_smp.a ^= smp_read(smp_dp(g_smp.x)); smp_nz(g_smp.a); break;
            case 0x47: g_smp.a ^= smp_read(smp_read16_dp((uint8_t)(smp_fetch8() + g_smp.x))); smp_nz(g_smp.a); break;
            case 0x48: g_smp.a ^= smp_fetch8(); smp_nz(g_smp.a); break;
            case 0x49: { uint8_t s = smp_read(smp_dp(smp_fetch8())); uint16_t da = smp_dp(smp_fetch8()); uint8_t r = smp_read(da) ^ s; smp_write(da, r); smp_nz(r); break; }
            case 0x54: g_smp.a ^= smp_read(smp_dp((uint8_t)(smp_fetch8() + g_smp.x))); smp_nz(g_smp.a); break;
            case 0x55: g_smp.a ^= smp_read((uint16_t)(smp_fetch16() + g_smp.x)); smp_nz(g_smp.a); break;
            case 0x56: g_smp.a ^= smp_read((uint16_t)(smp_fetch16() + g_smp.y)); smp_nz(g_smp.a); break;
            case 0x57: g_smp.a ^= smp_read((uint16_t)(smp_read16_dp(smp_fetch8()) + g_smp.y)); smp_nz(g_smp.a); break;
            case 0x58: { uint8_t imm = smp_fetch8(); uint16_t da = smp_dp(smp_fetch8()); uint8_t r = smp_read(da) ^ imm; smp_write(da, r); smp_nz(r); break; }
            case 0x59: { uint16_t dx = smp_dp(g_smp.x); uint8_t r = smp_read(dx) ^ smp_read(smp_dp(g_smp.y)); smp_write(dx, r); smp_nz(r); break; }

            /* CMP */
            case 0x64: smp_cmp(g_smp.a, smp_read(smp_dp(smp_fetch8()))); break;
            case 0x65: smp_cmp(g_smp.a, smp_read(smp_fetch16())); break;
            case 0x66: smp_cmp(g_smp.a, smp_read(smp_dp(g_smp.x))); break;
            case 0x67: smp_cmp(g_smp.a, smp_read(smp_read16_dp((uint8_t)(smp_fetch8() + g_smp.x)))); break;
            case 0x68: smp_cmp(g_smp.a, smp_fetch8()); break;
            case 0x69: { uint8_t s = smp_read(smp_dp(smp_fetch8())); uint8_t d = smp_read(smp_dp(smp_fetch8())); smp_cmp(d, s); break; }
            case 0x74: smp_cmp(g_smp.a, smp_read(smp_dp((uint8_t)(smp_fetch8() + g_smp.x)))); break;
            case 0x75: smp_cmp(g_smp.a, smp_read((uint16_t)(smp_fetch16() + g_smp.x))); break;
            case 0x76: smp_cmp(g_smp.a, smp_read((uint16_t)(smp_fetch16() + g_smp.y))); break;
            case 0x77: smp_cmp(g_smp.a, smp_read((uint16_t)(smp_read16_dp(smp_fetch8()) + g_smp.y))); break;
            case 0x78: { uint8_t imm = smp_fetch8(); uint8_t d = smp_read(smp_dp(smp_fetch8())); smp_cmp(d, imm); break; }
            case 0x79: smp_cmp(smp_read(smp_dp(g_smp.x)), smp_read(smp_dp(g_smp.y))); break;

            case 0xC8: smp_cmp(g_smp.x, smp_fetch8()); break;
            case 0x3E: smp_cmp(g_smp.x, smp_read(smp_dp(smp_fetch8()))); break;
            case 0x1E: smp_cmp(g_smp.x, smp_read(smp_fetch16())); break;
            case 0xAD: smp_cmp(g_smp.y, smp_fetch8()); break;
            case 0x7E: smp_cmp(g_smp.y, smp_read(smp_dp(smp_fetch8()))); break;
            case 0x5E: smp_cmp(g_smp.y, smp_read(smp_fetch16())); break;

            /* ADC */
            case 0x84: g_smp.a = smp_adc(g_smp.a, smp_read(smp_dp(smp_fetch8()))); break;
            case 0x85: g_smp.a = smp_adc(g_smp.a, smp_read(smp_fetch16())); break;
            case 0x86: g_smp.a = smp_adc(g_smp.a, smp_read(smp_dp(g_smp.x))); break;
            case 0x87: g_smp.a = smp_adc(g_smp.a, smp_read(smp_read16_dp((uint8_t)(smp_fetch8() + g_smp.x)))); break;
            case 0x88: g_smp.a = smp_adc(g_smp.a, smp_fetch8()); break;
            case 0x89: { uint8_t s = smp_read(smp_dp(smp_fetch8())); uint16_t da = smp_dp(smp_fetch8()); smp_write(da, smp_adc(smp_read(da), s)); break; }
            case 0x94: g_smp.a = smp_adc(g_smp.a, smp_read(smp_dp((uint8_t)(smp_fetch8() + g_smp.x)))); break;
            case 0x95: g_smp.a = smp_adc(g_smp.a, smp_read((uint16_t)(smp_fetch16() + g_smp.x))); break;
            case 0x96: g_smp.a = smp_adc(g_smp.a, smp_read((uint16_t)(smp_fetch16() + g_smp.y))); break;
            case 0x97: g_smp.a = smp_adc(g_smp.a, smp_read((uint16_t)(smp_read16_dp(smp_fetch8()) + g_smp.y))); break;
            case 0x98: { uint8_t imm = smp_fetch8(); uint16_t da = smp_dp(smp_fetch8()); smp_write(da, smp_adc(smp_read(da), imm)); break; }
            case 0x99: { uint16_t dx = smp_dp(g_smp.x); smp_write(dx, smp_adc(smp_read(dx), smp_read(smp_dp(g_smp.y)))); break; }

            /* SBC */
            case 0xA4: g_smp.a = smp_sbc(g_smp.a, smp_read(smp_dp(smp_fetch8()))); break;
            case 0xA5: g_smp.a = smp_sbc(g_smp.a, smp_read(smp_fetch16())); break;
            case 0xA6: g_smp.a = smp_sbc(g_smp.a, smp_read(smp_dp(g_smp.x))); break;
            case 0xA7: g_smp.a = smp_sbc(g_smp.a, smp_read(smp_read16_dp((uint8_t)(smp_fetch8() + g_smp.x)))); break;
            case 0xA8: g_smp.a = smp_sbc(g_smp.a, smp_fetch8()); break;
            case 0xA9: { uint8_t s = smp_read(smp_dp(smp_fetch8())); uint16_t da = smp_dp(smp_fetch8()); smp_write(da, smp_sbc(smp_read(da), s)); break; }
            case 0xB4: g_smp.a = smp_sbc(g_smp.a, smp_read(smp_dp((uint8_t)(smp_fetch8() + g_smp.x)))); break;
            case 0xB5: g_smp.a = smp_sbc(g_smp.a, smp_read((uint16_t)(smp_fetch16() + g_smp.x))); break;
            case 0xB6: g_smp.a = smp_sbc(g_smp.a, smp_read((uint16_t)(smp_fetch16() + g_smp.y))); break;
            case 0xB7: g_smp.a = smp_sbc(g_smp.a, smp_read((uint16_t)(smp_read16_dp(smp_fetch8()) + g_smp.y))); break;
            case 0xB8: { uint8_t imm = smp_fetch8(); uint16_t da = smp_dp(smp_fetch8()); smp_write(da, smp_sbc(smp_read(da), imm)); break; }
            case 0xB9: { uint16_t dx = smp_dp(g_smp.x); smp_write(dx, smp_sbc(smp_read(dx), smp_read(smp_dp(g_smp.y)))); break; }

            /* MOV loads / stores / transfers */
            case 0xE8: g_smp.a = smp_fetch8(); smp_nz(g_smp.a); break;
            case 0xE4: g_smp.a = smp_read(smp_dp(smp_fetch8())); smp_nz(g_smp.a); break;
            case 0xF4: g_smp.a = smp_read(smp_dp((uint8_t)(smp_fetch8() + g_smp.x))); smp_nz(g_smp.a); break;
            case 0xE5: g_smp.a = smp_read(smp_fetch16()); smp_nz(g_smp.a); break;
            case 0xF5: g_smp.a = smp_read((uint16_t)(smp_fetch16() + g_smp.x)); smp_nz(g_smp.a); break;
            case 0xF6: g_smp.a = smp_read((uint16_t)(smp_fetch16() + g_smp.y)); smp_nz(g_smp.a); break;
            case 0xE6: g_smp.a = smp_read(smp_dp(g_smp.x)); smp_nz(g_smp.a); break;
            case 0xBF: g_smp.a = smp_read(smp_dp(g_smp.x++)); smp_nz(g_smp.a); break;
            case 0xE7: g_smp.a = smp_read(smp_read16_dp((uint8_t)(smp_fetch8() + g_smp.x))); smp_nz(g_smp.a); break;
            case 0xF7: g_smp.a = smp_read((uint16_t)(smp_read16_dp(smp_fetch8()) + g_smp.y)); smp_nz(g_smp.a); break;

            case 0xCD: g_smp.x = smp_fetch8(); smp_nz(g_smp.x); break;
            case 0xF8: g_smp.x = smp_read(smp_dp(smp_fetch8())); smp_nz(g_smp.x); break;
            case 0xF9: g_smp.x = smp_read(smp_dp((uint8_t)(smp_fetch8() + g_smp.y))); smp_nz(g_smp.x); break;
            case 0xE9: g_smp.x = smp_read(smp_fetch16()); smp_nz(g_smp.x); break;

            case 0x8D: g_smp.y = smp_fetch8(); smp_nz(g_smp.y); break;
            case 0xEB: g_smp.y = smp_read(smp_dp(smp_fetch8())); smp_nz(g_smp.y); break;
            case 0xFB: g_smp.y = smp_read(smp_dp((uint8_t)(smp_fetch8() + g_smp.x))); smp_nz(g_smp.y); break;
            case 0xEC: g_smp.y = smp_read(smp_fetch16()); smp_nz(g_smp.y); break;

            case 0xC4: smp_write(smp_dp(smp_fetch8()), g_smp.a); break;
            case 0xD4: smp_write(smp_dp((uint8_t)(smp_fetch8() + g_smp.x)), g_smp.a); break;
            case 0xC5: smp_write(smp_fetch16(), g_smp.a); break;
            case 0xD5: smp_write((uint16_t)(smp_fetch16() + g_smp.x), g_smp.a); break;
            case 0xD6: smp_write((uint16_t)(smp_fetch16() + g_smp.y), g_smp.a); break;
            case 0xC6: smp_write(smp_dp(g_smp.x), g_smp.a); break;
            case 0xAF: smp_write(smp_dp(g_smp.x++), g_smp.a); break;
            case 0xC7: smp_write(smp_read16_dp((uint8_t)(smp_fetch8() + g_smp.x)), g_smp.a); break;
            case 0xD7: smp_write((uint16_t)(smp_read16_dp(smp_fetch8()) + g_smp.y), g_smp.a); break;

            case 0xD8: smp_write(smp_dp(smp_fetch8()), g_smp.x); break;
            case 0xD9: smp_write(smp_dp((uint8_t)(smp_fetch8() + g_smp.y)), g_smp.x); break;
            case 0xC9: smp_write(smp_fetch16(), g_smp.x); break;

            case 0xCB: smp_write(smp_dp(smp_fetch8()), g_smp.y); break;
            case 0xDB: smp_write(smp_dp((uint8_t)(smp_fetch8() + g_smp.x)), g_smp.y); break;
            case 0xCC: smp_write(smp_fetch16(), g_smp.y); break;

            case 0x8F: { uint8_t imm = smp_fetch8(); smp_write(smp_dp(smp_fetch8()), imm); break; }
            case 0xFA: { uint8_t s = smp_read(smp_dp(smp_fetch8())); smp_write(smp_dp(smp_fetch8()), s); break; }

            case 0x7D: g_smp.a = g_smp.x; smp_nz(g_smp.a); break;
            case 0xDD: g_smp.a = g_smp.y; smp_nz(g_smp.a); break;
            case 0x5D: g_smp.x = g_smp.a; smp_nz(g_smp.x); break;
            case 0xFD: g_smp.y = g_smp.a; smp_nz(g_smp.y); break;
            case 0x9D: g_smp.x = g_smp.sp; smp_nz(g_smp.x); break;
            case 0xBD: g_smp.sp = g_smp.x; break; /* MOV SP, X: no flags */

            /* Shifts / Rotates / INC / DEC */
            case 0x1C: g_smp.a = smp_asl(g_smp.a); break;
            case 0x0B: { uint16_t a = smp_dp(smp_fetch8()); smp_write(a, smp_asl(smp_read(a))); break; }
            case 0x1B: { uint16_t a = smp_dp((uint8_t)(smp_fetch8() + g_smp.x)); smp_write(a, smp_asl(smp_read(a))); break; }
            case 0x0C: { uint16_t a = smp_fetch16(); smp_write(a, smp_asl(smp_read(a))); break; }

            case 0x5C: g_smp.a = smp_lsr(g_smp.a); break;
            case 0x4B: { uint16_t a = smp_dp(smp_fetch8()); smp_write(a, smp_lsr(smp_read(a))); break; }
            case 0x5B: { uint16_t a = smp_dp((uint8_t)(smp_fetch8() + g_smp.x)); smp_write(a, smp_lsr(smp_read(a))); break; }
            case 0x4C: { uint16_t a = smp_fetch16(); smp_write(a, smp_lsr(smp_read(a))); break; }

            case 0x3C: g_smp.a = smp_rol(g_smp.a); break;
            case 0x2B: { uint16_t a = smp_dp(smp_fetch8()); smp_write(a, smp_rol(smp_read(a))); break; }
            case 0x3B: { uint16_t a = smp_dp((uint8_t)(smp_fetch8() + g_smp.x)); smp_write(a, smp_rol(smp_read(a))); break; }
            case 0x2C: { uint16_t a = smp_fetch16(); smp_write(a, smp_rol(smp_read(a))); break; }

            case 0x7C: g_smp.a = smp_ror(g_smp.a); break;
            case 0x6B: { uint16_t a = smp_dp(smp_fetch8()); smp_write(a, smp_ror(smp_read(a))); break; }
            case 0x7B: { uint16_t a = smp_dp((uint8_t)(smp_fetch8() + g_smp.x)); smp_write(a, smp_ror(smp_read(a))); break; }
            case 0x6C: { uint16_t a = smp_fetch16(); smp_write(a, smp_ror(smp_read(a))); break; }

            case 0xBC: g_smp.a++; smp_nz(g_smp.a); break;
            case 0xAB: { uint16_t a = smp_dp(smp_fetch8()); uint8_t v = (uint8_t)(smp_read(a) + 1u); smp_write(a, v); smp_nz(v); break; }
            case 0xBB: { uint16_t a = smp_dp((uint8_t)(smp_fetch8() + g_smp.x)); uint8_t v = (uint8_t)(smp_read(a) + 1u); smp_write(a, v); smp_nz(v); break; }
            case 0xAC: { uint16_t a = smp_fetch16(); uint8_t v = (uint8_t)(smp_read(a) + 1u); smp_write(a, v); smp_nz(v); break; }
            case 0x3D: g_smp.x++; smp_nz(g_smp.x); break;
            case 0xFC: g_smp.y++; smp_nz(g_smp.y); break;

            case 0x9C: g_smp.a--; smp_nz(g_smp.a); break;
            case 0x8B: { uint16_t a = smp_dp(smp_fetch8()); uint8_t v = (uint8_t)(smp_read(a) - 1u); smp_write(a, v); smp_nz(v); break; }
            case 0x9B: { uint16_t a = smp_dp((uint8_t)(smp_fetch8() + g_smp.x)); uint8_t v = (uint8_t)(smp_read(a) - 1u); smp_write(a, v); smp_nz(v); break; }
            case 0x8C: { uint16_t a = smp_fetch16(); uint8_t v = (uint8_t)(smp_read(a) - 1u); smp_write(a, v); smp_nz(v); break; }
            case 0x1D: g_smp.x--; smp_nz(g_smp.x); break;
            case 0xDC: g_smp.y--; smp_nz(g_smp.y); break;

            /* 16-bit YA ops */
            case 0xBA: { uint16_t v = smp_read16_dp(smp_fetch8()); g_smp.a = (uint8_t)v; g_smp.y = (uint8_t)(v >> 8);
                g_smp.psw = (uint8_t)((g_smp.psw & ~(SPC_N | SPC_Z)) | (g_smp.y & 0x80u) | (v == 0u ? SPC_Z : 0u)); break; }
            case 0xDA: { uint8_t dp = smp_fetch8(); uint16_t base = (g_smp.psw & SPC_P) ? 0x0100u : 0x0000u;
                smp_write((uint16_t)(base | dp), g_smp.a); smp_write((uint16_t)(base | (uint8_t)(dp + 1u)), g_smp.y); break; }
            case 0x3A: { uint8_t dp = smp_fetch8(); uint16_t base = (g_smp.psw & SPC_P) ? 0x0100u : 0x0000u;
                uint16_t v = (uint16_t)(smp_read16_dp(dp) + 1u);
                smp_write((uint16_t)(base | dp), (uint8_t)v); smp_write((uint16_t)(base | (uint8_t)(dp + 1u)), (uint8_t)(v >> 8));
                g_smp.psw = (uint8_t)((g_smp.psw & ~(SPC_N | SPC_Z)) | ((v >> 8) & 0x80u) | (v == 0u ? SPC_Z : 0u)); break; }
            case 0x1A: { uint8_t dp = smp_fetch8(); uint16_t base = (g_smp.psw & SPC_P) ? 0x0100u : 0x0000u;
                uint16_t v = (uint16_t)(smp_read16_dp(dp) - 1u);
                smp_write((uint16_t)(base | dp), (uint8_t)v); smp_write((uint16_t)(base | (uint8_t)(dp + 1u)), (uint8_t)(v >> 8));
                g_smp.psw = (uint8_t)((g_smp.psw & ~(SPC_N | SPC_Z)) | ((v >> 8) & 0x80u) | (v == 0u ? SPC_Z : 0u)); break; }
            case 0x7A: { /* ADDW YA, dp */
                uint16_t ya = (uint16_t)(g_smp.a | ((uint16_t)g_smp.y << 8));
                uint16_t v  = smp_read16_dp(smp_fetch8());
                uint32_t r  = (uint32_t)ya + (uint32_t)v;
                uint8_t p = (uint8_t)(g_smp.psw & ~(SPC_N | SPC_V | SPC_H | SPC_Z | SPC_C));
                if (r > 0xFFFFu) p |= SPC_C;
                if ((~(ya ^ v) & (ya ^ (uint16_t)r)) & 0x8000u) p |= SPC_V;
                if (((ya & 0x0FFFu) + (v & 0x0FFFu)) > 0x0FFFu) p |= SPC_H;
                uint16_t out = (uint16_t)r;
                p |= ((out >> 8) & 0x80u) | (out == 0u ? SPC_Z : 0u);
                g_smp.psw = p;
                g_smp.a = (uint8_t)out; g_smp.y = (uint8_t)(out >> 8);
                break;
            }
            case 0x9A: { /* SUBW YA, dp */
                uint16_t ya = (uint16_t)(g_smp.a | ((uint16_t)g_smp.y << 8));
                uint16_t v  = (uint16_t)(smp_read16_dp(smp_fetch8()) ^ 0xFFFFu);
                uint32_t r  = (uint32_t)ya + (uint32_t)v + 1u;
                uint8_t p = (uint8_t)(g_smp.psw & ~(SPC_N | SPC_V | SPC_H | SPC_Z | SPC_C));
                if (r > 0xFFFFu) p |= SPC_C;
                if ((~(ya ^ v) & (ya ^ (uint16_t)r)) & 0x8000u) p |= SPC_V;
                if (((ya & 0x0FFFu) + (v & 0x0FFFu) + 1u) > 0x0FFFu) p |= SPC_H;
                uint16_t out = (uint16_t)r;
                p |= ((out >> 8) & 0x80u) | (out == 0u ? SPC_Z : 0u);
                g_smp.psw = p;
                g_smp.a = (uint8_t)out; g_smp.y = (uint8_t)(out >> 8);
                break;
            }
            case 0x5A: { /* CMPW YA, dp */
                uint16_t ya = (uint16_t)(g_smp.a | ((uint16_t)g_smp.y << 8));
                uint16_t v  = smp_read16_dp(smp_fetch8());
                uint16_t r  = (uint16_t)(ya - v);
                g_smp.psw = (uint8_t)((g_smp.psw & ~(SPC_N | SPC_Z | SPC_C)) |
                                      (ya >= v ? SPC_C : 0u) | ((r >> 8) & 0x80u) | (r == 0u ? SPC_Z : 0u));
                break;
            }

            /* MUL / DIV / DAA / DAS / XCN */
            case 0xCF: { uint16_t r = (uint16_t)g_smp.y * (uint16_t)g_smp.a; g_smp.a = (uint8_t)r; g_smp.y = (uint8_t)(r >> 8); smp_nz(g_smp.y); break; }
            case 0x9E: { /* Exact hardware DIV YA, X */
                uint32_t yva = ((uint32_t)g_smp.y << 8) | g_smp.a;
                uint32_t x9  = (uint32_t)g_smp.x << 9;
                g_smp.psw &= (uint8_t)~(SPC_V | SPC_H);
                if ((g_smp.y & 0x0Fu) >= (g_smp.x & 0x0Fu)) g_smp.psw |= SPC_H;
                if (g_smp.y >= g_smp.x) g_smp.psw |= SPC_V;
                for (int i = 0; i < 9; i++) {
                    yva <<= 1;
                    if (yva & 0x20000u) yva = (yva & 0x1FFFFu) | 1u;
                    if (yva >= x9) yva ^= 1u;
                    if (yva & 1u) yva = (yva - x9) & 0x1FFFFu;
                }
                g_smp.a = (uint8_t)(yva & 0xFFu);
                g_smp.y = (uint8_t)((yva >> 9) & 0xFFu);
                smp_nz(g_smp.a);
                break;
            }
            case 0xDF: /* DAA */
                if ((g_smp.psw & SPC_C) || g_smp.a > 0x99u) { g_smp.a += 0x60u; g_smp.psw |= SPC_C; }
                if ((g_smp.psw & SPC_H) || (g_smp.a & 0x0Fu) > 0x09u) { g_smp.a += 0x06u; }
                smp_nz(g_smp.a);
                break;
            case 0xBE: /* DAS */
                if (!(g_smp.psw & SPC_C) || g_smp.a > 0x99u) { g_smp.a -= 0x60u; g_smp.psw &= (uint8_t)~SPC_C; }
                if (!(g_smp.psw & SPC_H) || (g_smp.a & 0x0Fu) > 0x09u) { g_smp.a -= 0x06u; }
                smp_nz(g_smp.a);
                break;
            case 0x9F: g_smp.a = (uint8_t)((g_smp.a >> 4) | (g_smp.a << 4)); smp_nz(g_smp.a); break; /* XCN */

            /* CBNE / DBNZ */
            case 0x2E: { uint8_t v = smp_read(smp_dp(smp_fetch8())); int8_t r = (int8_t)smp_fetch8(); if (g_smp.a != v) { g_smp.pc = (uint16_t)(g_smp.pc + r); c += 2; if (r == -3) smp_try_idle_skip(r, c); } break; }
            case 0xDE: { uint8_t v = smp_read(smp_dp((uint8_t)(smp_fetch8() + g_smp.x))); int8_t r = (int8_t)smp_fetch8(); if (g_smp.a != v) { g_smp.pc = (uint16_t)(g_smp.pc + r); c += 2; } break; }
            case 0x6E: { uint16_t a = smp_dp(smp_fetch8()); int8_t r = (int8_t)smp_fetch8(); uint8_t v = (uint8_t)(smp_read(a) - 1u); smp_write(a, v); if (v != 0u) { g_smp.pc = (uint16_t)(g_smp.pc + r); c += 2; } break; }
            case 0xFE: { int8_t r = (int8_t)smp_fetch8(); if (--g_smp.y != 0u) { g_smp.pc = (uint16_t)(g_smp.pc + r); c += 2; } break; }

            /* Jumps / Calls / Stack */
            case 0x5F: g_smp.pc = smp_fetch16(); break;
            case 0x1F: { uint16_t a = (uint16_t)(smp_fetch16() + g_smp.x); g_smp.pc = (uint16_t)(smp_read(a) | ((uint16_t)smp_read((uint16_t)(a + 1u)) << 8)); break; }
            case 0x3F: { uint16_t t = smp_fetch16(); smp_push((uint8_t)(g_smp.pc >> 8)); smp_push((uint8_t)g_smp.pc); g_smp.pc = t; break; }
            case 0x4F: { uint8_t u = smp_fetch8(); smp_push((uint8_t)(g_smp.pc >> 8)); smp_push((uint8_t)g_smp.pc); g_smp.pc = (uint16_t)(0xFF00u | u); break; }
            case 0x6F: { uint8_t lo = smp_pull(); uint8_t hi = smp_pull(); g_smp.pc = (uint16_t)(lo | ((uint16_t)hi << 8)); break; }
            case 0x7F: { g_smp.psw = smp_pull(); uint8_t lo = smp_pull(); uint8_t hi = smp_pull(); g_smp.pc = (uint16_t)(lo | ((uint16_t)hi << 8)); break; }
            case 0x0F: /* BRK */
                smp_push((uint8_t)(g_smp.pc >> 8)); smp_push((uint8_t)g_smp.pc); smp_push(g_smp.psw);
                g_smp.psw = (uint8_t)((g_smp.psw | SPC_B) & ~SPC_I);
                g_smp.pc = (uint16_t)(smp_read(0xFFDEu) | ((uint16_t)smp_read(0xFFDFu) << 8));
                break;

            case 0x2D: smp_push(g_smp.a); break;
            case 0x4D: smp_push(g_smp.x); break;
            case 0x6D: smp_push(g_smp.y); break;
            case 0x0D: smp_push(g_smp.psw); break;
            case 0xAE: g_smp.a = smp_pull(); break;
            case 0xCE: g_smp.x = smp_pull(); break;
            case 0xEE: g_smp.y = smp_pull(); break;
            case 0x8E: g_smp.psw = smp_pull(); break;

            /* Bit & Flag ops */
            case 0x60: g_smp.psw &= (uint8_t)~SPC_C; break;
            case 0x80: g_smp.psw |= SPC_C; break;
            case 0xED: g_smp.psw ^= SPC_C; break;
            case 0xE0: g_smp.psw &= (uint8_t)~(SPC_V | SPC_H); break;
            case 0x20: g_smp.psw &= (uint8_t)~SPC_P; break;
            case 0x40: g_smp.psw |= SPC_P; break;
            case 0xA0: g_smp.psw |= SPC_I; break;
            case 0xC0: g_smp.psw &= (uint8_t)~SPC_I; break;

            case 0x0E: { uint16_t a = smp_fetch16(); uint8_t v = smp_read(a); smp_nz((uint8_t)(g_smp.a - v)); smp_write(a, (uint8_t)(v | g_smp.a)); break; }
            case 0x4E: { uint16_t a = smp_fetch16(); uint8_t v = smp_read(a); smp_nz((uint8_t)(g_smp.a - v)); smp_write(a, (uint8_t)(v & ~g_smp.a)); break; }

            case 0x0A: { uint16_t w = smp_fetch16(); if (  smp_read(w & 0x1FFFu) & (1u << (w >> 13)))  g_smp.psw |= SPC_C; break; }
            case 0x2A: { uint16_t w = smp_fetch16(); if (!(smp_read(w & 0x1FFFu) & (1u << (w >> 13)))) g_smp.psw |= SPC_C; break; }
            case 0x4A: { uint16_t w = smp_fetch16(); if (!(smp_read(w & 0x1FFFu) & (1u << (w >> 13)))) g_smp.psw &= (uint8_t)~SPC_C; break; }
            case 0x6A: { uint16_t w = smp_fetch16(); if (  smp_read(w & 0x1FFFu) & (1u << (w >> 13)))  g_smp.psw &= (uint8_t)~SPC_C; break; }
            case 0x8A: { uint16_t w = smp_fetch16(); if (  smp_read(w & 0x1FFFu) & (1u << (w >> 13)))  g_smp.psw ^= SPC_C; break; }
            case 0xAA: { uint16_t w = smp_fetch16(); g_smp.psw = (uint8_t)((g_smp.psw & ~SPC_C) | ((smp_read(w & 0x1FFFu) >> (w >> 13)) & 1u)); break; }
            case 0xCA: { uint16_t w = smp_fetch16(); uint16_t a = w & 0x1FFFu; uint8_t m = (uint8_t)(1u << (w >> 13));
                uint8_t v = smp_read(a); smp_write(a, (g_smp.psw & SPC_C) ? (uint8_t)(v | m) : (uint8_t)(v & ~m)); break; }
            case 0xEA: { uint16_t w = smp_fetch16(); uint16_t a = w & 0x1FFFu; smp_write(a, (uint8_t)(smp_read(a) ^ (1u << (w >> 13)))); break; }
        }

        g_smp_timer_acc += c;
        g_cpu.spc_debt  -= (int32_t)c;
    }
    smp_flush_timers();
}

SNES_ITCM void snes_smp_catchup(int32_t master_cycles)
{
    if (master_cycles <= 0) return;
    uint32_t acc = g_cpu.spc_frac + (uint32_t)master_cycles * g_cpu.spc_ratio;
    int32_t spc_add = (int32_t)(acc >> 20);
    g_cpu.spc_frac = acc & 0xFFFFFu;
    g_cpu.spc_debt += spc_add;
    if (g_cpu.spc_debt > 0) {
        smp_run_debt();
    }
}

SNES_ITCM void snes_smp_sync(void)
{
    /* Cycle-exact catch-up from g_cpu.spc_last_cyc to current g_cpu.cycles */
    int32_t delta = g_cpu.cycles - g_cpu.spc_last_cyc;
    if (delta > 0) {
        g_cpu.spc_last_cyc = g_cpu.cycles;
        snes_smp_catchup(delta);
    }
}

SNES_ITCM uint8_t snes_smp_port_read(uint8_t port)
{
    snes_smp_sync();
    return g_smp.smp_to_cpu[port & 3u];
}

SNES_ITCM void snes_smp_port_write(uint8_t port, uint8_t val)
{
    snes_smp_sync();
    g_smp.cpu_to_smp[port & 3u] = val;
}
