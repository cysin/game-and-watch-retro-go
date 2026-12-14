#pragma once

#include <stdint.h>

extern uint8_t __OFFSAVEFLASH_START__;
extern uint8_t __OFFSAVEFLASH_END__;
extern uint8_t __SAVEFLASH_START__;
extern uint8_t __SAVEFLASH_END__;
extern uint8_t __CACHEFLASH_START__;
extern uint8_t __CACHEFLASH_END__;
extern uint8_t __EXTFLASH_START__;
extern uint8_t __EXTFLASH_BASE__;
extern uint32_t __INTFLASH__;  // From linker: 0x08000000 for bank 1, or 0x08100000 for bank 2

extern uint8_t __NULLPTR_LENGTH__;

extern uint8_t _Stack_Redzone_Size;
extern uint8_t _stack_redzone;

extern uint8_t _heap_start;
extern uint8_t _heap_end;

extern uint32_t _siramdata;
extern uint32_t __ram_exec_start__;
extern uint32_t __ram_exec_end__;

extern uint32_t _sitcram_hot;
extern uint32_t __itcram_hot_start__;
extern uint32_t __itcram_hot_end__;
extern uint8_t __itcram_end__[];
extern uint8_t __dtcm_emu_start__[];
extern uint8_t __dtcm_emu_end__[];

extern uint8_t __sram4_start__[];
extern uint8_t __sram4_end__[];

extern uint8_t __configflash_start__;
extern uint8_t __configflash_end__;
extern uint8_t __cacheflash_start__;
extern uint8_t __cacheflash_end__;
extern uint8_t __fbflash_start__;
extern uint8_t __fbflash_end__;

// Array declarations avoid GCC __memcpy_chk false dest_size=1 diagnostics
extern void * __RAM_EMU_START__[];

// NES (FCEUmm) overlay (ITCM zero-wait hot core + AXI RAM_EMU)
extern void * _OVERLAY_NES_FCEU_ITCM_LOAD_START[];
extern uint8_t _OVERLAY_NES_FCEU_ITCM_SIZE;
extern void * _OVERLAY_NES_FCEU_LOAD_START[];
extern uint8_t _OVERLAY_NES_FCEU_SIZE;
extern void * _OVERLAY_NES_FCEU_BSS_START[];
extern uint8_t _OVERLAY_NES_FCEU_BSS_SIZE;
extern uint8_t *_NES_FCEU_ROM_UNPACK_BUFFER;
extern uint8_t _NES_FCEU_ROM_UNPACK_BUFFER_SIZE;

// CPS1 overlays (ITCM zero-wait hot code + AXI RAM_EMU)
extern void * _OVERLAY_CPS1_ITCM_LOAD_START[];
extern uint8_t _OVERLAY_CPS1_ITCM_SIZE;
extern void * _OVERLAY_CPS1_LOAD_START[];
extern uint8_t _OVERLAY_CPS1_SIZE;
extern void * _OVERLAY_CPS1_BSS_START[];
extern uint8_t _OVERLAY_CPS1_BSS_SIZE;
extern uint8_t _CPS1_FREE_RAM_START[];
extern uint8_t _CPS1_FREE_RAM_SIZE;

// Neo Geo MVS overlays (ITCM zero-wait hot code + AXI RAM_EMU)
extern void * _OVERLAY_MVS_ITCM_LOAD_START[];
extern uint8_t _OVERLAY_MVS_ITCM_SIZE;
extern void * _OVERLAY_MVS_LOAD_START[];
extern uint8_t _OVERLAY_MVS_SIZE;
extern void * _OVERLAY_MVS_BSS_START[];
extern uint8_t _OVERLAY_MVS_BSS_SIZE;
extern uint8_t _MVS_FREE_RAM_START[];
extern uint8_t _MVS_FREE_RAM_SIZE;

// Super NES (SNES) overlays (ITCM zero-wait hot code + AXI RAM_EMU)
extern void * _OVERLAY_SNES_ITCM_LOAD_START[];
extern uint8_t _OVERLAY_SNES_ITCM_SIZE;
extern void * _OVERLAY_SNES_LOAD_START[];
extern uint8_t _OVERLAY_SNES_SIZE;
extern void * _OVERLAY_SNES_BSS_START[];
extern uint8_t _OVERLAY_SNES_BSS_SIZE;
extern uint8_t _SNES_FREE_RAM_START[];
extern uint8_t _SNES_FREE_RAM_SIZE;

// Sega Genesis / Mega Drive overlays (ITCM zero-wait hot code + AXI RAM_EMU)
extern void * _OVERLAY_GEN_ITCM_LOAD_START[];
extern uint8_t _OVERLAY_GEN_ITCM_SIZE;
extern void * _OVERLAY_GEN_LOAD_START[];
extern uint8_t _OVERLAY_GEN_SIZE;
extern void * _OVERLAY_GEN_BSS_START[];
extern uint8_t _OVERLAY_GEN_BSS_SIZE;
extern uint8_t _GEN_FREE_RAM_START[];
extern uint8_t _GEN_FREE_RAM_SIZE;
