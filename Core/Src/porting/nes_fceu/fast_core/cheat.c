#ifdef TARGET_GNW
#include "build/config.h"
#endif

#if !defined(TARGET_GNW) || (defined(TARGET_GNW) && defined(ENABLE_EMULATOR_NES) && FORCE_NOFRENDO == 0)
/*
 * Lean, zero-malloc, zero-MemRead-pollution NES cheat engine for Game & Watch
 * fast_core/ (replaces fceumm-go/src/cheat.c while keeping submodule clean).
 *
 * Key improvements over stock fceumm-go/src/cheat.c:
 *  1. Static fixed-size pool (FAST_MAX_CHEATS = 64) -> zero malloc/free leaks
 *     on live in-game cheat toggles.
 *  2. Uses a 32-bit 2KB page mask (fceu_cheat_page_mask) integrated directly
 *     into fast_core/fceu.c instead of injecting 1-byte SetReadHandler entries:
 *     - Eliminates MemRead[20] overflow hangs and SubCheatsRead() underflow
 *       HardFault crashes.
 *     - Zero overhead when cheats are OFF or on unpatched 2KB ROM pages.
 *     - Supports multiple compare-matched 8-char Game Genie codes at the same
 *       CPU address across different PRG banks.
 *  3. Supports unconditional and conditional periodic RAM/WRAM cheats (type 0)
 *     including internal RAM mirrors ($0000-$1FFF -> $0000-$07FF).
 */

#include <ctype.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "fceu-types.h"
#include "x6502.h"
#include "cheat.h"
#include "fceu.h"
#include "driver.h"

#define FAST_MAX_CHEATS 64

typedef struct {
	uint16 addr;
	uint8  val;
	uint8  type;    /* 0 = periodic RAM/WRAM write, 1 = read substitution (GG/ROM) */
	int16  compare; /* -1 = no compare, 0..255 = compare byte */
	uint8  status;  /* 1 = active, 0 = inactive */
} fast_cheat_t;

static uint8 *CheatRPtrs[64];
uint8 *MMapPtrs[64];

static fast_cheat_t cheat_pool[FAST_MAX_CHEATS];
static uint8 cheat_count = 0;

static fast_cheat_t sub_cheats[FAST_MAX_CHEATS];
uint32 fceu_cheat_page_mask = 0;
uint8  fceu_cheat_sub_count = 0;

#ifdef FCEU_LOW_RAM
extern void fceu_rebuild_fast_masks(void);
#endif

void FCEU_CheatResetRAM(void)
{
	memset(CheatRPtrs, 0, sizeof(CheatRPtrs));
	memset(MMapPtrs, 0, sizeof(MMapPtrs));
}

void FCEU_CheatAddRAM(int s, uint32 A, uint8 *p)
{
	uint32 AB = A >> 10;
	for (int x = s - 1; x >= 0; x--) {
		if (AB + (uint32)x < 64u) {
			CheatRPtrs[AB + (uint32)x] = p - A;
			MMapPtrs[AB + (uint32)x] = p + 1024 * x;
		}
	}
}

void RebuildSubCheats(void)
{
	uint32 mask = 0;
	uint8 sub_n = 0;

	for (uint8 i = 0; i < cheat_count; i++) {
		if (cheat_pool[i].status && cheat_pool[i].type == 1) {
			sub_cheats[sub_n++] = cheat_pool[i];
			mask |= (1u << (cheat_pool[i].addr >> 11));
		}
	}

	fceu_cheat_sub_count = sub_n;
	fceu_cheat_page_mask = mask;
#ifdef FCEU_LOW_RAM
	fceu_rebuild_fast_masks();
#endif
}

/*
 * Fast read-substitution lookup called by fast_core/fceu.c ONLY on patched 2KB pages.
 * Returns:
 *   1 -> unconditional match found, *out_val populated (no raw read required)
 *  -1 -> at least one compare-based cheat matches addr (caller reads raw byte)
 *   0 -> no cheat matches this exact address
 */
int fceu_cheat_probe_sub(uint16 addr, uint8 *out_val)
{
	int has_cmp = 0;
	for (uint8 i = 0; i < fceu_cheat_sub_count; i++) {
		if (sub_cheats[i].addr == addr) {
			if (sub_cheats[i].compare < 0) {
				*out_val = sub_cheats[i].val;
				return 1;
			}
			has_cmp = -1;
		}
	}
	return has_cmp;
}

uint8 fceu_cheat_apply_compare(uint16 addr, uint8 raw_val)
{
	for (uint8 i = 0; i < fceu_cheat_sub_count; i++) {
		if (sub_cheats[i].addr == addr && sub_cheats[i].compare == (int16)raw_val) {
			return sub_cheats[i].val;
		}
	}
	return raw_val;
}

void FCEU_PowerCheats(void)
{
	RebuildSubCheats();
}

void FCEU_LoadGameCheats(void)
{
	cheat_count = 0;
	RebuildSubCheats();
}

void FCEU_FlushGameCheats(void)
{
	cheat_count = 0;
	RebuildSubCheats();
}

void FCEU_ResetCheats(void)
{
	cheat_count = 0;
	RebuildSubCheats();
}

int FCEUI_AddCheat(const char *name, uint32 addr, uint8 val, int compare, int type)
{
	(void)name;
	if (cheat_count >= FAST_MAX_CHEATS) {
		return 0;
	}
	fast_cheat_t *c = &cheat_pool[cheat_count++];
	c->addr    = (uint16)(addr & 0xFFFFu);
	c->val     = val;
	c->type    = type ? 1u : 0u;
	c->compare = (compare >= 0 && compare <= 255) ? (int16)compare : -1;
	c->status  = 1u;

	RebuildSubCheats();
	return 1;
}

int FCEUI_DelCheat(uint32 which)
{
	if (which >= cheat_count) return 0;
	for (uint32 i = which; i + 1u < cheat_count; i++) {
		cheat_pool[i] = cheat_pool[i + 1u];
	}
	cheat_count--;
	RebuildSubCheats();
	return 1;
}

int FCEUI_ToggleCheat(uint32 which)
{
	if (which >= cheat_count) return 0;
	cheat_pool[which].status ^= 1u;
	RebuildSubCheats();
	return 1;
}

void FCEU_ApplyPeriodicCheats(void)
{
	for (uint8 i = 0; i < cheat_count; i++) {
		const fast_cheat_t *c = &cheat_pool[i];
		if (!c->status || c->type != 0u) continue;
		uint16 a = (c->addr < 0x2000u) ? (uint16)(c->addr & 0x07FFu) : c->addr;
		uint8 *base = CheatRPtrs[a >> 10];
		if (!base) continue;
		if (c->compare < 0 || base[a] == (uint8)c->compare) {
			base[a] = c->val;
		}
	}
}

void FCEUI_ListCheats(int (*callb)(char *name, uint32 a, uint8 v, int compare, int s, int type, void *data), void *data)
{
	for (uint8 i = 0; i < cheat_count; i++) {
		const fast_cheat_t *c = &cheat_pool[i];
		if (!callb(NULL, c->addr, c->val, c->compare, c->status, c->type, data)) {
			break;
		}
	}
}

int FCEUI_GetCheat(uint32 which, char **name, uint32 *a, uint8 *v, int *compare, int *s, int *type)
{
	if (which >= cheat_count) return 0;
	const fast_cheat_t *c = &cheat_pool[which];
	if (name)    *name    = NULL;
	if (a)       *a       = c->addr;
	if (v)       *v       = c->val;
	if (compare) *compare = c->compare;
	if (s)       *s       = c->status;
	if (type)    *type    = c->type;
	return 1;
}

int FCEUI_SetCheat(uint32 which, const char *name, int32 a, int32 v, int compare, int s, int type)
{
	(void)name;
	if (which >= cheat_count) return 0;
	fast_cheat_t *c = &cheat_pool[which];
	if (a >= 0)    c->addr    = (uint16)(a & 0xFFFF);
	if (v >= 0)    c->val     = (uint8)(v & 0xFF);
	if (s >= 0)    c->status  = s ? 1u : 0u;
	if (type >= 0) c->type    = type ? 1u : 0u;
	c->compare = (compare >= 0 && compare <= 255) ? (int16)compare : -1;
	RebuildSubCheats();
	return 1;
}

static int GGtobin(char c)
{
	static const char lets[16] = {
		'A', 'P', 'Z', 'L', 'G', 'I', 'T', 'Y',
		'E', 'O', 'X', 'U', 'K', 'S', 'V', 'N'
	};
	int u = toupper((unsigned char)c);
	for (int x = 0; x < 16; x++) {
		if (lets[x] == u) return x;
	}
	return -1;
}

/* Returns 1 on success, 0 on failure. Sets *a, *v, *c. */
int FCEUI_DecodeGG(const char *str, uint16 *a, uint8 *v, int *c)
{
	if (!str || !a || !v || !c) return 0;
	size_t s = strlen(str);
	if (s != 6u && s != 8u) return 0;

	int n[8];
	for (size_t i = 0; i < s; i++) {
		n[i] = GGtobin(str[i]);
		if (n[i] < 0) return 0;
	}

	uint16 A = 0x8000u;
	uint8  V = 0u;
	uint8  C = 0u;

	V |= (uint8)(n[0] & 0x07);
	V |= (uint8)((n[0] & 0x08) << 4);

	V |= (uint8)((n[1] & 0x07) << 4);
	A |= (uint16)((n[1] & 0x08) << 4);

	A |= (uint16)((n[2] & 0x07) << 4);

	A |= (uint16)((n[3] & 0x07) << 12);
	A |= (uint16)(n[3] & 0x08);

	A |= (uint16)(n[4] & 0x07);
	A |= (uint16)((n[4] & 0x08) << 8);

	if (s == 6u) {
		A |= (uint16)((n[5] & 0x07) << 8);
		V |= (uint8)(n[5] & 0x08);

		*a = A;
		*v = V;
		*c = -1;
		return 1;
	}

	A |= (uint16)((n[5] & 0x07) << 8);
	C |= (uint8)(n[5] & 0x08);

	C |= (uint8)(n[6] & 0x07);
	C |= (uint8)((n[6] & 0x08) << 4);

	C |= (uint8)((n[7] & 0x07) << 4);
	V |= (uint8)(n[7] & 0x08);

	*a = A;
	*v = V;
	*c = (int)C;
	return 1;
}

static int hex_nibble(char ch)
{
	if (ch >= '0' && ch <= '9') return ch - '0';
	if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
	if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
	return -1;
}

int FCEUI_DecodePAR(const char *str, uint16 *a, uint8 *v, int *c, int *type)
{
	if (!str || !a || !v || !c || !type) return 0;
	if (strlen(str) != 8u) return 0;

	uint8 b[4];
	for (int i = 0; i < 4; i++) {
		int hi = hex_nibble(str[i * 2]);
		int lo = hex_nibble(str[i * 2 + 1]);
		if (hi < 0 || lo < 0) return 0;
		b[i] = (uint8)((hi << 4) | lo);
	}

	*a = (uint16)(((uint16)b[1] << 8) | b[2]);
	*v = b[3];
	*c = -1;
	/* RAM & WRAM ($0000-$7FFF) use periodic write so zero-page/stack RdRAMFast stays consistent */
	*type = (*a < 0x8000u) ? 0 : 1;
	return 1;
}

#endif
