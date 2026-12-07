#include "gw_flash_stream.h"

#include <string.h>
#include "main.h"
#include "gw_flash.h"
#include "gw_linker.h"

bool gw_flash_stream_open_write(gw_flash_stream_t *fs, const uint8_t *flash_ptr, uint32_t max_size)
{
    if (!fs || !flash_ptr || max_size == 0) {
        return false;
    }
    wdog_refresh();
    store_erase(flash_ptr, max_size);

    fs->base            = flash_ptr;
    fs->max_size        = max_size;
    fs->pos             = 0;
    fs->page_pos        = 0;
    fs->page_flash_addr = (uint32_t)(flash_ptr - &__EXTFLASH_BASE__);
    memset(fs->page_buf, 0xFF, GW_FLASH_STREAM_PAGE_SIZE);
    return true;
}

bool gw_flash_stream_flush(gw_flash_stream_t *fs)
{
    if (!fs || fs->page_pos == 0) {
        return true;
    }
    if (fs->page_pos < GW_FLASH_STREAM_PAGE_SIZE) {
        memset(&fs->page_buf[fs->page_pos], 0xFF, GW_FLASH_STREAM_PAGE_SIZE - fs->page_pos);
    }
    wdog_refresh();
    OSPI_DisableMemoryMappedMode();
    OSPI_Program(fs->page_flash_addr, fs->page_buf, GW_FLASH_STREAM_PAGE_SIZE);
    OSPI_EnableMemoryMappedMode();

    fs->page_flash_addr += GW_FLASH_STREAM_PAGE_SIZE;
    fs->page_pos = 0;
    memset(fs->page_buf, 0xFF, GW_FLASH_STREAM_PAGE_SIZE);
    return true;
}

bool gw_flash_stream_write(gw_flash_stream_t *fs, const void *buf, uint32_t len)
{
    if (!fs || (fs->pos + len) > fs->max_size) {
        return false;
    }
    const uint8_t *src = (const uint8_t *)buf;
    while (len > 0) {
        uint32_t space = GW_FLASH_STREAM_PAGE_SIZE - fs->page_pos;
        uint32_t take  = (len < space) ? len : space;
        memcpy(&fs->page_buf[fs->page_pos], src, take);
        fs->page_pos += take;
        fs->pos      += take;
        src          += take;
        len          -= take;
        if (fs->page_pos == GW_FLASH_STREAM_PAGE_SIZE) {
            gw_flash_stream_flush(fs);
        }
    }
    return true;
}

void gw_flash_stream_open_read(gw_flash_stream_t *fs, const uint8_t *flash_ptr, uint32_t max_size)
{
    if (!fs) return;
    fs->base            = flash_ptr;
    fs->max_size        = max_size;
    fs->pos             = 0;
    fs->page_pos        = 0;
    fs->page_flash_addr = 0;
}

bool gw_flash_stream_read(gw_flash_stream_t *fs, void *buf, uint32_t len)
{
    if (!fs || !fs->base || (fs->pos + len) > fs->max_size) {
        return false;
    }
    memcpy(buf, fs->base + fs->pos, len);
    fs->pos += len;
    return true;
}
