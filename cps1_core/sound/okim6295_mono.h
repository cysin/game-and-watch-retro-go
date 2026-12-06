#ifndef OKIM6295_MONO_H
#define OKIM6295_MONO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OKIM6295_VOICES 4

typedef struct {
    uint32_t offset;
    int32_t  sample;
    uint32_t count;
    int32_t  signal;
    int32_t  step;
    int32_t  data;
    int32_t  volume;
} okim6295_voice_t;

typedef struct {
    okim6295_voice_t voice[OKIM6295_VOICES];
    int32_t  clock;
    int32_t  rate;
    int32_t  source_step;
    int32_t  stream_pos;
    int32_t  prev_sample;
    int32_t  curr_sample;
    int32_t  command;
    uint32_t status;
    uint32_t divisor;
} okim6295_state_t;

void    okim6295_init(int32_t clock, int32_t pin7, int32_t sample_rate,
                      const uint8_t *rom_base, uint32_t rom_size);
void    okim6295_reset(void);
void    okim6295_set_pin7(int32_t pin7);
uint8_t okim6295_status_r(void);
void    okim6295_data_w(uint8_t data);
void    okim6295_update_add_mono(int32_t *mono_buf, int32_t length);

void    okim6295_get_state(okim6295_state_t *out);
void    okim6295_set_state(const okim6295_state_t *in);

#ifdef __cplusplus
}
#endif

#endif /* OKIM6295_MONO_H */
