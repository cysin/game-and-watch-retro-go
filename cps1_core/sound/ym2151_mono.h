#ifndef YM2151_MONO_H
#define YM2151_MONO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*ym2151_irq_cb_t)(int irq);

void    ym2151_init(ym2151_irq_cb_t irq_cb);
void    ym2151_reset(void);
void    ym2151_write_reg(uint8_t r, uint8_t v);
uint8_t ym2151_read_status(void);

/* Advance YM2151 hardware timers by `z80_cycles` @ 3,579,545 Hz */
void    ym2151_tick_timers(int32_t z80_cycles);

/* Render `length` native-mono samples @ 22,050 Hz into `mono_buf` (overwrites buffer) */
void    ym2151_update_mono(int32_t *mono_buf, int32_t length);

/* Flat savestate snapshot API */
uint32_t ym2151_state_size(void);
void     ym2151_get_state(void *dst);
void     ym2151_set_state(const void *src);

#ifdef __cplusplus
}
#endif

#endif /* YM2151_MONO_H */
