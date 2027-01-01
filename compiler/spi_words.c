#include "spi_words.h"

static bool is_word_char(char c) {
    return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (unsigned char)c >= 0x80;
}

/* The next group of the list, from (*attr, *at) on. Empty: no more. */
static StrView next_group(const AstAttrList *attrs, uint32_t *attr, uint32_t *at) {
    for (; *attr < attrs->count; ++*attr, *at = 0) {
        const AstAttr *a = &attrs->items[*attr];
        if (!sv_eq_cstr(a->name, "@_spi")) continue;
        const StrView s = a->raw_args;
        uint32_t i = *at;
        while (i < s.len && !is_word_char(s.ptr[i])) i++;
        const uint32_t start = i;
        while (i < s.len && is_word_char(s.ptr[i])) i++;
        *at = i;
        if (i > start) return sv_make(s.ptr + start, i - start);
    }
    return sv_empty();
}

bool spi_has_group(const AstAttrList *attrs) {
    uint32_t attr = 0, at = 0;
    return next_group(attrs, &attr, &at).len > 0;
}

bool spi_share_group(const AstAttrList *a, const AstAttrList *b) {
    uint32_t attr = 0, at = 0;
    for (StrView want = next_group(a, &attr, &at); want.len; want = next_group(a, &attr, &at)) {
        uint32_t other = 0, there = 0;
        for (StrView has = next_group(b, &other, &there); has.len; has = next_group(b, &other, &there))
            if (sv_eq(has, want)) return true;
    }
    return false;
}
