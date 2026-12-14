#ifndef _GW_AUDIO_H_
#define _GW_AUDIO_H_

#include "main.h"

extern SAI_HandleTypeDef hsai_BlockA1;
extern DMA_HandleTypeDef hdma_sai1_a;

// Sized for native Genesis PAL 52,781 Hz / 50 Hz = 1,056 samples (+headroom = 1,088)
#define AUDIO_SAMPLE_RATE   (48000)
#define AUDIO_BUFFER_LENGTH (1088)
extern uint32_t audio_mute;

typedef enum {
    DMA_TRANSFER_STATE_HF = 0x00,
    DMA_TRANSFER_STATE_TC = 0x01,
} dma_transfer_state_t;

extern int16_t audiobuffer_dma[AUDIO_BUFFER_LENGTH * 2] __attribute__((section (".audio")));
extern dma_transfer_state_t dma_state;
extern uint32_t dma_counter;

void audio_set_frequency(uint32_t frequency);
void audio_set_configured_frequency(uint32_t frequency);
void audio_power_down(void);
void audio_power_up(void);
void audio_set_menu_pause(bool paused);
void audio_resume_if_needed(void);
bool audio_is_hw_active(void);
uint16_t audio_get_buffer_length(void);
uint16_t audio_get_buffer_size(void);
int16_t *audio_get_active_buffer(void);
int16_t *audio_get_inactive_buffer(void);
void audio_clear_active_buffer(void);
void audio_clear_inactive_buffer(void);
void audio_clear_buffers(void);
void audio_set_buffer_length(uint16_t length);
void audio_start_playing(uint16_t length);
void audio_stop_playing(void);

#endif
