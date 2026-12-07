#include <string.h>
#include <assert.h>
#include <stdio.h>
#include "main.h"
#include "gw_malloc.h"

static uint32_t current_ram_pointer;
uint32_t ram_start;
extern uint32_t __RAM_EMU_END__;

static uint32_t current_ahb_pointer;
extern uint32_t __ahbram_start__;
extern uint32_t __ahbram_end__;
extern uint16_t __AHBRAM_LENGTH__;

static uint32_t current_itc_pointer;
extern uint32_t __itcram_start__;
extern uint32_t __itcram_end__;
extern uint16_t __ITCMRAM_LENGTH__;
extern uint16_t __NULLPTR_LENGTH__;

/* Ram allocation here is simple and does not support free or reallocation  */
/* What is possible is to reinitialize all allocated buffers by calling the */
/* AHB/ITC init function.                                                   */

/* AHB RAM1 is 64 KB (uncached audio DMA + aux pool; AHBSRAM2 is clock-gated OFF in CSleep) */
#define AHBRAM1_USABLE_LENGTH (64U * 1024U)

void ahb_init() {
  current_ram_pointer = (uint32_t)0;
  current_ahb_pointer = (uint32_t)(&__ahbram_end__);
}

void *ram_malloc(size_t size) {
  if (current_ram_pointer == 0)
    current_ram_pointer = (ram_start + 3) & ~0x03; // Make sure pointers are always 32 bits aligned;
  void *pointer = (void *)current_ram_pointer;
  if (pointer == 0)
    return NULL;
  if ((current_ram_pointer + size) <= ((uint32_t)&__RAM_EMU_END__)) {
    current_ram_pointer = (current_ram_pointer + size + 3) & ~0x03; // Make sure pointers are always 32 bits aligned
    return pointer;
  } else {
    return NULL;
  }
}

void *ram_calloc(size_t count,size_t size) {
  size_t total = count * size;
  void *pointer = ram_malloc(total);
  if (pointer)
    memset(pointer, 0, total);
  return pointer;
}

void *ahb_malloc(size_t size) {
  void *pointer = ram_malloc(size);
  if (pointer)
    return pointer;
  pointer = (void *)current_ahb_pointer;
  current_ahb_pointer = (current_ahb_pointer + size + 3) & ~0x03; // Make sure pointers are always 32 bits aligned
  assert(current_ahb_pointer <= (((uint32_t)&__ahbram_start__) + AHBRAM1_USABLE_LENGTH));
  return pointer;
}

void *ahb_calloc(size_t count,size_t size) {
  size_t total = count * size;
  void *pointer = ahb_malloc(total);
  if (pointer)
    memset(pointer, 0, total);
  return pointer;
}

/* ITCMRAM is reserved for live 0-wait emulator executable overlays (.overlay_nes_fceu_itcm /
 * .overlay_cps1_itcm). Redirect legacy itc_malloc/itc_calloc data allocations to cached
 * RAM_EMU / AHBSRAM1 via ahb_malloc so 4-screen ROMs or mapper WRAM can never overwrite ITCM code. */
void itc_init() {
  current_itc_pointer = 0;
}

void *itc_malloc(size_t size) {
  return ahb_malloc(size);
}

void *itc_calloc(size_t count,size_t size) {
  return ahb_calloc(count, size);
}
