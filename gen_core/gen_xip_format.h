#ifndef GEN_XIP_FORMAT_H
#define GEN_XIP_FORMAT_H

#include <stdint.h>

/*
 * .mdx — 16 KB Paged LZ4-HC Pre-Byteswapped XIP Container for Sega Genesis / Mega Drive
 *
 * All ROM 16-bit big-endian words are pre-swapped to host little-endian so Cortex-M7
 * C68K fetches (READ_IMM_16 / READ_MEM_16) execute with zero byte-swapping overhead.
 * Each 16 KB page is compressed independently with LZ4-HC (or stored raw if incompressible).
 * At runtime, a 24-slot x (16384 + 16) B LRU cache in AXI RAM provides instant 0-wear XIP
 * boot (no CACHEFLASH erase!) and seamless multi-word 68K fetches across page boundaries.
 */

#define MDX_MAGIC       0x3158444Du /* "MDX1" */
#define MDX_VERSION     1u
#define GEN_PAGE_SHIFT  14u
#define GEN_PAGE_SIZE   (1u << GEN_PAGE_SHIFT) /* 16,384 bytes */
#define GEN_PAGE_MASK   (GEN_PAGE_SIZE - 1u)
#define GEN_PAGE_GUARD  16u                    /* 16-byte tail from page p+1 */

/* Header flags */
#define MDX_FLAG_PAL          (1u << 0)
#define MDX_FLAG_JP           (1u << 1)
#define MDX_FLAG_SRAM         (1u << 2)
#define MDX_FLAG_SRAM_ODD     (1u << 3) /* Odd-byte only SRAM (e.g. Sonic 3) */
#define MDX_FLAG_SRAM_EVEN    (1u << 4) /* Even-byte only SRAM */
#define MDX_FLAG_EEPROM_24C01 (1u << 5) /* 128 B 7-bit I2C EEPROM */
#define MDX_FLAG_EEPROM_24C02 (1u << 6) /* 256B..8KB 2/3-word I2C EEPROM */
#define MDX_FLAG_SSF2         (1u << 7) /* Sega 8x512KB bank mapper (>4 MB) */
#define MDX_FLAG_JCART        (1u << 8) /* Codemasters J-Cart */

/* Per-page flags */
#define MDX_PAGE_LZ4          (1u << 0)

typedef struct __attribute__((packed)) {
    uint32_t magic;        /* MDX_MAGIC */
    uint16_t version;      /* MDX_VERSION */
    uint16_t flags;        /* MDX_FLAG_* */
    uint32_t raw_size;     /* Original padded ROM size (multiple of 16 KB) */
    uint32_t num_pages;    /* raw_size >> 14 */
    uint32_t sram_start;   /* 68K start address of SRAM/EEPROM (e.g. 0x200000) */
    uint32_t sram_end;     /* 68K end address of SRAM (inclusive) */
    uint32_t crc32;        /* CRC32 of raw pre-swapped ROM image */
    uint8_t  eeprom_scl;   /* I2C SCL bit index */
    uint8_t  eeprom_sda_in;/* I2C SDA write bit index */
    uint8_t  eeprom_sda_out;/* I2C SDA read bit index */
    uint8_t  eeprom_type;  /* 0=none, 1=24C01, 2=24C02/04/08/16, 3=24C64/65 */
    char     title[48];    /* ASCII domestic/overseas title */
} mdx_header_t;

typedef struct __attribute__((packed)) {
    uint32_t offset;       /* Byte offset from start of .mdx file */
    uint16_t comp_size;    /* Stored byte length (raw 16384 if !MDX_PAGE_LZ4) */
    uint16_t flags;        /* MDX_PAGE_* */
} mdx_page_desc_t;

#endif /* GEN_XIP_FORMAT_H */
