/*
 * Headless host test harness comparing stock fceumm-go vs fast_core/ overrides.
 * Runs N deterministic frames with synthetic gamepad inputs, verifies non-blank
 * video output, exercises savestate save+load round-trip, and prints FNV-1a hashes.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fceu.h"
#include "fceu-state.h"
#include "fceu-cart.h"
#include "input.h"
#include "video.h"
#include "driver.h"
#include <streams/memory_stream.h>

/* Globals required by fceumm-go / fast_core */
unsigned overclock_enabled = 0;
unsigned overclocked = 0;
unsigned skip_7bit_overclocking = 1;
unsigned totalscanlines = 240;
unsigned normal_scanlines = 240;
unsigned extrascanlines = 0;
unsigned vblankscanlines = 0;
unsigned dendy = 0;
uint8_t *UNIFchrrama = NULL;

void *itc_calloc(size_t count, size_t size) { return calloc(count, size); }
void *itc_malloc(size_t size) { return malloc(size); }
void *ahb_calloc(size_t count, size_t size) { return calloc(count, size); }
void *ahb_malloc(size_t size) { return malloc(size); }

#ifdef STOCK_RUNNER
/* Stock fceumm-go/src/fceu.c references FDS symbols unconditionally */
int FDSLoad(const char *name, void *fp) { (void)name; (void)fp; return 0; }
DECLFR(FDSRead4030) { (void)A; return 0; }
DECLFR(FDSRead4031) { (void)A; return 0; }
DECLFR(FDSRead4032) { (void)A; return 0; }
DECLFR(FDSRead4033) { (void)A; return 0; }
DECLFR(FDSWaveRead) { (void)A; return 0; }
DECLFR(FDSSRead)    { (void)A; return 0; }
DECLFW(FDSWaveWrite){ (void)A; (void)V; }
DECLFW(FDSSWrite)   { (void)A; (void)V; }
#endif

static uint8_t nes_fb[(256 + 16) * 240];
static uint32_t fceu_joy = 0;
static uint8_t state_buf[256 * 1024];

/* FCEUD callbacks */
void FCEUD_SetPalette(uint8_t index, uint8_t r, uint8_t g, uint8_t b) {
    (void)index; (void)r; (void)g; (void)b;
}
void FCEUD_PrintError(char *c) { (void)c; }
void FCEUD_Message(char *s) { (void)s; }
void FCEUD_DispMessage(enum retro_log_level level, unsigned duration, const char *str) {
    (void)level; (void)duration; (void)str;
}

static uint64_t fnv1a_update(uint64_t h, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <rom.nes> [frames]\n", argv[0]);
        return 2;
    }
    int total_frames = (argc >= 3) ? atoi(argv[2]) : 180;
    if (total_frames < 60) total_frames = 60;

    FILE *fp = fopen(argv[1], "rb");
    if (!fp) {
        fprintf(stderr, "Cannot open %s\n", argv[1]);
        return 2;
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *rom = (uint8_t *)malloc((size_t)sz);
    if (!rom || fread(rom, 1, (size_t)sz, fp) != (size_t)sz) {
        fprintf(stderr, "Read failed\n");
        return 2;
    }
    fclose(fp);

    memset(nes_fb, 0, sizeof(nes_fb));
    XBuf = nes_fb;

    FCEUI_Initialize();
    FCEUGI *gi = FCEUI_LoadGame(argv[1], rom, (size_t)sz, NULL);
    if (!gi) {
        fprintf(stderr, "FCEUI_LoadGame failed for %s\n", argv[1]);
        free(rom);
        return 1;
    }

    PowerNES();
    FCEUI_SetInput(0, SI_GAMEPAD, &fceu_joy, 0);
    FCEUI_DisableFourScore(1);
    FCEUI_Sound(24000);
    FCEUI_SetSoundVolume(150);

    uint64_t fb_hash = 14695981039346656037ULL;
    uint64_t snd_hash = 14695981039346656037ULL;
    uint64_t post_state_hash = 14695981039346656037ULL;
    uint64_t nonzero_px = 0;

    int save_frame = total_frames * 2 / 3;

    for (int f = 0; f < total_frames; f++) {
        fceu_joy = 0;
        if (f >= 40 && f < 46) fceu_joy |= JOY_START;
        if (f >= 80 && f < 86) fceu_joy |= JOY_START;
        if (f >= 100 && f < 160) fceu_joy |= JOY_RIGHT | ((f & 4) ? JOY_A : 0);

        uint8_t *gfx = NULL;
        int32_t *sound = NULL;
        int32_t ssize = 0;
        FCEUI_Emulate(&gfx, &sound, &ssize, 0);

        if (gfx) {
            if (f < save_frame) {
                fb_hash = fnv1a_update(fb_hash, gfx, 256 * 240);
            } else {
                post_state_hash = fnv1a_update(post_state_hash, gfx, 256 * 240);
            }
            for (int i = 0; i < 256 * 240; i++) {
                if (gfx[i] != 0) nonzero_px++;
            }
        }
        if (sound && ssize > 0) {
            snd_hash = fnv1a_update(snd_hash, sound, (size_t)ssize * sizeof(int32_t));
        }

        /* Exercise savestate save + load round-trip mid-run */
        if (f == save_frame - 1) {
            memset(state_buf, 0xFF, sizeof(state_buf));
            memstream_set_buffer(state_buf, sizeof(state_buf));
            FCEUSS_Save_Mem();
            if (memcmp(state_buf, "FCS", 3) != 0) {
                fprintf(stderr, "Savestate header invalid!\n");
                return 3;
            }
            memstream_set_buffer(state_buf, sizeof(state_buf));
            FCEUSS_Load_Mem();
        }
    }

    printf("%016llx %016llx %016llx %llu\n",
           (unsigned long long)fb_hash,
           (unsigned long long)snd_hash,
           (unsigned long long)post_state_hash,
           (unsigned long long)nonzero_px);

    free(rom);
    return (nonzero_px > 0) ? 0 : 4;
}
