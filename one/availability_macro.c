/* availability_macro.c: names for lists of system versions, see the header. */
#include "availability_macro.h"

#include <string.h>

static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (unsigned char)c >= 0x80; }
static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

static StrView trimmed(StrView s) {
    while (s.len && is_space(s.ptr[0])) { s.ptr++; s.len--; }
    while (s.len && is_space(s.ptr[s.len - 1])) s.len--;
    return s;
}

static StrView rest_of(StrView s, uint32_t from) { return sv_make(s.ptr + from, s.len - from); }

static uint32_t word_length(StrView s) {
    uint32_t n = 0;
    while (n < s.len && (is_letter(s.ptr[n]) || (n && is_digit(s.ptr[n])))) n++;
    return n;
}

/* At most four numbers with points between them. */
static bool is_version(StrView s) {
    uint32_t parts = 1;
    for (uint32_t i = 0; i < s.len; i++) {
        if (is_digit(s.ptr[i])) continue;
        if (s.ptr[i] != '.' || i == 0 || i + 1 == s.len || !is_digit(s.ptr[i + 1]) || ++parts > 4) return false;
    }
    return s.len > 0;
}

/* `Name` or `Name 1.0`, nothing else. */
static bool read_name(StrView s, StrView *name, StrView *version) {
    s = trimmed(s);
    const uint32_t n = word_length(s);
    *name = sv_make(s.ptr, n);
    *version = trimmed(rest_of(s, n));
    if (!n || !version->len) return n > 0;
    return is_space(s.ptr[n]) && is_version(*version);
}

/* `1` is `1.0`. */
static bool same_version(StrView a, StrView b) {
    if (!a.len || !b.len) return a.len == b.len;
    uint32_t i = 0, k = 0;
    while (i < a.len || k < b.len) {
        uint64_t x = 0, y = 0;
        for (; i < a.len && a.ptr[i] != '.'; i++) x = x * 10u + (uint64_t)(a.ptr[i] - '0');
        for (; k < b.len && b.ptr[k] != '.'; k++) y = y * 10u + (uint64_t)(b.ptr[k] - '0');
        if (x != y) return false;
        i++;
        k++;
    }
    return true;
}

bool availability_macro_read(const char *feature, AvailabilityMacro *out) {
    static const char lead[] = "AvailabilityMacro=";
    if (strncmp(feature, lead, sizeof lead - 1)) return false;
    const char *text = feature + sizeof lead - 1, *colon = strchr(text, ':');
    if (!colon || !read_name(sv_make(text, (uint32_t)(colon - text)), &out->name, &out->version)) return false;
    out->list = trimmed(sv_make(colon + 1, (uint32_t)strlen(colon + 1)));
    StrView left = out->list;
    for (;;) {
        uint32_t end = 0;
        while (end < left.len && left.ptr[end] != ',') end++;
        StrView system, version;
        if (!read_name(sv_make(left.ptr, end), &system, &version) || !version.len) return false;
        if (end == left.len) return true;
        left = rest_of(left, end + 1);
    }
}

typedef struct Macros {
    ParseAvailability base;
    AvailabilityMacro *all;
    uint32_t count;
} Macros;

/* The end of one argument: a comma that is in no text and in no parentheses, or the end. */
static uint32_t end_of_argument(StrView s, uint32_t i) {
    uint32_t depth = 0;
    for (bool text = false; i < s.len; i++) {
        const char c = s.ptr[i];
        if (text && c == '\\') i++;
        else if (c == '"') text = !text;
        else if (text) continue;
        else if (c == '(') depth++;
        else if (c == ')' && depth) depth--;
        else if (c == ',' && !depth) return i;
    }
    return s.len;
}

/* The last definition of a name counts, as in the stock compiler. */
static const AvailabilityMacro *definition_of(const Macros *macros, StrView arg, const char **why) {
    StrView name, version;
    bool named = false;
    if (!read_name(arg, &name, &version)) return NULL;
    for (uint32_t i = macros->count; i-- > 0;) {
        if (!sv_eq(macros->all[i].name, name)) continue;
        if (same_version(macros->all[i].version, version)) return &macros->all[i];
        named = true;
    }
    if (named) *why = version.len ? "this version of the availability macro is not defined" : "the availability macro needs a version";
    return NULL;
}

/* The arguments with their parentheses, every name replaced. */
static StrView expand(const ParseAvailability *base, Arena *arena, StrView args, const char **why) {
    const Macros *macros = (const Macros *)base;
    if (args.len < 2 || args.ptr[0] != '(' || args.ptr[args.len - 1] != ')') return args;
    const StrView in = sv_make(args.ptr + 1, args.len - 2);
    static const char before[] = "before:";
    char *text = NULL;
    uint32_t used = 0;
    /* Twice: the length first, then the text. */
    for (;;) {
        uint32_t copied = 0, length = 0;
        for (uint32_t at = 0; at < in.len;) {
            const uint32_t end = end_of_argument(in, at);
            StrView arg = trimmed(sv_make(in.ptr + at, end - at));
            if (arg.len >= sizeof before - 1 && !memcmp(arg.ptr, before, sizeof before - 1)) arg = trimmed(rest_of(arg, sizeof before - 1));
            const AvailabilityMacro *m = definition_of(macros, arg, why);
            if (m) {
                const uint32_t start = (uint32_t)(arg.ptr - in.ptr), gap = start - copied;
                if (text) {
                    memcpy(text + 1 + length, in.ptr + copied, gap);
                    memcpy(text + 1 + length + gap, m->list.ptr, m->list.len);
                }
                length += gap + m->list.len;
                copied = start + arg.len;
            }
            at = end + 1;
        }
        if (!copied) return args;
        if (text) memcpy(text + 1 + length, in.ptr + copied, in.len - copied);
        used = length + in.len - copied;
        if (text) break;
        text = ARENA_ALLOC_N(arena, char, (size_t)used + 2);
    }
    text[0] = '(';
    text[used + 1] = ')';
    return sv_make(text, used + 2);
}

const ParseAvailability *availability_macros(Arena *arena, const char *const *features, size_t feature_count) {
    Macros *macros = NULL;
    AvailabilityMacro one;
    for (size_t i = 0; i < feature_count; i++) {
        if (!availability_macro_read(features[i], &one)) continue;
        if (!macros) {
            macros = ARENA_ALLOC(arena, Macros);
            macros->base.expand = expand;
            macros->all = ARENA_ALLOC_N(arena, AvailabilityMacro, feature_count);
        }
        macros->all[macros->count++] = one;
    }
    return macros ? &macros->base : NULL;
}
