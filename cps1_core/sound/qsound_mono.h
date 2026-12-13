#ifndef QSOUND_MONO_H
#define QSOUND_MONO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QSOUND_PCM_CHANNELS   16
#define QSOUND_ADPCM_CHANNELS 3

typedef struct {
    uint16_t bank;
    uint16_t address;
    uint16_t pitch;
    uint16_t loop;
    uint16_t end;
    uint16_t vol;
    uint16_t pan;
    uint8_t  key;
    uint8_t  pad;
    int16_t  lastdt;
    uint32_t offset;
} qsound_pcm_ch_t;

typedef struct {
    uint16_t start_addr;
    uint16_t end_addr;
    uint16_t bank;
    int16_t  vol;
    uint16_t flag;
    int16_t  cur_vol;
    int16_t  step_size;
    uint16_t cur_addr;
    int16_t  output;
    uint16_t pad;
} qsound_adpcm_ch_t;

typedef struct {
    qsound_pcm_ch_t   ch[QSOUND_PCM_CHANNELS];
    qsound_adpcm_ch_t adpcm[QSOUND_ADPCM_CHANNELS];
    uint16_t          data_latch;
    uint8_t           adpcm_phase;
    uint8_t           pad;
} qsound_state_t;

void    qsound_init(const uint8_t *sample_rom, uint32_t sample_rom_size);
void    qsound_init_4bit(const uint8_t *sample_rom, uint32_t sample_rom_size);
void    qsound_set_gain(uint16_t gain_q8);
void    qsound_reset(void);
uint8_t qsound_status_r(void);
void    qsound_data_h_w(uint8_t data);
void    qsound_data_l_w(uint8_t data);
void    qsound_cmd_w(uint8_t cmd);
void    qsound_update_mono(int16_t *out_buf, int32_t length);
void    qsound_update_mono_scaled(int16_t *out_buf, int32_t length, uint16_t vol_scale);

void    qsound_get_state(qsound_state_t *out);
void    qsound_set_state(const qsound_state_t *in);

#ifdef __cplusplus
}
#endif

#endif /* QSOUND_MONO_H */
