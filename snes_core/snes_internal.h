#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "snes.h"
#include "snes_xip_format.h"

/* Section placement macros for STM32H7B0 Game & Watch vs Host Linux */
#if defined(__arm__) && !defined(SNES_HOST_TEST)
  #define SNES_ITCM   __attribute__((section(".itcm_snes")))
  #define SNES_DTCM   __attribute__((section(".dtcm_snes")))
  #define SNES_AXI
  #define SNES_SRAM4  __attribute__((section(".sram4_snes")))
  #define SNES_NOINLINE __attribute__((noinline))
  static inline int32_t snes_ssat16(int32_t v) {
      int32_t out;
      __asm__ volatile ("ssat %0, #16, %1" : "=r"(out) : "r"(v));
      return out;
  }
#else
  #define SNES_ITCM
  #define SNES_DTCM
  #define SNES_AXI
  #define SNES_SRAM4
  #define SNES_NOINLINE
  static inline int32_t snes_ssat16(int32_t v) {
      if (v > 32767) return 32767;
      if (v < -32768) return -32768;
      return v;
  }
#endif

/* Map sentinel pointers (< 0x100 cannot be valid RAM/Flash pointers) */
#define SNES_MAP_OPEN_BUS  ((uint8_t *)(uintptr_t)0)
#define SNES_MAP_PPU       ((uint8_t *)(uintptr_t)1)
#define SNES_MAP_CPU_IO    ((uint8_t *)(uintptr_t)2)
#define SNES_MAP_SRAM      ((uint8_t *)(uintptr_t)3)
#define SNES_MAP_ROM_MISS  ((uint8_t *)(uintptr_t)4)
#define SNES_MAP_CHEAT     ((uint8_t *)(uintptr_t)5)
#define SNES_MAP_IS_SPECIAL(p) ((uintptr_t)(p) < 0x100u)

/* Master clock timing constants (NTSC / PAL) */
#define SNES_LINE_CYCLES     1364   /* Master clocks per scanline */
#define SNES_HBLANK_START    1096   /* Master clock where HBlank starts (~dot 274) */
#define SNES_HDMA_CYCLE      1104   /* Master clock where HDMA triggers (~dot 276) */
#define SNES_DRAM_REFRESH    538    /* DRAM refresh cycle (~dot 134, 40 master clocks) */
#define SNES_NTSC_LINES      262
#define SNES_PAL_LINES       312

/* SPC700 clock ratio: 1,024,000 Hz vs master 21,477,272 Hz (NTSC) / 21,281,370 Hz (PAL).
 * Fixed-point scale: spc_cycles = (master_cycles * spc_ratio_fp) >> 16
 *   NTSC: 1024000 / 21477272 * 65536 = 3124.53 -> use 32-bit numerator/denominator accumulator!
 * Using exact integer ratio:
 *   Per 1364-cycle scanline: NTSC = 65.036 SPC cycles (1024000 / 15734.265 = 65.081);
 *   Let's use exact accumulator: spc_acc += master_delta * 1024000; while >= master_hz...
 *   Even faster (1 multiply + shift, 0.002% accurate):
 *     NTSC: 1024000 / 21477272 * 2^20 = 49992 (actually 32040*32 = 1025280 -> 50055)
 *     PAL:  1024000 / 21281370 * 2^20 = 50452
 */
#define SNES_SPC_RATIO_NTSC  50055u  /* >> 20 gives 1.02528 MHz (matches 32,040 Hz hardware) */
#define SNES_SPC_RATIO_PAL   50452u

/* 65C816 status flags */
#define CPU_FLAG_C  0x01u
#define CPU_FLAG_Z  0x02u
#define CPU_FLAG_I  0x04u
#define CPU_FLAG_D  0x08u
#define CPU_FLAG_X  0x10u
#define CPU_FLAG_M  0x20u
#define CPU_FLAG_V  0x40u
#define CPU_FLAG_N  0x80u

/* ================= 65C816 CPU State ================= */
typedef struct {
    uint16_t a;          /* Full 16-bit accumulator C (B:A) */
    uint16_t x;
    uint16_t y;
    uint16_t s;          /* Stack pointer */
    uint16_t d;          /* Direct page register */
    uint16_t pc;         /* Program counter (16-bit within PBR) */
    uint8_t  pbr;        /* Program bank register */
    uint8_t  dbr;        /* Data bank register */
    uint8_t  p;          /* Processor status flags */
    uint8_t  e;          /* Emulation mode (1=6502, 0=native 65816) */
    uint8_t  mdr;        /* Memory Data Register (open bus) */
    uint8_t  waiting;    /* 1=WAI, 2=STP */

    uint8_t  nmi_pending;
    uint8_t  irq_line;
    uint8_t  nmi_flag;   /* $4210 bit 7 */
    uint8_t  irq_flag;   /* $4211 bit 7 */

    /* CPU hardware I/O registers ($4200-$421F) */
    uint8_t  nmitimen;   /* $4200 */
    uint8_t  wrio;       /* $4201 */
    uint8_t  wrmpya;     /* $4202 */
    uint8_t  wrmpyb;     /* $4203 */
    uint16_t wrdiva;     /* $4204-$4205 */
    uint8_t  wrdivb;     /* $4206 */
    uint16_t htime;      /* $4207-$4208 */
    uint16_t vtime;      /* $4209-$420A */
    uint8_t  hdmaen;     /* $420C */
    uint8_t  memsel;     /* $420D (FastROM bit 0) */
    uint16_t rddiv;      /* $4214-$4215 */
    uint16_t rdmpy;      /* $4216-$4217 */
    uint32_t wram_addr;  /* $2181-$2183 (17-bit WRAM port) */

    /* Joypad state */
    uint16_t joy_in[2];      /* Live controller inputs */
    uint16_t joy_latch[2];   /* Auto-read latched $4218-$421B */
    uint32_t joy_shift[2];   /* Manual serial shift $4016-$4017 */
    uint8_t  joy_strobe;

    /* Scanline / frame timing */
    int32_t  cycles;         /* Master clocks elapsed on current scanline (0..1364) */
    int32_t  next_event;     /* Next H-event cycle on current scanline */
    uint16_t v_counter;      /* Current scanline 0..261 (or 311 PAL) */
    uint16_t v_total;        /* 262 NTSC or 312 PAL */
    uint8_t  hirq_fired;     /* Per-scanline H/V IRQ edge latch */
    uint8_t  dram_refreshed; /* Per-scanline DRAM refresh latch */
    uint8_t  hdma_done;      /* Per-scanline HDMA latch */
    uint8_t  in_vblank;
    uint8_t  auto_joy_busy;
    uint8_t  pad0;

    /* SPC700 catch-up accumulator */
    uint32_t spc_frac;       /* Fixed-point .20 fractional SPC cycle remainder */
    int32_t  spc_debt;       /* Pending SPC700 cycles to run */
    int32_t  spc_last_cyc;   /* Master cycle on current scanline at last SPC sync */
    uint32_t spc_ratio;      /* SNES_SPC_RATIO_NTSC or PAL */
} snes_cpu_t;

/* ================= DMA / HDMA State ================= */
typedef struct {
    uint8_t  dmap;       /* $43x0 */
    uint8_t  bbad;       /* $43x1 */
    uint16_t a1t;        /* $43x2-$43x3 */
    uint8_t  a1b;        /* $43x4 */
    uint16_t das;        /* $43x5-$43x6 (DMA size / HDMA indirect addr) */
    uint8_t  dasb;       /* $43x7 (HDMA indirect bank) */
    uint16_t a2a;        /* $43x8-$43x9 (HDMA table addr) */
    uint8_t  ntrl;       /* $43xA (HDMA line counter + repeat) */
    uint8_t  unused;     /* $43xB / $43xF */
    uint8_t  hdma_do;    /* HDMA transfer active this line */
    uint8_t  hdma_term;  /* HDMA channel terminated this frame */
} snes_dma_ch_t;

/* ================= PPU State (distilled bsnes ppu-fast) ================= */
typedef struct {
    uint16_t tiledata_addr;  /* VRAM word address */
    uint16_t screen_addr;    /* VRAM word address */
    uint8_t  screen_size;    /* 0=32x32, 1=64x32, 2=32x64, 3=64x64 */
    uint8_t  tile_size;      /* 0=8x8, 1=16x16 */
    uint8_t  mosaic;
    uint8_t  above_en;
    uint8_t  below_en;
    uint8_t  win_above_en;
    uint8_t  win_below_en;
    uint8_t  win1_en;
    uint8_t  win1_inv;
    uint8_t  win2_en;
    uint8_t  win2_inv;
    uint8_t  win_mask_logic; /* 0=OR, 1=AND, 2=XOR, 3=XNOR */
    uint16_t hoffset;
    uint16_t voffset;
} snes_bg_t;

typedef struct {
    uint8_t  x_lo;
    uint8_t  x_hi;
    uint8_t  y;
    uint8_t  tile;
    uint8_t  attr;   /* vhoopppN */
    uint8_t  size;   /* 0=small, 1=large */
} snes_oam_obj_t;

typedef struct {
    /* Display control */
    uint8_t  inidisp;        /* $2100: bit7 force blank, bits3-0 brightness */
    uint8_t  objsel;         /* $2101: sssnnbbb */
    uint16_t oam_addr;       /* $2102-$2103 reload addr (word) */
    uint16_t oam_cur;        /* Current internal byte/word OAM pointer (0..1023) */
    uint8_t  oam_prio;       /* $2103 bit 7 OAM priority rotation */
    uint8_t  oam_latch;
    uint8_t  bgmode;         /* $2105 */
    uint8_t  mosaic;         /* $2106 */
    uint8_t  mosaic_counter;
    uint8_t  mosaic_y;

    snes_bg_t bg[4];
    snes_bg_t obj_cfg;       /* Uses above/below/win flags */

    /* VRAM access ($2115-$2119, $2139-$213A) */
    uint8_t  vmain;          /* $2115 */
    uint16_t vmaddr;         /* $2116-$2117 (word address) */
    uint16_t vram_prefetch;

    /* Mode 7 ($211A-$2120) */
    uint8_t  m7sel;          /* $211A */
    int16_t  m7a, m7b, m7c, m7d;
    int16_t  m7x, m7y;
    int16_t  m7hofs, m7vofs;
    uint8_t  m7_latch;
    uint8_t  bgofs_latch;
    uint8_t  bghofs_latch;
    int32_t  mpy_result;     /* Signed 16x8 M7A * (M7B>>8) -> $2134-$2136 */

    /* CGRAM ($2121-$2122, $213B) */
    uint16_t cgaddr;         /* Byte address 0..511 */
    uint8_t  cg_latch;
    uint8_t  cgram_dirty;

    /* Windows ($2123-$212F) */
    uint8_t  w12sel, w34sel, wobjsel;
    uint8_t  wh0, wh1, wh2, wh3;
    uint8_t  wbglog, wobjlog;
    uint8_t  tm, ts, tmw, tsw;

    /* Color math ($2130-$2133) */
    uint8_t  cgwsel;         /* $2130 */
    uint8_t  cgadsub;        /* $2131 */
    uint16_t fixed_color;    /* $2132 BGR555 */
    uint8_t  setini;         /* $2133 (overscan 239 lines, pseudo-hires, extbg) */
    uint8_t  col_win1_en, col_win1_inv, col_win2_en, col_win2_inv, col_win_logic;

    /* Counters & status ($2137, $213C-$213F) */
    uint16_t ophct, opvct;
    uint8_t  ophct_flip, opvct_flip;
    uint8_t  stat77, stat78;
    uint8_t  ppu1_mdr, ppu2_mdr;
    uint8_t  obj_range_over, obj_time_over;
    uint8_t  interlace_field;
    uint8_t  vdisp;          /* 224 or 239 */

    /* Palette & OAM */
    uint16_t cgram[256];     /* Raw 15-bit BGR555 */
    uint16_t cgram565[256];  /* Brightness-premultiplied RGB565 LUT */
    uint8_t  oam_raw[544];   /* Raw 512 + 32 bytes OAM */
    uint8_t  bright_tbl[32]; /* 5-bit channel scaled by current brightness (0..31) */
} snes_ppu_t;

/* Single-scanline PPU scratch buffers (kept in 0-wait DTCM!)
 * Packed pixel format in above[] / below[]:
 *   bit [31:28] = priority (0..12)
 *   bit [27]    = 1 (sentinel so strict '>' on (prio<<28) == (new_prio > old_prio))
 *   bit [26:24] = source layer ID (0..6)
 *   bit [15:0]  = color (pre-multiplied RGB565 if !need_math, else raw BGR555) */
typedef struct {
    uint32_t above[256];
    uint32_t below[256];
    uint8_t  win_buf[256];
    uint16_t line565[256];
} snes_linebuf_t;

/* ================= SPC700 SMP State ================= */
typedef struct {
    uint8_t  a, x, y, sp, psw;
    uint16_t pc;
    uint8_t  control;        /* $F1: IPL ROM enable + timer enables */
    uint8_t  dsp_addr;       /* $F2 */
    uint8_t  cpu_to_smp[4];  /* Written by 65816 $2140-$2143, read by SPC $F4-$F7 */
    uint8_t  smp_to_cpu[4];  /* Written by SPC $F4-$F7, read by 65816 $2140-$2143 */
    uint8_t  aux_io[2];      /* $F8-$F9 RAM-like registers */

    /* 3 Hardware Timers (T0/T1 = 8 kHz / 128 cyc; T2 = 64 kHz / 16 cyc) */
    uint8_t  t_target[3];    /* $FA-$FC */
    uint8_t  t_out[3];       /* $FD-$FF (4-bit counter, cleared on read) */
    uint8_t  t_stage2[3];    /* Internal divider counter matching target */
    uint16_t t_div_8k;       /* 0..127 cycle divider for T0/T1 */
    uint16_t t_div_64k;      /* 0..15 cycle divider for T2 */
    uint8_t  halted;         /* SLEEP / STOP */
    uint8_t  pad;
} snes_smp_t;

/* ================= S-DSP State (Sample-Accurate blargg Integer DSP) ================= */
#define SNES_DSP_VOICES 8

typedef struct {
    int16_t  buf[12];        /* Ring of 12 decoded BRR samples (for 4-pt Gaussian) */
    uint8_t  buf_pos;        /* Write position (0..11) */
    uint8_t  brr_offset;     /* Byte offset within 9-byte BRR block (1..8) */
    uint8_t  brr_hdr;        /* Current BRR block header byte */
    uint8_t  env_mode;       /* 0=release, 1=attack, 2=decay, 3=sustain */
    uint16_t brr_addr;       /* Current BRR block address in ARAM */
    uint16_t interp_pos;     /* 16-bit fractional Gaussian phase (bits 14..12 = sample step, 11..4 = gauss idx) */
    int16_t  env;            /* 11-bit envelope 0..0x7FF */
    int16_t  hidden_env;     /* For bent-line GAIN */
    int16_t  out_sample;     /* Last voice output (for Pitch Modulation of voice+1) */
    int16_t  aa_p0;          /* Previous-2 32 kHz half-step sample for [1,3,3,1]/8 AA filter */
    int16_t  aa_p1;          /* Previous-1 32 kHz half-step sample for [1,3,3,1]/8 AA filter */
    uint8_t  key_on_delay;   /* Delay ticks after KON */
    uint8_t  active;         /* Voice producing sound */
} snes_dsp_voice_t;

typedef struct {
    uint8_t  regs[128];
    snes_dsp_voice_t v[SNES_DSP_VOICES];
    int16_t  echo_hist[8][2]; /* 8-tap FIR history ring (L/R) */
    uint8_t  echo_hist_pos;
    uint8_t  echo_disabled;
    uint16_t echo_offset;     /* Current byte offset in ARAM echo ring */
    uint16_t echo_length;     /* Echo ring byte length (0..30720) */
    uint16_t noise_lfsr;      /* 15-bit noise generator (init 0x4000) */
    uint16_t counter;         /* Global envelope/noise rate counter (0..30719) */
    uint8_t  kon_latch;
    uint8_t  kof_latch;
    uint8_t  audio_mode;      /* SNES_AUDIO_32K or SNES_AUDIO_16K */
    uint8_t  muted;           /* Zero-Decode Mute flag */
    uint16_t volume_scale;    /* 0..255 master speaker volume multiplier */
} snes_dsp_t;

/* ================= .snesx 8 KB Block Cache Directory ================= */
#define SNES_CACHE_SLOTS       32u
#define SNES_CACHE_MAX_PAGES   8u
#define SNES_MAX_ROM_BLOCKS    1024u /* Up to 8 MB ROM */

typedef struct {
    uint16_t blk_id;                          /* 0xFFFF = empty */
    uint8_t  mapped_count;                    /* 0xFF = overflowed > 8 pages */
    uint8_t  pad;
    uint32_t last_use;
    uint16_t mapped_pages[SNES_CACHE_MAX_PAGES];
} snes_cache_slot_t;

typedef struct {
    snes_cache_slot_t slots[SNES_CACHE_SLOTS];
    uint32_t          tick;
    int8_t            blk_to_slot[SNES_MAX_ROM_BLOCKS]; /* -1 = uncached */
} snes_cache_dir_t;

/* ================= XIP-Safe Cheat Engine State ================= */
#define SNES_CHEAT_MAX_PATCHES  64u
#define SNES_CHEAT_SHADOW_SLOTS 4u

typedef struct {
    uint32_t addr;         /* 24-bit SNES address */
    uint8_t  val;          /* Replacement byte */
    uint8_t  cmp;          /* Compare byte (when has_cmp=1) */
    uint8_t  has_cmp;
    uint8_t  cheat_idx;    /* Parent cheat index 0..31 */
} snes_cheat_patch_t;

typedef struct {
    uint16_t half_blk;     /* 4 KB ROM half-block index, 0xFFFF = unused */
    uint16_t active_mask;  /* Unused pad */
} snes_cheat_shadow_t;

typedef struct {
    uint32_t            enabled_mask;
    uint8_t             patch_count;
    uint8_t             has_rom_cheats;
    uint8_t             has_slow_rom_cheats;
    uint8_t             pad;
    snes_cheat_patch_t  patches[SNES_CHEAT_MAX_PATCHES];
    snes_cheat_shadow_t shadows[SNES_CHEAT_SHADOW_SLOTS];
} snes_cheat_state_t;

/* ================= Global Engine Context ================= */
typedef struct {
    /* ROM metadata (points into read-only XIP Flash or host buffer) */
    const uint8_t  *rom_base;       /* Raw ROM pointer OR .snesx file start */
    const uint32_t *snesx_entries;  /* Block entry table if compressed */
    uint32_t        rom_file_size;
    uint32_t        rom_size;
    uint32_t        rom_mask;       /* Power-of-two or exact size for mirroring */
    uint32_t        sram_size;
    uint32_t        sram_mask;
    uint32_t        block_count;
    uint32_t        crc32;
    uint8_t         map_type;       /* SNES_MAP_LOROM / HIROM / EXHIROM */
    uint8_t         is_pal;
    uint8_t         is_fastrom;
    uint8_t         is_compressed;
    uint8_t         scale_mode;
    uint8_t         sram_dirty;
    char            title[24];

    /* Runtime frame output target */
    uint16_t       *fb;
    uint32_t        fb_stride;

    /* Stats */
    snes_stats_t    stats;
} snes_sys_t;

/* Global instances placed in DTCM / AXI / SRAM4 */
extern SNES_DTCM snes_sys_t         g_snes;
extern SNES_DTCM snes_cpu_t         g_cpu;
extern SNES_DTCM snes_dma_ch_t      g_dma[8];
extern SNES_DTCM snes_ppu_t         g_ppu;
extern SNES_DTCM snes_linebuf_t     g_line;
extern SNES_DTCM snes_smp_t         g_smp;
extern SNES_DTCM snes_dsp_t         g_dsp;
extern SNES_DTCM snes_cheat_state_t g_cheat;
extern SNES_DTCM uint32_t           g_planar_lut[256];
extern SNES_DTCM uint8_t            g_vram_tile_meta[2048];
extern SNES_DTCM int16_t            g_dsp_gauss[512];
typedef struct {
    uint32_t       page;
    const uint8_t *base;
    int32_t        cyc;
} snes_pc_cache_t;

extern SNES_DTCM uint8_t           *g_map[4096];
extern SNES_DTCM uint8_t            g_page_cyc[4096];
extern SNES_DTCM snes_pc_cache_t    g_pc;
extern SNES_DTCM snes_cache_dir_t   g_cache_dir;

/* Large arrays in AXI SRAM (724 KB overlay) */
extern SNES_AXI  uint8_t            g_wram[128 * 1024];
extern SNES_AXI  uint8_t            g_vram[64 * 1024];
extern SNES_AXI  uint32_t           g_vram_4bpp[2048][8];
extern SNES_AXI  uint8_t            g_aram[64 * 1024];
extern SNES_AXI  uint8_t           *g_write_map[4096];
extern SNES_AXI  uint16_t           g_rom_page_blk[4096];
extern SNES_AXI  uint8_t            g_block_cache[SNES_CACHE_SLOTS][SNESX_BLOCK_SIZE];
extern SNES_AXI  uint8_t            g_cheat_pages[SNES_CHEAT_SHADOW_SLOTS][4096];

/* Battery SRAM in SRAM4 (32 KB) */
extern SNES_SRAM4 uint8_t           g_sram[32 * 1024];

/* ================= Internal Module Interfaces ================= */
/* Memory & Bus (snes_mem.c) */
bool     snes_mem_init(const uint8_t *rom_data, uint32_t rom_size);
void     snes_mem_reset_cache(void);
void     snes_mem_rebuild_base_map(void);
uint8_t *snes_mem_fault_rom(uint32_t page);
bool     snes_mem_read_rom_halfblk(uint16_t half_blk, uint8_t *dst4k);
uint8_t  snes_read8_slow(uint32_t addr, uint8_t *p);
void     snes_write8_slow(uint32_t addr, uint8_t val, uint8_t *p);

static inline uint8_t snes_read8(uint32_t addr)
{
    uint32_t page = (addr >> 12) & 0xFFFu;
    uint8_t *p = g_map[page];
    if (!SNES_MAP_IS_SPECIAL(p)) {
        uint8_t v = p[addr & 0x0FFFu];
        g_cpu.mdr = v;
        return v;
    }
    return snes_read8_slow(addr, p);
}

static inline void snes_write8(uint32_t addr, uint8_t val)
{
    g_cpu.mdr = val;
    uint32_t page = (addr >> 12) & 0xFFFu;
    uint8_t *p = g_write_map[page];
    if (!SNES_MAP_IS_SPECIAL(p)) {
        p[addr & 0x0FFFu] = val;
        return;
    }
    snes_write8_slow(addr, val, p);
}

/* CPU (snes_cpu.c) */
void     snes_cpu_reset(void);
void     snes_cpu_rebuild_page_cyc(void);
uint8_t  snes_cpu_io_read(uint16_t addr);
void     snes_cpu_io_write(uint16_t addr, uint8_t val);
void     snes_cpu_run_scanline(void);
void     snes_cpu_update_next_event(void);
void     snes_cpu_trigger_nmi(void);
void     snes_cpu_trigger_irq(void);

/* DMA / HDMA (snes_dma.c) */
void     snes_dma_reset(void);
uint8_t  snes_dma_read(uint16_t addr);
void     snes_dma_write(uint16_t addr, uint8_t val);
void     snes_dma_run(uint8_t mask);
void     snes_hdma_init(void);
void     snes_hdma_run(void);

/* PPU (snes_ppu.c) */
void     snes_ppu_init_luts(void);
void     snes_ppu_reset(void);
uint8_t  snes_ppu_read(uint16_t addr);
void     snes_ppu_write(uint16_t addr, uint8_t val);
void     snes_ppu_render_scanline(uint16_t y);
void     snes_ppu_frame_start(void);
void     snes_ppu_vblank_start(void);
void     snes_ppu_invalidate_oam(void);
void     snes_ppu_invalidate_vram(void);

/* APU: SMP + S-DSP (snes_smp.c, snes_dsp.c) */
void     snes_smp_reset(void);
void     snes_smp_sync(void);
void     snes_smp_catchup(int32_t master_cycles);
uint8_t  snes_smp_port_read(uint8_t port);
void     snes_smp_port_write(uint8_t port, uint8_t val);

void     snes_dsp_reset(void);
uint8_t  snes_dsp_read(uint8_t reg);
void     snes_dsp_write(uint8_t reg, uint8_t val);
void     snes_dsp_render(int16_t *out, uint32_t count);

/* Cheats (snes_cheat.c) */
void     snes_cheat_apply_ram(void);
uint8_t  snes_cheat_read_slow(uint32_t addr);
void     snes_cheat_rebuild_rom_maps(void);
