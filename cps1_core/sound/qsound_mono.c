/*
 * Capcom QSound (DL-1425) Ultra-Lean Native-Mono Core @ 24,000 Hz
 *
 * Combines NJEMU's fast 16-channel PCM synthesizer + FBNeo's 3-channel ADPCM,
 * outputting native mono directly at 24 kHz (native QSound DSP rate is 24.038 kHz!)
 * while omitting the 95-tap stereo Q1 spatial FIR filter (~6x faster, <1 KB RAM).
 */

#include <string.h>
#include <stdlib.h>
#include "qsound_mono.h"

static qsound_state_t qs;
static const int8_t  *qs_rom      = NULL;
static uint32_t       qs_rom_mask = 0;
static uint8_t        qs_is_4bit  = 0;
static uint16_t       qs_gain_q8  = 256u; /* 1.0x default (dino/wof); 1024u (4.0x) for punisher */

void qsound_set_gain(uint16_t gain_q8)
{
    qs_gain_q8 = gain_q8 ? gain_q8 : 256u;
}

/* O(1) sample fetch supporting both raw 8-bit PCM and 33B/64-sample 4-bit block-float */
static inline int8_t qs_read_sample(uint32_t addr)
{
    addr &= qs_rom_mask;
    if (!qs_is_4bit) {
        return qs_rom[addr];
    }
    uint32_t blk = addr >> 6;
    uint32_t idx = addr & 63u;
    const uint8_t *p = (const uint8_t *)qs_rom + blk * 33u;
    uint32_t sc = p[0];
    uint8_t b = p[1u + (idx >> 1)];
    int32_t nib = (idx & 1u) ? ((int8_t)b >> 4) : ((int8_t)(b << 4) >> 4);
    int32_t v = (nib * (int32_t)sc) >> 3;
    if (v > 127) v = 127;
    else if (v < -128) v = -128;
    return (int8_t)v;
}

static const int16_t qs_adpcm_step_table[16] = {
    154, 154, 128, 102, 77, 58, 58, 58,
     58,  58,  58,  58, 77, 102, 128, 154
};

void qsound_init(const uint8_t *sample_rom, uint32_t sample_rom_size)
{
    qs_rom     = (const int8_t *)sample_rom;
    qs_is_4bit = 0;
    qs_gain_q8 = 256u;
    /* Compute power-of-two mask (all CPS1 QSound sample ROMs are 2 MB or 4 MB) */
    uint32_t m = 1;
    while (m < sample_rom_size) m <<= 1;
    qs_rom_mask = (sample_rom && sample_rom_size > 0) ? (m - 1u) : 0u;
    qsound_reset();
}

void qsound_init_4bit(const uint8_t *sample_rom, uint32_t sample_rom_size)
{
    qs_rom     = (const int8_t *)sample_rom;
    qs_is_4bit = 1;
    qs_gain_q8 = 256u;
    uint32_t orig_samples = (sample_rom_size / 33u) * 64u;
    uint32_t m = 1;
    while (m < orig_samples) m <<= 1;
    qs_rom_mask = (sample_rom && orig_samples > 0) ? (m - 1u) : 0u;
    qsound_reset();
}

void qsound_reset(void)
{
    memset(&qs, 0, sizeof(qs));
    for (int i = 0; i < QSOUND_PCM_CHANNELS; i++) {
        qs.ch[i].bank = 0x8000u;
    }
    for (int i = 0; i < QSOUND_ADPCM_CHANNELS; i++) {
        qs.adpcm[i].bank = 0x8000u;
    }
}

uint8_t qsound_status_r(void)
{
    return 0x80u;
}

void qsound_data_h_w(uint8_t data)
{
    qs.data_latch = (uint16_t)((qs.data_latch & 0x00ffu) | ((uint16_t)data << 8));
}

void qsound_data_l_w(uint8_t data)
{
    qs.data_latch = (uint16_t)((qs.data_latch & 0xff00u) | data);
}

void qsound_cmd_w(uint8_t cmd)
{
    uint16_t val = qs.data_latch;

    if (cmd < 0x80u) {
        int ch  = cmd >> 3;
        int reg = cmd & 7;
        switch (reg) {
        case 0: /* Bank applies to next channel */
            ch = (ch + 1) & 15;
            qs.ch[ch].bank = val;
            break;
        case 1: /* Start / current address */
            qs.ch[ch].address = val;
            break;
        case 2: /* Pitch (4.12 fixed point @ 24 kHz -> 16.16 via << 4) */
            qs.ch[ch].pitch = val;
            if (val == 0) qs.ch[ch].key = 0;
            break;
        case 4: /* Loop length */
            qs.ch[ch].loop = val;
            break;
        case 5: /* End address */
            qs.ch[ch].end = val;
            break;
        case 6: /* Master volume (also acts as Key On/Off) */
            if (val == 0) {
                qs.ch[ch].key = 0;
            } else if (!qs.ch[ch].key) {
                qs.ch[ch].key    = 1;
                qs.ch[ch].offset = 0;
                qs.ch[ch].lastdt = 0;
            }
            qs.ch[ch].vol = val;
            break;
        default:
            break;
        }
    } else if (cmd < 0x90u) {
        qs.ch[cmd - 0x80u].pan = val;
    } else if (cmd >= 0xcau && cmd <= 0xd5u) {
        int a = (cmd - 0xcau) >> 2;
        int r = (cmd - 0xcau) & 3;
        switch (r) {
        case 0: qs.adpcm[a].start_addr = val; break;
        case 1: qs.adpcm[a].end_addr   = val; break;
        case 2: qs.adpcm[a].bank       = val; break;
        case 3: qs.adpcm[a].vol        = (int16_t)val; break;
        }
    } else if (cmd >= 0xd6u && cmd <= 0xd8u) {
        qs.adpcm[cmd - 0xd6u].flag = val;
    }
}

static inline void qsound_adpcm_step(qsound_adpcm_ch_t *v, int nibble)
{
    int8_t step;
    if (!nibble) {
        if (v->cur_addr == v->end_addr)
            v->cur_vol = 0;
        if (v->flag) {
            v->output    = 0;
            v->flag      = 0;
            v->step_size = 10;
            v->cur_vol   = v->vol;
            v->cur_addr  = v->start_addr;
        }
        if (v->cur_vol == 0 || !(v->bank & 0x8000u) || !qs_rom) {
            v->output = 0;
            return;
        }
        uint32_t addr = (((uint32_t)(v->bank & 0x7fffu) << 16) | v->cur_addr) & qs_rom_mask;
        step = (int8_t)(qs_read_sample(addr) >> 4);
    } else {
        if (v->cur_vol == 0 || !(v->bank & 0x8000u) || !qs_rom) {
            v->output = 0;
            return;
        }
        uint32_t addr = (((uint32_t)(v->bank & 0x7fffu) << 16) | v->cur_addr++) & qs_rom_mask;
        step = (int8_t)((int8_t)(qs_read_sample(addr) << 4) >> 4);
    }

    int32_t astep = step < 0 ? -step : step;
    int32_t delta = ((1 + (astep << 1)) * v->step_size) >> 1;
    if (step <= 0) delta = -delta;
    delta += v->output;
    if (delta > 32767)       delta = 32767;
    else if (delta < -32768) delta = -32768;

    v->output = (int16_t)((delta * v->cur_vol) >> 16);

    int32_t ss = (qs_adpcm_step_table[8 + step] * v->step_size) >> 6;
    if (ss < 1)         ss = 1;
    else if (ss > 2000) ss = 2000;
    v->step_size = (int16_t)ss;
}

void qsound_update_mono_scaled(int16_t *out_buf, int32_t length, uint16_t vol_scale)
{
    if (!qs_rom || !qs_rom_mask) {
        memset(out_buf, 0, (size_t)length * sizeof(int16_t));
        return;
    }

    /* Stack mix buffer (24 kHz / 60 Hz = 400 samples max per frame; handle arbitrary chunks) */
    int32_t mix[512];

    while (length > 0) {
        int32_t chunk = length > 512 ? 512 : length;
        memset(mix, 0, (size_t)chunk * sizeof(int32_t));

        /* 16 PCM voices */
        for (int c = 0; c < QSOUND_PCM_CHANNELS; c++) {
            qsound_pcm_ch_t *p = &qs.ch[c];
            if (!p->key || !p->vol || !p->pitch) continue;

            uint32_t bank_base = (uint32_t)(p->bank & 0x7fu) << 16;
            uint32_t pitch_step = (uint32_t)p->pitch << 4; /* 16.16 @ 24 kHz */
            int32_t  vol = ((int32_t)p->vol * (int32_t)qs_gain_q8) >> 8;
            uint32_t ofs = p->offset;
            uint32_t adr = p->address;
            uint32_t end = p->end;
            uint32_t lp  = p->loop;
            int32_t  dt  = p->lastdt;

            for (int32_t i = 0; i < chunk; i++) {
                uint32_t adv = ofs >> 16;
                ofs &= 0xffffu;
                if (adv) {
                    adr += adv;
                    if (adr >= end) {
                        if (!lp) {
                            p->key = 0;
                            break;
                        }
                        adr = (end - lp) & 0xffffu;
                    }
                    dt = qs_read_sample(bank_base + (adr & 0xffffu));
                }
                ofs += pitch_step;
                mix[i] += (dt * vol) >> 7;
            }
            p->offset  = ofs;
            p->address = (uint16_t)adr;
            p->lastdt  = (int16_t)dt;
        }

        /* 3 ADPCM voices (rarely active on CPS1, fast skip when inactive) */
        int any_adpcm = 0;
        for (int a = 0; a < QSOUND_ADPCM_CHANNELS; a++) {
            if (qs.adpcm[a].flag || qs.adpcm[a].cur_vol) { any_adpcm = 1; break; }
        }
        if (any_adpcm) {
            for (int32_t i = 0; i < chunk; i++) {
                int ph = qs.adpcm_phase;
                qsound_adpcm_step(&qs.adpcm[ph % 3], ph / 3);
                qs.adpcm_phase = (uint8_t)((ph + 1) % 6);
                mix[i] += (qs.adpcm[0].output + qs.adpcm[1].output + qs.adpcm[2].output) >> 2;
            }
        }

        /* Soft-knee limit above +/-24576 + clamp to int16_t & fuse output volume scaling */
        if (vol_scale == 256u) {
            for (int32_t i = 0; i < chunk; i++) {
                int32_t s = mix[i];
                if (s > 24576)       s = 24576 + ((s - 24576) >> 2);
                else if (s < -24576) s = -24576 - ((-24576 - s) >> 2);
                if (s > 32767)       s = 32767;
                else if (s < -32768) s = -32768;
                out_buf[i] = (int16_t)s;
            }
        } else {
            int32_t vs = (int32_t)vol_scale;
            for (int32_t i = 0; i < chunk; i++) {
                int32_t s = mix[i];
                if (s > 24576)       s = 24576 + ((s - 24576) >> 2);
                else if (s < -24576) s = -24576 - ((-24576 - s) >> 2);
                if (s > 32767)       s = 32767;
                else if (s < -32768) s = -32768;
                out_buf[i] = (int16_t)((s * vs) >> 8);
            }
        }

        out_buf += chunk;
        length  -= chunk;
    }
}

void qsound_update_mono(int16_t *out_buf, int32_t length)
{
    qsound_update_mono_scaled(out_buf, length, 256u);
}

void qsound_get_state(qsound_state_t *out) { *out = qs; }
void qsound_set_state(const qsound_state_t *in) { qs = *in; }
