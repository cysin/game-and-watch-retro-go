/*
 * OKI M6295 ADPCM Native-Mono Core (0 B LUT RAM, direct AXI-SRAM / XIP ROM read)
 */

#include <string.h>
#include "okim6295_mono.h"
#include "ym2151_luts.h"

#define FRAC_BIT  12
#define FRAC_SIZE (1 << FRAC_BIT)

static const int8_t okim6295_index_shift[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

static okim6295_state_t oki;
static const uint8_t   *oki_rom      = NULL;
static uint32_t         oki_rom_size = 0;

void okim6295_init(int32_t clock, int32_t pin7, int32_t sample_rate,
                   const uint8_t *rom_base, uint32_t rom_size)
{
    memset(&oki, 0, sizeof(oki));
    oki.clock       = clock;
    oki.rate        = sample_rate > 0 ? sample_rate : 22050;
    oki.divisor     = pin7 ? 132u : 165u;
    oki.source_step = (int32_t)(((int64_t)(oki.clock / (int32_t)oki.divisor) << FRAC_BIT) / oki.rate);
    oki_rom         = rom_base;
    oki_rom_size    = rom_size;
    okim6295_reset();
}

void okim6295_reset(void)
{
    memset(oki.voice, 0, sizeof(oki.voice));
    oki.status      = 0;
    oki.command     = -1;
    oki.stream_pos  = 0;
    oki.prev_sample = 0;
    oki.curr_sample = 0;
}

void okim6295_set_pin7(int32_t pin7)
{
    oki.divisor     = pin7 ? 132u : 165u;
    oki.source_step = (int32_t)(((int64_t)(oki.clock / (int32_t)oki.divisor) << FRAC_BIT) / oki.rate);
}

uint8_t okim6295_status_r(void)
{
    return (uint8_t)(oki.status & 0x0fu);
}

void okim6295_data_w(uint8_t data)
{
    if (oki.command != -1) {
        int volume = data & 0x0f;
        uint8_t mask = (uint8_t)(data >> 4);

        if (oki_rom && (uint32_t)(oki.command + 6) <= oki_rom_size) {
            const uint8_t *base = &oki_rom[oki.command];
            uint32_t start = (((uint32_t)base[0] << 16) | ((uint32_t)base[1] << 8) | base[2]) & 0x3ffffu;
            uint32_t stop  = (((uint32_t)base[3] << 16) | ((uint32_t)base[4] << 8) | base[5]) & 0x3ffffu;

            for (int i = 0; i < OKIM6295_VOICES; i++) {
                uint32_t bit = 1u << i;
                if (mask & bit) {
                    if (start < stop && stop < oki_rom_size) {
                        if (!(oki.status & bit)) {
                            okim6295_voice_t *v = &oki.voice[i];
                            oki.status |= bit;
                            v->offset = start << 1;
                            v->count  = (stop - start + 1u) << 1;
                            v->sample = 0;
                            v->step   = 0;
                            v->signal = -2;
                            v->volume = okim6295_vol_lut[volume];
                        }
                    } else {
                        oki.status &= ~bit;
                    }
                }
            }
        }
        oki.command = -1;
    } else if (data & 0x80u) {
        oki.command = (int)((data & 0x7fu) << 3);
    } else {
        oki.status &= ~(uint32_t)(data >> 3);
    }
}

void okim6295_update_add_mono(int32_t *mono_buf, int32_t length)
{
    if (!oki_rom || (!oki.status && oki.prev_sample == 0 && oki.curr_sample == 0))
        return;

    int32_t prev_sample = oki.prev_sample;
    int32_t curr_sample = oki.curr_sample;
    int32_t stream_pos  = oki.stream_pos;

    while (length-- > 0) {
        if (stream_pos >= FRAC_SIZE) {
            prev_sample = curr_sample;
            do {
                curr_sample = 0;
                uint32_t active = oki.status;
                for (int i = 0; i < OKIM6295_VOICES; i++) {
                    if (active & (1u << i)) {
                        okim6295_voice_t *v = &oki.voice[i];
                        if (v->count-- == 0) {
                            oki.status &= ~(1u << i);
                            continue;
                        }
                        int nibble;
                        if (v->offset & 1u) {
                            nibble = v->data & 0x0f;
                        } else {
                            uint32_t byte_ofs = v->offset >> 1;
                            v->data = (byte_ofs < oki_rom_size) ? oki_rom[byte_ofs] : 0x80;
                            nibble  = v->data >> 4;
                        }

                        int32_t sig = v->signal + okim6295_diff_lut[(v->step << 4) + nibble];
                        if (sig > 2047)       sig = 2047;
                        else if (sig < -2048) sig = -2048;
                        v->signal = sig;
                        v->sample = sig * v->volume;

                        int32_t st = v->step + okim6295_index_shift[nibble & 7];
                        if (st > 48)     st = 48;
                        else if (st < 0) st = 0;
                        v->step = st;

                        /* -6 dB (>> 5) matches FBNeo CPS1 0.30/0.35 OKI/YM balance & stops multi-voice clipping */
                        curr_sample += v->sample >> 5;
                        v->offset++;
                    }
                }
                stream_pos -= FRAC_SIZE;
            } while (stream_pos >= FRAC_SIZE);
        }

        int32_t out = prev_sample + (((curr_sample - prev_sample) * stream_pos) >> FRAC_BIT);
        *mono_buf++ += out;
        stream_pos += oki.source_step;
    }

    oki.stream_pos  = stream_pos;
    oki.prev_sample = prev_sample;
    oki.curr_sample = curr_sample;
}

void okim6295_get_state(okim6295_state_t *out) { *out = oki; }
void okim6295_set_state(const okim6295_state_t *in) { oki = *in; }
