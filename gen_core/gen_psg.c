/*
 * gen_psg.c — Sega SN76489 / SN76496 Programmable Sound Generator (Pure Integer)
 *
 * Authentic Sega Mega Drive PSG:
 *   - 3 square-wave tone channels + 1 noise channel (periodic & 16-bit white noise LFSR).
 *   - Fixed Sega 16-bit Galois LFSR feedback (0x9000 = taps bit 0 ^ bit 3; white noise works!).
 *   - Ultrasonic period <= 1 clamped to constant +1 (eliminates aliasing on DAC/speech hacks).
 *   - Native 53,267 Hz NTSC / 52,781 Hz PAL exact Q8 clock step (PSG_CLK = Z80_CLK / 16).
 */

#include "gen_internal.h"

/* Logarithmic 2 dB/step SN76489 volume table (0 = max, 15 = silent) */
static const int16_t k_psg_vol[16] = {
    2800, 2224, 1767, 1403, 1115, 886, 703, 559,
     444,  352,  280,  222,  177, 140, 111,   0
};

/* PSG clock ratio per native YM2612 sample:
 * YM2612 native rate = MCLK / (7 * 144) = MCLK / 1008.
 * PSG divider clock  = MCLK / (15 * 16) = MCLK / 240.
 * Half-period ticks per native YM2612 sample = 1008 / 240 = 4.2 -> Q8 = 4.2 * 256 = 1075! */
#define PSG_STEP_Q8 1075

static inline int32_t psg_noise_period_q8(void)
{
    uint8_t n = (uint8_t)(g_psg.tone_reg[3] & 3u);
    int32_t p;
    if (n == 3u) {
        p = (int32_t)(g_psg.tone_reg[2] ? g_psg.tone_reg[2] : 1u);
    } else {
        p = 16 << n; /* 16, 32, 64 */
    }
    return (p << 9); /* Noise shifts at half tone rate (2 * p in Q8 = p << 9) */
}

static GEN_ITCM void psg_render_span(int16_t *dst, uint32_t count)
{
    if (count == 0u) return;

    /* Fast silent check */
    if (g_psg.vol[0] == 15u && g_psg.vol[1] == 15u &&
        g_psg.vol[2] == 15u && g_psg.vol[3] == 15u) {
        memset(dst, 0, count * sizeof(int16_t));
        return;
    }

    int32_t v0 = k_psg_vol[g_psg.vol[0] & 15u];
    int32_t v1 = k_psg_vol[g_psg.vol[1] & 15u];
    int32_t v2 = k_psg_vol[g_psg.vol[2] & 15u];
    int32_t v3 = k_psg_vol[g_psg.vol[3] & 15u];

    int32_t p0 = (int32_t)g_psg.tone_reg[0] << 8;
    int32_t p1 = (int32_t)g_psg.tone_reg[1] << 8;
    int32_t p2 = (int32_t)g_psg.tone_reg[2] << 8;
    int32_t p3 = psg_noise_period_q8();
    const uint16_t fb = (g_psg.tone_reg[3] & 4u) ? 0x9000u : 0x8000u; /* Sega 16-bit LFSR */

    int32_t c0 = g_psg.tone_cnt[0], c1 = g_psg.tone_cnt[1];
    int32_t c2 = g_psg.tone_cnt[2], c3 = g_psg.tone_cnt[3];
    int8_t  o0 = g_psg.polarity[0], o1 = g_psg.polarity[1];
    int8_t  o2 = g_psg.polarity[2], o3 = g_psg.polarity[3];
    uint16_t lfsr = g_psg.lfsr;

    for (uint32_t i = 0; i < count; i++) {
        int32_t sum = 0;

        /* Tone 0 */
        if (p0 <= 256) {
            sum += v0;
        } else {
            c0 -= PSG_STEP_Q8;
            while (c0 <= 0) { c0 += p0; o0 = (int8_t)-o0; }
            sum += (o0 > 0) ? v0 : -v0;
        }

        /* Tone 1 */
        if (p1 <= 256) {
            sum += v1;
        } else {
            c1 -= PSG_STEP_Q8;
            while (c1 <= 0) { c1 += p1; o1 = (int8_t)-o1; }
            sum += (o1 > 0) ? v1 : -v1;
        }

        /* Tone 2 */
        if (p2 <= 256) {
            sum += v2;
        } else {
            c2 -= PSG_STEP_Q8;
            while (c2 <= 0) { c2 += p2; o2 = (int8_t)-o2; }
            sum += (o2 > 0) ? v2 : -v2;
        }

        /* Noise (Channel 3) */
        c3 -= PSG_STEP_Q8;
        while (c3 <= 0) {
            c3 += p3;
            uint16_t lsb = lfsr & 1u;
            lfsr >>= 1;
            if (lsb) lfsr ^= fb;
            o3 = (lfsr & 1u) ? 1 : -1;
        }
        sum += (o3 > 0) ? v3 : -v3;

        dst[i] = (int16_t)sum;
    }

    g_psg.tone_cnt[0] = c0; g_psg.tone_cnt[1] = c1;
    g_psg.tone_cnt[2] = c2; g_psg.tone_cnt[3] = c3;
    g_psg.polarity[0] = o0; g_psg.polarity[1] = o1;
    g_psg.polarity[2] = o2; g_psg.polarity[3] = o3;
    g_psg.lfsr = lfsr;
}

void gen_psg_write(uint8_t val)
{
    if (!g_gen.muted) {
        gen_psg_catchup(gen_m68k_cycles_now());
    }

    if (val & 0x80u) {
        g_psg.latch = val;
        uint8_t ch = (val >> 5) & 3u;
        if (val & 0x10u) {
            /* Volume register */
            g_psg.vol[ch] = val & 0x0Fu;
        } else if (ch == 3u) {
            /* Noise control register resets LFSR */
            g_psg.tone_reg[3] = val & 0x07u;
            g_psg.lfsr        = 0x8000u;
            g_psg.polarity[3] = -1;
        } else {
            /* Tone low 4 bits */
            g_psg.tone_reg[ch] = (uint16_t)((g_psg.tone_reg[ch] & 0x3F0u) | (val & 0x0Fu));
        }
    } else {
        uint8_t ch = (g_psg.latch >> 5) & 3u;
        if (g_psg.latch & 0x10u) {
            g_psg.vol[ch] = val & 0x0Fu;
        } else if (ch == 3u) {
            g_psg.tone_reg[3] = val & 0x07u;
            g_psg.lfsr        = 0x8000u;
            g_psg.polarity[3] = -1;
        } else {
            /* Tone high 6 bits */
            g_psg.tone_reg[ch] = (uint16_t)((g_psg.tone_reg[ch] & 0x00Fu) | ((uint16_t)(val & 0x3Fu) << 4));
        }
    }
}

void gen_psg_catchup(uint32_t m68k_cyc_in_frame)
{
    if (g_gen.muted || g_gen.aud_frame_len == 0u) return;
    uint32_t target = (uint32_t)(((uint64_t)m68k_cyc_in_frame << 16) / g_gen.aud_cyc_per_smp);
    if (target > g_gen.aud_frame_len) target = g_gen.aud_frame_len;
    if (target > g_gen.aud_psg_pos) {
        psg_render_span(&g_gen_aud_psg[g_gen.aud_psg_pos], target - g_gen.aud_psg_pos);
        g_gen.aud_psg_pos = target;
    }
}

void gen_psg_finish_frame(int16_t *out, uint32_t total_samples)
{
    if (total_samples > 1088u) total_samples = 1088u;
    if (g_gen.muted) {
        memset(out, 0, total_samples * sizeof(int16_t));
        g_gen.aud_psg_pos = total_samples;
        return;
    }
    if (total_samples > g_gen.aud_psg_pos) {
        psg_render_span(&g_gen_aud_psg[g_gen.aud_psg_pos], total_samples - g_gen.aud_psg_pos);
        g_gen.aud_psg_pos = total_samples;
    }
    if (out != g_gen_aud_psg) {
        memcpy(out, g_gen_aud_psg, total_samples * sizeof(int16_t));
    }
}

void gen_psg_reset(void)
{
    memset(&g_psg, 0, sizeof(g_psg));
    for (int i = 0; i < 4; i++) {
        g_psg.vol[i]      = 15u; /* Silent */
        g_psg.polarity[i] = 1;
        g_psg.tone_cnt[i] = 256;
    }
    g_psg.lfsr = 0x8000u;
}
