#include "gw_audio.h"
#include "odroid_audio.h"
#include <gw_lcd.h>
#include <string.h>
#include "gw_multisync.h"

#define MD_AUDIO_FREQ_NTSC 53267
#define MD_AUDIO_FREQ_PAL 52781
#define GW_AUDIO_FREQUENCY 32768

//TODO: All below vars should be static and have extern removed from .h file
uint32_t audio_mute;

int16_t audiobuffer_dma[AUDIO_BUFFER_LENGTH * 2] __attribute__((section(".audio")));

dma_transfer_state_t dma_state;
uint32_t dma_counter;

static uint16_t audiobuffer_length = AUDIO_BUFFER_LENGTH;
static uint32_t audio_current_frequency = AUDIO_SAMPLE_RATE;
static bool audio_hw_active = false;
static bool audio_dma_requested = false;
static bool audio_menu_paused = false;

void HAL_SAI_TxHalfCpltCallback(SAI_HandleTypeDef *hsai) {
    dma_counter++;
    dma_state = DMA_TRANSFER_STATE_HF;
}

void HAL_SAI_TxCpltCallback(SAI_HandleTypeDef *hsai) {
    dma_counter++;
    dma_state = DMA_TRANSFER_STATE_TC;
}

void audio_set_configured_frequency(uint32_t frequency) {
    audio_current_frequency = frequency;
}

bool audio_is_hw_active(void) {
    return audio_hw_active;
}

/* set audio frequency  */
void audio_set_frequency(uint32_t frequency) {
    // (re)config PLL2 and SAI
    RCC_PeriphCLKInitTypeDef PeriphClkInitStruct = {0};
    audio_current_frequency = frequency;
    __HAL_RCC_DMA1_CLK_ENABLE();
    __HAL_RCC_SAI1_CLK_ENABLE();

    if (frequency == 12000) {
        // MCLK = 8, target = 12000, realized = 12000, error = 0.00%
        PeriphClkInitStruct.PLL2.PLL2M = 25;
        PeriphClkInitStruct.PLL2.PLL2N = 96;
        PeriphClkInitStruct.PLL2.PLL2P = 10;
        PeriphClkInitStruct.PLL2.PLL2FRACN = 0;
    } else if (frequency == SAI_AUDIO_FREQUENCY_16K) {
        // MCLK = 8, target = 16000, realized = 16000, error = 0.00%
        PeriphClkInitStruct.PLL2.PLL2M = 25;
        PeriphClkInitStruct.PLL2.PLL2N = 128;
        PeriphClkInitStruct.PLL2.PLL2P = 10;
        PeriphClkInitStruct.PLL2.PLL2FRACN = 0;
    } else if (frequency == 18000) {
        // MCLK = 8, target = 18000, realized = 18000, error = 0.00%
        PeriphClkInitStruct.PLL2.PLL2M = 25;
        PeriphClkInitStruct.PLL2.PLL2N = 144;
        PeriphClkInitStruct.PLL2.PLL2P = 10;
        PeriphClkInitStruct.PLL2.PLL2FRACN = 0;
    } else if (frequency == 22050) {
        // MCLK = 8, target = 22050, realized = 22050, error = 0.00%
        PeriphClkInitStruct.PLL2.PLL2M = 18;
        PeriphClkInitStruct.PLL2.PLL2N = 127;
        PeriphClkInitStruct.PLL2.PLL2P = 10;
        PeriphClkInitStruct.PLL2.PLL2FRACN = 66;
    } else if (frequency == 24000) {
        // MCLK = 8, target = 24000, realized = 24000, error = 0.00% (exact QSound / CPS1 rate)
        PeriphClkInitStruct.PLL2.PLL2M = 25;
        PeriphClkInitStruct.PLL2.PLL2N = 192;
        PeriphClkInitStruct.PLL2.PLL2P = 10;
        PeriphClkInitStruct.PLL2.PLL2FRACN = 0;
    } else if (frequency == 31200) {
        // MCLK = 8, target = 31200, realized = 31200, error = 0.00%
        PeriphClkInitStruct.PLL2.PLL2M = 14;
        PeriphClkInitStruct.PLL2.PLL2N = 55;
        PeriphClkInitStruct.PLL2.PLL2P = 4;
        PeriphClkInitStruct.PLL2.PLL2FRACN = 7458;
    } else if (frequency == 31440) {
        // MCLK = 8, target = 31440, realized = 31440, error = 0.00%
        PeriphClkInitStruct.PLL2.PLL2M = 33;
        PeriphClkInitStruct.PLL2.PLL2N = 166;
        PeriphClkInitStruct.PLL2.PLL2P = 5;
        PeriphClkInitStruct.PLL2.PLL2FRACN = 27;
    } else if (frequency == SAI_AUDIO_FREQUENCY_32K) {
        // MCLK = 8, target = 32000, realized = 32000, error = 0.00% (exact native SNES S-DSP rate)
        PeriphClkInitStruct.PLL2.PLL2M = 25;
        PeriphClkInitStruct.PLL2.PLL2N = 128;
        PeriphClkInitStruct.PLL2.PLL2P = 5;
        PeriphClkInitStruct.PLL2.PLL2FRACN = 0;
    } else if (frequency == GW_AUDIO_FREQUENCY) {
        // MCLK = 6, target = 32768, realized = 32768, error = 0.00%
        PeriphClkInitStruct.PLL2.PLL2M = 25;
        PeriphClkInitStruct.PLL2.PLL2N = 196;
        PeriphClkInitStruct.PLL2.PLL2P = 10;
        PeriphClkInitStruct.PLL2.PLL2FRACN = 5000;
    } else if (frequency == MD_AUDIO_FREQ_NTSC) {
        // MCLK = 8, target = 53267, realized = 53267, error = 0.00%
        PeriphClkInitStruct.PLL2.PLL2M = 11;
        PeriphClkInitStruct.PLL2.PLL2N = 75;
        PeriphClkInitStruct.PLL2.PLL2P = 4;
        PeriphClkInitStruct.PLL2.PLL2FRACN = 0;
    } else if (frequency == MD_AUDIO_FREQ_PAL) {
        // MCLK = 8, target = 52781, realized = 52781, error = 0.00%
        PeriphClkInitStruct.PLL2.PLL2M = 9;
        PeriphClkInitStruct.PLL2.PLL2N = 76;
        PeriphClkInitStruct.PLL2.PLL2P = 5;
        PeriphClkInitStruct.PLL2.PLL2FRACN = 38;
    } else {
        /* default to 48 KHz */
        // MCLK = 8, target = 48000, realized = 48000, error = 0.00%
        PeriphClkInitStruct.PLL2.PLL2M = 25;
        PeriphClkInitStruct.PLL2.PLL2N = 192;
        PeriphClkInitStruct.PLL2.PLL2P = 5;
        PeriphClkInitStruct.PLL2.PLL2FRACN = 0;
        frequency = SAI_AUDIO_FREQUENCY_48K;
    }

    PeriphClkInitStruct.PeriphClockSelection = RCC_PERIPHCLK_SAI1;
    PeriphClkInitStruct.Sai1ClockSelection = RCC_SAI1CLKSOURCE_PLL2;

    PeriphClkInitStruct.PLL2.PLL2Q = 2;
    PeriphClkInitStruct.PLL2.PLL2R = 5;
    PeriphClkInitStruct.PLL2.PLL2RGE = RCC_PLL2VCIRANGE_1;
    PeriphClkInitStruct.PLL2.PLL2VCOSEL = RCC_PLL2VCOWIDE;

    if (HAL_RCCEx_PeriphCLKConfig(&PeriphClkInitStruct) != HAL_OK) {
        Error_Handler();
    }

    /* remove the current configuration */
    HAL_SAI_DeInit(&hsai_BlockA1);

    /* set new frequency and let HAL_SAI_Init() auto calculate the MCLK */
    hsai_BlockA1.Init.AudioFrequency = frequency;

    /* apply the new configuration */
    HAL_SAI_Init(&hsai_BlockA1);
    HAL_SAI_RegisterCallback(&hsai_BlockA1, HAL_SAI_TX_HALFCOMPLETE_CB_ID, &multisync_SAI_TxHalfCpltCallback);
    HAL_SAI_RegisterCallback(&hsai_BlockA1, HAL_SAI_TX_COMPLETE_CB_ID, &multisync_SAI_TxCpltCallback);
}

uint16_t audio_get_buffer_length() {
    return audiobuffer_length;
}

uint16_t audio_get_buffer_size() {
    return audio_get_buffer_length() * sizeof(int16_t);
}

int16_t *audio_get_active_buffer(void) {
    size_t offset = (dma_state == DMA_TRANSFER_STATE_HF) ? 0 : audiobuffer_length;

    return &audiobuffer_dma[offset];
}

int16_t *audio_get_inactive_buffer(void) {
    size_t offset = (dma_state == DMA_TRANSFER_STATE_TC) ? 0 : audiobuffer_length;

    return &audiobuffer_dma[offset];
}

void audio_clear_active_buffer() {
    memset(audio_get_active_buffer(), 0, audiobuffer_length * sizeof(audiobuffer_dma[0]));
}

void audio_clear_inactive_buffer() {
    memset(audio_get_inactive_buffer(), 0, audiobuffer_length * sizeof(audiobuffer_dma[0]));
}

void audio_clear_buffers() {
    memset(audiobuffer_dma, 0, sizeof(audiobuffer_dma));
}

void audio_set_buffer_length(uint16_t length) {
    audiobuffer_length = length;
}

void audio_power_down(void) {
    /* Power down MAX98357A speaker amp (PE3 LOW) immediately */
    HAL_GPIO_WritePin(GPIO_Speaker_enable_GPIO_Port, GPIO_Speaker_enable_Pin, GPIO_PIN_RESET);

    if (audio_hw_active) {
        audio_clear_buffers();
        HAL_SAI_DMAStop(&hsai_BlockA1);
        audio_hw_active = false;
    }

    /* Gate SAI1 and DMA1 clocks and CSleep audio clocks */
    __HAL_RCC_SAI1_CLK_DISABLE();
    __HAL_RCC_DMA1_CLK_DISABLE();
    power_set_audio_csleep_clocks(false);

    /* Power off PLL2 completely (ADC1 uses CLKP/4 = 16 MHz, so nothing else needs PLL2) */
    if (RCC->CR & RCC_CR_PLL2ON) {
        __HAL_RCC_PLL2_DISABLE();
        uint32_t t0 = HAL_GetTick();
        while ((RCC->CR & RCC_CR_PLL2RDY) && ((HAL_GetTick() - t0) < 10U)) {
            __NOP();
        }
    }

    /* Restore centered LTDC PLL3FRACN for exact 60/50 Hz VBlank pacing while muted */
    lcd_set_pll_fracn(GW_LCD_PLL_FRACN_CENTER);
}

void audio_power_up(void) {
    if (audio_hw_active || !audio_dma_requested || audio_menu_paused) {
        return;
    }

    audio_clear_buffers();
    audio_set_frequency(audio_current_frequency);
    multisync_init();
    power_set_audio_csleep_clocks(true);

    // Initial sync of LCD clock & audio clock to aid a faster multisync
    lcd_wait_for_reload();
    HAL_SAI_Transmit_DMA(&hsai_BlockA1, (uint8_t *) audiobuffer_dma, audiobuffer_length * 2);
    audio_hw_active = true;

    /* Enable speaker amp only after DMA is streaming silence (zero pop) */
    HAL_GPIO_WritePin(GPIO_Speaker_enable_GPIO_Port, GPIO_Speaker_enable_Pin, GPIO_PIN_SET);
}

void audio_resume_if_needed(void) {
    if (audio_dma_requested && !audio_menu_paused && !audio_hw_active) {
        audio_power_up();
    }
}

void audio_set_menu_pause(bool paused) {
    audio_menu_paused = paused;
    if (paused) {
        audio_power_down();
    } else if (audio_dma_requested && odroid_audio_volume_get() > 0) {
        audio_power_up();
    }
}

void audio_start_playing(uint16_t length) {
    audio_set_buffer_length(length);
    audio_dma_requested = true;
    audio_menu_paused = false;

    if (odroid_audio_volume_get() == 0) {
        audio_power_down();
    } else {
        if (audio_hw_active) {
            HAL_SAI_DMAStop(&hsai_BlockA1);
            audio_hw_active = false;
        }
        audio_power_up();
    }
}

void audio_stop_playing() {
    audio_dma_requested = false;
    audio_menu_paused = false;
    audio_power_down();
}
