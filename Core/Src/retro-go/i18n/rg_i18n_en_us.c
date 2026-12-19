/* English (en_US) UI strings -- generated from the X-macro table in rg_i18n_strings.h */

static const char * const en_us_strings[TXT_COUNT] = {
#define I18N_X_EN(id, en) [id] = en,
    I18N_STRING_TABLE(I18N_X_EN)
#undef I18N_X_EN
};

const lang_t lang_en_us = {
    .code    = "en_US",
    .name    = "English",
    .strings = en_us_strings,
};
