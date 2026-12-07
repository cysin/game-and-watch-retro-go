#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GW_FLASH_STREAM_PAGE_SIZE 256U

typedef struct {
    const uint8_t *base;
    uint32_t       max_size;
    uint32_t       pos;
    uint32_t       page_pos;
    uint32_t       page_flash_addr;
    uint8_t        page_buf[GW_FLASH_STREAM_PAGE_SIZE];
} gw_flash_stream_t;

bool gw_flash_stream_open_write(gw_flash_stream_t *fs, const uint8_t *flash_ptr, uint32_t max_size);
bool gw_flash_stream_write(gw_flash_stream_t *fs, const void *buf, uint32_t len);
bool gw_flash_stream_flush(gw_flash_stream_t *fs);

void gw_flash_stream_open_read(gw_flash_stream_t *fs, const uint8_t *flash_ptr, uint32_t max_size);
bool gw_flash_stream_read(gw_flash_stream_t *fs, void *buf, uint32_t len);
