#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*ym2610_irq_cb_t)(int irq);

void    ym2610_init(const uint8_t *vrom_a, uint32_t vrom_a_stored, uint32_t vrom_a_logical, uint8_t vrom_a_pad,
                    const uint8_t *vrom_b, uint32_t vrom_b_stored, uint32_t vrom_b_logical, uint8_t vrom_b_pad,
                    ym2610_irq_cb_t irq_cb);
void    ym2610_reset(void);

uint8_t ym2610_read(int port);
void    ym2610_write(int port, uint8_t data);

/* Advance Timer A & Timer B by exact 4 MHz Z80 cycles (fires IRQ callback on overflow) */
void    ym2610_tick_timers(int32_t z80_cycles);

/* Generate 24 kHz mono PCM with fused volume scaling (vol_scale: 0..256, 256=unity) */
void    ym2610_update_mono_scaled(int16_t *out_buf, int32_t length, uint16_t vol_scale);
void    ym2610_update_mono(int16_t *out_buf, int32_t length);

/* Safe Zero-Decode Mute: O(1) advances 7-ch ADPCM EOS counters with 0 V-ROM reads & 0 synth! */
void    ym2610_advance_muted(int32_t samples);

/* Compact binary state snapshot for SaveState */
uint32_t ym2610_state_size(void);
void     ym2610_get_state(void *out_buf);
void     ym2610_set_state(const void *in_buf);

#ifdef __cplusplus
}
#endif
