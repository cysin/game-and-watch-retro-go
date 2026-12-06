#include "odroid_audio.h"
#include "gw_audio.h"
#include "gw_multisync.h"
#include "odroid_system.h"
#include "main.h"

uint8_t audio_level = ODROID_AUDIO_VOLUME_MAX;

static void update_speaker_amp(uint8_t level) {
    /* Power down MAX98357A speaker amp (PE3 LOW) when muted to save battery and eliminate hiss */
    HAL_GPIO_WritePin(GPIO_Speaker_enable_GPIO_Port, GPIO_Speaker_enable_Pin,
                      (level == 0) ? GPIO_PIN_RESET : GPIO_PIN_SET);
}

void odroid_audio_init(int sample_rate) {
    audio_set_frequency(sample_rate);
    multisync_init();
    audio_level = odroid_settings_Volume_get();
    update_speaker_amp(audio_level);
}

void odroid_audio_volume_set(int level) {
    audio_level = level;
    odroid_settings_Volume_set(audio_level);
    update_speaker_amp(audio_level);
}

int odroid_audio_volume_get() {
    return audio_level;
}
