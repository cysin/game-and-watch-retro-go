#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <assert.h>

#include "gw_linker.h"


void *
_sbrk (int incr)
{
    static char * heap_end;
    char *        prev_heap_end;

    if (heap_end == 0)
        heap_end = (char *) &_heap_start;

    assert((heap_end + incr) < (char *)(&_heap_end));

    prev_heap_end = heap_end;
    heap_end += incr;

    return (void *) prev_heap_end;
}

#ifdef DEBUG_RG_ALLOC

static struct {
    size_t   total_alloc_bytes;
    size_t   total_alloc_bytes_actual;
    uint32_t total_alloc_num;
} alloc_data;

void *rg_alloc(size_t size, uint32_t caps)
{
    uint32_t *p = malloc(size + sizeof(uint32_t));

    alloc_data.total_alloc_bytes += size;
    alloc_data.total_alloc_bytes_actual += size + sizeof(uint32_t);

#ifdef DEBUG_RG_ALLOC_PRINT
    printf("A %d %d %d %p\n", size, alloc_data.total_alloc_bytes, alloc_data.total_alloc_bytes_actual, p);
#endif

    p[0] = size;

    return &p[1];
}

void *rg_calloc(size_t nmemb, size_t size)
{
    uint8_t *p = rg_alloc(nmemb * size, 0);

    memset(p, '\x00', nmemb * size);

    return p;
}

void rg_free(void *ptr)
{
    assert(ptr != NULL);

    uint32_t *p = ((uint32_t *) ptr) - 1;

    alloc_data.total_alloc_bytes -= p[0];
    alloc_data.total_alloc_bytes_actual -= p[0] + sizeof(uint32_t);

#ifdef DEBUG_RG_ALLOC_PRINT
    printf("F %d %d %d %p\n",
            p[0],
            alloc_data.total_alloc_bytes,
            alloc_data.total_alloc_bytes_actual,
            p);
#endif

    free(p);
}

void *rg_realloc(void *ptr, size_t size)
{
    if (ptr == NULL) {
        return rg_alloc(size, 0);
    }

    uint32_t *p = ((uint32_t *) ptr) - 1;
    uint32_t old_size = p[0];
    uint32_t *new_p = realloc(p, size + sizeof(uint32_t));
    if (!new_p) {
        return NULL;
    }

    alloc_data.total_alloc_bytes = alloc_data.total_alloc_bytes - old_size + size;
    alloc_data.total_alloc_bytes_actual = alloc_data.total_alloc_bytes_actual - old_size + size;
    new_p[0] = size;

#ifdef DEBUG_RG_ALLOC_PRINT
    printf("R %lu=>%u %u %u %p\n",
            (unsigned long)old_size,
            (unsigned)size,
            (unsigned)alloc_data.total_alloc_bytes,
            (unsigned)alloc_data.total_alloc_bytes_actual,
            new_p);
#endif

    return &new_p[1];
}

#endif
