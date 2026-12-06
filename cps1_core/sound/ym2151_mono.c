/*
 * YM2151 (OPM) Native-Mono Core @ 22,050 Hz (derived from MAME / J. Burczynski / NJEMU)
 *
 * STM32H7B0 optimizations:
 *   - All 6 giant LUTs (tl_tab, sin_tab, d1l_tab, freq, dt1_freq, noise_tab) in Flash const (0 B RAM!)
 *   - Integer Z80-cycle Timer A/B (0 B float tables, 0 math.h calls!)
 *   - Native mono 8-channel mix loop (~4.2 KB RAM total!)
 */

#include <string.h>
#include "ym2151_mono.h"
#include "ym2151_luts.h"

#define FREQ_SH         16
#define EG_SH           16
#define LFO_SH          10
#define FREQ_MASK       ((1 << FREQ_SH) - 1)
#define ENV_BITS        10
#define ENV_LEN         (1 << ENV_BITS)
#define MAX_ATT_INDEX   (ENV_LEN - 1)
#define MIN_ATT_INDEX   0
#define EG_ATT          4
#define EG_DEC          3
#define EG_SUS          2
#define EG_REL          1
#define EG_OFF          0
#define SIN_BITS        10
#define SIN_LEN         (1 << SIN_BITS)
#define SIN_MASK        (SIN_LEN - 1)
#define TL_RES_LEN      256
#define TL_TAB_LEN      (13 * 2 * TL_RES_LEN)
#define ENV_QUIET       (TL_TAB_LEN >> 3)

#define YM2151_LFO_TIMER_ADD 2597u
#define YM2151_EG_TIMER_ADD  166227u

#define RATE_STEPS (8)
static const uint8_t eg_inc[19*RATE_STEPS]={

/*cycle:0 1  2 3  4 5  6 7*/

/* 0 */ 0,1, 0,1, 0,1, 0,1, /* rates 00..11 0 (increment by 0 or 1) */
/* 1 */ 0,1, 0,1, 1,1, 0,1, /* rates 00..11 1 */
/* 2 */ 0,1, 1,1, 0,1, 1,1, /* rates 00..11 2 */
/* 3 */ 0,1, 1,1, 1,1, 1,1, /* rates 00..11 3 */

/* 4 */ 1,1, 1,1, 1,1, 1,1, /* rate 12 0 (increment by 1) */
/* 5 */ 1,1, 1,2, 1,1, 1,2, /* rate 12 1 */
/* 6 */ 1,2, 1,2, 1,2, 1,2, /* rate 12 2 */
/* 7 */ 1,2, 2,2, 1,2, 2,2, /* rate 12 3 */

/* 8 */ 2,2, 2,2, 2,2, 2,2, /* rate 13 0 (increment by 2) */
/* 9 */ 2,2, 2,4, 2,2, 2,4, /* rate 13 1 */
/*10 */ 2,4, 2,4, 2,4, 2,4, /* rate 13 2 */
/*11 */ 2,4, 4,4, 2,4, 4,4, /* rate 13 3 */

/*12 */ 4,4, 4,4, 4,4, 4,4, /* rate 14 0 (increment by 4) */
/*13 */ 4,4, 4,8, 4,4, 4,8, /* rate 14 1 */
/*14 */ 4,8, 4,8, 4,8, 4,8, /* rate 14 2 */
/*15 */ 4,8, 8,8, 4,8, 8,8, /* rate 14 3 */

/*16 */ 8,8, 8,8, 8,8, 8,8, /* rates 15 0, 15 1, 15 2, 15 3 (increment by 8) */
/*17 */ 16,16,16,16,16,16,16,16, /* rates 15 2, 15 3 for attack */
/*18 */ 0,0, 0,0, 0,0, 0,0, /* infinity rates for attack and decay(s) */
};


#define O(a) (a*RATE_STEPS)

/*note that there is no O(17) in this table - it's directly in the code */
static const uint8_t eg_rate_select[32+64+32]={	/* Envelope Generator rates (32 + 64 rates + 32 RKS) */
/* 32 dummy (infinite time) rates */
O(18),O(18),O(18),O(18),O(18),O(18),O(18),O(18),
O(18),O(18),O(18),O(18),O(18),O(18),O(18),O(18),
O(18),O(18),O(18),O(18),O(18),O(18),O(18),O(18),
O(18),O(18),O(18),O(18),O(18),O(18),O(18),O(18),

/* rates 00-11 */
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),

/* rate 12 */
O( 4),O( 5),O( 6),O( 7),

/* rate 13 */
O( 8),O( 9),O(10),O(11),

/* rate 14 */
O(12),O(13),O(14),O(15),

/* rate 15 */
O(16),O(16),O(16),O(16),

/* 32 dummy rates (same as 15 3) */
O(16),O(16),O(16),O(16),O(16),O(16),O(16),O(16),
O(16),O(16),O(16),O(16),O(16),O(16),O(16),O(16),
O(16),O(16),O(16),O(16),O(16),O(16),O(16),O(16),
O(16),O(16),O(16),O(16),O(16),O(16),O(16),O(16)

};
#undef O

/*rate  0,    1,    2,   3,   4,   5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15*/
/*shift 11,   10,   9,   8,   7,   6,  5,  4,  3,  2, 1,  0,  0,  0,  0,  0 */
/*mask  2047, 1023, 511, 255, 127, 63, 31, 15, 7,  3, 1,  0,  0,  0,  0,  0 */

#define O(a) (a*1)
static const uint8_t eg_rate_shift[32+64+32]={	/* Envelope Generator counter shifts (32 + 64 rates + 32 RKS) */
/* 32 infinite time rates */
O(0),O(0),O(0),O(0),O(0),O(0),O(0),O(0),
O(0),O(0),O(0),O(0),O(0),O(0),O(0),O(0),
O(0),O(0),O(0),O(0),O(0),O(0),O(0),O(0),
O(0),O(0),O(0),O(0),O(0),O(0),O(0),O(0),


/* rates 00-11 */
O(11),O(11),O(11),O(11),
O(10),O(10),O(10),O(10),
O( 9),O( 9),O( 9),O( 9),
O( 8),O( 8),O( 8),O( 8),
O( 7),O( 7),O( 7),O( 7),
O( 6),O( 6),O( 6),O( 6),
O( 5),O( 5),O( 5),O( 5),
O( 4),O( 4),O( 4),O( 4),
O( 3),O( 3),O( 3),O( 3),
O( 2),O( 2),O( 2),O( 2),
O( 1),O( 1),O( 1),O( 1),
O( 0),O( 0),O( 0),O( 0),

/* rate 12 */
O( 0),O( 0),O( 0),O( 0),

/* rate 13 */
O( 0),O( 0),O( 0),O( 0),

/* rate 14 */
O( 0),O( 0),O( 0),O( 0),

/* rate 15 */
O( 0),O( 0),O( 0),O( 0),

/* 32 dummy rates (same as 15 3) */
O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),
O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),
O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),
O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0)

};
#undef O

/*  DT2 defines offset in cents from base note
*
*   This table defines offset in frequency-deltas table.
*   User's Manual page 22
*
*   Values below were calculated using formula: value =  orig.val / 1.5625
*
*   DT2=0 DT2=1 DT2=2 DT2=3
*   0     600   781   950
*/
static const uint32_t dt2_tab[4] = { 0, 384, 500, 608 };

/*  DT1 defines offset in Hertz from base note
*   This table is converted while initialization...
*   Detune table shown in YM2151 User's Manual is wrong (verified on the real chip)
*/


static const uint8_t lfo_noise_waveform[256] = {
0xFF,0xEE,0xD3,0x80,0x58,0xDA,0x7F,0x94,0x9E,0xE3,0xFA,0x00,0x4D,0xFA,0xFF,0x6A,
0x7A,0xDE,0x49,0xF6,0x00,0x33,0xBB,0x63,0x91,0x60,0x51,0xFF,0x00,0xD8,0x7F,0xDE,
0xDC,0x73,0x21,0x85,0xB2,0x9C,0x5D,0x24,0xCD,0x91,0x9E,0x76,0x7F,0x20,0xFB,0xF3,
0x00,0xA6,0x3E,0x42,0x27,0x69,0xAE,0x33,0x45,0x44,0x11,0x41,0x72,0x73,0xDF,0xA2,

0x32,0xBD,0x7E,0xA8,0x13,0xEB,0xD3,0x15,0xDD,0xFB,0xC9,0x9D,0x61,0x2F,0xBE,0x9D,
0x23,0x65,0x51,0x6A,0x84,0xF9,0xC9,0xD7,0x23,0xBF,0x65,0x19,0xDC,0x03,0xF3,0x24,
0x33,0xB6,0x1E,0x57,0x5C,0xAC,0x25,0x89,0x4D,0xC5,0x9C,0x99,0x15,0x07,0xCF,0xBA,
0xC5,0x9B,0x15,0x4D,0x8D,0x2A,0x1E,0x1F,0xEA,0x2B,0x2F,0x64,0xA9,0x50,0x3D,0xAB,

0x50,0x77,0xE9,0xC0,0xAC,0x6D,0x3F,0xCA,0xCF,0x71,0x7D,0x80,0xA6,0xFD,0xFF,0xB5,
0xBD,0x6F,0x24,0x7B,0x00,0x99,0x5D,0xB1,0x48,0xB0,0x28,0x7F,0x80,0xEC,0xBF,0x6F,
0x6E,0x39,0x90,0x42,0xD9,0x4E,0x2E,0x12,0x66,0xC8,0xCF,0x3B,0x3F,0x10,0x7D,0x79,
0x00,0xD3,0x1F,0x21,0x93,0x34,0xD7,0x19,0x22,0xA2,0x08,0x20,0xB9,0xB9,0xEF,0x51,

0x99,0xDE,0xBF,0xD4,0x09,0x75,0xE9,0x8A,0xEE,0xFD,0xE4,0x4E,0x30,0x17,0xDF,0xCE,
0x11,0xB2,0x28,0x35,0xC2,0x7C,0x64,0xEB,0x91,0x5F,0x32,0x0C,0x6E,0x00,0xF9,0x92,
0x19,0xDB,0x8F,0xAB,0xAE,0xD6,0x12,0xC4,0x26,0x62,0xCE,0xCC,0x0A,0x03,0xE7,0xDD,
0xE2,0x4D,0x8A,0xA6,0x46,0x95,0x0F,0x8F,0xF5,0x15,0x97,0x32,0xD4,0x28,0x1E,0x55
};




/* struct describing a single operator */
typedef struct
{
	uint32_t phase;					/* accumulated operator phase */
	uint32_t freq;					/* operator frequency count */
	int32_t dt1;					/* current DT1 (detune 1 phase inc/decrement) value */
	uint32_t mul;					/* frequency count multiply */
	uint32_t dt1_i;					/* DT1 index * 32 */
	uint32_t dt2;					/* current DT2 (detune 2) value */

	int32_t *connect;				/* operator output 'direction' */

	/* only M1 (operator 0) is filled with this data: */
	int32_t *mem_connect;			/* where to put the delayed sample (MEM) */
	int32_t mem_value;				/* delayed sample (MEM) value */

	/* channel specific data; note: each operator number 0 contains channel specific data */
	uint32_t fb_shift;				/* feedback shift value for operators 0 in each channel */
	int32_t fb_out_curr;			/* operator feedback value (used only by operators 0) */
	int32_t fb_out_prev;			/* previous feedback value (used only by operators 0) */
	uint32_t kc;						/* channel KC (copied to all operators) */
	uint32_t kc_i;					/* just for speedup */
	uint32_t pms;					/* channel PMS */
	uint32_t ams;					/* channel AMS */
	/* end of channel specific data */

	uint32_t AMmask;					/* LFO Amplitude Modulation enable mask */
	uint32_t state;					/* Envelope state: 4-attack(AR) 3-decay(D1R) 2-sustain(D2R) 1-release(RR) 0-off */
	uint8_t  eg_sh_ar;				/*  (attack state) */
	uint8_t  eg_sel_ar;				/*  (attack state) */
	uint32_t tl;						/* Total attenuation Level */
	int32_t volume;					/* current envelope attenuation level */
	uint8_t  eg_sh_d1r;				/*  (decay state) */
	uint8_t  eg_sel_d1r;				/*  (decay state) */
	uint32_t d1l;					/* envelope switches to sustain state after reaching this level */
	uint8_t  eg_sh_d2r;				/*  (sustain state) */
	uint8_t  eg_sel_d2r;				/*  (sustain state) */
	uint8_t  eg_sh_rr;				/*  (release state) */
	uint8_t  eg_sel_rr;				/*  (release state) */

	uint32_t key;					/* 0=last key was KEY OFF, 1=last key was KEY ON */

	uint32_t ks;						/* key scale    */
	uint32_t ar;						/* attack rate  */
	uint32_t d1r;					/* decay rate   */
	uint32_t d2r;					/* sustain rate */
	uint32_t rr;						/* release rate */

} FM_OPM;



typedef struct {
    FM_OPM   oper[32];
    uint32_t pan[16];
    uint32_t eg_cnt;
    uint32_t eg_timer;
    uint32_t eg_timer_add;
    uint32_t eg_timer_overflow;
    uint32_t lfo_phase;
    uint32_t lfo_timer;
    uint32_t lfo_timer_add;
    uint32_t lfo_overflow;
    uint32_t lfo_counter;
    uint32_t lfo_counter_add;
    uint8_t  lfo_wsel;
    uint8_t  amd;
    int8_t   pmd;
    uint8_t  pad0;
    uint32_t lfa;
    int32_t  lfp;
    uint8_t  test;
    uint8_t  ct;
    uint8_t  timer_a_en;
    uint8_t  timer_b_en;
    int32_t  timer_a_cnt;
    int32_t  timer_b_cnt;
    uint32_t timer_A_index;
    uint32_t timer_B_index;
    uint32_t noise;
    uint32_t noise_rng;
    uint32_t noise_p;
    uint32_t noise_f;
    uint32_t csm_req;
    uint32_t irq_enable;
    uint32_t status;
    uint8_t  connect[8];
} ym2151_state_t;

static ym2151_state_t YM2151;
static ym2151_state_t * const ym2151 = &YM2151;
static ym2151_irq_cb_t ym2151_irq_cb = NULL;

static int32_t chanout[8];
static int32_t m2, c1, c2;
static int32_t mem;

#define KEY_ON(op, key_set)																\
{																						\
	if (!(op)->key)																		\
	{																					\
		int incr;																		\
		(op)->phase = 0;			/* clear phase */									\
		(op)->state = EG_ATT;		/* KEY ON = attack */								\
		incr = eg_inc[(op)->eg_sel_ar + ((ym2151->eg_cnt >> (op)->eg_sh_ar) & 7)];		\
		(op)->volume += (~(op)->volume * incr) >> 4;									\
		if ((op)->volume <= MIN_ATT_INDEX)												\
		{																				\
			(op)->volume = MIN_ATT_INDEX;												\
			(op)->state = EG_DEC;														\
		}																				\
	}																					\
	(op)->key |= key_set;																\
}

#define KEY_OFF(op, key_clr)															\
{																						\
	if ((op)->key)																		\
	{																					\
		(op)->key &= key_clr;															\
		if (!(op)->key)																	\
		{																				\
			if ((op)->state>EG_REL)														\
				(op)->state = EG_REL;/* KEY OFF = release */							\
		}																				\
	}																					\
}




static void envelope_KONKOFF(FM_OPM *op, int v)
{
	if (v & 0x08)	/* M1 */
		KEY_ON (op+0, 1)
	else
		KEY_OFF(op+0,~1)

	if (v & 0x20)	/* M2 */
		KEY_ON (op+1, 1)
	else
		KEY_OFF(op+1,~1)

	if (v & 0x10)	/* C1 */
		KEY_ON (op+2, 1)
	else
		KEY_OFF(op+2,~1)

	if (v & 0x40)	/* C2 */
		KEY_ON (op+3, 1)
	else
		KEY_OFF(op+3,~1)
}



static void set_connect(FM_OPM *om1, int ch, int v)
{
	FM_OPM *om2 = om1 + 1;
	FM_OPM *oc1 = om1 + 2;

	/* set connect algorithm */

	/* MEM is simply one sample delay */

	switch (v & 7)
	{
	case 0:
		/* M1---C1---MEM---M2---C2---OUT */
		om1->connect = &c1;
		oc1->connect = &mem;
		om2->connect = &c2;
		om1->mem_connect = &m2;
		break;

	case 1:
		/* M1------+-MEM---M2---C2---OUT */
		/*      C1-+                     */
		om1->connect = &mem;
		oc1->connect = &mem;
		om2->connect = &c2;
		om1->mem_connect = &m2;
		break;

	case 2:
		/* M1-----------------+-C2---OUT */
		/*      C1---MEM---M2-+          */
		om1->connect = &c2;
		oc1->connect = &mem;
		om2->connect = &c2;
		om1->mem_connect = &m2;
		break;

	case 3:
		/* M1---C1---MEM------+-C2---OUT */
		/*                 M2-+          */
		om1->connect = &c1;
		oc1->connect = &mem;
		om2->connect = &c2;
		om1->mem_connect = &c2;
		break;

	case 4:
		/* M1---C1-+-OUT */
		/* M2---C2-+     */
		/* MEM: not used */
		om1->connect = &c1;
		oc1->connect = &chanout[ch];
		om2->connect = &c2;
		om1->mem_connect = &mem;	/* store it anywhere where it will not be used */
		break;

	case 5:
		/*    +----C1----+     */
		/* M1-+-MEM---M2-+-OUT */
		/*    +----C2----+     */
		om1->connect = 0;	/* special mark */
		oc1->connect = &chanout[ch];
		om2->connect = &chanout[ch];
		om1->mem_connect = &m2;
		break;

	case 6:
		/* M1---C1-+     */
		/*      M2-+-OUT */
		/*      C2-+     */
		/* MEM: not used */
		om1->connect = &c1;
		oc1->connect = &chanout[ch];
		om2->connect = &chanout[ch];
		om1->mem_connect = &mem;	/* store it anywhere where it will not be used */
		break;

	case 7:
		/* M1-+     */
		/* C1-+-OUT */
		/* M2-+     */
		/* C2-+     */
		/* MEM: not used*/
		om1->connect = &chanout[ch];
		oc1->connect = &chanout[ch];
		om2->connect = &chanout[ch];
		om1->mem_connect = &mem;	/* store it anywhere where it will not be used */
		break;
	}
}


static void refresh_EG(FM_OPM *op)
{
	uint32_t kc;
	uint32_t v;

	kc = op->kc;

	/* v = 32 + 2*RATE + RKS = max 126 */

	v = kc >> op->ks;
	if ((op->ar+v) < 32+62)
	{
		op->eg_sh_ar  = eg_rate_shift [op->ar  + v];
		op->eg_sel_ar = eg_rate_select[op->ar  + v];
	}
	else
	{
		op->eg_sh_ar  = 0;
		op->eg_sel_ar = 17*RATE_STEPS;
	}
	op->eg_sh_d1r = eg_rate_shift [op->d1r + v];
	op->eg_sel_d1r= eg_rate_select[op->d1r + v];
	op->eg_sh_d2r = eg_rate_shift [op->d2r + v];
	op->eg_sel_d2r= eg_rate_select[op->d2r + v];
	op->eg_sh_rr  = eg_rate_shift [op->rr  + v];
	op->eg_sel_rr = eg_rate_select[op->rr  + v];


	op+=1;

	v = kc >> op->ks;
	if ((op->ar+v) < 32+62)
	{
		op->eg_sh_ar  = eg_rate_shift [op->ar  + v];
		op->eg_sel_ar = eg_rate_select[op->ar  + v];
	}
	else
	{
		op->eg_sh_ar  = 0;
		op->eg_sel_ar = 17*RATE_STEPS;
	}
	op->eg_sh_d1r = eg_rate_shift [op->d1r + v];
	op->eg_sel_d1r= eg_rate_select[op->d1r + v];
	op->eg_sh_d2r = eg_rate_shift [op->d2r + v];
	op->eg_sel_d2r= eg_rate_select[op->d2r + v];
	op->eg_sh_rr  = eg_rate_shift [op->rr  + v];
	op->eg_sel_rr = eg_rate_select[op->rr  + v];

	op+=1;

	v = kc >> op->ks;
	if ((op->ar+v) < 32+62)
	{
		op->eg_sh_ar  = eg_rate_shift [op->ar  + v];
		op->eg_sel_ar = eg_rate_select[op->ar  + v];
	}
	else
	{
		op->eg_sh_ar  = 0;
		op->eg_sel_ar = 17*RATE_STEPS;
	}
	op->eg_sh_d1r = eg_rate_shift [op->d1r + v];
	op->eg_sel_d1r= eg_rate_select[op->d1r + v];
	op->eg_sh_d2r = eg_rate_shift [op->d2r + v];
	op->eg_sel_d2r= eg_rate_select[op->d2r + v];
	op->eg_sh_rr  = eg_rate_shift [op->rr  + v];
	op->eg_sel_rr = eg_rate_select[op->rr  + v];

	op+=1;

	v = kc >> op->ks;
	if ((op->ar+v) < 32+62)
	{
		op->eg_sh_ar  = eg_rate_shift [op->ar  + v];
		op->eg_sel_ar = eg_rate_select[op->ar  + v];
	}
	else
	{
		op->eg_sh_ar  = 0;
		op->eg_sel_ar = 17*RATE_STEPS;
	}
	op->eg_sh_d1r = eg_rate_shift [op->d1r + v];
	op->eg_sel_d1r= eg_rate_select[op->d1r + v];
	op->eg_sh_d2r = eg_rate_shift [op->d2r + v];
	op->eg_sel_d2r= eg_rate_select[op->d2r + v];
	op->eg_sh_rr  = eg_rate_shift [op->rr  + v];
	op->eg_sel_rr = eg_rate_select[op->rr  + v];
}


/* write a register on YM2151 chip number 'n' */
void ym2151_write_reg(uint8_t r, uint8_t v)
{
	FM_OPM *op = &ym2151->oper[((r & 7) << 2) + ((r & 0x18) >> 3)];

	/* adjust bus to 8 bits */
	r &= 0xff;
	v &= 0xff;

	switch (r & 0xe0)
	{
	case 0x00:
		switch(r)
		{
		case 0x01:	/* LFO reset(bit 1), Test Register (other bits) */
			ym2151->test = v;
			if (v&2) ym2151->lfo_phase = 0;
			break;

		case 0x08:
			envelope_KONKOFF(&ym2151->oper[(v & 7) << 2], v);
			break;

		case 0x0f:	/* noise mode enable, noise period */
			ym2151->noise = v;
			ym2151->noise_f = ym2151_noise_22050[v & 0x1f];
			break;

		case 0x10:	/* timer A hi */
			ym2151->timer_A_index = (ym2151->timer_A_index & 0x003) | (v << 2);
			break;

		case 0x11:	/* timer A low */
			ym2151->timer_A_index = (ym2151->timer_A_index & 0x3fc) | (v & 3);
			break;

		case 0x12:	/* timer B */
			ym2151->timer_B_index = v;
			break;

		case 0x14:	/* CSM, irq flag reset, irq enable, timer start/stop */

			ym2151->irq_enable = v;	/* bit 3-timer B, bit 2-timer A, bit 7 - CSM */

			if (v & 0x20)	/* reset timer B irq flag */
			{
				int oldstate = ym2151->status & 3;

				ym2151->status &= 0xfd;
				if (oldstate == 2) if (ym2151_irq_cb) ym2151_irq_cb(0);
			}

			if (v & 0x10)	/* reset timer A irq flag */
			{
				int oldstate = ym2151->status & 3;

				ym2151->status &= 0xfe;
				if (oldstate == 1) if (ym2151_irq_cb) ym2151_irq_cb(0);
			}

			if (v & 0x02) /* load and start timer B */
            {
                if (!ym2151->timer_b_en) {
                    ym2151->timer_b_en  = 1;
                    ym2151->timer_b_cnt = (int32_t)(1024u * (256u - ym2151->timer_B_index));
                }
            } else {
                ym2151->timer_b_en = 0;
            }
            if (v & 0x01) /* load and start timer A */
            {
                if (!ym2151->timer_a_en) {
                    ym2151->timer_a_en  = 1;
                    ym2151->timer_a_cnt = (int32_t)(64u * (1024u - ym2151->timer_A_index));
                }
            } else {
                ym2151->timer_a_en = 0;
            }
            break;

		case 0x18:	/* LFO frequency */
			ym2151->lfo_overflow    = (1 << ((15 - (v >> 4)) + 3)) * (1 << LFO_SH);
			ym2151->lfo_counter_add = 0x10 + (v & 0x0f);
			break;

		case 0x19:	/* PMD (bit 7==1) or AMD (bit 7==0) */
			if (v & 0x80)
				ym2151->pmd = v & 0x7f;
			else
				ym2151->amd = v & 0x7f;
			break;

		case 0x1b:	/* CT2, CT1, LFO waveform */
			ym2151->ct = v >> 6;
			ym2151->lfo_wsel = v & 3;
			break;

		default:
//			logerror("YM2151 Write %02x to undocumented register #%02x\n",v,r);
			break;
		}
		break;

	case 0x20:
		op = &ym2151->oper[(r & 7) << 2];
		switch (r & 0x18)
		{
		case 0x00:	/* RL enable, Feedback, Connection */
			op->fb_shift = ((v >> 3) & 7) ? ((v >> 3) & 7) + 6 : 0;
			ym2151->pan[r & 7] = (v & 0xc0u) ? ~0u : 0u;
			ym2151->connect[r & 7] = v & 7;
			set_connect(op, r & 7, v & 7);
			break;

		case 0x08:	/* Key Code */
			v &= 0x7f;
			if ((uint32_t)v != op->kc)
			{
				uint32_t kc, kc_channel;

				kc_channel = (v - (v >> 2)) << 6;
				kc_channel += 768;
				kc_channel |= (op->kc_i & 63);

				(op+0)->kc = v;
				(op+0)->kc_i = kc_channel;
				(op+1)->kc = v;
				(op+1)->kc_i = kc_channel;
				(op+2)->kc = v;
				(op+2)->kc_i = kc_channel;
				(op+3)->kc = v;
				(op+3)->kc_i = kc_channel;

				kc = v>>2;

				(op+0)->dt1 = ym2151_dt1_22050[(op+0)->dt1_i + kc];
				(op+0)->freq = ((ym2151_get_freq(kc_channel + (op+0)->dt2) + (op+0)->dt1) * (op+0)->mul) >> 1;

				(op+1)->dt1 = ym2151_dt1_22050[(op+1)->dt1_i + kc];
				(op+1)->freq = ((ym2151_get_freq(kc_channel + (op+1)->dt2) + (op+1)->dt1) * (op+1)->mul) >> 1;

				(op+2)->dt1 = ym2151_dt1_22050[(op+2)->dt1_i + kc];
				(op+2)->freq = ((ym2151_get_freq(kc_channel + (op+2)->dt2) + (op+2)->dt1) * (op+2)->mul) >> 1;

				(op+3)->dt1 = ym2151_dt1_22050[(op+3)->dt1_i + kc];
				(op+3)->freq = ((ym2151_get_freq(kc_channel + (op+3)->dt2) + (op+3)->dt1) * (op+3)->mul) >> 1;

				refresh_EG(op);
			}
			break;

		case 0x10:	/* Key Fraction */
			v >>= 2;
			if ((uint32_t)v !=  (op->kc_i & 63))
			{
				uint32_t kc_channel;

				kc_channel = v;
				kc_channel |= (op->kc_i & ~63);

				(op+0)->kc_i = kc_channel;
				(op+1)->kc_i = kc_channel;
				(op+2)->kc_i = kc_channel;
				(op+3)->kc_i = kc_channel;

				(op+0)->freq = ((ym2151_get_freq(kc_channel + (op+0)->dt2) + (op+0)->dt1) * (op+0)->mul) >> 1;
				(op+1)->freq = ((ym2151_get_freq(kc_channel + (op+1)->dt2) + (op+1)->dt1) * (op+1)->mul) >> 1;
				(op+2)->freq = ((ym2151_get_freq(kc_channel + (op+2)->dt2) + (op+2)->dt1) * (op+2)->mul) >> 1;
				(op+3)->freq = ((ym2151_get_freq(kc_channel + (op+3)->dt2) + (op+3)->dt1) * (op+3)->mul) >> 1;
			}
			break;

		case 0x18:	/* PMS, AMS */
			op->pms = (v>>4) & 7;
			op->ams = (v & 3);
			break;
		}
		break;

	case 0x40:		/* DT1, MUL */
		{
			uint32_t olddt1_i = op->dt1_i;
			uint32_t oldmul = op->mul;

			op->dt1_i = (v&0x70)<<1;
			op->mul   = (v&0x0f) ? (v&0x0f)<<1: 1;

			if (olddt1_i != op->dt1_i)
				op->dt1 = ym2151_dt1_22050[op->dt1_i + (op->kc>>2)];

			if ((olddt1_i != op->dt1_i) || (oldmul != op->mul))
				op->freq = ((ym2151_get_freq(op->kc_i + op->dt2) + op->dt1) * op->mul) >> 1;
		}
		break;

	case 0x60:		/* TL */
		op->tl = (v&0x7f)<<(ENV_BITS-7); /* 7bit TL */
		break;

	case 0x80:		/* KS, AR */
		{
			uint32_t oldks = op->ks;
			uint32_t oldar = op->ar;

			op->ks = 5-(v>>6);
			op->ar = (v&0x1f) ? 32 + ((v&0x1f)<<1) : 0;

			if ((op->ar != oldar) || (op->ks != oldks))
			{
				if ((op->ar + (op->kc>>op->ks)) < 32+62)
				{
					op->eg_sh_ar  = eg_rate_shift [op->ar  + (op->kc>>op->ks)];
					op->eg_sel_ar = eg_rate_select[op->ar  + (op->kc>>op->ks)];
				}
				else
				{
					op->eg_sh_ar  = 0;
					op->eg_sel_ar = 17*RATE_STEPS;
				}
			}

			if (op->ks != oldks)
			{
				op->eg_sh_d1r = eg_rate_shift [op->d1r + (op->kc>>op->ks)];
				op->eg_sel_d1r= eg_rate_select[op->d1r + (op->kc>>op->ks)];
				op->eg_sh_d2r = eg_rate_shift [op->d2r + (op->kc>>op->ks)];
				op->eg_sel_d2r= eg_rate_select[op->d2r + (op->kc>>op->ks)];
				op->eg_sh_rr  = eg_rate_shift [op->rr  + (op->kc>>op->ks)];
				op->eg_sel_rr = eg_rate_select[op->rr  + (op->kc>>op->ks)];
			}
		}
		break;

	case 0xa0:		/* LFO AM enable, D1R */
		op->AMmask = (v&0x80) ? ~0 : 0;
		op->d1r    = (v&0x1f) ? 32 + ((v&0x1f)<<1) : 0;
		op->eg_sh_d1r = eg_rate_shift [op->d1r + (op->kc>>op->ks)];
		op->eg_sel_d1r= eg_rate_select[op->d1r + (op->kc>>op->ks)];
		break;

	case 0xc0:		/* DT2, D2R */
		{
			uint32_t olddt2 = op->dt2;
			op->dt2 = dt2_tab[v>>6];
			if (op->dt2 != olddt2)
				op->freq = ((ym2151_get_freq(op->kc_i + op->dt2) + op->dt1) * op->mul) >> 1;
		}
		op->d2r = (v&0x1f) ? 32 + ((v&0x1f)<<1) : 0;
		op->eg_sh_d2r = eg_rate_shift [op->d2r + (op->kc>>op->ks)];
		op->eg_sel_d2r= eg_rate_select[op->d2r + (op->kc>>op->ks)];
		break;

	case 0xe0:		/* D1L, RR */
		op->d1l = ym2151_d1l_tab[v>>4];
		op->rr  = 34 + ((v&0x0f)<<2);
		op->eg_sh_rr  = eg_rate_shift [op->rr  + (op->kc>>op->ks)];
		op->eg_sel_rr = eg_rate_select[op->rr  + (op->kc>>op->ks)];
		break;
	}
}


uint8_t ym2151_read_status(void)
{
	return ym2151->status;
}


#define volume_calc(OP) ((OP)->tl + ((uint32_t)(OP)->volume) + (AM & (OP)->AMmask))


static inline int32_t op_calc(uint32_t phase, uint32_t env, int32_t pm)
{
	env = (env << 3) + ym2151_sin_tab[(((int32_t)((phase & ~FREQ_MASK) + (pm))) >> FREQ_SH) & SIN_MASK];

	return ((env < TL_TAB_LEN) ? ym2151_get_tl(env) : 0);
}

static void chan_calc(uint32_t chan)
{
	FM_OPM *op = &ym2151->oper[chan << 2];		/* M1 */
	uint32_t AM = ((op->ams) ? ym2151->lfa << (op->ams - 1) : 0);
	uint32_t env;

	chanout[chan] = m2 = c1 = c2 = mem = 0;

	*op->mem_connect = op->mem_value;	/* restore delayed sample (MEM) value to m2 or c2 */

	if (!op->connect)
		/* algorithm 5 */
		mem = c1 = c2 = op->fb_out_curr;
	else
		/* other algorithms */
		*op->connect = op->fb_out_curr;

	env = volume_calc(op);
	if (env < ENV_QUIET)
	{
		int32_t out = ((op->fb_shift) ? (op->fb_out_prev + op->fb_out_curr) << op->fb_shift : 0);

		op->fb_out_prev = op->fb_out_curr;
		op->fb_out_curr = op_calc(op->phase, env, out);
	}
	else
	{
		op->fb_out_prev = op->fb_out_curr;
		op->fb_out_curr = 0;
	}

	env = volume_calc(op+1);	/* M2 */
	if (env < ENV_QUIET)
	{
		*(op+1)->connect += op_calc((op+1)->phase, env, m2 << 15);
	}

	env = volume_calc(op+2);	/* C1 */
	if (env < ENV_QUIET)
	{
		*(op+2)->connect += op_calc((op+2)->phase, env, c1 << 15);
	}

	env = volume_calc(op+3);	/* C2 */
	if (env < ENV_QUIET)
	{
		chanout[chan] += op_calc((op+3)->phase, env, c2 << 15);
	}

	/* M1 */
	op->mem_value = mem;
}


static void chan7_calc_noise(void)
{
	FM_OPM *op = &ym2151->oper[7 * 4];		/* M1 */
	uint32_t AM = ((op->ams) ? ym2151->lfa << (op->ams - 1) : 0);
	uint32_t env;

	chanout[7] = m2 = c1 = c2 = mem = 0;

	*op->mem_connect = op->mem_value;	/* restore delayed sample (MEM) value to m2 or c2 */

	if (!op->connect)
		/* algorithm 5 */
		mem = c1 = c2 = op->fb_out_curr;
	else
		/* other algorithms */
		*op->connect = op->fb_out_curr;

	env = volume_calc(op);
	if (env < ENV_QUIET)
	{
		int32_t out = ((op->fb_shift) ? (op->fb_out_prev + op->fb_out_curr) << op->fb_shift : 0);

		op->fb_out_prev = op->fb_out_curr;
		op->fb_out_curr = op_calc(op->phase, env, out);
	}
	else
	{
		op->fb_out_prev = op->fb_out_curr;
		op->fb_out_curr = 0;
	}

	env = volume_calc(op+1);	/* M2 */
	if (env < ENV_QUIET)
	{
		*(op+1)->connect += op_calc((op+1)->phase, env, m2 << 15);
	}

	env = volume_calc(op+2);	/* C1 */
	if (env < ENV_QUIET)
	{
		*(op+2)->connect += op_calc((op+2)->phase, env, c1 << 15);
	}

	env = volume_calc(op+3);	/* C2 */
	if (env < 0x3ff)
	{
		env = (env ^ 0x3ff) << 1;
		chanout[7] += ((ym2151->noise_rng & 0x10000) ? env : -env);
	}

	/* M1 */
	op->mem_value = mem;
}


static void advance_eg(void)
{
	FM_OPM *op;
	uint32_t i;

	ym2151->eg_timer += ym2151->eg_timer_add;

	while (ym2151->eg_timer >= ym2151->eg_timer_overflow)
	{
		ym2151->eg_timer -= ym2151->eg_timer_overflow;

		ym2151->eg_cnt++;

		/* envelope generator */
		op = &ym2151->oper[0];	/* CH 0 M1 */
		i = 32;
		do
		{
			switch (op->state)
			{
			case EG_ATT:	/* attack phase */
				if (!(ym2151->eg_cnt & ((1 << op->eg_sh_ar) - 1)))
				{
					op->volume += (~op->volume * (eg_inc[op->eg_sel_ar + ((ym2151->eg_cnt >> op->eg_sh_ar) & 7)])) >> 4;

					if (op->volume <= MIN_ATT_INDEX)
					{
						op->volume = MIN_ATT_INDEX;
						op->state = EG_DEC;
					}
				}
				break;

			case EG_DEC:	/* decay phase */
				if (!(ym2151->eg_cnt & ((1 << op->eg_sh_d1r) - 1)))
				{
					op->volume += eg_inc[op->eg_sel_d1r + ((ym2151->eg_cnt >> op->eg_sh_d1r) & 7)];

					if ((uint32_t)op->volume >= op->d1l)
						op->state = EG_SUS;
				}
				break;

			case EG_SUS:	/* sustain phase */
				if (!(ym2151->eg_cnt & ((1 << op->eg_sh_d2r) - 1)))
				{
					op->volume += eg_inc[op->eg_sel_d2r + ((ym2151->eg_cnt >> op->eg_sh_d2r) & 7)];

					if (op->volume >= MAX_ATT_INDEX)
					{
						op->volume = MAX_ATT_INDEX;
						op->state = EG_OFF;
					}
				}
				break;

			case EG_REL:	/* release phase */
				if (!(ym2151->eg_cnt & ((1 << op->eg_sh_rr) - 1)))
				{
					op->volume += eg_inc[op->eg_sel_rr + ((ym2151->eg_cnt >> op->eg_sh_rr) & 7)];

					if (op->volume >= MAX_ATT_INDEX)
					{
						op->volume = MAX_ATT_INDEX;
						op->state = EG_OFF;
					}
				}
				break;
			}
			op++;
			i--;
		} while (i);
	}
}


static void advance(void)
{
	FM_OPM *op;
	uint32_t i;
	int a,p;

	/* LFO */
	if (ym2151->test & 2)
		ym2151->lfo_phase = 0;
	else
	{
		ym2151->lfo_timer += ym2151->lfo_timer_add;
		if (ym2151->lfo_timer >= ym2151->lfo_overflow)
		{
			ym2151->lfo_timer   -= ym2151->lfo_overflow;
			ym2151->lfo_counter += ym2151->lfo_counter_add;
			ym2151->lfo_phase   += ym2151->lfo_counter >> 4;
			ym2151->lfo_phase   &= 255;
			ym2151->lfo_counter &= 15;
		}
	}

	i = ym2151->lfo_phase;
	/* calculate LFO AM and PM waveform value (all verified on real chip, except for noise algorithm which is impossible to analyse)*/
	switch (ym2151->lfo_wsel)
	{
	case 0:
		/* saw */
		/* AM: 255 down to 0 */
		/* PM: 0 to 127, -127 to 0 (at PMD=127: LFP = 0 to 126, -126 to 0) */
		a = 255 - i;
		p = (i < 128) ? i : i - 255;
		break;

	case 1:
		/* square */
		/* AM: 255, 0 */
		/* PM: 128,-128 (LFP = exactly +PMD, -PMD) */
		if (i < 128){
			a = 255;
			p = 128;
		}else{
			a = 0;
			p = -128;
		}
		break;

	case 2:
		/* triangle */
		/* AM: 255 down to 1 step -2; 0 up to 254 step +2 */
		/* PM: 0 to 126 step +2, 127 to 1 step -2, 0 to -126 step -2, -127 to -1 step +2*/
		a = (i < 128) ? 255 - (i << 1) : (i << 1) - 256;

		if (i < 64)					/* i = 0..63 */
			p = i << 1;				/* 0 to 126 step +2 */
		else if (i < 128)			/* i = 64..127 */
			p = 255 - (i << 1);		/* 127 to 1 step -2 */
		else if (i < 192)			/* i = 128..191 */
			p = 256 - (i << 1);		/* 0 to -126 step -2*/
		else						/* i = 192..255 */
			p = (i << 1) - 511;		/*-127 to -1 step +2*/
		break;

	case 3:
	default:	/*keep the compiler happy*/
		/* random */
		/* the real algorithm is unknown !!!
            We just use a snapshot of data from real chip */

		/* AM: range 0 to 255    */
		/* PM: range -128 to 127 */

		a = lfo_noise_waveform[i];
		p = a - 128;
		break;
	}
	ym2151->lfa = a * ym2151->amd >> 7;
	ym2151->lfp = p * ym2151->pmd >> 7;

	/*  The Noise Generator of the YM2151 is 17-bit shift register.
    *   Input to the bit16 is negated (bit0 XOR bit3) (EXNOR).
    *   Output of the register is negated (bit0 XOR bit3).
    *   Simply use bit16 as the noise output.
    */
	ym2151->noise_p += ym2151->noise_f;
	i = (ym2151->noise_p >> 16);	/* number of events (shifts of the shift register) */
	ym2151->noise_p &= 0xffff;
	while (i)
	{
		uint32_t j;
		j = ((ym2151->noise_rng ^ (ym2151->noise_rng >> 3)) & 1) ^ 1;
		ym2151->noise_rng = (j << 16) | (ym2151->noise_rng >> 1);
		i--;
	}


	/* phase generator */
	op = &ym2151->oper[0];	/* CH 0 M1 */
	i = 8;
	do
	{
		if (op->pms)	/* only when phase modulation from LFO is enabled for this channel */
		{
			int32_t mod_ind = ym2151->lfp;		/* -128..+127 (8bits signed) */
			if (op->pms < 6)
				mod_ind >>= (6 - op->pms);
			else
				mod_ind <<= (op->pms - 5);

			if (mod_ind)
			{
				uint32_t kc_channel =	op->kc_i + mod_ind;
				(op+0)->phase += ((ym2151_get_freq(kc_channel + (op+0)->dt2) + (op+0)->dt1) * (op+0)->mul) >> 1;
				(op+1)->phase += ((ym2151_get_freq(kc_channel + (op+1)->dt2) + (op+1)->dt1) * (op+1)->mul) >> 1;
				(op+2)->phase += ((ym2151_get_freq(kc_channel + (op+2)->dt2) + (op+2)->dt1) * (op+2)->mul) >> 1;
				(op+3)->phase += ((ym2151_get_freq(kc_channel + (op+3)->dt2) + (op+3)->dt1) * (op+3)->mul) >> 1;
			}
			else		/* phase modulation from LFO is equal to zero */
			{
				(op+0)->phase += (op+0)->freq;
				(op+1)->phase += (op+1)->freq;
				(op+2)->phase += (op+2)->freq;
				(op+3)->phase += (op+3)->freq;
			}
		}
		else			/* phase modulation from LFO is disabled */
		{
			(op+0)->phase += (op+0)->freq;
			(op+1)->phase += (op+1)->freq;
			(op+2)->phase += (op+2)->freq;
			(op+3)->phase += (op+3)->freq;
		}

		op += 4;
		i--;
	} while (i);


	/* CSM is calculated *after* the phase generator calculations (verified on real chip)
    * CSM keyon line seems to be ORed with the KO line inside of the chip.
    * The result is that it only works when KO (register 0x08) is off, ie. 0
    *
    * Interesting effect is that when timer A is set to 1023, the KEY ON happens
    * on every sample, so there is no KEY OFF at all - the result is that
    * the sound played is the same as after normal KEY ON.
    */

	if (ym2151->csm_req)			/* CSM KEYON/KEYOFF seqeunce request */
	{
		if (ym2151->csm_req == 2)	/* KEY ON */
		{
			op = &ym2151->oper[0];	/* CH 0 M1 */
			i = 32;
			do
			{
				KEY_ON(op, 2);
				op++;
				i--;
			} while (i);
			ym2151->csm_req = 1;
		}
		else					/* KEY OFF */
		{
			op = &ym2151->oper[0];	/* CH 0 M1 */
			i = 32;
			do
			{
				KEY_OFF(op, ~2);
				op++;
				i--;
			} while (i);
			ym2151->csm_req = 0;
		}
	}
}




void ym2151_tick_timers(int32_t z80_cycles)
{
    if (ym2151->timer_a_en) {
        ym2151->timer_a_cnt -= z80_cycles;
        while (ym2151->timer_a_cnt <= 0) {
            ym2151->timer_a_cnt += (int32_t)(64u * (1024u - ym2151->timer_A_index));
            if (ym2151->irq_enable & 0x04u) {
                uint32_t oldstate = ym2151->status & 3u;
                ym2151->status |= 1u;
                if (!oldstate && ym2151_irq_cb) ym2151_irq_cb(1);
            }
            if (ym2151->irq_enable & 0x80u) {
                ym2151->csm_req = 2u;
            }
        }
    }
    if (ym2151->timer_b_en) {
        ym2151->timer_b_cnt -= z80_cycles;
        while (ym2151->timer_b_cnt <= 0) {
            ym2151->timer_b_cnt += (int32_t)(1024u * (256u - ym2151->timer_B_index));
            if (ym2151->irq_enable & 0x08u) {
                uint32_t oldstate = ym2151->status & 3u;
                ym2151->status |= 2u;
                if (!oldstate && ym2151_irq_cb) ym2151_irq_cb(1);
            }
        }
    }
}

void ym2151_update_mono(int32_t *mono_buf, int32_t length)
{
    for (int32_t i = 0; i < length; i++) {
        advance_eg();

        chan_calc(0);
        chan_calc(1);
        chan_calc(2);
        chan_calc(3);
        chan_calc(4);
        chan_calc(5);
        chan_calc(6);
        if (ym2151->noise & 0x80u)
            chan7_calc_noise();
        else
            chan_calc(7);

        int32_t sample;
        sample  = chanout[0] & (int32_t)ym2151->pan[0];
        sample += chanout[1] & (int32_t)ym2151->pan[1];
        sample += chanout[2] & (int32_t)ym2151->pan[2];
        sample += chanout[3] & (int32_t)ym2151->pan[3];
        sample += chanout[4] & (int32_t)ym2151->pan[4];
        sample += chanout[5] & (int32_t)ym2151->pan[5];
        sample += chanout[6] & (int32_t)ym2151->pan[6];
        sample += chanout[7] & (int32_t)ym2151->pan[7];
        mono_buf[i] = sample;

        advance();
    }
}

void ym2151_init(ym2151_irq_cb_t irq_cb)
{
    ym2151_irq_cb = irq_cb;
    ym2151_reset();
}

void ym2151_reset(void)
{
    memset(ym2151, 0, sizeof(*ym2151));
    for (int i = 0; i < 32; i++) {
        ym2151->oper[i].volume = MAX_ATT_INDEX;
        ym2151->oper[i].kc_i   = 768;
    }
    ym2151->lfo_timer_add     = YM2151_LFO_TIMER_ADD;
    ym2151->eg_timer_add      = YM2151_EG_TIMER_ADD;
    ym2151->eg_timer_overflow = 3u * (1u << EG_SH);
    ym2151->noise_f           = ym2151_noise_22050[0];

    ym2151_write_reg(0x1b, 0);
    ym2151_write_reg(0x18, 0);
    for (int i = 0x20; i < 0x100; i++) {
        ym2151_write_reg((uint8_t)i, 0);
    }
}

uint32_t ym2151_state_size(void)
{
    return (uint32_t)sizeof(ym2151_state_t);
}

void ym2151_get_state(void *dst)
{
    memcpy(dst, ym2151, sizeof(ym2151_state_t));
}

void ym2151_set_state(const void *src)
{
    memcpy(ym2151, src, sizeof(ym2151_state_t));
    for (int ch = 0; ch < 8; ch++) {
        set_connect(&ym2151->oper[ch * 4], ch, ym2151->connect[ch]);
    }
}
