/*
 * Linker script for Game & Watch Zelda (STM32H7B0VBTx) — FC + CPS1 Custom Firmware
 *
 * Internal SRAM (1,376 KB total):
 *   ITCMRAM :  64 KB @ 0x00000000 (zero-wait instruction TCM + per-emu .overlay_cps1_itcm)
 *   DTCMRAM : 128 KB @ 0x20000000 (zero-wait data TCM: core, heap, stack, hot emu state)
 *   RAM_UC  : 300 KB @ 0x24000000 (uncached LTDC double LCD framebuffers)
 *   RAM_EMU : 724 KB @ 0x2404B000 (cached AXI SRAM mutually exclusive FC / CPS1 overlay)
 *   AHBRAM  : 128 KB @ 0x30000000 (uncached SAI audio DMA + aux pool)
 *   SRAM4   :  32 KB @ 0x38000000 (D3 domain SRAM: audio work / cheat / scratch buffers)
 *
 * Flash:
 *   INTFLASH : 256 KB (BIG_BANK=1) Bank 2 @ 0x08100000 (dual-boot keeps Bank 1 Zelda OS intact)
 *   EXTFLASH :  64 MB OSPI XIP @ 0x90000000 (+ EXTFLASH_OFFSET for stock Zelda firmware)
 */

ENTRY(Reset_Handler)

_estack = _stack_top;

_Heap_Size = 24 * 1024;
_Stack_Redzone_Size = 256;
_Min_Stack_Size = 18 * 1024;

__NULLPTR_LENGTH__  = 0x0;
__ITCMRAM_LENGTH__  = 64K;
__DTCMRAM_LENGTH__  = 128K;
__RAM_UC_LENGTH__   = 300K;
__RAM_CORE_LENGTH__ = 0K;
__RAM_EMU_LENGTH__  = 1024K - __RAM_UC_LENGTH__ - __RAM_CORE_LENGTH__;
__AHBRAM_LENGTH__   = 128K;
__SRAM4_LENGTH__    = 32K;
__FLASH_LENGTH__    = DEFINED(__FLASH_LENGTH__) ? __FLASH_LENGTH__ : 256K;

__EXTFLASH_TOTAL_LENGTH__ = DEFINED(__EXTFLASH_TOTAL_LENGTH__) ? __EXTFLASH_TOTAL_LENGTH__ : 64M;
__EXTFLASH_OFFSET__ = DEFINED(__EXTFLASH_OFFSET__) ? __EXTFLASH_OFFSET__ : 0;
__EXTFLASH_BASE__ = 0x90000000;
__EXTFLASH_START__ = __EXTFLASH_BASE__ + __EXTFLASH_OFFSET__;

__RAM_START__       = 0x24000000;
__RAM_UC_START__    = __RAM_START__;
__RAM_CORE_START__  = __RAM_START__ + __RAM_UC_LENGTH__;
__RAM_EMU_START__   = __RAM_CORE_START__ + __RAM_CORE_LENGTH__;
__RAM_EMU_END__     = __RAM_EMU_START__ + __RAM_EMU_LENGTH__;

INCLUDE build/saveflash.ld
INCLUDE build/cacheflash.ld
INCLUDE build/offsaveflash.ld
__CONFIGFLASH_LENGTH__ = 4096;
__FBFLASH_LENGTH__ = ENABLE_SCREENSHOT ? ((320 * 240 * 2 + 4095) / 4096) * 4096 : 0;

/* Note: __EXTFLASH_TOTAL_LENGTH__ is full chip size; subtract __EXTFLASH_OFFSET__ when dual-booting! */
__EXTFLASH_USABLE__ = __EXTFLASH_TOTAL_LENGTH__ - __EXTFLASH_OFFSET__;
__EXTFLASH_LENGTH__ = __EXTFLASH_USABLE__ - (__CACHEFLASH_LENGTH__ + __OFFSAVEFLASH_LENGTH__ + __SAVEFLASH_LENGTH__ + __CONFIGFLASH_LENGTH__ + __FBFLASH_LENGTH__);
__EXTFLASH_END__ = __EXTFLASH_START__ + __EXTFLASH_LENGTH__;
__CACHEFLASH_START__ = __EXTFLASH_END__;
__CACHEFLASH_END__   = __CACHEFLASH_START__ + __CACHEFLASH_LENGTH__;
__OFFSAVEFLASH_START__ = __CACHEFLASH_END__;
__OFFSAVEFLASH_END__   = __OFFSAVEFLASH_START__ + __OFFSAVEFLASH_LENGTH__;
__SAVEFLASH_START__ = __OFFSAVEFLASH_END__;
__SAVEFLASH_END__   = __SAVEFLASH_START__ + __SAVEFLASH_LENGTH__;
__CONFIGFLASH_START__ = __SAVEFLASH_END__;
__CONFIGFLASH_END__   = __CONFIGFLASH_START__ + __CONFIGFLASH_LENGTH__;
__FBFLASH_START__ = __CONFIGFLASH_END__;
__FBFLASH_END__   = __FBFLASH_START__ + __FBFLASH_LENGTH__;

__INTFLASH__ = DEFINED(__INTFLASH__) ? __INTFLASH__ : 0x08000000;

MEMORY
{
  /* RAM */
  NULLPTR  (xrw) : ORIGIN = 0x00000000, LENGTH = __NULLPTR_LENGTH__
  ITCMRAM  (xrw) : ORIGIN = 0x00000000 + __NULLPTR_LENGTH__, LENGTH = __ITCMRAM_LENGTH__ - __NULLPTR_LENGTH__
  DTCMRAM  (xrw) : ORIGIN = 0x20000000, LENGTH = __DTCMRAM_LENGTH__
  RAM_UC   (xrw) : ORIGIN = __RAM_UC_START__, LENGTH = __RAM_UC_LENGTH__
  RAM      (xrw) : ORIGIN = __RAM_CORE_START__, LENGTH = __RAM_CORE_LENGTH__
  RAM_EMU  (xrw) : ORIGIN = __RAM_EMU_START__, LENGTH = __RAM_EMU_LENGTH__
  AHBRAM   (xrw) : ORIGIN = 0x30000000, LENGTH = __AHBRAM_LENGTH__
  SRAM4    (xrw) : ORIGIN = 0x38000000, LENGTH = __SRAM4_LENGTH__

  /* FLASH */
  FLASH        (xr) : ORIGIN = __INTFLASH__,          LENGTH = __FLASH_LENGTH__
  EXTFLASH     (xr) : ORIGIN = __EXTFLASH_START__,    LENGTH = __EXTFLASH_LENGTH__
  CACHEFLASH   (xr) : ORIGIN = __CACHEFLASH_START__,  LENGTH = __CACHEFLASH_LENGTH__
  OFFSAVEFLASH (xr) : ORIGIN = __OFFSAVEFLASH_START__, LENGTH = __OFFSAVEFLASH_LENGTH__
  SAVEFLASH    (xr) : ORIGIN = __SAVEFLASH_START__,   LENGTH = __SAVEFLASH_LENGTH__
  CONFIGFLASH  (xr) : ORIGIN = __CONFIGFLASH_START__, LENGTH = __CONFIGFLASH_LENGTH__
  FBFLASH      (xr) : ORIGIN = __FBFLASH_START__,     LENGTH = __FBFLASH_LENGTH__
}

SECTIONS
{
  ._itcram :
  {
    __itcram_start__ = .;
    . = ALIGN(4);
    *(.itcram_data)
    . = ALIGN(4);
    *(.itcram_text)
    . = ALIGN(4);
  } > ITCMRAM

  /* Copied from extflash to ITCM at boot */
  _sitcram_hot = LOADADDR(._itcram_hot);
  ._itcram_hot :
  {
    __itcram_hot_start__ = .;
    . = ALIGN(4);
    *(.itcram_hot_data)
    . = ALIGN(4);
    *(.itcram_hot_text)
    . = ALIGN(4);
    __itcram_hot_end__ = .;
    __itcram_end__ = .;
  } > ITCMRAM AT> EXTFLASH

  /* Uncached and unbuffered memory for LTDC LCD framebuffers */
  ._ram_uc (NOLOAD) :
  {
    __ram_uc_start__ = .;
    . = ALIGN(4);
    *(.lcd1)
    *(.lcd2)
    __ram_uc_end__ = .;
  } > RAM_UC

  _siramdata = LOADADDR(._ram_exec);
  __extflash_start__ = LOADADDR(._ram_exec);
  ._ram_exec :
  {
    __ram_start__ = .;
    __ram_exec_start__ = .;
    . = ALIGN(4);
    _sram_text = .;
    *(.ram_text)
    _eram_text = .;
    _sram_data = .;
    *(.ram_data)
    _eram_data = .;
    __ram_exec_end__ = .;
  } > RAM AT> EXTFLASH

  ._extflash :
  {
    . = ALIGN(4);
    __extflash_font_start__ = .;
    *(.extflash_font)
    . = ALIGN(4);
    __extflash_font_end__ = .;
    __extflash_emu_data_start__ = .;
    *(.extflash_emu_data)
    . = ALIGN(4);
    __extflash_emu_data_end__ = .;
    __extflash_logo_data_start__ = .;
    *(.extflash_logo)
    . = ALIGN(4);
    /* Keep ROM metadata tables in ExtFlash so Bank 2 stays independent of ROM count (16MB & 64MB) */
    build/core/rom_manager.o (.rodata .rodata*)
    . = ALIGN(4);
    __extflash_nes_start__ = .;
    build/core/logo*.o (.text .text* .rodata .rodata*)
    . = ALIGN(4);
    build/core/header*.o (.text .text* .rodata .rodata*)
    . = ALIGN(4);
    __extflash_text_start__ = .;
    *(.extflash_text)
    . = ALIGN(4);
    __extflash_text_end__ = .;
    __extflash_data_start__ = .;
    . = ALIGN(4);
    *(.extflash_data)
    . = ALIGN(4);
    __extflash_data_end__ = .;
    . = ALIGN(4K);
    __extflash_game_rom_start__ = .;
    *(.extflash_game_rom)
    . = ALIGN(4);
    __extflash_game_rom_end__ = .;
  } > EXTFLASH

  /* ==================== FC (FCEUmm) Overlays (0-wait ITCM hot core + AXI RAM_EMU) ==================== */
  .overlay_nes_fceu_itcm __itcram_end__ : {
    . = ALIGN(4);
    _OVERLAY_NES_FCEU_ITCM_VMA = .;
    build/nes_fceu/x6502.o (.text .text* .rodata.CycTable)
    build/nes_fceu/ppu.o (.text .text*)
    build/nes_fceu/fceu-sound.o (.text .text*)
    build/nes_fceu/fceu.o (.text .text*)
    build/nes_fceu/fceu-cart.o (.text .text*)
    build/nes_fceu/filter.o (.text .text*)
    build/nes_fceu/input.o (.text .text*)
    build/nes_fceu/datalatch.o (.text .text*)
    build/nes_fceu/*bmc42in1r.o (.text .text*)
    build/nes_fceu/*mmc1.o (.text .text*)
    build/nes_fceu/*mmc3.o (.text .text*)
    build/nes_fceu/*vrc2and4.o (.text .text*)
    build/nes_fceu/*mmc5.o (.text .text*)
    build/nes_fceu/main_nes_fceu.o (.text.nes_repaint_menu_bg* .text.blit* .text.screen_blit_nn* .text.update_sound_nes*)
    . = ALIGN(4);
    ASSERT((. - ORIGIN(ITCMRAM)) <= LENGTH(ITCMRAM), "Error: FC ITCM overlay overflow (>64KB ITCMRAM)");
  } AT> EXTFLASH
  _OVERLAY_NES_FCEU_ITCM_LOAD_START = LOADADDR(.overlay_nes_fceu_itcm);
  _OVERLAY_NES_FCEU_ITCM_SIZE = SIZEOF(.overlay_nes_fceu_itcm);

  .overlay_nes_fceu __RAM_EMU_START__ : {
    . = ALIGN(4);
    __ram_emu_nes_fceu_start__ = .;
    build/nes_fceu/*.o (.data .data* .text .text* .rodata .rodata*)
    . = ALIGN(4);
    _OVERLAY_NES_FCEU_LOAD_END = .;
  } AT> EXTFLASH
  _OVERLAY_NES_FCEU_LOAD_START = LOADADDR(.overlay_nes_fceu);
  _OVERLAY_NES_FCEU_SIZE = SIZEOF(.overlay_nes_fceu);

  .overlay_nes_fceu_bss _OVERLAY_NES_FCEU_LOAD_END (NOLOAD) : {
    . = ALIGN(4);
    _OVERLAY_NES_FCEU_BSS_START = .;
    build/nes_fceu/fceu-cart.o (.bss.nothing)
    EXCLUDE_FILE(build/nes_fceu/x6502.o build/nes_fceu/ppu.o build/nes_fceu/fceu.o build/nes_fceu/fceu-cart.o) build/nes_fceu/*.o (.bss .bss*)
    . = ALIGN(4);
    EXCLUDE_FILE(build/nes_fceu/x6502.o build/nes_fceu/ppu.o build/nes_fceu/fceu.o build/nes_fceu/fceu-cart.o) build/nes_fceu/*.o (COMMON)
    . = ALIGN(4);
    _NES_FCEU_ROM_UNPACK_BUFFER = .;
    _OVERLAY_NES_FCEU_BSS_END = .;
    __ram_emu_nes_fceu_end__ = .;
    ASSERT(ABSOLUTE(_OVERLAY_NES_FCEU_BSS_END) < __RAM_EMU_END__, "Error: NES_FCEU BSS overflow");
  }
  _OVERLAY_NES_FCEU_BSS_SIZE = SIZEOF(.overlay_nes_fceu_bss);
  _NES_FCEU_ROM_UNPACK_BUFFER_SIZE = __RAM_EMU_START__ + __RAM_EMU_LENGTH__ - _NES_FCEU_ROM_UNPACK_BUFFER;

  /* ==================== CPS1 Overlays (0-wait ITCM + AXI RAM_EMU, stored in EXTFLASH) ==================== */
  .overlay_cps1_itcm __itcram_end__ : {
    . = ALIGN(4);
    build/cps1/*.o (.itcm_emu .itcm_emu*)
    . = ALIGN(4);
    _OVERLAY_CPS1_ITCM_END = .;
    ASSERT(ABSOLUTE(_OVERLAY_CPS1_ITCM_END) <= ORIGIN(ITCMRAM) + LENGTH(ITCMRAM), "Error: CPS1 ITCM overflow (>64KB)");
  } AT> EXTFLASH
  _OVERLAY_CPS1_ITCM_LOAD_START = LOADADDR(.overlay_cps1_itcm);
  _OVERLAY_CPS1_ITCM_SIZE = SIZEOF(.overlay_cps1_itcm);

  .overlay_cps1 __RAM_EMU_START__ : {
    . = ALIGN(4);
    __ram_emu_cps1_start__ = .;
    build/cps1/*.o (.data .data* .text .text* .rodata .rodata*)
    . = ALIGN(4);
    _OVERLAY_CPS1_LOAD_END = .;
  } AT> EXTFLASH
  _OVERLAY_CPS1_LOAD_START = LOADADDR(.overlay_cps1);
  _OVERLAY_CPS1_SIZE = SIZEOF(.overlay_cps1);

  .overlay_cps1_bss _OVERLAY_CPS1_LOAD_END (NOLOAD) : {
    . = ALIGN(4);
    _OVERLAY_CPS1_BSS_START = .;
    build/cps1/*.o (.bss .bss*)
    . = ALIGN(4);
    build/cps1/*.o (COMMON)
    . = ALIGN(16);
    _CPS1_FREE_RAM_START = .;
    _OVERLAY_CPS1_BSS_END = .;
    __ram_emu_cps1_end__ = .;
    ASSERT(ABSOLUTE(_OVERLAY_CPS1_BSS_END) < __RAM_EMU_END__, "Error: CPS1 BSS overflow (>724KB RAM_EMU)");
  }
  _OVERLAY_CPS1_BSS_SIZE = SIZEOF(.overlay_cps1_bss);
  _CPS1_FREE_RAM_SIZE = __RAM_EMU_END__ - _CPS1_FREE_RAM_START;

  /* ==================== Neo Geo MVS Overlays (0-wait ITCM + AXI RAM_EMU, stored in EXTFLASH) ==================== */
  .overlay_mvs_itcm __itcram_end__ : {
    . = ALIGN(4);
    build/mvs/*.o (.itcm_mvs .itcm_mvs*)
    build/mvs/ym2610_mono.o (.text.ym2610_tick_timers* .text.ym2610_read*)
    build/mvs/mvs_machine.o (.text.m68k_io_read16* .text.m68k_io_write16* .text.z80_read8* .text.z80_write8*)
    build/mvs/mvs_video.o (.text.mvs_vram_write_data* .text.mvs_vram_read_data* .text.mvs_vram_set_offset*)
    . = ALIGN(4);
    _OVERLAY_MVS_ITCM_END = .;
    ASSERT(ABSOLUTE(_OVERLAY_MVS_ITCM_END) <= ORIGIN(ITCMRAM) + LENGTH(ITCMRAM), "Error: MVS ITCM overflow (>64KB)");
  } AT> EXTFLASH
  _OVERLAY_MVS_ITCM_LOAD_START = LOADADDR(.overlay_mvs_itcm);
  _OVERLAY_MVS_ITCM_SIZE = SIZEOF(.overlay_mvs_itcm);

  .overlay_mvs __RAM_EMU_START__ : {
    . = ALIGN(4);
    __ram_emu_mvs_start__ = .;
    build/mvs/*.o (.data .data* .text .text* .rodata .rodata*)
    . = ALIGN(4);
    _OVERLAY_MVS_LOAD_END = .;
  } AT> EXTFLASH
  _OVERLAY_MVS_LOAD_START = LOADADDR(.overlay_mvs);
  _OVERLAY_MVS_SIZE = SIZEOF(.overlay_mvs);

  .overlay_mvs_bss _OVERLAY_MVS_LOAD_END (NOLOAD) : {
    . = ALIGN(4);
    _OVERLAY_MVS_BSS_START = .;
    build/mvs/*.o (.bss .bss*)
    . = ALIGN(4);
    build/mvs/*.o (COMMON)
    . = ALIGN(16);
    _MVS_FREE_RAM_START = .;
    _OVERLAY_MVS_BSS_END = .;
    __ram_emu_mvs_end__ = .;
    ASSERT(ABSOLUTE(_OVERLAY_MVS_BSS_END) < __RAM_EMU_END__, "Error: MVS BSS overflow (>724KB RAM_EMU)");
  }
  _OVERLAY_MVS_BSS_SIZE = SIZEOF(.overlay_mvs_bss);
  _MVS_FREE_RAM_SIZE = __RAM_EMU_END__ - _MVS_FREE_RAM_START;

  /* ==================== Super NES (SNES) Overlays (0-wait ITCM + AXI RAM_EMU, stored in EXTFLASH) ==================== */
  .overlay_snes_itcm __itcram_end__ : {
    . = ALIGN(4);
    build/snes/*.o (.itcm_snes .itcm_snes*)
    . = ALIGN(4);
    _OVERLAY_SNES_ITCM_END = .;
    ASSERT(ABSOLUTE(_OVERLAY_SNES_ITCM_END) <= ORIGIN(ITCMRAM) + LENGTH(ITCMRAM), "Error: SNES ITCM overflow (>64KB)");
  } AT> EXTFLASH
  _OVERLAY_SNES_ITCM_LOAD_START = LOADADDR(.overlay_snes_itcm);
  _OVERLAY_SNES_ITCM_SIZE = SIZEOF(.overlay_snes_itcm);

  .overlay_snes __RAM_EMU_START__ : {
    . = ALIGN(4);
    __ram_emu_snes_start__ = .;
    build/snes/*.o (.data .data* .text .text* .rodata .rodata*)
    . = ALIGN(4);
    _OVERLAY_SNES_LOAD_END = .;
  } AT> EXTFLASH
  _OVERLAY_SNES_LOAD_START = LOADADDR(.overlay_snes);
  _OVERLAY_SNES_SIZE = SIZEOF(.overlay_snes);

  .overlay_snes_bss _OVERLAY_SNES_LOAD_END (NOLOAD) : {
    . = ALIGN(4);
    _OVERLAY_SNES_BSS_START = .;
    build/snes/*.o (.bss .bss*)
    . = ALIGN(4);
    build/snes/*.o (COMMON)
    . = ALIGN(16);
    _SNES_FREE_RAM_START = .;
    _OVERLAY_SNES_BSS_END = .;
    __ram_emu_snes_end__ = .;
    ASSERT(ABSOLUTE(_OVERLAY_SNES_BSS_END) < __RAM_EMU_END__, "Error: SNES BSS overflow (>724KB RAM_EMU)");
  }
  _OVERLAY_SNES_BSS_SIZE = SIZEOF(.overlay_snes_bss);
  _SNES_FREE_RAM_SIZE = __RAM_EMU_END__ - _SNES_FREE_RAM_START;

  /* ==================== Sega Genesis / Mega Drive Overlays (0-wait ITCM + AXI RAM_EMU, stored in EXTFLASH) ==================== */
  .overlay_gen_itcm __itcram_end__ : {
    . = ALIGN(4);
    build/gen/*.o (.itcm_gen .itcm_gen*)
    . = ALIGN(4);
    _OVERLAY_GEN_ITCM_END = .;
    ASSERT(ABSOLUTE(_OVERLAY_GEN_ITCM_END) <= ORIGIN(ITCMRAM) + LENGTH(ITCMRAM), "Error: GEN ITCM overflow (>64KB)");
  } AT> EXTFLASH
  _OVERLAY_GEN_ITCM_LOAD_START = LOADADDR(.overlay_gen_itcm);
  _OVERLAY_GEN_ITCM_SIZE = SIZEOF(.overlay_gen_itcm);

  .overlay_gen __RAM_EMU_START__ : {
    . = ALIGN(4);
    __ram_emu_gen_start__ = .;
    build/gen/*.o (.data .data* .text .text* .rodata .rodata*)
    . = ALIGN(4);
    _OVERLAY_GEN_LOAD_END = .;
  } AT> EXTFLASH
  _OVERLAY_GEN_LOAD_START = LOADADDR(.overlay_gen);
  _OVERLAY_GEN_SIZE = SIZEOF(.overlay_gen);

  .overlay_gen_bss _OVERLAY_GEN_LOAD_END (NOLOAD) : {
    . = ALIGN(4);
    _OVERLAY_GEN_BSS_START = .;
    build/gen/*.o (.bss .bss*)
    . = ALIGN(4);
    build/gen/*.o (COMMON)
    . = ALIGN(16);
    _GEN_FREE_RAM_START = .;
    _OVERLAY_GEN_BSS_END = .;
    __ram_emu_gen_end__ = .;
    ASSERT(ABSOLUTE(_OVERLAY_GEN_BSS_END) < __RAM_EMU_END__, "Error: GEN BSS overflow (>724KB RAM_EMU)");
  }
  _OVERLAY_GEN_BSS_SIZE = SIZEOF(.overlay_gen_bss);
  _GEN_FREE_RAM_SIZE = __RAM_EMU_END__ - _GEN_FREE_RAM_START;

  /* Place this symbol after the last overlay definition */
  .overlay_end : {
    __extflash_end__ = .;
  } AT> EXTFLASH

  ._cacheflash (NOLOAD) :
  {
    __cacheflash_start__ = .;
    *(.cacheflash)
    __cacheflash_end__ = .;
  } > CACHEFLASH

  ._offsaveflash (NOLOAD) :
  {
    __offsaveflash_start__ = .;
    *(.offsaveflash)
    __offsaveflash_end__ = .;
  } > OFFSAVEFLASH

  ._saveflash (NOLOAD) :
  {
    __saveflash_start__ = .;
    *(.saveflash)
    __saveflash_end__ = .;
  } > SAVEFLASH

  ._configflash (NOLOAD) :
  {
    . = ALIGN(4K);
    __configflash_start__ = .;
    *(.configflash)
    __configflash_end__ = .;
  } > CONFIGFLASH

  ._fbflash (NOLOAD) :
  {
    . = ALIGN(4K);
    __fbflash_start__ = .;
    *(.fbflash)
    __fbflash_end__ = .;
  } > FBFLASH

  ._ram (NOLOAD) :
  {
    . = ALIGN(4);
    *(.emulator_data)
    __ram_end__ = .;
  } > RAM

  ._ahbram (NOLOAD) :
  {
    __ahbram_start__ = .;
    . = ALIGN(4);
    *(.audio)
    *(.ahb)
    . = ALIGN(4);
    *(.ahb_mvs .ahb_mvs*)
    . = ALIGN(4);
    __ahbram_end__ = .;
  } > AHBRAM

  ._sram4 (NOLOAD) :
  {
    __sram4_start__ = .;
    . = ALIGN(4);
    *(.sram4 .sram4*)
    . = ALIGN(4);
    __sram4_end__ = .;
  } > SRAM4

  /* Internal Flash (Bank 1 standalone, or Bank 2 dual-boot with stock Zelda) */
  .isr_vector :
  {
    __flash_start__ = .;
    . = ALIGN(4);
    KEEP(*(.isr_vector))
    . = ALIGN(4);
  } > FLASH

  .text :
  {
    . = ALIGN(4);
    *(.text)
    *(.text*)
    *(.glue_7)
    *(.glue_7t)
    *(.eh_frame)
    KEEP (*(.init))
    KEEP (*(.fini))
    . = ALIGN(4);
    _etext = .;
  } > FLASH

  .rodata :
  {
    . = ALIGN(4);
    *(.rodata)
    *(.rodata*)
    . = ALIGN(4);
  } > FLASH

  .ARM.extab : { *(.ARM.extab* .gnu.linkonce.armextab.*) } > FLASH
  .ARM : {
    __exidx_start = .;
    *(.ARM.exidx*)
    __exidx_end = .;
  } > FLASH

  .preinit_array :
  {
    PROVIDE_HIDDEN (__preinit_array_start = .);
    KEEP (*(.preinit_array*))
    PROVIDE_HIDDEN (__preinit_array_end = .);
  } > FLASH
  .init_array :
  {
    PROVIDE_HIDDEN (__init_array_start = .);
    KEEP (*(SORT(.init_array.*)))
    KEEP (*(.init_array*))
    PROVIDE_HIDDEN (__init_array_end = .);
  } > FLASH
  .fini_array :
  {
    PROVIDE_HIDDEN (__fini_array_start = .);
    KEEP (*(SORT(.fini_array.*)))
    KEEP (*(.fini_array*))
    PROVIDE_HIDDEN (__fini_array_end = .);
  } > FLASH

  _sidata = LOADADDR(.data);

  .data :
  {
    __dtcram_start__ = .;
    . = ALIGN(4);
    _sdata = .;
    *(.data)
    *(.data*)
    . = ALIGN(4);
    _edata = .;
  } > DTCMRAM AT> FLASH

  __flash_end__ = LOADADDR(.data) + SIZEOF(.data);
  ASSERT(__flash_end__ <= ORIGIN(FLASH) + LENGTH(FLASH), "Error: Internal FLASH overflow")

  . = ALIGN(4);
  .bss :
  {
    _sbss = .;
    __bss_start__ = _sbss;
    EXCLUDE_FILE(build/nes_fceu/*.o build/cps1/*.o build/mvs/*.o build/snes/*.o build/gen/*.o) *(.bss)
    EXCLUDE_FILE(build/nes_fceu/*.o build/cps1/*.o build/mvs/*.o build/snes/*.o build/gen/*.o) *(.bss*)
    EXCLUDE_FILE(build/nes_fceu/*.o build/cps1/*.o build/mvs/*.o build/snes/*.o build/gen/*.o) *(COMMON)
    . = ALIGN(4);
    _ebss = .;
    __bss_end__ = _ebss;
  } > DTCMRAM

  ._dtcm_emu (NOLOAD) :
  {
    . = ALIGN(16);
    __dtcm_emu_start__ = .;
    build/cps1/*.o (.dtcm_emu .dtcm_emu*)
    . = ALIGN(16);
    . = MAX(., __dtcm_emu_start__ + 40960);
    __dtcm_emu_end__ = .;
  } > DTCMRAM

  /* Mutually exclusive 0-wait DTCM hot BSS for FC (overlaid onto CPS1 ._dtcm_emu, 0 extra DTCM) */
  ._dtcm_emu_nes __dtcm_emu_start__ (NOLOAD) :
  {
    . = ALIGN(16);
    *(.nes_dtcm .nes_dtcm*)
    build/nes_fceu/x6502.o (.bss .bss* COMMON)
    build/nes_fceu/ppu.o (.bss .bss* COMMON)
    build/nes_fceu/fceu.o (.bss .bss* COMMON)
    build/nes_fceu/fceu-cart.o (.bss .bss* COMMON)
    . = ALIGN(16);
    __dtcm_emu_nes_end__ = .;
    ASSERT(ABSOLUTE(__dtcm_emu_nes_end__) <= ABSOLUTE(__dtcm_emu_end__), "Error: NES DTCM overlay exceeds ._dtcm_emu");
  }

  /* Mutually exclusive 0-wait DTCM hot BSS for Neo Geo MVS (overlaid onto ._dtcm_emu, 0 extra DTCM) */
  ._dtcm_emu_mvs __dtcm_emu_start__ (NOLOAD) :
  {
    . = ALIGN(16);
    __dtcm_emu_mvs_start__ = .;
    build/mvs/*.o (.dtcm_mvs .dtcm_mvs*)
    . = ALIGN(16);
    __dtcm_emu_mvs_end__ = .;
    ASSERT(ABSOLUTE(__dtcm_emu_mvs_end__) <= ABSOLUTE(__dtcm_emu_end__), "Error: MVS DTCM overlay exceeds ._dtcm_emu");
  }

  /* Mutually exclusive 0-wait DTCM hot BSS for Super NES (overlaid onto ._dtcm_emu, 0 extra DTCM) */
  ._dtcm_emu_snes __dtcm_emu_start__ (NOLOAD) :
  {
    . = ALIGN(16);
    __dtcm_emu_snes_start__ = .;
    build/snes/*.o (.dtcm_snes .dtcm_snes*)
    . = ALIGN(16);
    __dtcm_emu_snes_end__ = .;
    ASSERT(ABSOLUTE(__dtcm_emu_snes_end__) <= ABSOLUTE(__dtcm_emu_end__), "Error: SNES DTCM overlay exceeds ._dtcm_emu");
  }

  /* Mutually exclusive 0-wait DTCM hot BSS for Sega Genesis (overlaid onto ._dtcm_emu, 0 extra DTCM) */
  ._dtcm_emu_gen __dtcm_emu_start__ (NOLOAD) :
  {
    . = ALIGN(16);
    __dtcm_emu_gen_start__ = .;
    build/gen/*.o (.dtcm_gen .dtcm_gen*)
    . = ALIGN(16);
    __dtcm_emu_gen_end__ = .;
    ASSERT(ABSOLUTE(__dtcm_emu_gen_end__) <= ABSOLUTE(__dtcm_emu_end__), "Error: GEN DTCM overlay exceeds ._dtcm_emu");
  }

  ._persistent (NOLOAD) :
  {
    . = ALIGN(8);
    *(.persistent)
    . = ALIGN(8);
  } > DTCMRAM

  ._user_heap :
  {
    . = ALIGN(16);
    _heap_start = .;
    . = . + _Heap_Size;
    . = ALIGN(16);
    _heap_end = .;
  } > DTCMRAM

  ._user_stack :
  {
    __dtc_padding_start__ = .;
    . = . + __DTCMRAM_LENGTH__ - (_Min_Stack_Size + _Stack_Redzone_Size) - (__dtc_padding_start__ - __dtcram_start__);
    __dtc_padding_end__ = .;

    _stack_redzone = .;
    . = . + _Stack_Redzone_Size;
    _stack_bottom = .;
    . = . + _Min_Stack_Size;
    _stack_top = .;
    __dtcram_end__ = .;
  } > DTCMRAM

  /DISCARD/ :
  {
    libc.a ( * )
    libm.a ( * )
    libgcc.a ( * )
  }

  .ARM.attributes 0 : { *(.ARM.attributes) }
}
