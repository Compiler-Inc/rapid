/*
 * text_cluster.c: which texts the language takes for one Character.
 *
 * The stock compiler has a table of its own for this, older than that of the library: it looks at two neighbours at a time,
 * so a joiner holds on to whatever follows, any number of flags is one character, a consonant behind a virama is a new
 * one, and the modifier of an emoji joins even a line break. The table is measured (tools/measure_clusters.c), not taken from Unicode.
 */
#include "text_cluster.h"

typedef enum ClusterClass {
    OTHER, CONTROL, CR, LF, EXTEND, JOINER, FLAG, HANGUL_L, HANGUL_V, HANGUL_T, HANGUL_LV, HANGUL_LVT,
    MODIFIER,                       /* skin of an emoji */
    TAG                             /* E0020 to E007F, for flags of regions */
} ClusterClass;

typedef struct ClusterRange { uint32_t first, last; ClusterClass is; } ClusterRange;

/* Everything that is not here is OTHER. */
static const ClusterRange ranges[] = {
#include "text_cluster_table.inc"
};

static ClusterClass class_of(uint32_t c) {
    if (c == '\r') return CR;
    if (c >= ' ' && c < 0x7F) return OTHER;
    size_t low = 0, high = sizeof ranges / sizeof *ranges;
    while (low < high) {
        const size_t mid = (low + high) / 2;
        if (c > ranges[mid].last) low = mid + 1;
        else high = mid;
    }
    return low < sizeof ranges / sizeof *ranges && c >= ranges[low].first ? ranges[low].is : OTHER;
}

static bool joins(ClusterClass a, ClusterClass b) {
    if (a == JOINER || b == MODIFIER || b == TAG) return true;
    if (a == CR && b == LF) return true;
    if (a == CONTROL || a == CR || a == LF || a == TAG || b == CONTROL || b == CR || b == LF) return false;
    if (b == EXTEND || b == JOINER) return true;
    switch (a) {
        case FLAG: return b == FLAG;
        case HANGUL_L: return b == HANGUL_L || b == HANGUL_V || b == HANGUL_LV || b == HANGUL_LVT;
        case HANGUL_V: case HANGUL_LV: return b == HANGUL_V || b == HANGUL_T;
        case HANGUL_T: case HANGUL_LVT: return b == HANGUL_T;
        default: return false;
    }
}

/* The scalar at *i of valid UTF-8. */
static uint32_t next_scalar(StrView s, uint32_t *i) {
    const unsigned char *p = (const unsigned char *)s.ptr + *i;
    const uint32_t n = p[0] < 0x80 ? 1 : p[0] < 0xE0 ? 2 : p[0] < 0xF0 ? 3 : 4;
    uint32_t c = n == 1 ? p[0] : p[0] & (0xFFu >> (n + 1));
    if (s.len - *i < n) {
        *i = s.len;
        return 0;
    }
    for (uint32_t k = 1; k < n; k++) c = c << 6 | (p[k] & 0x3Fu);
    *i += n;
    return c;
}

bool text_is_one_character(StrView s) {
    if (!s.len) return false;
    uint32_t i = 0;
    ClusterClass before = class_of(next_scalar(s, &i));
    while (i < s.len) {
        const ClusterClass now = class_of(next_scalar(s, &i));
        if (!joins(before, now)) return false;
        before = now;
    }
    return true;
}

/* Signs that a joiner makes one of. Which ones do has no table here: letters and ASCII do not. */
static bool can_be_joined(uint32_t c) { return c >= 0xA9 && class_of(c) == OTHER; }

uint32_t text_character_end(StrView s, uint32_t at) {
    uint32_t base = next_scalar(s, &at), flags = 1;
    ClusterClass before = class_of(base);
    while (at < s.len) {
        uint32_t next = at;
        const uint32_t c = next_scalar(s, &next);
        const ClusterClass now = class_of(c);
        bool one;
        if (before == CONTROL || before == CR || before == LF) one = before == CR && now == LF;
        else if (before == JOINER) one = joins(EXTEND, now) || (can_be_joined(base) && can_be_joined(c));
        else if (before == FLAG && now == FLAG) one = flags++ % 2;
        else one = joins(before == TAG ? EXTEND : before, now);
        if (!one) break;
        before = now;
        at = next;
    }
    return at;
}
