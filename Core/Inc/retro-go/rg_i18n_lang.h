#pragma once

#include <stdint.h>

#if !defined (CHEAT_CODES)
#define CHEAT_CODES 0
#endif

#include "rg_i18n_strings.h"

/* One UI language: native display name + translation table (UTF-8).
 * strings[] has TXT_COUNT entries; NULL entries fall back to English. */
typedef struct
{
    const char *code;              /* e.g. "en_US", "zh_CN" */
    const char *name;              /* Native display name, e.g. "English" */
    const char * const *strings;   /* [TXT_COUNT] */
} lang_t;
