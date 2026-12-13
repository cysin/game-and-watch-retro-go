/*
 * YM2610 (OPNB) Ultra-Fast DTCM-LUT Channel-Major Native-Mono Core @ 18,000 Hz (STM32H7B0 / Neo Geo MVS)
 *
 * Derived from J. Burczynski / T. Satoh / NJEMU ym2610.c, deeply optimized for Cortex-M7:
 *   - 18,000 Hz exact PLL2 rate (300 samples/frame, matching ADPCM-A native 18.5 kHz, -25% audio CPU!)
 *   - 128 KB lfo_pm_table & 16 KB fn_table eliminated; 13.3 KB tl_tab compressed to bit-exact 512 B base
 *   - All hot LUTs (tl_base, sin_tab, jedi_table, ssg_vol = 4.2 KB) & 32B/ch V-ROM prefetch in 0-wait DTCM
 *   - Channel-major mixing into 512 B DTCM mix_buf (zero ARM register spilling across 14 channels!)
 *   - Integer 4 MHz Z80-cycle Timer A/B (zero floats, zero math.h!)
 *   - Safe Zero-Decode Mute (ym2610_advance_muted) maintains ADPCM-A/B EOS flags with 0 V-ROM reads
 */

#include <string.h>
#include "ym2610_mono.h"
#include "ym2610_luts.h"

#ifdef TARGET_GNW
#define YM_DTCM_VAR __attribute__((section(".dtcm_mvs")))
#define YM_ITCM_FN  __attribute__((section(".itcm_mvs")))
#else
#define YM_DTCM_VAR
#define YM_ITCM_FN
#endif

#define FREQ_SH          16
#define EG_SH            16
#define LFO_SH           24
#define ADPCM_SHIFT      16
#define FREQ_MASK        ((1u << FREQ_SH) - 1u)

#define ENV_BITS         10
#define ENV_LEN          (1u << ENV_BITS)
#define MAX_ATT_INDEX    (ENV_LEN - 1u)
#define MIN_ATT_INDEX    0u

#define EG_ATT           4
#define EG_DEC           3
#define EG_SUS           2
#define EG_REL           1
#define EG_OFF           0

#define SIN_BITS         10
#define SIN_LEN          (1u << SIN_BITS)
#define SIN_MASK         (SIN_LEN - 1u)
#define TL_RES_LEN       256
#define TL_TAB_LEN       (13 * 2 * TL_RES_LEN)
#define ENV_QUIET        (TL_TAB_LEN >> 3)

#define SLOT1            0
#define SLOT2            2
#define SLOT3            1
#define SLOT4            3

#define SSG_STEP         0x8000
#define ADPCMB_DELTA_MAX 24576
#define ADPCMB_DELTA_MIN 127
#define ADPCMB_DELTA_DEF 127
#define ADPCMB_DECODE_MAX  32767
#define ADPCMB_DECODE_MIN -32768

/* 8 MHz YM2610 prescaler 6*24=144 YM ticks = 72 Z80 cycles (4 MHz Z80) */
#define YM_TIMER_Z80_PRESCALE 72

/* ---- Compact const tables (Flash) ---- */
static const uint16_t sl_table[16] = {
    0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448, 992
};

#define RATE_STEPS 8
static const uint8_t eg_inc[19 * RATE_STEPS] = {
    0,1,0,1,0,1,0,1,  0,1,0,1,1,1,0,1,  0,1,1,1,0,1,1,1,  0,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,  1,1,1,2,1,1,1,2,  1,2,1,2,1,2,1,2,  1,2,2,2,1,2,2,2,
    2,2,2,2,2,2,2,2,  2,2,2,4,2,2,2,4,  2,4,2,4,2,4,2,4,  2,4,4,4,2,4,4,4,
    4,4,4,4,4,4,4,4,  4,4,4,8,4,4,4,8,  4,8,4,8,4,8,4,8,  4,8,8,8,4,8,8,8,
    8,8,8,8,8,8,8,8,  16,16,16,16,16,16,16,16,  0,0,0,0,0,0,0,0
};

#define O(a) ((a) * RATE_STEPS)
static const uint8_t eg_rate_select[128] = {
    O(18),O(18),O(18),O(18),O(18),O(18),O(18),O(18), O(18),O(18),O(18),O(18),O(18),O(18),O(18),O(18),
    O(18),O(18),O(18),O(18),O(18),O(18),O(18),O(18), O(18),O(18),O(18),O(18),O(18),O(18),O(18),O(18),
    O(0),O(1),O(2),O(3), O(0),O(1),O(2),O(3), O(0),O(1),O(2),O(3), O(0),O(1),O(2),O(3),
    O(0),O(1),O(2),O(3), O(0),O(1),O(2),O(3), O(0),O(1),O(2),O(3), O(0),O(1),O(2),O(3),
    O(0),O(1),O(2),O(3), O(0),O(1),O(2),O(3), O(0),O(1),O(2),O(3), O(0),O(1),O(2),O(3),
    O(4),O(5),O(6),O(7), O(8),O(9),O(10),O(11), O(12),O(13),O(14),O(15), O(16),O(16),O(16),O(16),
    O(16),O(16),O(16),O(16),O(16),O(16),O(16),O(16), O(16),O(16),O(16),O(16),O(16),O(16),O(16),O(16),
    O(16),O(16),O(16),O(16),O(16),O(16),O(16),O(16), O(16),O(16),O(16),O(16),O(16),O(16),O(16),O(16)
};
#undef O

static const uint8_t eg_rate_shift[128] = {
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    11,11,11,11, 10,10,10,10, 9,9,9,9, 8,8,8,8, 7,7,7,7, 6,6,6,6,
    5,5,5,5, 4,4,4,4, 3,3,3,3, 2,2,2,2, 1,1,1,1, 0,0,0,0,
    0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0,
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0
};

static const uint8_t opn_fktable[16] = { 0,0,0,0,0,0,0,1,2,3,3,3,3,3,3,3 };
static const uint8_t lfo_ams_depth_shift[4] = { 8, 3, 1, 0 };

static const uint8_t lfo_pm_output[56][8] = {
    {0,0,0,0,0,0,0,0},{0,0,0,0,0,0,0,0},{0,0,0,0,0,0,0,0},{0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0},{0,0,0,0,0,0,0,0},{0,0,0,0,0,0,0,0},{0,0,0,0,1,1,1,1},
    {0,0,0,0,0,0,0,0},{0,0,0,0,0,0,0,0},{0,0,0,0,0,0,0,0},{0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0},{0,0,0,0,0,0,0,0},{0,0,0,0,1,1,1,1},{0,0,1,1,2,2,2,3},
    {0,0,0,0,0,0,0,0},{0,0,0,0,0,0,0,0},{0,0,0,0,0,0,0,0},{0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,1},{0,0,0,0,1,1,1,1},{0,0,1,1,2,2,2,3},{0,0,2,3,4,4,5,6},
    {0,0,0,0,0,0,0,0},{0,0,0,0,0,0,0,0},{0,0,0,0,0,0,1,1},{0,0,0,0,1,1,1,1},
    {0,0,0,1,1,1,1,2},{0,0,1,1,2,2,2,3},{0,0,2,3,4,4,5,6},{0,0,4,6,8,8,10,12},
    {0,0,0,0,0,0,0,0},{0,0,0,0,1,1,1,1},{0,0,0,1,1,1,2,2},{0,0,1,1,2,2,3,3},
    {0,0,1,2,2,2,3,4},{0,0,2,3,4,4,5,6},{0,0,4,6,8,8,10,12},{0,0,8,12,16,16,20,24},
    {0,0,0,0,0,0,0,0},{0,0,0,0,2,2,2,2},{0,0,0,2,2,2,4,4},{0,0,2,2,4,4,6,6},
    {0,0,2,4,4,4,6,8},{0,0,4,6,8,8,10,12},{0,0,8,12,16,16,20,24},{0,0,16,24,32,32,40,48},
    {0,0,0,0,0,0,0,0},{0,0,0,0,4,4,4,4},{0,0,0,4,4,4,8,8},{0,0,4,4,8,8,12,12},
    {0,0,4,8,8,8,12,16},{0,0,8,12,16,16,20,24},{0,0,16,24,32,32,40,48},{0,0,32,48,64,64,80,96},
};

static const int16_t adpcma_step_inc[8] = { -16, -16, -16, -16, 32, 80, 112, 144 };
static const int8_t adpcmb_dec1[16]    = { 1,3,5,7,9,11,13,15,-1,-3,-5,-7,-9,-11,-13,-15 };
static const uint8_t adpcmb_dec2[16]   = { 57,57,57,57,77,102,128,153,57,57,57,57,77,102,128,153 };

/* ---- Compact DTCM state (~3.0 KB total!) ---- */
typedef struct {
    uint32_t phase;
    uint32_t incr;
    int32_t  volume;
    uint32_t vol_out;
    uint32_t tl;
    uint16_t sl;
    uint8_t  dt_idx;
    uint8_t  mul;
    uint8_t  ksr_shift;
    uint8_t  ksr;
    uint8_t  ar, d1r, d2r, rr;
    uint8_t  eg_sh_ar, eg_sel_ar;
    uint8_t  eg_sh_d1r, eg_sel_d1r;
    uint8_t  eg_sh_d2r, eg_sel_d2r;
    uint8_t  eg_sh_rr, eg_sel_rr;
    uint8_t  state;
    uint8_t  key;
    uint8_t  ssg, ssgn;
    uint8_t  am_en;
    uint8_t  pad[3];
} fm_slot_t;

typedef struct {
    fm_slot_t slot[4];
    int32_t   op1_out[2];
    int32_t   mem_val;
    uint32_t  fc;
    uint16_t  block_fnum;
    uint8_t   kcode;
    uint8_t   algo;
    uint8_t   fb;
    uint8_t   pms;
    uint8_t   ams;
    uint8_t   pan_en; /* 1 if L or R enabled */
} fm_ch_t;

typedef struct {
    uint8_t  flag;
    uint8_t  flag_mask;
    uint8_t  now_data;
    uint8_t  il;
    uint8_t  vol_mul;
    uint8_t  vol_shift;
    uint8_t  pan_en;
    uint8_t  pad;
    uint32_t start;
    uint32_t end;
    uint32_t now_addr;
    uint32_t now_step;
    int32_t  acc;
    int32_t  step_idx;
    int32_t  out;
} adpcma_ch_t;

typedef struct {
    uint8_t  portstate;
    uint8_t  now_data;
    uint8_t  eos_mask;
    uint8_t  pan_en;
    uint32_t start;
    uint32_t end;
    uint32_t now_addr;
    uint32_t now_step;
    uint32_t step;
    uint16_t delta;
    uint16_t pad;
    int32_t  volume;
    int32_t  acc;
    int32_t  prev_acc;
    int32_t  adpcmd;
    int32_t  adpcml;
} adpcmb_ch_t;

typedef struct {
    int32_t  period[3];
    int32_t  count[3];
    int32_t  period_n, count_n;
    int32_t  period_e, count_e;
    int32_t  vol[3];
    int32_t  vol_e;
    int32_t  count_env;
    uint32_t rng;
    uint8_t  output[3];
    uint8_t  output_n;
    uint8_t  envelope[3];
    uint8_t  hold, alternate, attack, holding;
    uint8_t  pad;
} ssg_state_t;

typedef struct {
    uint8_t     regs[512];
    fm_ch_t     ch[4]; /* indices 0,1,2,3 correspond to YM2610 channels 1,2,4,5 */
    uint32_t    sl3_fc[3];
    uint16_t    sl3_bfn[3];
    uint8_t     sl3_kcode[3];
    uint8_t     sl3_fn_h;

    uint32_t    eg_timer;
    uint32_t    eg_cnt;
    uint32_t    lfo_cnt;
    uint32_t    lfo_inc;

    int32_t     ta_cnt;    /* Remaining Z80 cycles until Timer A overflow (0 = stopped) */
    int32_t     tb_cnt;    /* Remaining Z80 cycles until Timer B overflow (0 = stopped) */
    uint16_t    ta;
    uint8_t     tb;
    uint8_t     mode;
    uint8_t     status;
    uint8_t     irq;
    uint8_t     address;
    uint8_t     addr_a1;
    uint8_t     fn_h;
    uint8_t     adpcma_tl;
    uint8_t     eos_status;
    uint8_t     pad0;

    ssg_state_t ssg;
    adpcma_ch_t adpcma[6];
    adpcmb_ch_t adpcmb;
} ym2610_state_t;

static ym2610_state_t ym YM_DTCM_VAR;

/* Non-serialized 0-wait DTCM hot LUTs, channel-major mix buffer, & 32B/ch V-ROM prefetch cache */
#define YM_MIX_CHUNK 128
static uint16_t dt_tl_base[256]    YM_DTCM_VAR;
static uint16_t dt_sin_tab[1024]   YM_DTCM_VAR;
static int16_t  dt_jedi_table[784] YM_DTCM_VAR;
static uint16_t dt_ssg_vol[32]     YM_DTCM_VAR;
static int32_t  dt_mix_buf[YM_MIX_CHUNK] YM_DTCM_VAR;

typedef struct {
    uint32_t base; /* 32-byte aligned V-ROM byte offset, 0xffffffffu = invalid */
    uint8_t  buf[32] __attribute__((aligned(4)));
} ym_vcache_t;

static ym_vcache_t dt_vcache_a[6]  YM_DTCM_VAR;
static ym_vcache_t dt_vcache_b     YM_DTCM_VAR;

static void ym_vcache_invalidate(void)
{
    for (int c = 0; c < 6; c++) dt_vcache_a[c].base = 0xffffffffu;
    dt_vcache_b.base = 0xffffffffu;
}

/* Non-serialized ROM pointers & IRQ callback */
static const uint8_t  *g_vrom_a;
static uint32_t        g_vrom_a_stored;
static uint32_t        g_vrom_a_logical;
static uint8_t         g_vrom_a_pad;
static const uint8_t  *g_vrom_b;
static uint32_t        g_vrom_b_stored;
static uint32_t        g_vrom_b_logical;
static uint8_t         g_vrom_b_pad;
static ym2610_irq_cb_t g_irq_cb;

static inline uint8_t read_vrom_a_slow(uint32_t byte_addr)
{
    if (!g_vrom_a || !g_vrom_a_logical) return 0u;
    if (byte_addr >= g_vrom_a_logical) byte_addr %= g_vrom_a_logical;
    return (byte_addr < g_vrom_a_stored) ? g_vrom_a[byte_addr] : g_vrom_a_pad;
}

static inline uint8_t read_vrom_b_slow(uint32_t byte_addr)
{
    if (!g_vrom_b || !g_vrom_b_logical) return 0u;
    if (byte_addr >= g_vrom_b_logical) byte_addr %= g_vrom_b_logical;
    return (byte_addr < g_vrom_b_stored) ? g_vrom_b[byte_addr] : g_vrom_b_pad;
}

static YM_ITCM_FN __attribute__((noinline))
uint8_t vcache_fill_a(ym_vcache_t *vc, uint32_t byte_addr)
{
    uint32_t base = byte_addr & ~31u;
    if (__builtin_expect(g_vrom_a && base + 32u <= g_vrom_a_stored, 1)) {
        vc->base = base;
        const uint8_t *src8 = g_vrom_a + base;
        if (__builtin_expect(((uintptr_t)src8 & 3u) == 0u, 1)) {
            const uint32_t *s32 = (const uint32_t *)src8;
            uint32_t *d32 = (uint32_t *)vc->buf;
            d32[0] = s32[0]; d32[1] = s32[1]; d32[2] = s32[2]; d32[3] = s32[3];
            d32[4] = s32[4]; d32[5] = s32[5]; d32[6] = s32[6]; d32[7] = s32[7];
        } else {
            for (int k = 0; k < 32; k++) vc->buf[k] = src8[k];
        }
        return vc->buf[byte_addr & 31u];
    }
    return read_vrom_a_slow(byte_addr);
}

static YM_ITCM_FN __attribute__((noinline))
uint8_t vcache_fill_b(ym_vcache_t *vc, uint32_t byte_addr)
{
    uint32_t base = byte_addr & ~31u;
    if (__builtin_expect(g_vrom_b && base + 32u <= g_vrom_b_stored, 1)) {
        vc->base = base;
        const uint8_t *src8 = g_vrom_b + base;
        if (__builtin_expect(((uintptr_t)src8 & 3u) == 0u, 1)) {
            const uint32_t *s32 = (const uint32_t *)src8;
            uint32_t *d32 = (uint32_t *)vc->buf;
            d32[0] = s32[0]; d32[1] = s32[1]; d32[2] = s32[2]; d32[3] = s32[3];
            d32[4] = s32[4]; d32[5] = s32[5]; d32[6] = s32[6]; d32[7] = s32[7];
        } else {
            for (int k = 0; k < 32; k++) vc->buf[k] = src8[k];
        }
        return vc->buf[byte_addr & 31u];
    }
    return read_vrom_b_slow(byte_addr);
}

static inline uint8_t vcache_read_a(ym_vcache_t *vc, uint32_t byte_addr)
{
    if (__builtin_expect((byte_addr & ~31u) == vc->base, 1)) {
        return vc->buf[byte_addr & 31u];
    }
    return vcache_fill_a(vc, byte_addr);
}

static inline uint8_t vcache_read_b(ym_vcache_t *vc, uint32_t byte_addr)
{
    if (__builtin_expect((byte_addr & ~31u) == vc->base, 1)) {
        return vc->buf[byte_addr & 31u];
    }
    return vcache_fill_b(vc, byte_addr);
}

static inline uint32_t ym_fn_inc(uint32_t fn12)
{
    return (uint32_t)(((uint64_t)fn12 * YM2610_FN_SCALE_Q16_18K) >> 16);
}

static inline int32_t ym_lfo_pm_delta(uint32_t block_fnum, uint8_t pms, uint8_t lfo_pm)
{
    if (!pms) return 0;
    uint32_t step = lfo_pm & 7u;
    if (lfo_pm & 8u) step ^= 7u;
    uint32_t fnum7 = (block_fnum >> 4) & 0x7fu;
    int32_t val = 0;
    for (uint32_t b = 0; b < 7u; b++) {
        if (fnum7 & (1u << b)) {
            val += lfo_pm_output[(b << 3) + pms][step];
        }
    }
    return (lfo_pm & 16u) ? -val : val;
}

/* Map YM2610 6-channel index (0..5) -> our 4-channel array (0..3), or -1 for unused ch 0/3 */
static inline int map_fm_ch(int c)
{
    switch (c) {
    case 1: return 0;
    case 2: return 1;
    case 4: return 2;
    case 5: return 3;
    default: return -1;
    }
}

static void ym_update_irq(void)
{
    uint8_t next = (ym.status & 0x03u) ? 1u : 0u;
    if (next != ym.irq) {
        ym.irq = next;
        if (g_irq_cb) g_irq_cb(next);
    }
}

static void fm_slot_refresh_rates(fm_slot_t *s)
{
    uint32_t idx_ar = (uint32_t)s->ar + s->ksr;
    if (idx_ar < 94u) {
        s->eg_sh_ar  = eg_rate_shift[idx_ar];
        s->eg_sel_ar = eg_rate_select[idx_ar];
    } else {
        s->eg_sh_ar  = 0;
        s->eg_sel_ar = 17 * RATE_STEPS;
    }
    s->eg_sh_d1r  = eg_rate_shift[s->d1r + s->ksr];
    s->eg_sel_d1r = eg_rate_select[s->d1r + s->ksr];
    s->eg_sh_d2r  = eg_rate_shift[s->d2r + s->ksr];
    s->eg_sel_d2r = eg_rate_select[s->d2r + s->ksr];
    s->eg_sh_rr   = eg_rate_shift[s->rr + s->ksr];
    s->eg_sel_rr  = eg_rate_select[s->rr + s->ksr];
}

static void fm_refresh_slot(fm_slot_t *s, uint32_t fc, uint8_t kc)
{
    s->incr = (uint32_t)((((int32_t)fc + ym2610_dt_tab_18k[s->dt_idx][kc]) * (int32_t)s->mul) >> 1);
    uint8_t ksr = kc >> s->ksr_shift;
    if (s->ksr != ksr) {
        s->ksr = ksr;
        fm_slot_refresh_rates(s);
    }
}

static void fm_refresh_chan(fm_ch_t *ch)
{
    if ((int32_t)ch->slot[SLOT1].incr == -1) {
        for (int i = 0; i < 4; i++) {
            fm_refresh_slot(&ch->slot[i], ch->fc, ch->kcode);
        }
    }
}

static inline void fm_keyon(fm_ch_t *ch, int s)
{
    fm_slot_t *sl = &ch->slot[s];
    if (!sl->key) {
        sl->key   = 1;
        sl->phase = 0;
        sl->state = EG_ATT;
    }
}

static inline void fm_keyoff(fm_ch_t *ch, int s)
{
    fm_slot_t *sl = &ch->slot[s];
    if (sl->key) {
        sl->key = 0;
        if (sl->state > EG_REL) sl->state = EG_REL;
    }
}

/* ---- Register Writers ---- */

static void ssg_write(int r, uint8_t v)
{
    int32_t old;
    ym.regs[r] = v;

    switch (r) {
    case 0: case 1: case 2: case 3: case 4: case 5: {
        int c = r >> 1;
        int b = r & ~1;
        ym.regs[b + 1] &= 0x0fu;
        old = ym.ssg.period[c];
        ym.ssg.period[c] = ((int32_t)ym.regs[b] + ((int32_t)ym.regs[b + 1] << 8)) * YM2610_SSG_STEP_18K;
        if (ym.ssg.period[c] == 0) ym.ssg.period[c] = YM2610_SSG_STEP_18K;
        ym.ssg.count[c] += ym.ssg.period[c] - old;
        if (ym.ssg.count[c] <= 0) ym.ssg.count[c] = 1;
        break;
    }
    case 6:
        ym.regs[6] &= 0x1fu;
        old = ym.ssg.period_n;
        ym.ssg.period_n = (int32_t)ym.regs[6] * YM2610_SSG_STEP_18K;
        if (ym.ssg.period_n == 0) ym.ssg.period_n = YM2610_SSG_STEP_18K;
        ym.ssg.count_n += ym.ssg.period_n - old;
        if (ym.ssg.count_n <= 0) ym.ssg.count_n = 1;
        break;
    case 7:
        break;
    case 8: case 9: case 10: {
        int c = r - 8;
        ym.regs[r] &= 0x1fu;
        ym.ssg.envelope[c] = (ym.regs[r] & 0x10u) ? 1u : 0u;
        ym.ssg.vol[c] = ym.ssg.envelope[c]
                        ? ym.ssg.vol_e
                        : (int32_t)dt_ssg_vol[ym.regs[r] ? (ym.regs[r] * 2u + 1u) : 0u];
        break;
    }
    case 11: case 12:
        old = ym.ssg.period_e;
        ym.ssg.period_e = ((int32_t)ym.regs[11] + ((int32_t)ym.regs[12] << 8)) * YM2610_SSG_STEP_18K;
        if (ym.ssg.period_e == 0) ym.ssg.period_e = YM2610_SSG_STEP_18K >> 1;
        ym.ssg.count_e += ym.ssg.period_e - old;
        if (ym.ssg.count_e <= 0) ym.ssg.count_e = 1;
        break;
    case 13:
        ym.regs[13] &= 0x0fu;
        ym.ssg.attack = (ym.regs[13] & 0x04u) ? 0x1fu : 0x00u;
        if ((ym.regs[13] & 0x08u) == 0u) {
            ym.ssg.hold      = 1;
            ym.ssg.alternate = ym.ssg.attack;
        } else {
            ym.ssg.hold      = ym.regs[13] & 0x01u;
            ym.ssg.alternate = ym.regs[13] & 0x02u;
        }
        ym.ssg.count_e   = ym.ssg.period_e;
        ym.ssg.count_env = 0x1f;
        ym.ssg.holding   = 0;
        ym.ssg.vol_e     = dt_ssg_vol[ym.ssg.count_env ^ ym.ssg.attack];
        for (int c = 0; c < 3; c++) {
            if (ym.ssg.envelope[c]) ym.ssg.vol[c] = ym.ssg.vol_e;
        }
        break;
    default:
        break;
    }
}

static void opn_write_mode(int r, uint8_t v)
{
    switch (r) {
    case 0x22:
        ym.lfo_inc = (v & 0x08u) ? ym2610_lfo_freq_18k[v & 7u] : 0u;
        break;
    case 0x24:
        ym.ta = (uint16_t)((ym.ta & 0x03u) | ((uint16_t)v << 2));
        break;
    case 0x25:
        ym.ta = (uint16_t)((ym.ta & 0x3fcu) | (v & 0x03u));
        break;
    case 0x26:
        ym.tb = v;
        break;
    case 0x27:
        ym.mode = v;
        if (v & 0x20u) { ym.status &= (uint8_t)~0x02u; ym_update_irq(); }
        if (v & 0x10u) { ym.status &= (uint8_t)~0x01u; ym_update_irq(); }
        if (v & 0x02u) {
            if (ym.tb_cnt == 0) ym.tb_cnt = ((256 - (int32_t)ym.tb) << 4) * YM_TIMER_Z80_PRESCALE;
        } else {
            ym.tb_cnt = 0;
        }
        if (v & 0x01u) {
            if (ym.ta_cnt == 0) ym.ta_cnt = (1024 - (int32_t)ym.ta) * YM_TIMER_Z80_PRESCALE;
        } else {
            ym.ta_cnt = 0;
        }
        break;
    case 0x28: {
        int raw_c = v & 0x03;
        if (raw_c == 3) break;
        if (v & 0x04u) raw_c += 3;
        int mc = map_fm_ch(raw_c);
        if (mc < 0) break;
        fm_ch_t *ch = &ym.ch[mc];
        if (v & 0x10u) fm_keyon(ch, SLOT1); else fm_keyoff(ch, SLOT1);
        if (v & 0x20u) fm_keyon(ch, SLOT2); else fm_keyoff(ch, SLOT2);
        if (v & 0x40u) fm_keyon(ch, SLOT3); else fm_keyoff(ch, SLOT3);
        if (v & 0x80u) fm_keyon(ch, SLOT4); else fm_keyoff(ch, SLOT4);
        break;
    }
    default:
        break;
    }
}

static void opn_write_reg(int r, uint8_t v)
{
    int raw_c = r & 3;
    if (raw_c == 3) return;
    if (r >= 0x100) raw_c += 3;

    if ((r & 0xf0) == 0xa0 && ((r >> 2) & 3) >= 2) {
        /* 3-slot mode channel 2 (raw_c 0..2 -> SL3[raw_c]) */
        if (r < 0x100) {
            if (((r >> 2) & 3) == 2) {
                uint32_t fn = (((uint32_t)(ym.sl3_fn_h & 7u)) << 8) | v;
                uint8_t blk = ym.sl3_fn_h >> 3;
                ym.sl3_kcode[raw_c] = (uint8_t)((blk << 2) | opn_fktable[fn >> 7]);
                ym.sl3_fc[raw_c]    = ym_fn_inc(fn << 1) >> (7u - blk);
                ym.sl3_bfn[raw_c]   = (uint16_t)((blk << 11) | fn);
                ym.ch[1].slot[SLOT1].incr = (uint32_t)-1;
            } else {
                ym.sl3_fn_h = v & 0x3fu;
            }
        }
        return;
    }

    int mc = map_fm_ch(raw_c);
    if (mc < 0) {
        /* Still track fn_h even on unused channel 0/3 writes */
        if ((r & 0xfc) == 0xa4) ym.fn_h = v & 0x3fu;
        return;
    }

    fm_ch_t *ch = &ym.ch[mc];
    int slot_idx = (r >> 2) & 3;
    fm_slot_t *sl = &ch->slot[slot_idx];

    switch (r & 0xf0) {
    case 0x30:
        sl->mul    = (v & 0x0fu) ? (uint8_t)((v & 0x0fu) << 1) : 1u;
        sl->dt_idx = (v >> 4) & 7u;
        ch->slot[SLOT1].incr = (uint32_t)-1;
        break;
    case 0x40:
        sl->tl = (uint32_t)(v & 0x7fu) << (ENV_BITS - 7);
        break;
    case 0x50: {
        uint8_t old_ksr = sl->ksr_shift;
        sl->ar        = (v & 0x1fu) ? (uint8_t)(32u + ((v & 0x1fu) << 1)) : 0u;
        sl->ksr_shift = (uint8_t)(3u - (v >> 6));
        if (sl->ksr_shift != old_ksr) ch->slot[SLOT1].incr = (uint32_t)-1;
        else fm_slot_refresh_rates(sl);
        break;
    }
    case 0x60:
        sl->d1r       = (v & 0x1fu) ? (uint8_t)(32u + ((v & 0x1fu) << 1)) : 0u;
        sl->eg_sh_d1r = eg_rate_shift[sl->d1r + sl->ksr];
        sl->eg_sel_d1r= eg_rate_select[sl->d1r + sl->ksr];
        sl->am_en     = (v & 0x80u) ? 1u : 0u;
        break;
    case 0x70:
        sl->d2r       = (v & 0x1fu) ? (uint8_t)(32u + ((v & 0x1fu) << 1)) : 0u;
        sl->eg_sh_d2r = eg_rate_shift[sl->d2r + sl->ksr];
        sl->eg_sel_d2r= eg_rate_select[sl->d2r + sl->ksr];
        break;
    case 0x80:
        sl->sl        = sl_table[v >> 4];
        sl->rr        = (uint8_t)(34u + ((v & 0x0fu) << 2));
        sl->eg_sh_rr  = eg_rate_shift[sl->rr + sl->ksr];
        sl->eg_sel_rr = eg_rate_select[sl->rr + sl->ksr];
        break;
    case 0x90:
        sl->ssg  = v & 0x0fu;
        sl->ssgn = (v & 0x04u) >> 1;
        break;
    case 0xa0:
        if (slot_idx == 0) {
            uint32_t fn = (((uint32_t)(ym.fn_h & 7u)) << 8) | v;
            uint8_t blk = ym.fn_h >> 3;
            ch->kcode      = (uint8_t)((blk << 2) | opn_fktable[fn >> 7]);
            ch->fc         = ym_fn_inc(fn << 1) >> (7u - blk);
            ch->block_fnum = (uint16_t)((blk << 11) | fn);
            ch->slot[SLOT1].incr = (uint32_t)-1;
        } else if (slot_idx == 1) {
            ym.fn_h = v & 0x3fu;
        }
        break;
    case 0xb0:
        if (slot_idx == 0) {
            uint8_t fb = (v >> 3) & 7u;
            ch->algo = v & 7u;
            ch->fb   = fb ? (uint8_t)(fb + 6u) : 0u;
        } else if (slot_idx == 1) {
            ch->pms    = v & 7u;
            ch->ams    = lfo_ams_depth_shift[(v >> 4) & 3u];
            ch->pan_en = (v & 0xc0u) ? 1u : 0u;
        }
        break;
    default:
        break;
    }
}

static void adpcma_update_vol(adpcma_ch_t *ch)
{
    int vol = (int)ym.adpcma_tl + (int)ch->il;
    if (vol >= 63) {
        ch->vol_mul   = 0;
        ch->vol_shift = 0;
    } else {
        ch->vol_mul   = (uint8_t)(15 - (vol & 7));
        ch->vol_shift = (uint8_t)(1 + (vol >> 3));
    }
    ch->out = ((ch->acc * (int32_t)ch->vol_mul) >> ch->vol_shift) & ~3;
}

static void adpcma_write(int r, uint8_t v)
{
    ym.regs[r] = v;
    if (r == 0x100) {
        if (!(v & 0x80u)) {
            for (int c = 0; c < 6; c++) {
                if ((v >> c) & 1u) {
                    adpcma_ch_t *ch = &ym.adpcma[c];
                    ch->now_addr = ch->start << 1;
                    ch->now_step = 0;
                    ch->acc      = 0;
                    ch->step_idx = 0;
                    ch->out      = 0;
                    ch->flag     = (g_vrom_a && ch->start < g_vrom_a_logical) ? 1u : 0u;
                }
            }
        } else {
            for (int c = 0; c < 6; c++) {
                if ((v >> c) & 1u) ym.adpcma[c].flag = 0;
            }
        }
        return;
    }
    if (r == 0x101) {
        ym.adpcma_tl = (v & 0x3fu) ^ 0x3fu;
        for (int c = 0; c < 6; c++) adpcma_update_vol(&ym.adpcma[c]);
        return;
    }
    int c = r & 7;
    if (c >= 6) return;
    adpcma_ch_t *ch = &ym.adpcma[c];
    switch (r & 0x138) {
    case 0x108:
        ch->il     = (v & 0x1fu) ^ 0x1fu;
        ch->pan_en = (v & 0xc0u) ? 1u : 0u;
        adpcma_update_vol(ch);
        break;
    case 0x110: case 0x118:
        ch->start = (((uint32_t)ym.regs[0x118 + c] << 8) | ym.regs[0x110 + c]) << 8;
        break;
    case 0x120: case 0x128:
        ch->end = ((((uint32_t)ym.regs[0x128 + c] << 8) | ym.regs[0x120 + c]) << 8) + 0xffu;
        break;
    default:
        break;
    }
}

static void adpcmb_write(int r, uint8_t v)
{
    adpcmb_ch_t *b = &ym.adpcmb;
    ym.regs[r] = v;
    switch (r) {
    case 0x10:
        b->portstate = v & (0x80u | 0x10u | 0x01u);
        if (b->portstate & 0x80u) {
            b->now_step = 0;
            b->acc      = 0;
            b->prev_acc = 0;
            b->adpcml   = 0;
            b->adpcmd   = ADPCMB_DELTA_DEF;
            b->now_data = 0;
        }
        b->now_addr = b->start << 1;
        if (!g_vrom_b || !g_vrom_b_logical || b->start >= g_vrom_b_logical) {
            b->portstate = 0;
        } else if (b->end >= g_vrom_b_logical) {
            b->end = g_vrom_b_logical - 1u;
        }
        if (b->portstate & 0x01u) {
            b->portstate = 0;
        }
        break;
    case 0x11:
        b->pan_en = (v & 0xc0u) ? 1u : 0u;
        break;
    case 0x12: case 0x13:
        b->start = (((uint32_t)ym.regs[0x13] << 8) | ym.regs[0x12]) << 8;
        break;
    case 0x14: case 0x15:
        b->end = ((((uint32_t)ym.regs[0x15] << 8) | ym.regs[0x14]) << 8) + 0xffu;
        break;
    case 0x19: case 0x1a:
        b->delta = (uint16_t)(((uint16_t)ym.regs[0x1a] << 8) | ym.regs[0x19]);
        b->step  = (uint32_t)(((uint64_t)b->delta * YM2610_ADPCMB_FREQBASE_18K) >> 16);
        break;
    case 0x1b:
        /* (v & 0xff) * (1<<15) / 32768 = v */
        b->volume = (int32_t)v;
        break;
    default:
        break;
    }
}

/* ---- Public Register & Timer API ---- */

void ym2610_init(const uint8_t *vrom_a, uint32_t vrom_a_stored, uint32_t vrom_a_logical, uint8_t vrom_a_pad,
                 const uint8_t *vrom_b, uint32_t vrom_b_stored, uint32_t vrom_b_logical, uint8_t vrom_b_pad,
                 ym2610_irq_cb_t irq_cb)
{
    /* Copy hot synthesis LUTs (4,192 B total) into 0-wait DTCM once at boot */
    memcpy(dt_tl_base,    ym2610_tl_base,    sizeof(dt_tl_base));
    memcpy(dt_sin_tab,    ym2610_sin_tab,    sizeof(dt_sin_tab));
    memcpy(dt_jedi_table, ym2610_jedi_table, sizeof(dt_jedi_table));
    memcpy(dt_ssg_vol,    ym2610_ssg_vol_tab,sizeof(dt_ssg_vol));

    g_vrom_a         = vrom_a;
    g_vrom_a_stored  = vrom_a_stored;
    g_vrom_a_logical = vrom_a_logical;
    g_vrom_a_pad     = vrom_a_pad;
    g_vrom_b         = vrom_b ? vrom_b : vrom_a;
    g_vrom_b_stored  = vrom_b ? vrom_b_stored : vrom_a_stored;
    g_vrom_b_logical = vrom_b ? vrom_b_logical : vrom_a_logical;
    g_vrom_b_pad     = vrom_b ? vrom_b_pad : vrom_a_pad;
    g_irq_cb         = irq_cb;
    ym2610_reset();
}

void ym2610_reset(void)
{
    memset(&ym, 0, sizeof(ym));
    ym_vcache_invalidate();

    ym.ssg.rng      = 1u;
    ym.ssg.output_n = 0xffu;
    for (int i = 0; i < 14; i++) ssg_write(i, 0);

    for (int c = 0; c < 4; c++) {
        ym.ch[c].pan_en = 1;
        for (int s = 0; s < 4; s++) {
            ym.ch[c].slot[s].state   = EG_OFF;
            ym.ch[c].slot[s].volume  = MAX_ATT_INDEX;
            ym.ch[c].slot[s].vol_out = MAX_ATT_INDEX;
            ym.ch[c].slot[s].mul     = 1;
        }
    }
    for (int i = 0xb6; i >= 0xb4; i--) {
        opn_write_reg(i, 0xc0u);
        opn_write_reg(i | 0x100, 0xc0u);
    }
    for (int i = 0xb2; i >= 0x30; i--) {
        opn_write_reg(i, 0x00u);
        opn_write_reg(i | 0x100, 0x00u);
    }

    for (int c = 0; c < 6; c++) {
        ym.adpcma[c].flag_mask = (uint8_t)(1u << c);
        ym.adpcma[c].pan_en    = 1;
    }
    ym.adpcma_tl = 0x3fu;

    ym.adpcmb.eos_mask  = 0x80u;
    ym.adpcmb.pan_en    = 1;
    ym.adpcmb.adpcmd    = ADPCMB_DELTA_DEF;
    ym.adpcmb.portstate = 0x20u;

    if (g_irq_cb) g_irq_cb(0);
}

void ym2610_write(int port, uint8_t v)
{
    switch (port & 3) {
    case 0:
        ym.address = v;
        ym.addr_a1 = 0;
        break;
    case 1:
        if (ym.addr_a1 != 0) break;
        {
            int addr = ym.address;
            ym.regs[addr] = v;
            switch (addr & 0xf0) {
            case 0x00:
                if (addr < 14) ssg_write(addr, v);
                break;
            case 0x10:
                if (addr == 0x1c) {
                    uint8_t mask = (uint8_t)~v;
                    for (int c = 0; c < 6; c++) ym.adpcma[c].flag_mask = mask & (uint8_t)(1u << c);
                    ym.adpcmb.eos_mask = mask & 0x80u;
                    ym.eos_status &= mask;
                } else if (addr <= 0x1b) {
                    adpcmb_write(addr, v);
                }
                break;
            case 0x20:
                opn_write_mode(addr, v);
                break;
            default:
                opn_write_reg(addr, v);
                break;
            }
        }
        break;
    case 2:
        ym.address = v;
        ym.addr_a1 = 1;
        break;
    case 3:
        if (ym.addr_a1 != 1) break;
        {
            int addr = ym.address | 0x100;
            ym.regs[addr] = v;
            if (addr < 0x130) adpcma_write(addr, v);
            else              opn_write_reg(addr, v);
        }
        break;
    }
}

uint8_t ym2610_read(int port)
{
    switch (port & 3) {
    case 0: return ym.status & 0x83u;
    case 1:
        if (ym.address < 14u) return ym.regs[ym.address];
        if (ym.address == 0xffu) return 0x01u;
        return 0u;
    case 2: return ym.eos_status;
    default: return 0u;
    }
}

void ym2610_tick_timers(int32_t z80_cycles)
{
    if (ym.ta_cnt > 0) {
        ym.ta_cnt -= z80_cycles;
        if (ym.ta_cnt <= 0) {
            int32_t reload = (1024 - (int32_t)ym.ta) * YM_TIMER_Z80_PRESCALE;
            if (reload < YM_TIMER_Z80_PRESCALE) reload = YM_TIMER_Z80_PRESCALE;
            ym.ta_cnt += reload;
            if (ym.ta_cnt <= 0) ym.ta_cnt = reload;
            if (ym.mode & 0x04u) {
                ym.status |= 0x01u;
                ym_update_irq();
            }
            if (ym.mode & 0x80u) {
                fm_keyon(&ym.ch[1], SLOT1);
                fm_keyon(&ym.ch[1], SLOT2);
                fm_keyon(&ym.ch[1], SLOT3);
                fm_keyon(&ym.ch[1], SLOT4);
            }
        }
    }
    if (ym.tb_cnt > 0) {
        ym.tb_cnt -= z80_cycles;
        if (ym.tb_cnt <= 0) {
            int32_t reload = ((256 - (int32_t)ym.tb) << 4) * YM_TIMER_Z80_PRESCALE;
            if (reload < YM_TIMER_Z80_PRESCALE) reload = YM_TIMER_Z80_PRESCALE;
            ym.tb_cnt += reload;
            if (ym.tb_cnt <= 0) ym.tb_cnt = reload;
            if (ym.mode & 0x08u) {
                ym.status |= 0x02u;
                ym_update_irq();
            }
        }
    }
}

/* ---- Synthesis Internals (0-wait ITCM + DTCM LUTs + Channel-Major Mixing) ---- */

static inline int32_t ym2610_get_tl(uint32_t idx)
{
    uint32_t k = idx >> 1;
    int32_t  v = (int32_t)(dt_tl_base[k & 255u] >> (k >> 8));
    return (idx & 1u) ? -v : v;
}

static inline int32_t op_calc(uint32_t phase, uint32_t env, int32_t pm)
{
    uint32_t idx = (env << 3) + dt_sin_tab[(((int32_t)((phase & ~FREQ_MASK) + (uint32_t)pm)) >> FREQ_SH) & SIN_MASK];
    return (idx < TL_TAB_LEN) ? ym2610_get_tl(idx) : 0;
}

static YM_ITCM_FN __attribute__((noinline))
void advance_eg_chan(fm_ch_t *ch)
{
    uint32_t eg_cnt = ym.eg_cnt;
    for (int i = 0; i < 4; i++) {
        fm_slot_t *sl = &ch->slot[i];
        uint8_t swap_flag = 0;

        switch (sl->state) {
        case EG_ATT:
            if (!(eg_cnt & ((1u << sl->eg_sh_ar) - 1u))) {
                sl->volume += (~sl->volume * (int32_t)eg_inc[sl->eg_sel_ar + ((eg_cnt >> sl->eg_sh_ar) & 7u)]) >> 4;
                if (sl->volume <= (int32_t)MIN_ATT_INDEX) {
                    sl->volume = MIN_ATT_INDEX;
                    sl->state  = EG_DEC;
                }
            }
            break;
        case EG_DEC:
            if (!(eg_cnt & ((1u << sl->eg_sh_d1r) - 1u))) {
                int32_t inc = eg_inc[sl->eg_sel_d1r + ((eg_cnt >> sl->eg_sh_d1r) & 7u)];
                sl->volume += (sl->ssg & 0x08u) ? (inc << 2) : inc;
                if (sl->volume >= (int32_t)sl->sl) sl->state = EG_SUS;
            }
            break;
        case EG_SUS:
            if (!(eg_cnt & ((1u << sl->eg_sh_d2r) - 1u))) {
                int32_t inc = eg_inc[sl->eg_sel_d2r + ((eg_cnt >> sl->eg_sh_d2r) & 7u)];
                if (sl->ssg & 0x08u) {
                    sl->volume += inc << 2;
                    if (sl->volume >= (int32_t)MAX_ATT_INDEX) {
                        sl->volume = MAX_ATT_INDEX;
                        if (sl->ssg & 0x01u) {
                            if (!(sl->ssgn & 1u)) swap_flag = (sl->ssg & 0x02u) | 1u;
                        } else {
                            sl->state = EG_ATT;
                            swap_flag = sl->ssg & 0x02u;
                        }
                    }
                } else {
                    sl->volume += inc;
                    if (sl->volume >= (int32_t)MAX_ATT_INDEX) sl->volume = MAX_ATT_INDEX;
                }
            }
            break;
        case EG_REL:
            if (!(eg_cnt & ((1u << sl->eg_sh_rr) - 1u))) {
                sl->volume += eg_inc[sl->eg_sel_rr + ((eg_cnt >> sl->eg_sh_rr) & 7u)];
                if (sl->volume >= (int32_t)MAX_ATT_INDEX) {
                    sl->volume = MAX_ATT_INDEX;
                    sl->state  = EG_OFF;
                }
            }
            break;
        default:
            break;
        }

        uint32_t out = sl->tl + (uint32_t)sl->volume;
        if ((sl->ssg & 0x08u) && (sl->ssgn & 2u)) out ^= 1023u;
        sl->vol_out = out;
        sl->ssgn   ^= swap_flag;
    }
}

static YM_ITCM_FN __attribute__((noinline))
int32_t fm_calc_chan(fm_ch_t *ch, uint32_t lfo_am, uint8_t lfo_pm)
{
    uint32_t am = lfo_am >> ch->ams;
    int32_t m2 = 0, c1 = 0, c2 = 0, mem = 0, out_ch = 0;

    /* Restore delayed sample */
    if (ch->algo <= 2 || ch->algo == 5) m2 = ch->mem_val;
    else if (ch->algo == 3)             c2 = ch->mem_val;

    /* Route previous SLOT1 output */
    switch (ch->algo) {
    case 0: case 3: case 4: case 6: c1 = ch->op1_out[0]; break;
    case 1:                         mem = ch->op1_out[0]; break;
    case 2:                         c2 += ch->op1_out[0]; break;
    case 5:                         mem = c1 = c2 = ch->op1_out[0]; break;
    case 7:                         out_ch = ch->op1_out[0]; break;
    }

    /* SLOT 1 */
    uint32_t env = ch->slot[SLOT1].vol_out + (ch->slot[SLOT1].am_en ? am : 0u);
    ch->op1_out[0] = ch->op1_out[1];
    if (env < ENV_QUIET) {
        int32_t fb = ch->fb ? ((ch->op1_out[0] + ch->op1_out[1]) << ch->fb) : 0;
        ch->op1_out[1] = op_calc(ch->slot[SLOT1].phase, env, fb);
    } else {
        ch->op1_out[1] = 0;
    }

    /* SLOT 3 (m2 -> c2 or out) */
    env = ch->slot[SLOT3].vol_out + (ch->slot[SLOT3].am_en ? am : 0u);
    if (env < ENV_QUIET) {
        int32_t o3 = op_calc(ch->slot[SLOT3].phase, env, m2 << 15);
        if (ch->algo >= 5) out_ch += o3;
        else               c2     += o3;
    }

    /* SLOT 2 (c1 -> mem or out) */
    env = ch->slot[SLOT2].vol_out + (ch->slot[SLOT2].am_en ? am : 0u);
    if (env < ENV_QUIET) {
        int32_t o2 = op_calc(ch->slot[SLOT2].phase, env, c1 << 15);
        if (ch->algo >= 4) out_ch += o2;
        else               mem    += o2;
    }

    /* SLOT 4 (c2 -> out) */
    env = ch->slot[SLOT4].vol_out + (ch->slot[SLOT4].am_en ? am : 0u);
    if (env < ENV_QUIET) {
        out_ch += op_calc(ch->slot[SLOT4].phase, env, c2 << 15);
    }

    ch->mem_val = mem;

    /* Advance phases (skip PM LUT completely when LFO PM inactive!) */
    int32_t pm_off = (lfo_pm && ch->pms) ? ym_lfo_pm_delta(ch->block_fnum, ch->pms, lfo_pm) : 0;
    if (pm_off) {
        uint32_t bfn = ((uint32_t)ch->block_fnum << 1) + (uint32_t)pm_off;
        uint8_t blk  = (uint8_t)((bfn >> 12) & 7u);
        uint32_t fn  = bfn & 0xfffu;
        uint8_t kc   = (uint8_t)((blk << 2) | opn_fktable[fn >> 8]);
        int32_t fc   = (int32_t)(ym_fn_inc(fn) >> (7u - blk));
        for (int i = 0; i < 4; i++) {
            fm_slot_t *sl = &ch->slot[i];
            sl->phase += (uint32_t)(((fc + ym2610_dt_tab_18k[sl->dt_idx][kc]) * (int32_t)sl->mul) >> 1);
        }
    } else {
        ch->slot[0].phase += ch->slot[0].incr;
        ch->slot[1].phase += ch->slot[1].incr;
        ch->slot[2].phase += ch->slot[2].incr;
        ch->slot[3].phase += ch->slot[3].incr;
    }

    return ch->pan_en ? (out_ch >> 1) : 0;
}

static YM_ITCM_FN __attribute__((noinline))
void ym_mix_fm(int32_t *buf, int32_t n, uint32_t fm_mask)
{
    const uint32_t eg_overflow = 3u << EG_SH;
    if (!fm_mask) {
        if (ym.lfo_inc) ym.lfo_cnt += ym.lfo_inc * (uint32_t)n;
        uint32_t et = ym.eg_timer + YM2610_EG_TIMER_ADD_18K * (uint32_t)n;
        while (et >= eg_overflow) { et -= eg_overflow; ym.eg_cnt++; }
        ym.eg_timer = et;
        for (int32_t i = 0; i < n; i++) buf[i] = 0;
        return;
    }

    for (int32_t i = 0; i < n; i++) {
        uint32_t lfo_am = 0;
        uint8_t  lfo_pm = 0;
        if (ym.lfo_inc) {
            ym.lfo_cnt += ym.lfo_inc;
            uint32_t pos = (ym.lfo_cnt >> LFO_SH) & 127u;
            lfo_am = (pos < 64u) ? (pos << 1) : (126u - ((pos & 63u) << 1));
            lfo_pm = (uint8_t)(pos >> 2);
        }

        ym.eg_timer += YM2610_EG_TIMER_ADD_18K;
        while (ym.eg_timer >= eg_overflow) {
            ym.eg_timer -= eg_overflow;
            ym.eg_cnt++;
            uint32_t m = fm_mask;
            while (m) {
                int c = __builtin_ctz(m);
                m &= m - 1u;
                advance_eg_chan(&ym.ch[c]);
            }
        }

        int32_t mix = 0;
        uint32_t m = fm_mask;
        while (m) {
            int c = __builtin_ctz(m);
            m &= m - 1u;
            mix += fm_calc_chan(&ym.ch[c], lfo_am, lfo_pm);
        }
        buf[i] = mix;
    }
}

static YM_ITCM_FN __attribute__((noinline))
void ym_mix_ssg(int32_t *buf, int32_t n)
{
    ssg_state_t *s = &ym.ssg;
    int outn = (int)(s->output_n | ym.regs[7]);

    for (int32_t i = 0; i < n; i++) {
        int32_t vol[3] = { 0, 0, 0 };
        int32_t left = SSG_STEP;

        do {
            int32_t next = (s->count_n < left) ? s->count_n : left;
            for (int c = 0; c < 3; c++) {
                if (outn & (0x08 << c)) {
                    if (s->output[c]) vol[c] += s->count[c];
                    s->count[c] -= next;
                    while (s->count[c] <= 0) {
                        s->count[c] += s->period[c];
                        if (s->count[c] > 0) {
                            s->output[c] ^= 1u;
                            if (s->output[c]) vol[c] += s->period[c];
                            break;
                        }
                        s->count[c] += s->period[c];
                        vol[c] += s->period[c];
                    }
                    if (s->output[c]) vol[c] -= s->count[c];
                } else {
                    s->count[c] -= next;
                    while (s->count[c] <= 0) {
                        s->count[c] += s->period[c];
                        if (s->count[c] > 0) {
                            s->output[c] ^= 1u;
                            break;
                        }
                        s->count[c] += s->period[c];
                    }
                }
            }
            s->count_n -= next;
            if (s->count_n <= 0) {
                if ((s->rng + 1u) & 2u) {
                    s->output_n = (uint8_t)~s->output_n;
                    outn = (int)(s->output_n | ym.regs[7]);
                }
                if (s->rng & 1u) s->rng ^= 0x24000u;
                s->rng >>= 1;
                s->count_n += s->period_n;
            }
            left -= next;
        } while (left > 0);

        if (!s->holding) {
            s->count_e -= SSG_STEP;
            if (s->count_e <= 0) {
                do {
                    s->count_env--;
                    s->count_e += s->period_e;
                } while (s->count_e <= 0);

                if (s->count_env < 0) {
                    if (s->hold) {
                        if (s->alternate) s->attack ^= 0x1fu;
                        s->holding   = 1;
                        s->count_env = 0;
                    } else {
                        if (s->alternate && (s->count_env & 0x20)) s->attack ^= 0x1fu;
                        s->count_env &= 0x1f;
                    }
                }
                s->vol_e = dt_ssg_vol[s->count_env ^ s->attack];
                for (int c = 0; c < 3; c++) {
                    if (s->envelope[c]) s->vol[c] = s->vol_e;
                }
            }
        }

        uint32_t sum = (uint32_t)(((vol[0] * s->vol[0]) + (vol[1] * s->vol[1]) + (vol[2] * s->vol[2])) >> 15);
        /* Fast multiply-reciprocal / 3 (exact within 1 LSB for 0..98301, zero hardware divide!) */
        buf[i] += (int32_t)((sum * 21845u) >> 16);
    }
}

static YM_ITCM_FN __attribute__((noinline))
void ym_mix_adpcmb(int32_t *buf, int32_t n)
{
    adpcmb_ch_t *b = &ym.adpcmb;
    uint32_t now_addr  = b->now_addr;
    uint32_t now_step  = b->now_step;
    uint32_t step_inc  = b->step;
    uint32_t end_n     = b->end << 1;
    uint8_t  now_data  = b->now_data;
    uint8_t  portstate = b->portstate;
    uint8_t  pan_en    = b->pan_en;
    int32_t  acc       = b->acc;
    int32_t  prev_acc  = b->prev_acc;
    int32_t  adpcmd    = b->adpcmd;
    int32_t  volume    = b->volume;
    int32_t  adpcml    = b->adpcml;

    for (int32_t i = 0; i < n; i++) {
        now_step += step_inc;
        if (now_step >= (1u << ADPCM_SHIFT)) {
            uint32_t step = now_step >> ADPCM_SHIFT;
            now_step &= (1u << ADPCM_SHIFT) - 1u;
            do {
                if (now_addr == end_n) {
                    if (portstate & 0x10u) {
                        now_addr = b->start << 1;
                        acc      = 0;
                        prev_acc = 0;
                        adpcmd   = ADPCMB_DELTA_DEF;
                    } else {
                        if (b->eos_mask) ym.eos_status |= b->eos_mask;
                        portstate = 0;
                        adpcml    = 0;
                        prev_acc  = 0;
                        goto done_b;
                    }
                }
                uint8_t data;
                if (now_addr & 1u) {
                    data = now_data & 0x0fu;
                } else {
                    now_data = vcache_read_b(&dt_vcache_b, now_addr >> 1);
                    data = now_data >> 4;
                }
                now_addr = (now_addr + 1u) & ((1u << 25) - 1u);
                prev_acc = acc;
                int32_t prod = (int32_t)adpcmb_dec1[data] * adpcmd;
                acc += (prod + ((prod >> 31) & 7)) >> 3;
                if (acc > ADPCMB_DECODE_MAX)      acc = ADPCMB_DECODE_MAX;
                else if (acc < ADPCMB_DECODE_MIN) acc = ADPCMB_DECODE_MIN;
                adpcmd = (adpcmd * (int32_t)adpcmb_dec2[data]) >> 6;
                if (adpcmd > ADPCMB_DELTA_MAX)      adpcmd = ADPCMB_DELTA_MAX;
                else if (adpcmd < ADPCMB_DELTA_MIN) adpcmd = ADPCMB_DELTA_MIN;
            } while (--step);
        }

        int32_t interp = ((prev_acc >> 1) * (int32_t)((1u << ADPCM_SHIFT) - now_step)
                        + (acc      >> 1) * (int32_t)now_step) >> (ADPCM_SHIFT - 1);
        adpcml = interp * volume;
        if (pan_en) buf[i] += adpcml >> 9;
    }

done_b:
    b->now_addr  = now_addr;
    b->now_step  = now_step;
    b->now_data  = now_data;
    b->portstate = portstate;
    b->acc       = acc;
    b->prev_acc  = prev_acc;
    b->adpcmd    = adpcmd;
    b->adpcml    = adpcml;
}

static YM_ITCM_FN __attribute__((noinline))
void ym_mix_adpcma_ch(int32_t *buf, int32_t n, int c)
{
    adpcma_ch_t *ch = &ym.adpcma[c];
    ym_vcache_t *vc = &dt_vcache_a[c];

    uint32_t now_addr  = ch->now_addr;
    uint32_t now_step  = ch->now_step;
    uint32_t end20     = (ch->end << 1) & 0x1fffffu;
    uint8_t  now_data  = ch->now_data;
    uint8_t  pan_en    = ch->pan_en;
    int32_t  vol_mul   = (int32_t)ch->vol_mul;
    uint8_t  vol_shift = ch->vol_shift;
    int32_t  acc       = ch->acc;
    int32_t  step_idx  = ch->step_idx;
    int32_t  out       = ch->out;

    for (int32_t i = 0; i < n; i++) {
        now_step += YM2610_ADPCMA_STEP_18K;
        if (now_step >= (1u << ADPCM_SHIFT)) {
            uint32_t step = now_step >> ADPCM_SHIFT;
            now_step &= (1u << ADPCM_SHIFT) - 1u;
            do {
                if ((now_addr & 0x1fffffu) == end20) {
                    ch->flag = 0;
                    ym.eos_status |= ch->flag_mask;
                    goto done_a;
                }
                uint8_t data;
                if (now_addr & 1u) {
                    data = now_data & 0x0fu;
                } else {
                    now_data = vcache_read_a(vc, now_addr >> 1);
                    data = now_data >> 4;
                }
                now_addr++;
                acc += dt_jedi_table[step_idx + data];
                if (acc & 0x800) acc |= ~0xfff;
                else             acc &= 0xfff;
                step_idx += adpcma_step_inc[data & 7u];
                if (step_idx < 0)        step_idx = 0;
                else if (step_idx > 768) step_idx = 768;
            } while (--step);
            out = ((acc * vol_mul) >> vol_shift) & ~3;
        }
        if (pan_en) buf[i] += out;
    }

done_a:
    ch->now_addr = now_addr;
    ch->now_step = now_step;
    ch->now_data = now_data;
    ch->acc      = acc;
    ch->step_idx = step_idx;
    ch->out      = out;
}

static inline int fm_chan_is_active(const fm_ch_t *ch)
{
    return ((ch->slot[0].state | ch->slot[1].state | ch->slot[2].state | ch->slot[3].state) != EG_OFF)
        || ((ch->op1_out[0] | ch->op1_out[1] | ch->mem_val) != 0);
}

static inline int32_t ym_clamp16(int32_t v)
{
#if defined(TARGET_GNW) && defined(__ARM_ARCH_7EM__)
    int32_t r;
    __asm__("ssat %0, #16, %1" : "=r"(r) : "r"(v));
    return r;
#else
    if (v > 32767)  return 32767;
    if (v < -32768) return -32768;
    return v;
#endif
}

/* ---- Main Mono Render & Zero-Decode Mute ---- */

YM_ITCM_FN
void ym2610_update_mono_scaled(int16_t *out_buf, int32_t length, uint16_t vol_scale)
{
    if (!out_buf || length <= 0) return;

    /* Refresh dirty FM channel increments */
    fm_refresh_chan(&ym.ch[0]);
    if (ym.mode & 0xc0u) {
        if ((int32_t)ym.ch[1].slot[SLOT1].incr == -1) {
            fm_refresh_slot(&ym.ch[1].slot[SLOT1], ym.sl3_fc[1], ym.sl3_kcode[1]);
            fm_refresh_slot(&ym.ch[1].slot[SLOT2], ym.sl3_fc[2], ym.sl3_kcode[2]);
            fm_refresh_slot(&ym.ch[1].slot[SLOT3], ym.sl3_fc[0], ym.sl3_kcode[0]);
            fm_refresh_slot(&ym.ch[1].slot[SLOT4], ym.ch[1].fc,  ym.ch[1].kcode);
        }
    } else {
        fm_refresh_chan(&ym.ch[1]);
    }
    fm_refresh_chan(&ym.ch[2]);
    fm_refresh_chan(&ym.ch[3]);

    /* Precompute active FM & ADPCM-A channel bitmasks */
    uint32_t fm_mask = 0;
    for (int c = 0; c < 4; c++) {
        if (fm_chan_is_active(&ym.ch[c])) fm_mask |= (1u << c);
    }

    /* SSG fast-skip prep */
    for (int c = 0; c < 3; c++) {
        if (ym.regs[7] & (1u << c)) {
            if (ym.ssg.count[c] <= length * SSG_STEP) ym.ssg.count[c] += length * SSG_STEP;
            ym.ssg.output[c] = 1;
        } else if (ym.regs[8 + c] == 0) {
            if (ym.ssg.count[c] <= length * SSG_STEP) ym.ssg.count[c] += length * SSG_STEP;
        }
    }
    if ((ym.regs[7] & 0x38u) == 0x38u) {
        if (ym.ssg.count_n <= length * SSG_STEP) ym.ssg.count_n += length * SSG_STEP;
    }
    int ssg_active = (ym.ssg.vol[0] | ym.ssg.vol[1] | ym.ssg.vol[2] | (!ym.ssg.holding)) != 0;

    int32_t vs  = (int32_t)vol_scale;
    int32_t rem = length;
    int16_t *dst = out_buf;

    while (rem > 0) {
        int32_t n = (rem > YM_MIX_CHUNK) ? YM_MIX_CHUNK : rem;

        /* Channel-major passes into 0-wait DTCM dt_mix_buf[0..n-1] */
        ym_mix_fm(dt_mix_buf, n, fm_mask);
        if (ssg_active) {
            ym_mix_ssg(dt_mix_buf, n);
        }
        if (ym.adpcmb.portstate & 0x80u) {
            ym_mix_adpcmb(dt_mix_buf, n);
        }
        for (int c = 0; c < 6; c++) {
            if (ym.adpcma[c].flag) {
                ym_mix_adpcma_ch(dt_mix_buf, n, c);
            }
        }

        if (vs == 256) {
            for (int32_t i = 0; i < n; i++) {
                dst[i] = (int16_t)ym_clamp16(dt_mix_buf[i]);
            }
        } else {
            for (int32_t i = 0; i < n; i++) {
                dst[i] = (int16_t)((ym_clamp16(dt_mix_buf[i]) * vs) >> 8);
            }
        }

        dst += n;
        rem -= n;
    }
}

void ym2610_update_mono(int16_t *out_buf, int32_t length)
{
    ym2610_update_mono_scaled(out_buf, length, 256u);
}

/*
 * Safe Zero-Decode Mute:
 * Advances ONLY ADPCM-A (6 ch) & ADPCM-B (1 ch) sample addresses in O(1) math
 * so EOS flags (IN A,(0x06)) fire accurately on schedule with 0 V-ROM Flash reads!
 */
void ym2610_advance_muted(int32_t samples)
{
    if (samples <= 0) return;

    uint64_t a_inc = (uint64_t)YM2610_ADPCMA_STEP_18K * (uint32_t)samples;
    for (int c = 0; c < 6; c++) {
        adpcma_ch_t *ch = &ym.adpcma[c];
        if (!ch->flag) continue;
        uint64_t total = (uint64_t)ch->now_step + a_inc;
        uint32_t nibs  = (uint32_t)(total >> ADPCM_SHIFT);
        ch->now_step   = (uint32_t)(total & ((1u << ADPCM_SHIFT) - 1u));
        uint32_t cur20 = ch->now_addr & ((1u << 21) - 1u);
        uint32_t end20 = (ch->end << 1) & ((1u << 21) - 1u);
        uint32_t dist  = (end20 - cur20) & ((1u << 21) - 1u);
        if (nibs >= dist) {
            ch->flag = 0;
            ym.eos_status |= ch->flag_mask;
        } else {
            ch->now_addr += nibs;
        }
    }

    adpcmb_ch_t *b = &ym.adpcmb;
    if ((b->portstate & 0x80u) && b->step > 0) {
        uint64_t total = (uint64_t)b->now_step + (uint64_t)b->step * (uint32_t)samples;
        uint32_t nibs  = (uint32_t)(total >> ADPCM_SHIFT);
        b->now_step    = (uint32_t)(total & ((1u << ADPCM_SHIFT) - 1u));
        uint32_t end_n = b->end << 1;
        uint32_t dist  = (end_n - b->now_addr) & ((1u << 25) - 1u);
        if (nibs >= dist) {
            if (b->portstate & 0x10u) {
                uint32_t span = ((end_n - (b->start << 1)) & ((1u << 25) - 1u));
                if (span == 0) span = 1;
                b->now_addr = ((b->start << 1) + ((nibs - dist) % span)) & ((1u << 25) - 1u);
            } else {
                if (b->eos_mask) ym.eos_status |= b->eos_mask;
                b->portstate = 0;
                b->adpcml    = 0;
                b->prev_acc  = 0;
            }
        } else {
            b->now_addr = (b->now_addr + nibs) & ((1u << 25) - 1u);
        }
    }
}

uint32_t ym2610_state_size(void) { return (uint32_t)sizeof(ym2610_state_t); }

void ym2610_get_state(void *out_buf)
{
    memcpy(out_buf, &ym, sizeof(ym2610_state_t));
}

void ym2610_set_state(const void *in_buf)
{
    memcpy(&ym, in_buf, sizeof(ym2610_state_t));
    ym_vcache_invalidate();
    /* Ensure IRQ line matches restored state cleanly */
    if (g_irq_cb) g_irq_cb(ym.irq);
}
