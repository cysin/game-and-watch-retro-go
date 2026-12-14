#ifndef GEN_INTERNAL_H
#define GEN_INTERNAL_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include "gen.h"
#include "gen_xip_format.h"

/* Ensure Genesis CPU symbol & section prefixes are active inside gen_core */
#ifndef C68K_BUS_GENESIS
#define C68K_BUS_GENESIS
#endif
#ifndef CZ80_PREFIX_GENESIS
#define CZ80_PREFIX_GENESIS
#endif
#ifndef CZ80_ENCRYPTED_ROM
#define CZ80_ENCRYPTED_ROM 0
#endif
#ifndef CZ80_FETCH_BITS
#define CZ80_FETCH_BITS 5
#endif

#include "c68k.h"
#include "cz80.h"

/* ================= STM32H7B0 Section Placement Macros ================= */
#ifdef TARGET_GNW
#define GEN_ITCM        __attribute__((section(".itcm_gen")))
#define GEN_DTCM        __attribute__((section(".dtcm_gen")))
#define GEN_FLASH_CONST __attribute__((section(".extflash_emu_data")))
#define GEN_NOINLINE    __attribute__((noinline))
#else
#define GEN_ITCM
#define GEN_DTCM
#define GEN_FLASH_CONST
#define GEN_NOINLINE
#endif

/* ================= Master Timing Constants ================= */
/* NTSC: MCLK = 53,693,175 Hz; 68K = MCLK/7 = 7,670,454 Hz; Z80 = MCLK/15 = 3,579,545 Hz
 * PAL:  MCLK = 53,203,424 Hz; 68K = MCLK/7 = 7,600,489 Hz; Z80 = MCLK/15 = 3,546,895 Hz
 * 3420 master cycles/line = 488.57 68K cycles/line = 228 Z80 cycles/line */
#define GEN_M68K_CYCLES_LINE 488
#define GEN_Z80_CYCLES_LINE  228
#define GEN_LINES_NTSC       262
#define GEN_LINES_PAL        313
#define GEN_VINT_LAG_CYCLES  112

/* ================= Paged LZ4-HC ROM Cache ================= */
#define GEN_CACHE_SLOTS      24u   /* 24 x 16,400 B = 393,600 B in AXI RAM_EMU */
#define GEN_MAX_ROM_PAGES    512u  /* Up to 8 MB ROMs (SSF2 banking) */
#define GEN_MAX_CHEATS       16u

/* ================= VDP State ================= */
#define VDP_SAT_MAX          80u
#define VDP_LINE_SPR_MAX     20u

/* HighLnSpr per-line flags (stored in high_ln_spr[y][0]) */
#define SPRL_HAVE_HI         0x80u
#define SPRL_HAVE_LO         0x40u
#define SPRL_MAY_HAVE_OP     0x20u
#define SPRL_LO_ABOVE_HI     0x10u
#define SPRL_HAVE_MASK0      0x08u
#define SPRL_TILE_OVFL       0x04u

/* VDP status register bits */
#define VDP_SR_PAL           0x0001u
#define VDP_SR_DMA           0x0002u
#define VDP_SR_HB            0x0004u
#define VDP_SR_VB            0x0008u
#define VDP_SR_ODD           0x0010u
#define VDP_SR_COLL          0x0020u
#define VDP_SR_SOVR          0x0040u
#define VDP_SR_F             0x0080u
#define VDP_SR_FIFO_FULL     0x0100u
#define VDP_SR_FIFO_EMPTY    0x0200u

/* VDP dirty flags */
#define VDP_DIRTY_PAL        (1u << 0)
#define VDP_DIRTY_SPRITES    (1u << 1)
#define VDP_DIRTY_SYNC       (1u << 2)

typedef struct {
    uint8_t  reg[32];
    uint16_t cram[64];         /* 9-bit BGR stored as raw VDP 0000BBB0GGG0RRR0 */
    uint16_t vsram[40];        /* 40 x 10-bit vertical scroll words */
    uint16_t high_pal[256];    /* RGB565 LUT: [0..63] normal, [64..127] hi, [128..191] sh, [192..255] norm */

    /* Port & Command State */
    uint32_t addr;             /* Current 16-bit VDP address */
    uint8_t  type;             /* Command code (0..15) */
    uint8_t  pending;          /* Second control word pending */
    uint16_t pending_hi;       /* First word of 32-bit control command */
    uint16_t status;           /* VDP status register */
    uint16_t read_buf;         /* Prefetched data port word */
    uint16_t hv_latch;         /* Latched HV counter (reg0 bit 1) */

    /* DMA / FIFO timing */
    uint8_t  dma_fill_pending; /* Waiting for data write to start DMA Fill */
    uint8_t  dma_mode;         /* 0=none, 1=68k, 2=fill, 3=copy */
    uint16_t dma_len;
    uint32_t dma_src;
    int32_t  fifo_total;       /* Pending FIFO slot cost */
    int32_t  dma_end_cyc;      /* Master 68K cycle when current BG DMA completes */

    /* Interrupt & scanline tracking */
    int16_t  hint_cnt;         /* H-Int down-counter */
    uint8_t  irq_pending;      /* bit 4 = H-Int (level 4), bit 6 = V-Int (level 6) */
    uint8_t  dirty;            /* VDP_DIRTY_* */
    int16_t  rendered_line;    /* Last scanline caught up to (-1 at frame start) */
    uint8_t  interlace_field;  /* 0/1 odd frame bit in interlace mode */
    uint8_t  pad0;

    /* SAT Cache & Parsed Line Sprites (DTCM hot) */
    uint16_t sat_cache[512];   /* 128 x 4 words = 1 KB mirror of SAT */
    uint8_t  spr_x_lo[VDP_SAT_MAX];
    int16_t  spr_x[VDP_SAT_MAX];
    int16_t  spr_y[VDP_SAT_MAX];
    uint16_t spr_attr[VDP_SAT_MAX];
    uint8_t  spr_w[VDP_SAT_MAX]; /* tiles (1..4) */
    uint8_t  spr_h[VDP_SAT_MAX]; /* pixels (8..32) */
    uint8_t  spr_count;
    uint8_t  pad1;
    /* Per-scanline sprite index list: [y][0]=flags, [y][1]=count, [y][2..21]=spr idx */
    uint8_t  line_spr[240][22];
} gen_vdp_t;

/* ================= YM2612 FM + DAC State ================= */
typedef struct {
    uint32_t phase;            /* 10.10 fixed-point phase accumulator */
    uint32_t incr;             /* Phase increment per sample */
    int32_t  eg_out;           /* 10-bit envelope attenuation (0..1023, <<2 for LUT) */
    uint16_t tl;               /* Total level (0..127 << 3) */
    uint8_t  eg_state;         /* 0=OFF, 1=REL, 2=SUS, 3=DEC, 4=ATT */
    uint8_t  ar, dr, sr, rr;   /* Raw rates */
    uint8_t  sl;               /* Sustain level (0..1023 >> 5) */
    uint8_t  ksr_shift;        /* 3 - ks */
    uint8_t  ksr;              /* Key-scale rate (0..31) */
    uint8_t  mul;              /* Frequency multiplier (0..15) */
    uint8_t  dt;               /* Detune (0..7) */
    uint8_t  am_on;            /* LFO AM sensitivity enable */
    uint8_t  ssg_eg;           /* SSG-EG register (bits 3..0) */
    uint8_t  ssg_inv;          /* Current SSG-EG inversion flag */
    uint8_t  key_on;           /* Key-on state */
    uint8_t  pad;
} ym_slot_t;

typedef struct {
    ym_slot_t slot[4];         /* S1(0), S3(1), S2(2), S4(3) or hardware order 0,1,2,3 */
    int32_t   op1_out[2];      /* Previous 2 OP1 outputs for self-feedback */
    int32_t   mem_val;         /* Delayed operator value for algos 3/4/5 */
    uint16_t  fnum;            /* 11-bit F-Number */
    uint8_t   block;           /* 3-bit octave block */
    uint8_t   keycode;         /* 5-bit keycode */
    uint8_t   algo;            /* Algorithm 0..7 */
    uint8_t   fb;              /* Feedback shift (0=off, else 9-fb) */
    uint8_t   pms;             /* Phase mod sensitivity (0..7) */
    uint8_t   ams;             /* Amp mod shift (0,1,2,8) */
    uint8_t   pan;             /* bit7=L, bit6=R */
    uint8_t   pad[3];
} ym_ch_t;

typedef struct {
    ym_ch_t  ch[6];
    uint16_t ch3_fnum[3];      /* CH3 special mode per-slot F-Numbers (slots 0,1,2) */
    uint8_t  ch3_block[3];
    uint8_t  ch3_keycode[3];
    uint8_t  regs[512];        /* Full register mirror (0x00..0xFF bank 0 & bank 1) */
    uint8_t  addr_latch[2];    /* Port 0 and Port 1 address latches */
    uint8_t  status;           /* Bit 0=TA, Bit 1=TB, Bit 7=BUSY */
    uint8_t  mode;             /* Reg 0x27 (bits 7:6 = CH3/CSM, bits 5:0 = timers) */
    uint8_t  dac_en;           /* Reg 0x2B bit 7 */
    int16_t  dac_val;          /* Current signed DAC sample (-128..+127 << 6) */
    int16_t  dac_prev;         /* Bessel smoothing previous DAC sample */
    uint8_t  lfo_en;
    uint8_t  lfo_freq;
    uint32_t lfo_cnt;
    uint32_t lfo_step;
    uint8_t  lfo_am;
    int8_t   lfo_pm_idx;
    uint16_t eg_cnt;           /* Global envelope counter (1..4095) */
    uint8_t  eg_sub;           /* 0..2 divide-by-3 prescaler */
    uint8_t  pad0;

    /* Decoupled hardware timers in 68K cycles (exact 144-OPN-tick period) */
    uint16_t ta_load;          /* 10-bit Timer A load */
    uint8_t  tb_load;          /* 8-bit Timer B load */
    uint8_t  pad1;
    int32_t  ta_cnt;           /* Remaining 68K cycles to Timer A overflow */
    int32_t  tb_cnt;           /* Remaining 68K cycles to Timer B overflow */
    int32_t  busy_until;       /* 68K cycle until BUSY clears */

    uint32_t slot_mask;        /* 24-bit active operator mask (skips silent channels!) */
    uint32_t ssg_mask;         /* 24-bit SSG-EG active mask */
    int32_t  mix_lp_prev;      /* Q12 EMA low-pass state */
    int32_t  mix_dc_prev;      /* DC-block filter state */
} gen_ym2612_t;

/* ================= SN76489 PSG State ================= */
typedef struct {
    int32_t  tone_cnt[4];      /* Q8 phase counters (3 tones + noise) */
    uint16_t tone_reg[4];      /* 10-bit frequency dividers (reg[3] = noise ctrl) */
    uint8_t  vol[4];           /* 4-bit attenuation (0=max, 15=off) */
    int8_t   polarity[4];      /* +1 / -1 */
    uint16_t lfsr;             /* 16-bit Sega LFSR (init 0x8000, feedback 0x0009!) */
    uint8_t  latch;            /* Latched channel/type byte */
    uint8_t  pad;
} gen_psg_t;

/* ================= I2C EEPROM State (PicoDrive X24C01/X24C02+) ================= */
typedef struct {
    uint8_t  type;             /* 0=none, 1=24C01, 2=24C02..16, 3=24C64/65 */
    uint8_t  scl_bit;
    uint8_t  sda_in_bit;
    uint8_t  sda_out_bit;
    uint8_t  old_val;
    uint8_t  bit_cnt;
    uint8_t  state;
    uint8_t  rw;
    uint16_t addr;
    uint8_t  data;
    uint8_t  slave;
    uint32_t last_cyc;
} gen_eeprom_t;

/* ================= Live XIP-Safe Cheat Entry ================= */
typedef struct {
    uint32_t addr;             /* 24-bit 68K address */
    uint16_t val;              /* Replacement value (8-bit or 16-bit) */
    uint8_t  is_byte;          /* 1 = 8-bit PAR (:YY), 0 = 16-bit GG/PAR (:YYYY) */
    uint8_t  enabled;
} gen_cheat_t;

/* ================= Top-Level Genesis Machine State ================= */
typedef struct {
    /* ROM source & .mdx metadata */
    const uint8_t         *rom_blob;       /* Raw .md/.bin OR .mdx in ExtFlash */
    uint32_t               rom_blob_size;
    const mdx_page_desc_t *mdx_pages;      /* NULL if raw flat ROM */
    uint32_t               rom_size;       /* Logical 68K ROM size (bytes) */
    uint32_t               num_pages;      /* Logical 16 KB pages */
    uint32_t               sram_start;
    uint32_t               sram_end;
    uint32_t               sram_size;
    uint32_t               crc32;
    uint16_t               cart_flags;     /* MDX_FLAG_* */
    uint8_t                is_mdx;
    uint8_t                is_pal;
    uint8_t                is_jp;
    uint8_t                region_override;
    uint8_t                scale_mode;
    uint8_t                pad_type;
    uint8_t                muted;
    uint8_t                sram_dirty;
    uint16_t               volume_scale;
    char                   title[49];

    /* Runtime M68K/Z80/IO/Mapper state (serialized in SaveState!) */
    uint8_t                z80_busreq;     /* 1 = M68K requested Z80 bus */
    uint8_t                z80_reset;      /* 1 = Z80 held in reset */
    uint16_t               z80_bank;       /* 9-bit Z80->68K bank (bits 23..15) */
    uint8_t                sram_ctrl;      /* $A130F1: bit0=mapped, bit1=readonly */
    uint8_t                ssf2_banks[8];  /* $A130F3..$A130FF 512 KB bank map */
    uint8_t                io_data[3];     /* Port 1, Port 2, Ext data */
    uint8_t                io_ctrl[3];     /* Port 1, Port 2, Ext direction */
    uint8_t                io_tx[3];
    uint8_t                pad_th_phase[2];/* 6-button TH rising-edge counter (0..3) */
    uint32_t               pad_th_timeout[2]; /* 68K cycle when TH phase resets */
    uint32_t               pad_th_latency[2]; /* RC pull-up quirk (Decap Attack) */
    uint16_t               pad_state[2];   /* Current MXYZ SACB RLDU masks */
    uint8_t                tmss[4];        /* "SEGA" */
    uint32_t               frame_m68k_cyc; /* Master 68K cycles elapsed in current frame */
    uint32_t               z80_cyc_done;   /* Z80 cycles executed in current frame */
    uint32_t               z80_bus_steal;  /* Fractional Z80->68K bus stall */
    uint32_t               refresh_frac;   /* Q14 DRAM refresh accumulator */
    uint32_t               aud_ym_pos;     /* Samples rendered in current frame */
    uint32_t               aud_psg_pos;
    uint32_t               aud_frame_len;  /* Target samples for current frame */
    uint32_t               aud_cyc_per_smp;/* Q16 68K cycles per audio sample */

    /* Active frame framebuffer target */
    uint16_t              *fb;
    uint32_t               fb_stride;

    /* LRU Cache metadata */
    int16_t                cache_page_of_slot[GEN_CACHE_SLOTS];
    uint32_t               cache_lru[GEN_CACHE_SLOTS];
    uint32_t               cache_tick;

    /* EEPROM & Cheats */
    gen_eeprom_t           eeprom;
    gen_cheat_t            cheats[GEN_MAX_CHEATS];
    uint8_t                rom_cheat_active;
    uint8_t                wram_cheat_active;
    uint8_t                auto_csum_active;
    uint16_t               auto_csum_val;

    gen_stats_t            stats;
} gen_state_t;

/* ================= Global Memory Instances ================= */
/* Hot DTCM state (<= 40 KB ._dtcm_emu_gen) */
extern GEN_DTCM gen_state_t  g_gen;
extern GEN_DTCM gen_vdp_t    g_vdp;
extern GEN_DTCM gen_ym2612_t g_ym;
extern GEN_DTCM gen_psg_t    g_psg;
extern GEN_DTCM uint8_t      g_gen_zram[8192];

/* Cold / Large AXI RAM_EMU buffers (.overlay_gen_bss) */
extern uint8_t  g_gen_wram[65536];
extern uint8_t  g_gen_vram[65536];
extern uint8_t  g_gen_sram[65536];
extern uint8_t  g_gen_rom_cache[GEN_CACHE_SLOTS][GEN_PAGE_SIZE + GEN_PAGE_GUARD];
extern int16_t  g_gen_aud_ym[1088];
extern int16_t  g_gen_aud_psg[1088];

/* ================= Internal Cross-Module API ================= */
/* gen_mem.c */
bool     gen_mem_init(const uint8_t *blob, uint32_t blob_size);
void     gen_mem_reset(void);
void     gen_mem_rebuild_rom_map(void);
const uint8_t *gen_rom_get_page(uint32_t phys_page);
void     gen_m68k_fetch_miss(c68k_struc *cpu, UINT32 pc);
UINT8    gen_m68k_read8(UINT32 addr);
UINT16   gen_m68k_read16(UINT32 addr);
void     gen_m68k_write8(UINT32 addr, UINT8 val);
void     gen_m68k_write16(UINT32 addr, UINT16 val);
UINT8    gen_z80_read8(UINT32 addr);
void     gen_z80_write8(UINT32 addr, UINT8 val);
void     gen_z80_sync(void);
uint32_t gen_m68k_cycles_now(void);

/* gen_vdp.c */
void     gen_vdp_reset(void);
void     gen_vdp_frame_start(void);
void     gen_vdp_sync(int target_line);
void     gen_vdp_render_line(int line);
uint16_t gen_vdp_ctrl_read(void);
uint16_t gen_vdp_data_read(void);
void     gen_vdp_ctrl_write(uint16_t val);
void     gen_vdp_data_write(uint16_t val);
uint16_t gen_vdp_hv_read(void);
void     gen_vdp_update_irqs(void);
int32_t  gen_vdp_irq_ack(int32_t level);
void     gen_vdp_line_events(int line);
void     gen_vdp_rebuild_palette(void);
void     gen_vdp_rebuild_sat_cache(void);

/* gen_ym2612.c */
void     gen_ym_init_tables(void);
void     gen_ym_reset(void);
void     gen_ym_write(uint32_t port, uint8_t val);
uint8_t  gen_ym_read_status(void);
void     gen_ym_sync_timers(int32_t m68k_cycles);
void     gen_ym_catchup(uint32_t m68k_cyc_in_frame);
void     gen_ym_finish_frame(int16_t *out, uint32_t total_samples);
void     gen_ym_post_load(void);

/* gen_psg.c */
void     gen_psg_reset(void);
void     gen_psg_write(uint8_t val);
void     gen_psg_catchup(uint32_t m68k_cyc_in_frame);
void     gen_psg_finish_frame(int16_t *out, uint32_t total_samples);

/* gen_cheat.c */
bool     gen_cheat_rom_read16(uint32_t addr, uint16_t *out_val);
bool     gen_cheat_rom_read8(uint32_t addr, uint8_t *out_val);
void     gen_cheat_apply_wram(void);
void     gen_cheat_rebuild_rom_maps(void);

/* gen_machine.c */
void     gen_audio_mix_frame(int16_t *out, uint32_t count);

#endif /* GEN_INTERNAL_H */
