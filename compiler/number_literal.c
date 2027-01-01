/* number_literal.c: see number_literal.h. */
#include "number_literal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned digit(char c) {
    if (c >= '0' && c <= '9') return (unsigned)(c - '0');
    if (c >= 'a' && c <= 'f') return (unsigned)(c - 'a') + 10;
    return c >= 'A' && c <= 'F' ? (unsigned)(c - 'A') + 10 : 99;
}

static unsigned base_of(StrView *text) {
    if (text->len < 3 || text->ptr[0] != '0') return 10;
    const char c = text->ptr[1];
    const unsigned base = c == 'x' ? 16 : c == 'o' ? 8 : c == 'b' ? 2 : 10;
    if (base != 10) *text = sv_make(text->ptr + 2, text->len - 2);
    return base;
}

static bool is_whole(StrView s, unsigned base) {
    for (uint32_t i = 0; i < s.len; i++)
        if (s.ptr[i] != '_' && digit(s.ptr[i]) >= base) return false;
    return s.len != 0;
}

bool number_whole(StrView s, NumberWide *out) {
    const unsigned base = base_of(&s);
    *out = 0;
    if (!is_whole(s, base)) return false;
    for (uint32_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == '_') continue;
        const unsigned v = digit(s.ptr[i]);
        if (*out > (~(NumberWide)0 - v) / base) return false;
        *out = *out * base + v;
    }
    return true;
}

/* Without underscores, ended by a NUL. */
static StrView plain(Arena *arena, StrView s) {
    char *to = arena_alloc(arena, (size_t)s.len + 1, 1);
    uint32_t n = 0;
    for (uint32_t i = 0; i < s.len; i++)
        if (s.ptr[i] != '_') to[n++] = s.ptr[i];
    to[n] = 0;
    return sv_make(to, n);
}

StrView number_decimal(Arena *arena, StrView s) {
    enum { GROUP = 1000000000 };
    const unsigned base = base_of(&s);
    if (base == 10) {
        s = plain(arena, s);
        while (s.len > 1 && s.ptr[0] == '0') s = sv_make(s.ptr + 1, s.len - 1);
        return s;
    }
    /* Groups of nine decimal digits, the lowest first. A digit of the source has at most four bits, a group 29. */
    uint32_t *groups = arena_alloc(arena, ((size_t)s.len / 7 + 2) * sizeof *groups, _Alignof(uint32_t)), count = 0;
    for (uint32_t i = 0; i < s.len;) {
        uint64_t carry = 0, scale = 1;                       /* as many digits as fit in 28 bits */
        for (; i < s.len && scale * base <= 1u << 28; i++) {
            if (s.ptr[i] == '_') continue;
            carry = carry * base + digit(s.ptr[i]);
            scale *= base;
        }
        for (uint32_t k = 0; k < count; k++) {
            carry += groups[k] * scale;
            groups[k] = (uint32_t)(carry % GROUP);
            carry /= GROUP;
        }
        if (carry) groups[count++] = (uint32_t)carry;
    }
    if (!count) return sv_from_cstr("0");
    char *to = arena_alloc(arena, (size_t)count * 9 + 2, 1);
    int n = snprintf(to, 11, "%u", groups[count - 1]);
    for (uint32_t k = count - 1; k-- > 0;) n += snprintf(to + n, 10, "%09u", groups[k]);
    return sv_make(to, (uint32_t)n);
}

/* What strtod reads: it knows decimal and hexadecimal numbers and rounds once. NULL: no number. */
static const char *readable(Arena *arena, StrView text) {
    StrView digits = text;
    const unsigned base = base_of(&digits);
    if (!text.len || digit(text.ptr[0]) > 9) return NULL;
    if (base != 2 && base != 8) return plain(arena, text).ptr;
    if (!is_whole(digits, base)) return NULL;
    const StrView d = number_decimal(arena, text);
    return arena_copy_bytes(arena, d.ptr, d.len);
}

bool number_double(Arena *arena, StrView text, double *out) {
    const char *s = readable(arena, text);
    char *end = NULL;
    *out = s ? strtod(s, &end) : 0;
    return s && end != s && !*end;
}

bool number_float(Arena *arena, StrView text, float *out) {
    const char *s = readable(arena, text);
    char *end = NULL;
    *out = s ? strtof(s, &end) : 0;
    return s && end != s && !*end;
}

/* ---- Faults ---- */

/* `what` has a %s for the character at `at`, which can have several bytes. */
static TextFault wrong_digit(Arena *arena, StrView s, uint32_t at, const char *what) {
    char character[5] = {0}, text[128];
    uint32_t n = at < s.len ? 1 : 0;
    while (n && n < 4 && at + n < s.len && ((unsigned char)s.ptr[at] & 0xC0) == 0xC0 &&
           ((unsigned char)s.ptr[at + n] & 0xC0) == 0x80) n++;
    if (n) memcpy(character, s.ptr + at, n);
    snprintf(text, sizeof text, what, character);
    return (TextFault){arena_copy_cstr(arena, text), at};
}

static uint32_t skip_digits(StrView s, uint32_t i, unsigned base) {
    while (i < s.len && (digit(s.ptr[i]) < base || s.ptr[i] == '_')) i++;
    return i;
}

/* Whether the character at `i` would go on with a word. */
static bool goes_on(StrView s, uint32_t i) {
    const char c = i < s.len ? s.ptr[i] : 0;
    return (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') || c == '_' || (unsigned char)c >= 0x80;
}

/* `i` is behind the `e` or `p`. */
static TextFault exponent_fault(Arena *arena, StrView s, uint32_t i) {
    static const char digits[] = "'%s' is not a valid digit in floating point exponent";
    if (i < s.len && (s.ptr[i] == '+' || s.ptr[i] == '-')) i++;
    if (i < s.len && digit(s.ptr[i]) < 10) return wrong_digit(arena, s, skip_digits(s, i, 10), digits);
    if (i < s.len && s.ptr[i] == '_')
        return (TextFault){"'_' is not a valid first character in floating point exponent", i};
    return goes_on(s, i) ? wrong_digit(arena, s, i, digits) : (TextFault){"expected a digit in floating point exponent", i};
}

TextFault number_fault(Arena *arena, StrView s) {
    const char kind = s.len > 1 && s.ptr[0] == '0' ? s.ptr[1] : 0;
    const unsigned base = kind == 'x' ? 16 : kind == 'o' ? 8 : kind == 'b' ? 2 : 10;
    const char *what = base == 16  ? "'%s' is not a valid hexadecimal digit (0-9, A-F) in integer literal"
                       : base == 8 ? "'%s' is not a valid octal digit (0-7) in integer literal"
                       : base == 2 ? "'%s' is not a valid binary digit (0 or 1) in integer literal"
                                   : "'%s' is not a valid digit in integer literal";
    uint32_t i = base == 10 ? 0 : 2;
    if (i >= s.len || digit(s.ptr[i]) >= base) return wrong_digit(arena, s, i, what);
    i = skip_digits(s, i, base);
    const bool fraction = i + 1 < s.len && s.ptr[i] == '.' && digit(s.ptr[i + 1]) < 10 && (base == 10 || base == 16);
    if (fraction) i = skip_digits(s, i + 1, base);
    const char exponent = i < s.len ? (char)(s.ptr[i] | 0x20) : 0;
    if ((base == 10 && exponent == 'e') || (base == 16 && exponent == 'p')) return exponent_fault(arena, s, i + 1);
    if (fraction && base == 16) return (TextFault){"hexadecimal floating point literal must end with an exponent", i};
    return wrong_digit(arena, s, i, what);
}
