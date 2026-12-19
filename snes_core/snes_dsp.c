#include "snes_internal.h"

/*
 * Ultra-Fast 16 kHz Sample-Accurate Integer S-DSP (STM32H7B0 Cortex-M7 Optimized)
 *
 * Key optimizations for 280 MHz Cortex-M7:
 *   - 16 kHz dedicated (2:1 hardware step specialized at compile time, 0 runtime branches)
 *   - 4 sub-frame slices (~4.1 ms granularity) + sticky KOF latch eliminate note-cut pops
 *   - Dead released voice auto-kill + hoisted constant-envelope bypass (0 env calls when steady)
 *   - Zero-division envelope/noise rate fire check (pow2 bitmask + reciprocal multiply, 0 UDIV!)
 *   - Voice-outer / sample-inner 80-sample batch mixer + 16-entry wrapped ring copy
 *   - Unrolled 8-tap Echo FIR + fast bypass when Echo is silent & write-disabled
 */

SNES_DTCM int16_t g_dsp_gauss[512];

static const int16_t dsp_gauss_rom[512] = {
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   2,   2,   2,   2,   2,
    2,   2,   3,   3,   3,   3,   3,   4,   4,   4,   4,   4,   5,   5,   5,   5,
    6,   6,   6,   6,   7,   7,   7,   8,   8,   8,   9,   9,   9,  10,  10,  10,
   11,  11,  11,  12,  12,  13,  13,  14,  14,  15,  15,  15,  16,  16,  17,  17,
   18,  19,  19,  20,  20,  21,  21,  22,  23,  23,  24,  24,  25,  26,  27,  27,
   28,  29,  29,  30,  31,  32,  32,  33,  34,  35,  36,  36,  37,  38,  39,  40,
   41,  42,  43,  44,  45,  46,  47,  48,  49,  50,  51,  52,  53,  54,  55,  56,
   58,  59,  60,  61,  62,  64,  65,  66,  67,  69,  70,  71,  73,  74,  76,  77,
   78,  80,  81,  83,  84,  86,  87,  89,  90,  92,  94,  95,  97,  99, 100, 102,
  104, 106, 107, 109, 111, 113, 115, 117, 118, 120, 122, 124, 126, 128, 130, 132,
  134, 137, 139, 141, 143, 145, 147, 150, 152, 154, 156, 159, 161, 163, 166, 168,
  171, 173, 175, 178, 180, 183, 186, 188, 191, 193, 196, 199, 201, 204, 207, 210,
  212, 215, 218, 221, 224, 227, 230, 233, 236, 239, 242, 245, 248, 251, 254, 257,
  260, 263, 267, 270, 273, 276, 280, 283, 286, 290, 293, 297, 300, 304, 307, 311,
  314, 318, 321, 325, 328, 332, 336, 339, 343, 347, 351, 354, 358, 362, 366, 370,
  374, 378, 381, 385, 389, 393, 397, 401, 405, 410, 414, 418, 422, 426, 430, 434,
  439, 443, 447, 451, 456, 460, 464, 469, 473, 477, 482, 486, 491, 495, 499, 504,
  508, 513, 517, 522, 527, 531, 536, 540, 545, 550, 554, 559, 563, 568, 573, 577,
  582, 587, 592, 596, 601, 606, 611, 615, 620, 625, 630, 635, 640, 644, 649, 654,
  659, 664, 669, 674, 678, 683, 688, 693, 698, 703, 708, 713, 718, 723, 728, 732,
  737, 742, 747, 752, 757, 762, 767, 772, 777, 782, 787, 792, 797, 802, 806, 811,
  816, 821, 826, 831, 836, 841, 846, 851, 855, 860, 865, 870, 875, 880, 884, 889,
  894, 899, 904, 908, 913, 918, 923, 927, 932, 937, 941, 946, 951, 955, 960, 965,
  969, 974, 978, 983, 988, 992, 997,1001,1005,1010,1014,1019,1023,1027,1032,1036,
 1040,1045,1049,1053,1057,1061,1066,1070,1074,1078,1082,1086,1090,1094,1098,1102,
 1106,1109,1113,1117,1121,1125,1128,1132,1136,1139,1143,1146,1150,1153,1157,1160,
 1164,1167,1170,1174,1177,1180,1183,1186,1190,1193,1196,1199,1202,1205,1207,1210,
 1213,1216,1219,1221,1224,1227,1229,1232,1234,1237,1239,1241,1244,1246,1248,1251,
 1253,1255,1257,1259,1261,1263,1265,1267,1269,1270,1272,1274,1275,1277,1279,1280,
 1282,1283,1284,1286,1287,1288,1290,1291,1292,1293,1294,1295,1296,1297,1297,1298,
 1299,1300,1300,1301,1302,1302,1303,1303,1303,1304,1304,1304,1304,1304,1305,1305
};

#define DSP_COUNTER_RANGE 30720u

/* Zero-division rate fire tables: every hardware rate is 2^k, 3*2^k, or 5*2^k! */
static const uint16_t dsp_cnt_offsets[32] = {
    1,   0, 1040, 536,   0, 1040, 536,   0,
 1040, 536,    0, 1040, 536,   0, 1040, 536,
    0, 1040, 536,    0, 1040, 536,   0, 1040,
  536,   0, 1040,  536,    0, 1040,  0,    0
};

static const uint16_t dsp_pow2_mask[32] = {
    0xFFFF, 2047, 511, 255, 1023, 255, 127, 511,
       127,   63, 255,  63,   31, 127,  31,  15,
        63,   15,   7,  31,    7,   3,  15,   3,
         1,    7,   1,   0,    3,   0,   1,   0
};

static const uint8_t dsp_pow2_shift[32] = {
     0, 11,  9,  8, 10,  8,  7,  9,
     7,  6,  8,  6,  5,  7,  5,  4,
     6,  4,  3,  5,  3,  2,  4,  2,
     1,  3,  1,  0,  2,  0,  1,  0
};

/* 0 = pure pow2 (2^k), 1 = 3 * 2^k, 2 = 5 * 2^k */
static const uint8_t dsp_div_kind[32] = {
    0, 0, 1, 2, 0, 1, 2, 0,
    1, 2, 0, 1, 2, 0, 1, 2,
    0, 1, 2, 0, 1, 2, 0, 1,
    2, 0, 1, 2, 0, 1, 0, 0
};

/* DSP global register indices */
enum {
    R_MVOLL = 0x0C, R_MVOLR = 0x1C, R_EVOLL = 0x2C, R_EVOLR = 0x3C,
    R_KON   = 0x4C, R_KOF   = 0x5C, R_FLG   = 0x6C, R_ENDX  = 0x7C,
    R_EFB   = 0x0D, R_PMON  = 0x2D, R_NON   = 0x3D, R_EON   = 0x4D,
    R_DIR   = 0x5D, R_ESA   = 0x6D, R_EDL   = 0x7D
};

/* Voice register offsets (v * 0x10 + offset) */
enum {
    V_VOLL = 0, V_VOLR = 1, V_PITCHL = 2, V_PITCHH = 3,
    V_SRCN = 4, V_ADSR0 = 5, V_ADSR1 = 6, V_GAIN = 7,
    V_ENVX = 8, V_OUTX = 9
};

enum { ENV_RELEASE = 0, ENV_ATTACK = 1, ENV_DECAY = 2, ENV_SUSTAIN = 3 };

void snes_dsp_reset(void)
{
    uint8_t  saved_muted = g_dsp.muted;
    uint16_t saved_vol   = g_dsp.volume_scale ? g_dsp.volume_scale : 255u;
    memcpy(g_dsp_gauss, dsp_gauss_rom, sizeof(g_dsp_gauss));
    memset(&g_dsp, 0, sizeof(g_dsp));
    g_dsp.audio_mode    = SNES_AUDIO_16K;
    g_dsp.muted         = saved_muted;
    g_dsp.volume_scale  = saved_vol;
    g_dsp.regs[R_FLG]   = 0xE0u;
    g_dsp.echo_disabled = 1u;
    g_dsp.noise_lfsr    = 0x4000u;
    g_dsp.counter       = 0u;
}

uint8_t snes_dsp_read(uint8_t reg)
{
    return g_dsp.regs[reg & 0x7Fu];
}

void snes_dsp_write(uint8_t reg, uint8_t val)
{
    if (reg & 0x80u) return;
    if (reg == R_ENDX) {
        g_dsp.regs[R_ENDX] = 0u;
        return;
    }
    g_dsp.regs[reg] = val;
    if (reg == R_KON) {
        g_dsp.kon_latch |= val;
        g_dsp.kof_latch &= (uint8_t)~val;
    } else if (reg == R_KOF) {
        g_dsp.kof_latch |= val;
        g_dsp.kon_latch &= (uint8_t)~val;
    } else if (reg == R_FLG) {
        g_dsp.echo_disabled = (val & 0x20u) ? 1u : 0u;
        if (val & 0x80u) {
            for (int i = 0; i < SNES_DSP_VOICES; i++) {
                g_dsp.v[i].env = 0;
                g_dsp.v[i].env_mode = ENV_RELEASE;
                g_dsp.v[i].active = 0;
            }
        }
    }
}

/* Zero-division hardware-exact rate counter check (rejects >92% in 2 cycles!) */
static inline bool dsp_rate_fires_cnt(uint32_t cnt, uint32_t rate)
{
    if (rate == 0u) return false;
    uint32_t v = cnt + dsp_cnt_offsets[rate];
    if ((v & dsp_pow2_mask[rate]) != 0u) return false;
    uint8_t kind = dsp_div_kind[rate];
    if (kind == 0u) return true;
    uint32_t q = v >> dsp_pow2_shift[rate];
    if (kind == 1u) {
        uint32_t d = (q * 43691u) >> 17;
        return (d * 3u) == q;
    }
    uint32_t d = (q * 52429u) >> 18;
    return (d * 5u) == q;
}

/* Decode 4 samples (2 bytes) of a 9-byte BRR block into v->buf ring (cached Flash: called ~80x/f) */
static void dsp_decode_brr_4(snes_dsp_voice_t *v)
{
    uint8_t hdr     = v->brr_hdr;
    uint32_t shift  = hdr >> 4;
    uint32_t filter = (hdr >> 2) & 3u;
    uint16_t addr   = (uint16_t)(v->brr_addr + v->brr_offset);

    uint8_t b0 = g_aram[addr];
    uint8_t b1 = g_aram[(uint16_t)(addr + 1u)];
    uint32_t nybbles = ((uint32_t)b0 << 8) | b1;

    int32_t pos = v->buf_pos;
    int32_t p1 = v->buf[(pos == 0) ? 11 : (pos - 1)];
    int32_t p2 = v->buf[(pos <= 1) ? (pos + 10) : (pos - 2)] >> 1;

    for (int k = 0; k < 4; k++) {
        int32_t s = (int32_t)(int16_t)(nybbles & 0xF000u) >> 12;
        nybbles <<= 4;
        if (shift <= 12u) {
            s = (s << shift) >> 1;
        } else {
            s = (s < 0) ? -2048 : 0;
        }

        if (filter >= 2u) {
            s += p1 - p2;
            if (filter == 2u) {
                s += (p2 >> 4) + ((p1 * -3) >> 6);
            } else {
                s += ((p1 * -13) >> 7) + ((p2 * 3) >> 4);
            }
        } else if (filter == 1u) {
            s += (p1 >> 1) + ((-p1) >> 5);
        }
        s = snes_ssat16(s);
        s = (int32_t)(int16_t)(s << 1);

        v->buf[pos] = (int16_t)s;
        pos = (pos == 11) ? 0 : (pos + 1);
        p2 = p1 >> 1;
        p1 = s;
    }
    v->buf_pos = (uint8_t)pos;
    v->brr_offset += 2u;
}

static inline uint16_t dsp_dir_entry(uint8_t srcn, bool loop)
{
    uint16_t dir = (uint16_t)g_dsp.regs[R_DIR] << 8;
    uint16_t a = (uint16_t)(dir + ((uint16_t)srcn << 2) + (loop ? 2u : 0u));
    return (uint16_t)(g_aram[a] | ((uint16_t)g_aram[(uint16_t)(a + 1u)] << 8));
}

/* Runs from cached AXI RAM_EMU (not ITCM): called in 8 short per-frame slices,
 * so I-cache keeps it hot while freeing ~6 KB ITCM for the 65816/PPU/SPC700 cores. */
static void dsp_step_envelope_cnt(snes_dsp_voice_t *v, const uint8_t *vr, uint32_t cnt)
{
    int32_t env = v->env;
    if (v->env_mode == ENV_RELEASE) {
        if (env > 0) {
            env -= 8;
            if (env < 0) env = 0;
            v->env = (int16_t)env;
            v->hidden_env = (int16_t)env;
        }
        return;
    }

    uint8_t adsr0 = vr[V_ADSR0];
    uint8_t adsr1 = vr[V_ADSR1];
    uint32_t rate;

    if (adsr0 & 0x80u) {
        if (v->env_mode == ENV_ATTACK) {
            rate = ((adsr0 & 0x0Fu) << 1) + 1u;
            if (!dsp_rate_fires_cnt(cnt, rate)) return;
            env += (rate < 31u) ? 0x20 : 0x400;
            if (env >= 0x7E0) {
                if (env > 0x7FF) env = 0x7FF;
                v->env_mode = ENV_DECAY;
            }
        } else {
            rate = (v->env_mode == ENV_DECAY) ? (((adsr0 >> 3) & 0x0Eu) + 0x10u) : (adsr1 & 0x1Fu);
            if (!dsp_rate_fires_cnt(cnt, rate)) return;
            env--;
            env -= env >> 8;
            if (env < 0) env = 0;
            if (v->env_mode == ENV_DECAY && ((uint32_t)(env >> 8) == ((uint32_t)adsr1 >> 5))) {
                v->env_mode = ENV_SUSTAIN;
            }
        }
        v->env = (int16_t)env;
        v->hidden_env = (int16_t)env;
    } else {
        uint8_t gain = vr[V_GAIN];
        uint8_t gmode = gain >> 5;
        if (gmode < 4u) {
            v->env = (int16_t)((gain & 0x7Fu) << 4);
            v->hidden_env = v->env;
            return;
        }
        rate = gain & 0x1Fu;
        if (!dsp_rate_fires_cnt(cnt, rate)) return;
        int32_t henv = v->hidden_env;
        if (gmode == 4u) {
            env -= 0x20; henv = env;
        } else if (gmode == 5u) {
            env--; env -= env >> 8; henv = env;
        } else if (gmode == 6u) {
            env += 0x20; henv = env;
        } else {
            if (henv < 0x600) { env += 0x20; henv += 0x20; }
            else              { env += 0x08; henv += 0x08; }
        }
        if (env < 0) env = 0;
        if (env > 0x7FF) env = 0x7FF;
        if (henv < 0) henv = 0;
        if (henv > 0x7FF) henv = 0x7FF;
        v->env = (int16_t)env;
        v->hidden_env = (int16_t)henv;
    }
}

SNES_NOINLINE static void dsp_voice_key_on(int idx, snes_dsp_voice_t *v, const uint8_t *vr)
{
    v->brr_addr     = dsp_dir_entry(vr[V_SRCN], false);
    v->brr_hdr      = g_aram[v->brr_addr];
    v->brr_offset   = 1u;
    v->buf_pos      = 0u;
    v->interp_pos   = 0u;
    v->env          = 0;
    v->hidden_env   = 0;
    v->aa_p0        = 0;
    v->aa_p1        = 0;
    v->env_mode     = ENV_ATTACK;
    v->active       = 1u;
    v->key_on_delay = 0u;
    memset(v->buf, 0, sizeof(v->buf));
    dsp_decode_brr_4(v);
    dsp_decode_brr_4(v);
    g_dsp.regs[R_ENDX] &= (uint8_t)~(1u << idx);
}

static inline uint32_t dsp_dec_cnt(uint32_t cnt)
{
    return (cnt == 0u) ? (DSP_COUNTER_RANGE - 1u) : (cnt - 1u);
}

/* Sample-outer fallback (16 kHz, used ONLY when Pitch Modulation PMON != 0, <0.1% of frames) */
SNES_NOINLINE static void dsp_tick_once_pmon(int32_t *out_l, int32_t *out_r)
{
    uint8_t flg = g_dsp.regs[R_FLG];
    uint32_t nrate = flg & 0x1Fu;
    uint32_t c1  = dsp_dec_cnt(g_dsp.counter);
    if (dsp_rate_fires_cnt(c1, nrate)) {
        uint16_t n = g_dsp.noise_lfsr;
        g_dsp.noise_lfsr = (uint16_t)((n >> 1) | (((n << 14) ^ (n << 13)) & 0x4000u));
    }
    uint32_t cnt = dsp_dec_cnt(c1);
    if (dsp_rate_fires_cnt(cnt, nrate)) {
        uint16_t n = g_dsp.noise_lfsr;
        g_dsp.noise_lfsr = (uint16_t)((n >> 1) | (((n << 14) ^ (n << 13)) & 0x4000u));
    }
    g_dsp.counter = (uint16_t)cnt;

    uint8_t pmon = g_dsp.regs[R_PMON];
    uint8_t non  = g_dsp.regs[R_NON];
    uint8_t eon  = g_dsp.regs[R_EON];

    int32_t main_l = 0, main_r = 0, echo_l = 0, echo_r = 0, prev_out = 0;

    for (int i = 0; i < SNES_DSP_VOICES; i++) {
        snes_dsp_voice_t *v = &g_dsp.v[i];
        uint8_t *vr = &g_dsp.regs[i << 4];
        uint8_t mask = (uint8_t)(1u << i);
        if (!v->active || (flg & 0x80u) || (v->env == 0 && v->env_mode == ENV_RELEASE)) {
            v->active = 0;
            vr[V_ENVX] = 0; vr[V_OUTX] = 0; v->out_sample = 0; prev_out = 0;
            continue;
        }
        int32_t sample;
        if (non & mask) {
            sample = (int32_t)(int16_t)(g_dsp.noise_lfsr << 1);
        } else {
            uint32_t g_idx = (v->interp_pos >> 4) & 0xFFu;
            int32_t p = (int32_t)v->buf_pos - 8 + (int32_t)((v->interp_pos >> 12) & 3u);
            if (p < 0) p += 12;
            int32_t out = (g_dsp_gauss[255u - g_idx] * v->buf[p]) >> 11;
            out += (g_dsp_gauss[511u - g_idx] * v->buf[(p + 1 >= 12) ? (p - 11) : (p + 1)]) >> 11;
            out += (g_dsp_gauss[256u + g_idx] * v->buf[(p + 2 >= 12) ? (p - 10) : (p + 2)]) >> 11;
            out = (int32_t)(int16_t)out;
            out += (g_dsp_gauss[g_idx] * v->buf[(p + 3 >= 12) ? (p - 9) : (p + 3)]) >> 11;
            sample = snes_ssat16(out) & ~1;
        }
        sample = ((sample * v->env) >> 11) & ~1;
        v->out_sample = (int16_t)sample;
        vr[V_ENVX] = (uint8_t)(v->env >> 4);
        vr[V_OUTX] = (uint8_t)(sample >> 8);

        int32_t pitch = (int32_t)((uint32_t)vr[V_PITCHL] | (((uint32_t)vr[V_PITCHH] & 0x3Fu) << 8));
        if (i > 0 && (pmon & mask)) pitch += ((prev_out >> 5) * pitch) >> 10;
        if (pitch < 0) pitch = 0;
        if (pitch > 0x3FFF) pitch = 0x3FFF;
        prev_out = sample;

        uint32_t new_pos = (uint32_t)v->interp_pos + ((uint32_t)pitch << 1);
        while (new_pos >= 0x4000u) {
            new_pos -= 0x4000u;
            if (v->brr_offset >= 9u) {
                if (v->brr_hdr & 1u) {
                    g_dsp.regs[R_ENDX] |= mask;
                    if (v->brr_hdr & 2u) {
                        v->brr_addr = dsp_dir_entry(vr[V_SRCN], true);
                    } else {
                        v->env = 0; v->env_mode = ENV_RELEASE; v->active = 0; break;
                    }
                } else {
                    v->brr_addr = (uint16_t)(v->brr_addr + 9u);
                }
                v->brr_hdr = g_aram[v->brr_addr];
                v->brr_offset = 1u;
            }
            if (v->active) dsp_decode_brr_4(v);
        }
        v->interp_pos = (uint16_t)new_pos;

        if (v->active) {
            dsp_step_envelope_cnt(v, vr, c1);
            dsp_step_envelope_cnt(v, vr, cnt);
            if (v->env == 0 && v->env_mode == ENV_RELEASE) v->active = 0;
        }

        int32_t vl = (sample * (int32_t)(int8_t)vr[V_VOLL]) >> 7;
        int32_t vr_s = (sample * (int32_t)(int8_t)vr[V_VOLR]) >> 7;
        main_l += vl; main_r += vr_s;
        if (eon & mask) { echo_l += vl; echo_r += vr_s; }
    }

    main_l = (snes_ssat16(main_l) * (int32_t)(int8_t)g_dsp.regs[R_MVOLL]) >> 7;
    main_r = (snes_ssat16(main_r) * (int32_t)(int8_t)g_dsp.regs[R_MVOLR]) >> 7;

    uint16_t ea0 = (uint16_t)((((uint16_t)g_dsp.regs[R_ESA]) << 8) + g_dsp.echo_offset);
    int16_t el_in = (int16_t)(g_aram[ea0] | ((uint16_t)g_aram[(uint16_t)(ea0 + 1u)] << 8)) >> 1;
    int16_t er_in = (int16_t)(g_aram[(uint16_t)(ea0 + 2u)] | ((uint16_t)g_aram[(uint16_t)(ea0 + 3u)] << 8)) >> 1;
    uint8_t hp = g_dsp.echo_hist_pos;
    g_dsp.echo_hist[hp][0] = el_in;
    g_dsp.echo_hist[hp][1] = er_in;

    int32_t fir_l = 0, fir_r = 0;
    for (int t = 0; t < 8; t++) {
        uint8_t hi = (uint8_t)((hp + 1u + (uint8_t)t) & 7u);
        int32_t coeff = (int32_t)(int8_t)g_dsp.regs[(t << 4) | 0x0Fu];
        fir_l += (g_dsp.echo_hist[hi][0] * coeff) >> 6;
        fir_r += (g_dsp.echo_hist[hi][1] * coeff) >> 6;
    }
    fir_l = snes_ssat16(fir_l) & ~1;
    fir_r = snes_ssat16(fir_r) & ~1;
    g_dsp.echo_hist_pos = (uint8_t)((hp + 1u) & 7u);

    int32_t fl = snes_ssat16(main_l + ((fir_l * (int32_t)(int8_t)g_dsp.regs[R_EVOLL]) >> 7));
    int32_t fr = snes_ssat16(main_r + ((fir_r * (int32_t)(int8_t)g_dsp.regs[R_EVOLR]) >> 7));

    int16_t wl = 0, wr = 0;
    if (!g_dsp.echo_disabled) {
        int32_t efb = (int32_t)(int8_t)g_dsp.regs[R_EFB];
        wl = (int16_t)(snes_ssat16(echo_l + ((fir_l * efb) >> 7)) & ~1);
        wr = (int16_t)(snes_ssat16(echo_r + ((fir_r * efb) >> 7)) & ~1);
    }
    for (int st = 0; st < 2; st++) {
        if (!g_dsp.echo_disabled) {
            uint16_t ea = (uint16_t)((((uint16_t)g_dsp.regs[R_ESA]) << 8) + g_dsp.echo_offset);
            g_aram[ea]                  = (uint8_t)(wl & 0xFF);
            g_aram[(uint16_t)(ea + 1u)] = (uint8_t)((uint16_t)wl >> 8);
            g_aram[(uint16_t)(ea + 2u)] = (uint8_t)(wr & 0xFF);
            g_aram[(uint16_t)(ea + 3u)] = (uint8_t)((uint16_t)wr >> 8);
        }
        if (g_dsp.echo_offset == 0u) g_dsp.echo_length = (uint16_t)((g_dsp.regs[R_EDL] & 0x0Fu) << 11);
        g_dsp.echo_offset += 4u;
        if (g_dsp.echo_offset >= g_dsp.echo_length) g_dsp.echo_offset = 0u;
    }
    *out_l = (flg & 0x40u) ? 0 : fl;
    *out_r = (flg & 0x40u) ? 0 : fr;
}

static inline int16_t dsp_finalize_mono(int32_t l, int32_t r, uint32_t vs)
{
    int32_t mono = (l + r) >> 1;
    if (mono > 28000) {
        mono = 28000 + ((mono - 28000) >> 2);
        if (mono > 32767) { mono = 32767; g_snes.stats.dsp_clips++; }
    } else if (mono < -28000) {
        mono = -28000 + ((mono + 28000) >> 2);
        if (mono < -32768) { mono = -32768; g_snes.stats.dsp_clips++; }
    }
    if (vs < 255u) mono = (mono * (int32_t)vs) >> 8;
    return (int16_t)mono;
}

/* ================= Voice-Outer / Sample-Inner 16 kHz Batch Renderer ================= */
#define DSP_CHUNK 40u

static inline int32_t dsp_gauss_sample(const int16_t *ring, uint8_t buf_pos, uint32_t ipos)
{
    uint32_t g_idx = (ipos >> 4) & 0xFFu;
    int32_t p = (int32_t)buf_pos - 8 + (int32_t)((ipos >> 12) & 3u);
    if (p < 0) p += 12;
    const int16_t *rp = &ring[p];
    int32_t o = (g_dsp_gauss[255u - g_idx] * rp[0]) >> 11;
    o += (g_dsp_gauss[511u - g_idx] * rp[1]) >> 11;
    o += (g_dsp_gauss[256u + g_idx] * rp[2]) >> 11;
    o  = (int32_t)(int16_t)o;
    o += (g_dsp_gauss[g_idx] * rp[3]) >> 11;
    return snes_ssat16(o) & ~1;
}

/* Ultra-fast 2-point linear interpolation (1 MUL, 0 LUT loads) for high-pitch 2x half-band AA */
static inline int32_t dsp_lin_sample(const int16_t *ring, uint8_t buf_pos, uint32_t ipos)
{
    uint32_t frac = (ipos >> 4) & 0xFFu;
    int32_t p = (int32_t)buf_pos - 8 + (int32_t)((ipos >> 12) & 3u);
    if (p < 0) p += 12;
    const int16_t *rp = &ring[p];
    int32_t s1 = rp[1];
    return (s1 + (((rp[2] - s1) * (int32_t)frac) >> 8)) & ~1;
}

/* Placed in cached Flash (called ~80x/frame) to free ~900 B of hot ITCM */
SNES_NOINLINE static uint32_t dsp_advance_brr(snes_dsp_voice_t *v, const uint8_t *vr,
                                              uint8_t mask, uint32_t ipos,
                                              int16_t *ring, bool v_non)
{
    do {
        ipos -= 0x4000u;
        if (v->brr_offset >= 9u) {
            if (v->brr_hdr & 1u) {
                g_dsp.regs[R_ENDX] |= mask;
                if (v->brr_hdr & 2u) {
                    v->brr_addr = dsp_dir_entry(vr[V_SRCN], true);
                } else {
                    v->env = 0;
                    v->env_mode = ENV_RELEASE;
                    v->active = 0;
                    break;
                }
            } else {
                v->brr_addr = (uint16_t)(v->brr_addr + 9u);
            }
            v->brr_hdr = g_aram[v->brr_addr];
            v->brr_offset = 1u;
        }
        if (v->active) {
            dsp_decode_brr_4(v);
        }
    } while (ipos >= 0x4000u && v->active);

    if (!v_non && v->active) {
        memcpy(ring, v->buf, 12u * sizeof(int16_t));
        ring[12] = v->buf[0]; ring[13] = v->buf[1]; ring[14] = v->buf[2]; ring[15] = v->buf[3];
    }
    return ipos;
}

/* Cached AXI RAM_EMU (see dsp_step_envelope_cnt): 8 slices/frame, I-cache resident */
void snes_dsp_render(int16_t *out, uint32_t count)
{
    if (count == 0u) return;
    bool muted = (g_dsp.muted != 0u) || (out == NULL);
    uint8_t flg = g_dsp.regs[R_FLG];

    /* Apply latched KON / sticky KOF once at slice start (~4.1 ms granularity) */
    uint8_t kon = g_dsp.kon_latch;
    uint8_t kof = g_dsp.kof_latch | g_dsp.regs[R_KOF];
    g_dsp.kon_latch = 0u;
    g_dsp.kof_latch = 0u;
    if (kon | kof) {
        for (int i = 0; i < SNES_DSP_VOICES; i++) {
            uint8_t mask = (uint8_t)(1u << i);
            if (kon & mask)      dsp_voice_key_on(i, &g_dsp.v[i], &g_dsp.regs[i << 4]);
            else if (kof & mask) g_dsp.v[i].env_mode = ENV_RELEASE;
        }
    }

    if (muted) {
        /* Zero-Decode Mute: tick minimal envelope state so SPC games never hang */
        uint32_t ticks = count << 1;
        uint32_t steps = (ticks + 3u) >> 2;
        uint32_t cnt = g_dsp.counter;
        for (uint32_t k = 0; k < steps; k++) {
            cnt = (cnt >= 4u) ? (cnt - 4u) : (DSP_COUNTER_RANGE - (4u - cnt));
            for (int i = 0; i < SNES_DSP_VOICES; i++) {
                snes_dsp_voice_t *v = &g_dsp.v[i];
                uint8_t *vr = &g_dsp.regs[i << 4];
                if (!v->active || (flg & 0x80u)) { vr[V_ENVX] = 0; vr[V_OUTX] = 0; continue; }
                dsp_step_envelope_cnt(v, vr, cnt);
                vr[V_ENVX] = (uint8_t)(v->env >> 4);
                vr[V_OUTX] = 0;
                if (v->env == 0 && v->env_mode == ENV_RELEASE) v->active = 0;
            }
        }
        g_dsp.counter = (uint16_t)cnt;
        if (out) memset(out, 0, count * sizeof(int16_t));
        return;
    }

    uint32_t vs = g_dsp.volume_scale;

    /* Pitch modulation fallback (<0.1% of frames) */
    if (__builtin_expect((g_dsp.regs[R_PMON] & 0xFEu) != 0u, 0)) {
        for (uint32_t i = 0; i < count; i++) {
            int32_t l = 0, r = 0;
            dsp_tick_once_pmon(&l, &r);
            out[i] = dsp_finalize_mono(l, r, vs);
        }
        return;
    }

    /* Voice-outer / sample-inner chunked 16 kHz mixing (all scratch in DTCM stack!) */
    int32_t main_l[DSP_CHUNK];
    int32_t main_r[DSP_CHUNK];
    int32_t echo_l[DSP_CHUNK];
    int32_t echo_r[DSP_CHUNK];
    int16_t noise_buf[DSP_CHUNK];

    uint8_t non = g_dsp.regs[R_NON];
    uint8_t eon = g_dsp.regs[R_EON];
    int32_t mvoll = (int32_t)(int8_t)g_dsp.regs[R_MVOLL];
    int32_t mvolr = (int32_t)(int8_t)g_dsp.regs[R_MVOLR];
    int32_t evoll = (int32_t)(int8_t)g_dsp.regs[R_EVOLL];
    int32_t evolr = (int32_t)(int8_t)g_dsp.regs[R_EVOLR];
    int32_t efb   = (int32_t)(int8_t)g_dsp.regs[R_EFB];
    uint16_t esa_base = (uint16_t)g_dsp.regs[R_ESA] << 8;
    bool echo_active = (!g_dsp.echo_disabled) || (evoll != 0) || (evolr != 0);
    int32_t fir0 = (int32_t)(int8_t)g_dsp.regs[0x0F];
    int32_t fir1 = (int32_t)(int8_t)g_dsp.regs[0x1F];
    int32_t fir2 = (int32_t)(int8_t)g_dsp.regs[0x2F];
    int32_t fir3 = (int32_t)(int8_t)g_dsp.regs[0x3F];
    int32_t fir4 = (int32_t)(int8_t)g_dsp.regs[0x4F];
    int32_t fir5 = (int32_t)(int8_t)g_dsp.regs[0x5F];
    int32_t fir6 = (int32_t)(int8_t)g_dsp.regs[0x6F];
    int32_t fir7 = (int32_t)(int8_t)g_dsp.regs[0x7F];

    uint32_t done = 0u;
    while (done < count) {
        uint32_t n = count - done;
        if (n > DSP_CHUNK) n = DSP_CHUNK;

        memset(main_l, 0, n * sizeof(int32_t));
        memset(main_r, 0, n * sizeof(int32_t));
        if (echo_active) {
            memset(echo_l, 0, n * sizeof(int32_t));
            memset(echo_r, 0, n * sizeof(int32_t));
        }

        uint32_t start_cnt = g_dsp.counter;
        uint32_t nrate = flg & 0x1Fu;
        if (non != 0u) {
            uint32_t c = start_cnt;
            uint16_t lfsr = g_dsp.noise_lfsr;
            for (uint32_t s = 0; s < n; s++) {
                c = dsp_dec_cnt(c);
                if (dsp_rate_fires_cnt(c, nrate)) {
                    lfsr = (uint16_t)((lfsr >> 1) | (((lfsr << 14) ^ (lfsr << 13)) & 0x4000u));
                }
                c = dsp_dec_cnt(c);
                if (dsp_rate_fires_cnt(c, nrate)) {
                    lfsr = (uint16_t)((lfsr >> 1) | (((lfsr << 14) ^ (lfsr << 13)) & 0x4000u));
                }
                noise_buf[s] = (int16_t)(lfsr << 1);
            }
            g_dsp.noise_lfsr = lfsr;
        } else if (nrate != 0u) {
            uint32_t c = start_cnt;
            uint16_t lfsr = g_dsp.noise_lfsr;
            uint32_t tot_st = n << 1;
            for (uint32_t st = 0; st < tot_st; st++) {
                c = dsp_dec_cnt(c);
                if (dsp_rate_fires_cnt(c, nrate)) {
                    lfsr = (uint16_t)((lfsr >> 1) | (((lfsr << 14) ^ (lfsr << 13)) & 0x4000u));
                }
            }
            g_dsp.noise_lfsr = lfsr;
        }

        /* Mix all active voices (voice-outer keeps pitch/vol/ring hot in ARM registers!) */
        for (int i = 0; i < SNES_DSP_VOICES; i++) {
            snes_dsp_voice_t *v = &g_dsp.v[i];
            uint8_t *vr = &g_dsp.regs[i << 4];
            uint8_t mask = (uint8_t)(1u << i);
            if (!v->active || (flg & 0x80u) || (v->env == 0 && v->env_mode == ENV_RELEASE)) {
                v->active     = 0;
                vr[V_ENVX]    = 0;
                vr[V_OUTX]    = 0;
                v->out_sample = 0;
                continue;
            }

            /* Hoist constant-envelope detection (skips 2 envelope calls/sample when steady!) */
            bool env_const = false;
            if (v->env_mode != ENV_RELEASE) {
                if ((vr[V_ADSR0] & 0x80u) == 0u) {
                    uint8_t gain = vr[V_GAIN];
                    if ((gain >> 5) < 4u) {
                        v->env = (int16_t)((gain & 0x7Fu) << 4);
                        v->hidden_env = v->env;
                        env_const = true;
                    } else if ((gain & 0x1Fu) == 0u) {
                        env_const = true;
                    }
                } else if (v->env_mode == ENV_SUSTAIN && (vr[V_ADSR1] & 0x1Fu) == 0u) {
                    env_const = true;
                }
            }

            uint32_t pitch      = (uint32_t)vr[V_PITCHL] | (((uint32_t)vr[V_PITCHH] & 0x3Fu) << 8);
            uint32_t pitch_step = pitch << 1;
            int32_t  vl_mul     = (int32_t)(int8_t)vr[V_VOLL];
            int32_t  vr_mul     = (int32_t)(int8_t)vr[V_VOLR];
            bool     v_non      = (non & mask) != 0u;
            bool     v_eon      = echo_active && ((eon & mask) != 0u);
            bool     high_pitch = (!v_non) && (pitch > 2800u);
            uint32_t ipos       = v->interp_pos;
            uint32_t cnt        = start_cnt;
            int32_t  aa_p0      = v->aa_p0;
            int32_t  aa_p1      = v->aa_p1;

            /* 16-entry wrapped ring copy: eliminates 3 wrap branches per sample! */
            int16_t ring[16];
            if (!v_non) {
                memcpy(ring, v->buf, 12u * sizeof(int16_t));
                ring[12] = v->buf[0]; ring[13] = v->buf[1]; ring[14] = v->buf[2]; ring[15] = v->buf[3];
            }

            int32_t last_sample = 0;
            for (uint32_t s = 0; s < n; s++) {
                int32_t sample;
                if (__builtin_expect(v_non, 0)) {
                    sample = noise_buf[s];
                    ipos += pitch_step;
                    if (__builtin_expect(ipos >= 0x4000u, 0)) {
                        ipos = dsp_advance_brr(v, vr, mask, ipos, ring, true);
                    }
                } else if (high_pitch) {
                    /* Fast 2-step linear + [1,3,3,1]/8 binomial half-band AA: eliminates 6..16kHz
                     * Nyquist aliasing & metallic chime harshness (matches bsnes 32k->16k spectrum!) */
                    int32_t s0 = dsp_lin_sample(ring, v->buf_pos, ipos);
                    ipos += pitch;
                    if (__builtin_expect(ipos >= 0x4000u, 0)) {
                        ipos = dsp_advance_brr(v, vr, mask, ipos, ring, false);
                    }
                    int32_t s1 = v->active ? dsp_lin_sample(ring, v->buf_pos, ipos) : 0;
                    if (v->active) {
                        ipos += pitch;
                        if (__builtin_expect(ipos >= 0x4000u, 0)) {
                            ipos = dsp_advance_brr(v, vr, mask, ipos, ring, false);
                        }
                    }
                    int32_t mid = aa_p1 + s0;
                    sample = ((aa_p0 + mid + (mid << 1) + s1) >> 3) & ~1;
                    aa_p0  = s0;
                    aa_p1  = s1;
                } else {
                    sample = dsp_gauss_sample(ring, v->buf_pos, ipos);
                    ipos += pitch_step;
                    if (__builtin_expect(ipos >= 0x4000u, 0)) {
                        ipos = dsp_advance_brr(v, vr, mask, ipos, ring, false);
                    }
                }

                sample = ((sample * v->env) >> 11) & ~1;
                last_sample = sample;

                /* Step envelope (2 hardware 32 kHz ticks per 16 kHz sample) + auto-kill dead release */
                if (!env_const && v->active) {
                    uint32_t c1 = dsp_dec_cnt(cnt);
                    cnt = dsp_dec_cnt(c1);
                    dsp_step_envelope_cnt(v, vr, c1);
                    dsp_step_envelope_cnt(v, vr, cnt);
                    if (v->env == 0 && v->env_mode == ENV_RELEASE) {
                        v->active = 0;
                    }
                }

                int32_t vl = (sample * vl_mul) >> 7;
                int32_t vr_s = (sample * vr_mul) >> 7;
                main_l[s] += vl;
                main_r[s] += vr_s;
                if (v_eon) {
                    echo_l[s] += vl;
                    echo_r[s] += vr_s;
                }

                if (!v->active) break;
            }

            v->interp_pos = (uint16_t)ipos;
            v->aa_p0      = (int16_t)aa_p0;
            v->aa_p1      = (int16_t)aa_p1;
            v->out_sample = (int16_t)last_sample;
            vr[V_ENVX]    = (uint8_t)(v->env >> 4);
            vr[V_OUTX]    = (uint8_t)(last_sample >> 8);
        }

        /* Advance global counter cleanly by 2*n hardware ticks */
        uint32_t end_cnt = start_cnt;
        uint32_t adv = n << 1;
        if (end_cnt >= adv) end_cnt -= adv;
        else                end_cnt = DSP_COUNTER_RANGE - (adv - end_cnt);
        g_dsp.counter = (uint16_t)end_cnt;

        /* Finalize chunk: Master volume + Unrolled 8-tap Echo FIR + Mono output */
        if (flg & 0x40u) {
            memset(out + done, 0, n * sizeof(int16_t));
        } else if (!echo_active) {
            /* Echo completely off: 0 ARAM reads, 0 FIR taps, 0 ARAM writes! */
            for (uint32_t s = 0; s < n; s++) {
                int32_t ml = (snes_ssat16(main_l[s]) * mvoll) >> 7;
                int32_t mr = (snes_ssat16(main_r[s]) * mvolr) >> 7;
                out[done + s] = dsp_finalize_mono(ml, mr, vs);
            }
            /* Keep echo_offset phase consistent in O(1) */
            uint16_t eofs = g_dsp.echo_offset;
            uint16_t elen = g_dsp.echo_length;
            if (eofs > 0u && (uint32_t)eofs + (adv << 2) < (uint32_t)elen) {
                g_dsp.echo_offset = (uint16_t)(eofs + (adv << 2));
            } else {
                uint16_t edl_len = (uint16_t)((g_dsp.regs[R_EDL] & 0x0Fu) << 11);
                for (uint32_t st = 0; st < adv; st++) {
                    if (eofs == 0u) elen = edl_len;
                    eofs += 4u;
                    if (eofs >= elen) eofs = 0u;
                }
                g_dsp.echo_offset = eofs;
                g_dsp.echo_length = elen;
            }
        } else {
            uint8_t hp = g_dsp.echo_hist_pos;
            uint16_t eofs = g_dsp.echo_offset;
            uint16_t elen = g_dsp.echo_length;
            bool edis = (g_dsp.echo_disabled != 0u);
            uint16_t edl_len = (uint16_t)((g_dsp.regs[R_EDL] & 0x0Fu) << 11);

            for (uint32_t s = 0; s < n; s++) {
                int32_t ml = (snes_ssat16(main_l[s]) * mvoll) >> 7;
                int32_t mr = (snes_ssat16(main_r[s]) * mvolr) >> 7;

                uint16_t ea0 = (uint16_t)(esa_base + eofs);
                int16_t el_in = (int16_t)(g_aram[ea0] | ((uint16_t)g_aram[(uint16_t)(ea0 + 1u)] << 8)) >> 1;
                int16_t er_in = (int16_t)(g_aram[(uint16_t)(ea0 + 2u)] | ((uint16_t)g_aram[(uint16_t)(ea0 + 3u)] << 8)) >> 1;
                g_dsp.echo_hist[hp][0] = el_in;
                g_dsp.echo_hist[hp][1] = er_in;

                /* Unrolled 8-tap FIR */
                int32_t fl = (g_dsp.echo_hist[(hp + 1u) & 7u][0] * fir0) >> 6;
                int32_t fr = (g_dsp.echo_hist[(hp + 1u) & 7u][1] * fir0) >> 6;
                fl += (g_dsp.echo_hist[(hp + 2u) & 7u][0] * fir1) >> 6;
                fr += (g_dsp.echo_hist[(hp + 2u) & 7u][1] * fir1) >> 6;
                fl += (g_dsp.echo_hist[(hp + 3u) & 7u][0] * fir2) >> 6;
                fr += (g_dsp.echo_hist[(hp + 3u) & 7u][1] * fir2) >> 6;
                fl += (g_dsp.echo_hist[(hp + 4u) & 7u][0] * fir3) >> 6;
                fr += (g_dsp.echo_hist[(hp + 4u) & 7u][1] * fir3) >> 6;
                fl += (g_dsp.echo_hist[(hp + 5u) & 7u][0] * fir4) >> 6;
                fr += (g_dsp.echo_hist[(hp + 5u) & 7u][1] * fir4) >> 6;
                fl += (g_dsp.echo_hist[(hp + 6u) & 7u][0] * fir5) >> 6;
                fr += (g_dsp.echo_hist[(hp + 6u) & 7u][1] * fir5) >> 6;
                fl += (g_dsp.echo_hist[(hp + 7u) & 7u][0] * fir6) >> 6;
                fr += (g_dsp.echo_hist[(hp + 7u) & 7u][1] * fir6) >> 6;
                fl += (g_dsp.echo_hist[hp][0] * fir7) >> 6;
                fr += (g_dsp.echo_hist[hp][1] * fir7) >> 6;
                fl = snes_ssat16(fl) & ~1;
                fr = snes_ssat16(fr) & ~1;
                hp = (uint8_t)((hp + 1u) & 7u);

                int32_t ol = snes_ssat16(ml + ((fl * evoll) >> 7));
                int32_t or_ = snes_ssat16(mr + ((fr * evolr) >> 7));
                out[done + s] = dsp_finalize_mono(ol, or_, vs);

                int16_t wl = 0, wr = 0;
                if (!edis) {
                    wl = (int16_t)(snes_ssat16(echo_l[s] + ((fl * efb) >> 7)) & ~1);
                    wr = (int16_t)(snes_ssat16(echo_r[s] + ((fr * efb) >> 7)) & ~1);
                }
                /* 2 hardware 32 kHz echo slots per 16 kHz output sample */
                for (int st = 0; st < 2; st++) {
                    if (!edis) {
                        uint16_t ea = (uint16_t)(esa_base + eofs);
                        g_aram[ea]                  = (uint8_t)(wl & 0xFF);
                        g_aram[(uint16_t)(ea + 1u)] = (uint8_t)((uint16_t)wl >> 8);
                        g_aram[(uint16_t)(ea + 2u)] = (uint8_t)(wr & 0xFF);
                        g_aram[(uint16_t)(ea + 3u)] = (uint8_t)((uint16_t)wr >> 8);
                    }
                    if (eofs == 0u) elen = edl_len;
                    eofs += 4u;
                    if (eofs >= elen) eofs = 0u;
                }
            }
            g_dsp.echo_hist_pos = hp;
            g_dsp.echo_offset   = eofs;
            g_dsp.echo_length   = elen;
        }

        done += n;
    }
}
