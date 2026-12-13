/*
 * Lean TARGET_GNW audio filter override for fceumm-go fast_core.
 * Drops the unused 5.8 KB FIR coefficient tables (fcoeffs.h / NeoFilterSound)
 * while preserving bit-exact SexyFilter high-pass/DC-blocking behavior.
 */
#ifdef TARGET_GNW
#include "build/config.h"
#endif

#if !defined(TARGET_GNW) || (defined(TARGET_GNW) && defined(ENABLE_EMULATOR_NES) && FORCE_NOFRENDO == 0)
#include "fceu-types.h"
#include "fceu-sound.h"
#include "x6502.h"
#include "fceu.h"
#include "filter.h"

int64 sexyfilter_acc1 = 0, sexyfilter_acc2 = 0;

void SexyFilter2(int32 *in, int32 count) {
	(void)in;
	(void)count;
}

void SexyFilter(int32 *in, int32 *out, int32 count) {
	int32 mul1, mul2, vmul;

	mul1 = (94 << 16) / FSettings.SndRate;
	mul2 = (24 << 16) / FSettings.SndRate;
	vmul = (FSettings.SoundVolume << 16) * 3 / 4 / 100;
	vmul *= 2;

	while (count) {
		int64 ino = (int64)*in * vmul;
		sexyfilter_acc1 += ((ino - sexyfilter_acc1) * mul1) >> 16;
		sexyfilter_acc2 += ((ino - sexyfilter_acc1 - sexyfilter_acc2) * mul2) >> 16;
		*in = 0;
		{
			int32 t = (sexyfilter_acc1 - ino + sexyfilter_acc2) >> 16;
			if (t > 32767) t = 32767;
			if (t < -32768) t = -32768;
			*out = t;
		}
		in++;
		out++;
		count--;
	}
}

void MakeFilters(int32 rate) {
	(void)rate;
}
#endif
