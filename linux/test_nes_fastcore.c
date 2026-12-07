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
#include "cheat.h"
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

#ifndef STOCK_RUNNER
extern uint32 fceu_fast_cartbr_mask;
extern uint32 fceu_cheat_page_mask;
extern uint8  fceu_cheat_sub_count;
extern uint8  fceu_read(int32 a);

static int run_cheat_tests(const char *rom_path) {
    FILE *fp = fopen(rom_path, "rb");
    if (!fp) {
        fprintf(stderr, "Cannot open %s\n", rom_path);
        return 2;
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *rom = (uint8_t *)malloc((size_t)sz);
    if (!rom || fread(rom, 1, (size_t)sz, fp) != (size_t)sz) {
        fclose(fp);
        free(rom);
        return 2;
    }
    fclose(fp);

    memset(nes_fb, 0, sizeof(nes_fb));
    XBuf = nes_fb;
    FCEUI_Initialize();
    if (!FCEUI_LoadGame(rom_path, rom, (size_t)sz, NULL)) {
        free(rom);
        return 1;
    }
    PowerNES();
    FCEUI_SetInput(0, SI_GAMEPAD, &fceu_joy, 0);
    FCEUI_DisableFourScore(1);
    FCEUI_Sound(24000);
    FCEUI_SetSoundVolume(150);

    /* Warmup 20 frames */
    for (int f = 0; f < 20; f++) {
        uint8_t *gfx = NULL; int32_t *snd = NULL; int32_t ssize = 0;
        FCEUI_Emulate(&gfx, &snd, &ssize, 0);
    }

    uint32 baseline_fast_mask = fceu_fast_cartbr_mask;

    /* 1. 6-char Game Genie unconditional patch (SXTIEG) */
    uint16 a6 = 0; uint8 v6 = 0; int c6 = 0;
    if (!FCEUI_DecodeGG("SXTIEG", &a6, &v6, &c6) || c6 != -1 || a6 < 0x8000u) {
        fprintf(stderr, "GG6 decode failed\n");
        free(rom);
        return 10;
    }
    uint8 orig6 = fceu_read(a6);
    uint8 orig6_adj = fceu_read(a6 ^ 1u);
    uint8 test_v6 = (uint8)(orig6 ^ 0x3Cu);

    if (!FCEUI_AddCheat(NULL, a6, test_v6, -1, 1)) {
        fprintf(stderr, "AddCheat GG6 failed\n");
        free(rom);
        return 11;
    }
    if (fceu_cheat_sub_count != 1u ||
        ((fceu_cheat_page_mask >> (a6 >> 11)) & 1u) == 0u ||
        ((fceu_fast_cartbr_mask >> (a6 >> 11)) & 1u) != 0u ||
        fceu_read(a6) != test_v6 ||
        fceu_read(a6 ^ 1u) != orig6_adj) {
        fprintf(stderr, "GG6 patch verification failed\n");
        free(rom);
        return 12;
    }

    FCEU_ResetCheats();
    if (fceu_cheat_sub_count != 0u || fceu_cheat_page_mask != 0u ||
        fceu_fast_cartbr_mask != baseline_fast_mask || fceu_read(a6) != orig6) {
        fprintf(stderr, "GG6 reset restoration failed\n");
        free(rom);
        return 13;
    }

    /* 2. 8-char compare-based Game Genie + multiple compare entries on SAME address */
    uint16 a8 = 0; uint8 v8 = 0; int c8 = -1;
    if (!FCEUI_DecodeGG("SUOANXVS", &a8, &v8, &c8) || c8 < 0 || a8 < 0x8000u) {
        fprintf(stderr, "GG8 decode failed\n");
        free(rom);
        return 14;
    }
    uint8 orig8 = fceu_read(a8);
    /* First add mismatching compare -> must leave byte untouched */
    FCEUI_AddCheat(NULL, a8, (uint8)(orig8 ^ 0xAAu), (int)(orig8 ^ 0xFFu), 1);
    if (fceu_read(a8) != orig8) {
        fprintf(stderr, "GG8 mismatch compare unexpectedly patched byte\n");
        free(rom);
        return 15;
    }
    /* Second add matching compare at SAME address -> must patch cleanly */
    uint8 match_v8 = (uint8)(orig8 ^ 0x55u);
    FCEUI_AddCheat(NULL, a8, match_v8, (int)orig8, 1);
    if (fceu_read(a8) != match_v8) {
        fprintf(stderr, "GG8 multi-compare same-addr failed\n");
        free(rom);
        return 16;
    }
    FCEU_ResetCheats();
    if (fceu_read(a8) != orig8 || fceu_fast_cartbr_mask != baseline_fast_mask) {
        fprintf(stderr, "GG8 reset failed\n");
        free(rom);
        return 17;
    }

    /* 3. PAR decoder + Periodic RAM cheats (zero-page + $075A) */
    uint16 ap = 0; uint8 vp = 0; int cp = 0; int tp = 1;
    if (!FCEUI_DecodePAR("00004809", &ap, &vp, &cp, &tp) || ap != 0x0048u || vp != 0x09u || tp != 0) {
        fprintf(stderr, "PAR RAM decode failed\n");
        free(rom);
        return 18;
    }
    FCEUI_AddCheat(NULL, 0x0048u, 0xA5u, -1, 0);
    FCEUI_AddCheat(NULL, 0x075Au, 0x5Au, -1, 0);
    RAM[0x0048u] = 0x11u;
    RAM[0x075Au] = 0x22u;
    FCEU_ApplyPeriodicCheats();
    if (RAM[0x0048u] != 0xA5u || RAM[0x075Au] != 0x5Au) {
        fprintf(stderr, "Periodic RAM cheat failed\n");
        free(rom);
        return 19;
    }
    FCEU_ResetCheats();

    /* 4. 50x live cheat ON/OFF toggle stress test with real emulated frames */
    static const char * const multi_gg[] = { "OXNTVVPK", "AENTNTEA", "TUNVOTIU", "SXTIEG", "SUOANXVS" };
    for (int iter = 0; iter < 50; iter++) {
        FCEU_ResetCheats();
        for (size_t j = 0; j < sizeof(multi_gg) / sizeof(multi_gg[0]); j++) {
            uint16 aa = 0; uint8 vv = 0; int cc = -1;
            if (FCEUI_DecodeGG(multi_gg[j], &aa, &vv, &cc)) {
                FCEUI_AddCheat(NULL, aa, vv, cc, 1);
            }
        }
        FCEUI_AddCheat(NULL, 0x0050u, 0x07u, -1, 0);
        for (int f = 0; f < 2; f++) {
            uint8_t *gfx = NULL; int32_t *snd = NULL; int32_t ssize = 0;
            FCEUI_Emulate(&gfx, &snd, &ssize, 0);
        }
        FCEU_ResetCheats();
        if (fceu_cheat_sub_count != 0u || fceu_cheat_page_mask != 0u) {
            fprintf(stderr, "Stress toggle reset failed at iter %d\n", iter);
            free(rom);
            return 20;
        }
        uint8_t *gfx = NULL; int32_t *snd = NULL; int32_t ssize = 0;
        FCEUI_Emulate(&gfx, &snd, &ssize, 0);
    }

    if (fceu_read(a6) != orig6 || fceu_fast_cartbr_mask != baseline_fast_mask) {
        fprintf(stderr, "Post-stress baseline mismatch\n");
        free(rom);
        return 21;
    }

    const char *base = strrchr(rom_path, '/');
    printf("[PASS] CHEATS %s (GG6 + GG8 multi-cmp + RAM/PAR + 50x live toggle)\n", base ? base + 1 : rom_path);
    free(rom);
    return 0;
}
#endif

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s [--test-cheats] <rom.nes> [frames]\n", argv[0]);
        return 2;
    }
#ifndef STOCK_RUNNER
    if (strcmp(argv[1], "--test-cheats") == 0) {
        if (argc < 3) return 2;
        return run_cheat_tests(argv[2]);
    }
#endif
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
