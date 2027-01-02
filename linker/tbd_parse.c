#include "tbd_parse.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The temporary syntax tree is a packed preorder stream. The children of a
 * map alternate between key and value. Skip a subtree with node.end. */
enum { TP_SCALAR, TP_MAP, TP_LIST, TP_LITERAL };

typedef struct TpNode {
    uint32_t off, len, end;
    uint8_t kind, version;
} TpNode;

typedef struct TpParse {
    char *text;          /* writable copy, ends in NUL. No internal NULs */
    uint32_t size;
    TpNode *nodes;
    uint32_t count, cap;
    TbdStatus status;
    size_t error;
} TpParse;

#define TP_DEPTH 64

static bool tp_error(TpParse *p, uint32_t at) {
    if (p->status == TBD_OK) {
        p->status = TBD_INVALID_FORMAT;
        p->error = at;
    }
    return false;
}

/* Add node with a span into text. Container lengths may be zero.
 * Returns false on allocation failure. Output index is optional. */
static bool tp_node(TpParse *p, unsigned kind, uint32_t off, uint32_t len, uint32_t *index);
static void tp_close(TpParse *p, uint32_t index) {
    p->nodes[index].end = p->count;
}

/* At an opening quote, decode a scalar in place, append one TP_SCALAR node,
 * and advance pos to just after its closing quote. */
static bool tp_quoted(TpParse *p, uint32_t *pos, bool yaml);

/* YAML */

/* The block cursor points at the next unconsumed token. Flow collections
 * advance directly through the input, including physical line breaks. */
typedef struct ty_cursor {
    uint32_t pos, indent;
} ty_cursor;

static bool ty_space(char c) { return c == ' ' || c == '\t'; }
static bool ty_eol(char c) { return c == '\n' || c == '\r' || !c; }
static bool ty_break(char c) { return ty_space(c) || ty_eol(c); }

static uint32_t ty_spaces(const char *s, uint32_t at) {
    while (ty_space(s[at])) at++;
    return at;
}

static uint32_t ty_comment(const char *s, uint32_t at) {
    if (s[at] == '#') {
        while (!ty_eol(s[at])) at++;
    }
    return at;
}

static void ty_line(const char *s, ty_cursor *cursor) {
    uint32_t pos = cursor->pos;
    for (;;) {
        uint32_t start = pos;
        pos = ty_comment(s, ty_spaces(s, pos));
        if (!s[pos] || !ty_eol(s[pos])) {
            cursor->pos = pos;
            cursor->indent = pos - start;
            return;
        }
        pos++;
    }
}

static bool ty_finish(TpParse *p, ty_cursor *cursor) {
    uint32_t pos = ty_comment(p->text, ty_spaces(p->text, cursor->pos));
    if (!ty_eol(p->text[pos])) return tp_error(p, pos);
    cursor->pos = pos;
    ty_line(p->text, cursor);
    return true;
}

static bool ty_marker(const char *s, ty_cursor cursor, char c) {
    const char *t = s + cursor.pos;
    return !cursor.indent && t[0] == c && t[1] == c && t[2] == c && ty_break(t[3]);
}

static bool ty_dash(const char *s, uint32_t at) {
    return s[at] == '-' && ty_break(s[at + 1]);
}

static uint32_t ty_flow_space(const char *s, uint32_t at) {
    for (;;) {
        while (s[at] && ty_break(s[at])) at++;
        if (s[at] != '#') return at;
        at = ty_comment(s, at);
    }
}

static bool ty_plain(TpParse *p, uint32_t *pos, bool flow, bool key) {
    const char *s = p->text;
    uint32_t start = *pos, at = start;
    while (!ty_eol(s[at])) {
        char c = s[at];
        if (c == '#' && (at == start || ty_space(s[at - 1]))) break;
        if (flow && (c == ',' || c == ']' || c == '}')) break;
        if (key && c == ':') break;
        if (flow && (c == '[' || c == '{')) return tp_error(p, at);
        at++;
    }
    *pos = at;
    while (at > start && ty_space(s[at - 1])) at--;
    if (at == start) return tp_error(p, at);
    return tp_node(p, TP_SCALAR, start, at - start, NULL);
}

static bool ty_key(TpParse *p, uint32_t *pos, bool flow) {
    char c = p->text[*pos];
    if (c == '\'' || c == '"') {
        if (!tp_quoted(p, pos, true)) return false;
    } else if (!ty_plain(p, pos, flow, true)) return false;
    uint32_t at = ty_spaces(p->text, *pos);
    if (p->text[at] != ':') return tp_error(p, at);
    *pos = at + 1;
    return true;
}

static bool ty_inline(TpParse *p, uint32_t *pos, unsigned depth, bool flow) {
    const char *s = p->text;
    char open = s[*pos];
    if (open == '\'' || open == '"') return tp_quoted(p, pos, true);
    if (open == ']' || open == '}') return tp_error(p, *pos);
    if (open != '[' && open != '{') return ty_plain(p, pos, flow, false);
    if (depth >= TP_DEPTH) return tp_error(p, *pos);
    uint32_t index;
    bool map = open == '{';
    char close = map ? '}' : ']';
    if (!tp_node(p, map ? TP_MAP : TP_LIST, *pos, 0, &index)) return false;
    *pos = ty_flow_space(s, *pos + 1);
    while (s[*pos] != close) {
        if (map) {
            if (!ty_key(p, pos, true)) return false;
            *pos = ty_flow_space(s, *pos);
        }
        if (!ty_inline(p, pos, depth + 1, true)) return false;
        *pos = ty_flow_space(s, *pos);
        if (s[*pos] == close) break;
        if (s[*pos] != ',') return tp_error(p, *pos);
        *pos = ty_flow_space(s, *pos + 1);
    }
    tp_close(p, index);
    (*pos)++;
    return true;
}

/* A dash can introduce a scalar ("- _f") or the first key of a compact
 * mapping ("- targets: [...]"). Look ahead without decoding a quote twice. */
static bool ty_is_map(const char *s, uint32_t at) {
    char c = s[at];
    if (c == '[' || c == '{') return false;
    if (c == '"' || c == '\'') {
        at++;
        while (s[at]) {
            char t = s[at++];
            if (c == '"' && t == '\\' && s[at]) at++;
            else if (t == c) {
                if (c == '\'' && s[at] == '\'') at++;
                else return s[ty_spaces(s, at)] == ':';
            }
        }
        return false;
    }
    uint32_t start = at;
    while (!ty_eol(s[at])) {
        if (s[at] == '#' && (start == at || ty_space(s[at - 1]))) break;
        if (s[at] == ':' && (ty_break(s[at + 1]) || s[at + 1] == '[' || s[at + 1] == '{'))
            return true;
        at++;
    }
    return false;
}

static bool ty_end(const char *s, ty_cursor cursor) {
    return !s[cursor.pos] || ty_marker(s, cursor, '-') || ty_marker(s, cursor, '.');
}

static bool ty_block(TpParse *p, ty_cursor *cursor, unsigned depth) {
    const char *s = p->text;
    uint32_t start = cursor->pos, indent = cursor->indent;
    bool list = ty_dash(s, start);
    if (!list && !ty_is_map(s, start))
        return ty_inline(p, &cursor->pos, depth, false) && ty_finish(p, cursor);
    if (depth >= TP_DEPTH) return tp_error(p, start);
    uint32_t index;
    if (!tp_node(p, list ? TP_LIST : TP_MAP, start, 0, &index)) return false;
    while (!ty_end(s, *cursor) && cursor->indent == indent &&
           ty_dash(s, cursor->pos) == list) {
        uint32_t line = cursor->pos;
        if (list) cursor->pos++;
        else if (!ty_key(p, &cursor->pos, false)) return false;
        cursor->pos = ty_spaces(s, cursor->pos);
        if (ty_eol(s[cursor->pos]) || s[cursor->pos] == '#') {
            uint32_t empty = cursor->pos;
            if (!ty_finish(p, cursor)) return false;
            /* YAML permits a sequence at its parent key's indentation. */
            if (!ty_end(s, *cursor) && (cursor->indent > indent ||
                (!list && cursor->indent == indent && ty_dash(s, cursor->pos)))) {
                if (!ty_block(p, cursor, depth + 1)) return false;
            } else if (!tp_node(p, TP_SCALAR, empty, 0, NULL)) return false;
        } else if (list) {
            cursor->indent = indent + (cursor->pos - line);
            if (!ty_block(p, cursor, depth + 1)) return false;
        } else {
            if (!ty_inline(p, &cursor->pos, depth + 1, false) || !ty_finish(p, cursor))
                return false;
        }
        if (!ty_end(s, *cursor) && cursor->indent > indent) return tp_error(p, cursor->pos);
    }
    tp_close(p, index);
    return true;
}

static bool tp_yaml(TpParse *p) {
    ty_cursor cursor = {0};
    const char *s = p->text;
    if (p->size >= 3 && !memcmp(s, "\xef\xbb\xbf", 3)) cursor.pos = 3;
    ty_line(s, &cursor);
    if (!s[cursor.pos]) return tp_error(p, cursor.pos);
    while (s[cursor.pos]) {
        unsigned version = 0;
        if (ty_marker(s, cursor, '-')) {
            cursor.pos = ty_spaces(s, cursor.pos + 3);
            if (s[cursor.pos] == '!') {
                uint32_t tag = cursor.pos;
                while (!ty_break(s[cursor.pos])) cursor.pos++;
                uint32_t n = cursor.pos - tag;
                if (n == 12 && !memcmp(s + tag, "!tapi-tbd-v3", n)) version = 3;
                else if ((n == 9 && !memcmp(s + tag, "!tapi-tbd", n)) ||
                         (n == 12 && !memcmp(s + tag, "!tapi-tbd-v4", n))) version = 4;
                else {
                    p->status = TBD_UNSUPPORTED_VERSION;
                    p->error = tag;
                    return false;
                }
                cursor.pos = ty_spaces(s, cursor.pos);
            }
            if (ty_eol(s[cursor.pos]) || s[cursor.pos] == '#') {
                if (!ty_finish(p, &cursor)) return false;
            }
        }
        if (ty_end(s, cursor)) return tp_error(p, cursor.pos);
        uint32_t root = p->count, start = cursor.pos;
        if (!ty_block(p, &cursor, 0)) return false;
        if (p->nodes[root].kind != TP_MAP) return tp_error(p, start);
        p->nodes[root].version = (uint8_t)version;
        if (ty_marker(s, cursor, '.')) {
            cursor.pos += 3;
            if (!ty_finish(p, &cursor)) return false;
        }
        if (s[cursor.pos] && !ty_marker(s, cursor, '-')) return tp_error(p, cursor.pos);
    }
    return true;
}

/* JSON */

/* Decode JSON strings and the two quoted scalar styles used by the YAML
 * reader. Escapes never expand beyond their source spelling, so a second
 * cursor can write into the same span without moving later input. */
static bool tj_hex(TpParse *p, uint32_t *at, unsigned digits, uint32_t *out) {
    uint32_t scalar = 0;
    for (unsigned i = 0; i < digits; i++) {
        if (*at >= p->size) return tp_error(p, *at);
        unsigned char c = (unsigned char)p->text[*at];
        unsigned d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return tp_error(p, *at);
        scalar = (scalar << 4) | d;
        (*at)++;
    }
    *out = scalar;
    return true;
}

static bool tj_escape(TpParse *p, uint32_t *at, bool yaml, uint32_t *out) {
    if (*at >= p->size) return tp_error(p, *at);
    uint32_t start = *at;
    char c = p->text[(*at)++];
    switch (c) {
    case '"': case '/': case '\\': *out = (uint8_t)c; return true;
    case 'b': *out = '\b'; return true;
    case 'f': *out = '\f'; return true;
    case 'n': *out = '\n'; return true;
    case 'r': *out = '\r'; return true;
    case 't': *out = '\t'; return true;
    case 'u': break;
    default:
        if (!yaml) return tp_error(p, start);
        switch (c) {
        case ' ': *out = ' '; return true;
        case 'a': *out = '\a'; return true;
        case 'v': *out = '\v'; return true;
        case 'e': *out = 0x1b; return true;
        case 'N': *out = 0x85; return true;
        case '_': *out = 0xa0; return true;
        case 'x': case 'U': break;
        default: return tp_error(p, start);
        }
    }
    uint32_t scalar;
    if (!tj_hex(p, at, c == 'x' ? 2 : c == 'u' ? 4 : 8, &scalar)) return false;
    if (c == 'u' && scalar >= 0xd800 && scalar <= 0xdbff) {
        if (p->size - *at < 2 || memcmp(p->text + *at, "\\u", 2))
            return tp_error(p, *at);
        *at += 2;
        uint32_t low;
        if (!tj_hex(p, at, 4, &low)) return false;
        if (low < 0xdc00 || low > 0xdfff) return tp_error(p, *at - 4);
        scalar = 0x10000 + ((scalar - 0xd800) << 10) + (low - 0xdc00);
    }
    if (!scalar || scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff))
        return tp_error(p, start);
    *out = scalar;
    return true;
}

static void tj_utf8(char *text, uint32_t *at, uint32_t scalar) {
    if (scalar < 0x80) {
        text[(*at)++] = (char)scalar;
        return;
    }
    unsigned n = scalar < 0x800 ? 2 : scalar < 0x10000 ? 3 : 4;
    for (unsigned i = n - 1; i; i--) {
        text[*at + i] = (char)(0x80 | (scalar & 63));
        scalar >>= 6;
    }
    text[*at] = (char)((n == 2 ? 0xc0 : n == 3 ? 0xe0 : 0xf0) | scalar);
    *at += n;
}

static bool tp_quoted(TpParse *p, uint32_t *pos, bool yaml) {
    if (*pos >= p->size) return tp_error(p, *pos);
    char quote = p->text[*pos];
    if (quote != '"' && !(yaml && quote == '\'')) return tp_error(p, *pos);
    uint32_t start = *pos + 1, read = start, write = start;
    /* Most quoted symbols are long, unescaped ASCII. Skip whole words
     * until a quote, escape, control code or UTF-8 sequence needs decoding.
     * memcpy permits unaligned input. Each byte uses the same test, so byte
     * order does not affect the result. */
    const uint64_t ones = UINT64_C(0x0101010101010101), high = ones << 7;
    while (p->size - read >= 8) {
        uint64_t word;
        memcpy(&word, p->text + read, sizeof(word));
        uint64_t q = word ^ (ones * (uint8_t)quote);
        uint64_t stop = word | (word - ones * 32) | (word + ones) | (q - ones);
        if (quote == '"') stop |= (word ^ (ones * '\\')) - ones;
        if (stop & high) break;
        read += 8;
    }
    write = read;
    while (read < p->size) {
        uint32_t first = read;
        uint8_t c = (uint8_t)p->text[read++];
        if (c == (uint8_t)quote) {
            if (quote == '\'' && read < p->size && p->text[read] == '\'') {
                read++;
                p->text[write++] = '\'';
                continue;
            }
            *pos = read;
            return tp_node(p, TP_SCALAR, start, write - start, NULL);
        }
        if (c == '\\' && quote == '"') {
            uint32_t scalar;
            if (!tj_escape(p, &read, yaml, &scalar)) return false;
            tj_utf8(p->text, &write, scalar);
            continue;
        }
        if (c < 0x20 || (yaml && c == 0x7f)) return tp_error(p, first);
        if (c < 0x80) {
            if (write != first) p->text[write] = (char)c;
            write++;
            continue;
        }
        if (c < 0xc2 || c > 0xf4) return tp_error(p, first);
        unsigned extra = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
        if (p->size - read < extra) return tp_error(p, first);
        uint32_t scalar = c & (0x3fu >> extra);
        for (unsigned i = 0; i < extra; i++) {
            uint8_t next = (uint8_t)p->text[read++];
            if ((next & 0xc0) != 0x80) return tp_error(p, read - 1);
            scalar = (scalar << 6) | (next & 63);
        }
        if ((extra == 2 && scalar < 0x800) || (extra == 3 && scalar < 0x10000) ||
            (scalar >= 0xd800 && scalar <= 0xdfff) || scalar > 0x10ffff ||
            (yaml && scalar >= 0x80 && scalar < 0xa0)) return tp_error(p, first);
        if (write != first) memmove(p->text + write, p->text + first, read - first);
        write += read - first;
    }
    return tp_error(p, read);
}

static void tj_skip(const TpParse *p, uint32_t *at) {
    while (*at < p->size) {
        char c = p->text[*at];
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') break;
        (*at)++;
    }
}

static bool tj_take(const TpParse *p, uint32_t *at, char c) {
    if (*at >= p->size || p->text[*at] != c) return false;
    (*at)++;
    return true;
}

static bool tj_digits(const TpParse *p, uint32_t *at) {
    uint32_t start = *at;
    while (*at < p->size && p->text[*at] >= '0' && p->text[*at] <= '9') (*at)++;
    return *at != start;
}

/* Validate the grammar without rounding version numbers through a float. */
static bool tj_scalar(TpParse *p, uint32_t *at) {
    uint32_t start = *at;
    char c = p->text[start];
    if (c == '"') return tp_quoted(p, at, false);
    if (c == 't' || c == 'f' || c == 'n') {
        const char *literal = c == 't' ? "true" : c == 'f' ? "false" : "null";
        size_t n = strlen(literal);
        if (n > p->size - start || memcmp(p->text + start, literal, n)) return tp_error(p, start);
        *at += (uint32_t)n;
    } else {
        tj_take(p, at, '-');
        if (!tj_take(p, at, '0') && !tj_digits(p, at)) return tp_error(p, *at);
        if (tj_take(p, at, '.') && !tj_digits(p, at)) return tp_error(p, *at);
        if (tj_take(p, at, 'e') || tj_take(p, at, 'E')) {
            if (!tj_take(p, at, '+')) tj_take(p, at, '-');
            if (!tj_digits(p, at)) return tp_error(p, *at);
        }
    }
    return tp_node(p, TP_LITERAL, start, *at - start, NULL);
}

static bool tj_value(TpParse *p, uint32_t *at, unsigned depth) {
    if (*at >= p->size) return tp_error(p, *at);
    char c = p->text[*at];
    if (c != '{' && c != '[') return tj_scalar(p, at);
    if (depth >= TP_DEPTH) return tp_error(p, *at);

    bool map = c == '{';
    char close = map ? '}' : ']';
    uint32_t index;
    if (!tp_node(p, map ? TP_MAP : TP_LIST, *at, 0, &index)) return false;
    (*at)++;
    tj_skip(p, at);
    if (!tj_take(p, at, close)) {
        for (;;) {
            if (map) {
                if (!tp_quoted(p, at, false)) return false;
                tj_skip(p, at);
                if (!tj_take(p, at, ':')) return tp_error(p, *at);
                tj_skip(p, at);
            }
            if (!tj_value(p, at, depth + 1)) return false;
            tj_skip(p, at);
            if (tj_take(p, at, close)) break;
            if (!tj_take(p, at, ',')) return tp_error(p, *at);
            tj_skip(p, at);
        }
    }
    tp_close(p, index);
    return true;
}

static bool tp_json(TpParse *p) {
    uint32_t at = p->size >= 3 && !memcmp(p->text, "\xef\xbb\xbf", 3) ? 3 : 0;
    uint32_t root = p->count;
    tj_skip(p, &at);
    if (at == p->size || p->text[at] != '{') return tp_error(p, at);
    if (!tj_value(p, &at, 0)) return false;
    tj_skip(p, &at);
    if (at != p->size) return tp_error(p, at);
    p->nodes[root].version = 5;
    return true;
}

/* SHARED READER */

typedef struct TpSpan {
    const char *data;
    uint32_t len;
} TpSpan;

static bool tp_eq(TpSpan a, const char *s) {
    size_t n = strlen(s);
    return a.len == n && (!n || !memcmp(a.data, s, n));
}

static bool tp_number(TpSpan s, uint32_t limit, uint32_t *out) {
    if (!s.len) return false;
    uint32_t value = 0;
    for (uint32_t i = 0; i < s.len; ++i) {
        uint32_t d = (unsigned char)s.data[i] - (uint32_t)'0';
        if (d > 9 || d > limit || value > (limit - d) / 10) return false;
        value = value * 10 + d;
    }
    *out = value;
    return true;
}

static bool tp_version(TpSpan s, uint32_t *out) {
    uint32_t v[3] = {0};
    for (uint32_t i = 0; i < 3; ++i) {
        const char *dot = memchr(s.data, '.', s.len);
        uint32_t n = dot ? (uint32_t)(dot - s.data) : s.len;
        if (!tp_number((TpSpan){s.data, n}, i ? 255 : 65535, &v[i])) return false;
        if (!dot) {
            *out = TBD_VERSION(v[0], v[1], v[2]);
            return true;
        }
        s.data += n + 1;
        s.len -= n + 1;
    }
    return false;
}

/* All offsets and counts are also representable in the binary index. */
static void *tp_grow(void *data, uint32_t *capacity, uint32_t need, size_t width, TbdStatus *status) {
    uint32_t cap = *capacity ? *capacity : 16;
    while (cap < need) {
        if (cap > UINT32_MAX / 2) { cap = need; break; }
        cap *= 2;
    }
    if (cap > SIZE_MAX / width) {
        *status = TBD_OVERFLOW;
        return NULL;
    }
    void *next = realloc(data, cap * width);
    if (!next) {
        *status = TBD_NO_MEMORY;
        return NULL;
    }
    *capacity = cap;
    return next;
}

static bool tp_node(TpParse *p, unsigned kind, uint32_t off, uint32_t len, uint32_t *index) {
    if (p->count == p->cap) {
        if (p->count == UINT32_MAX) {
            p->status = TBD_OVERFLOW;
            return false;
        }
        void *next = tp_grow(p->nodes, &p->cap, p->count + 1, sizeof(TpNode), &p->status);
        if (!next) return false;
        p->nodes = next;
    }
    uint32_t i = p->count++;
    if (index) *index = i;
    p->nodes[i] = (TpNode){off, len, i + 1, (uint8_t)kind, 0};
    return true;
}

static TpSpan tp_span(const TpParse *p, uint32_t i) {
    const TpNode *node = p->nodes + i;
    return (TpSpan){p->text + node->off, node->len};
}

/* Zero is reserved for the root. A member value is always at a later index. */
static uint32_t tp_get(const TpParse *p, uint32_t map, const char *key) {
    if (p->nodes[map].kind != TP_MAP) return 0;
    for (uint32_t i = map + 1; i < p->nodes[map].end; i = p->nodes[i + 1].end)
        if (tp_eq(tp_span(p, i), key)) return i + 1;
    return 0;
}

#define TP_EACH(p, list, i) \
    for (uint32_t i = (list) + 1; i < (p)->nodes[list].end; i = (p)->nodes[i].end)

/* INDEX */

/* Nonzero offsets refer to NUL-terminated strings in the shared pool.
 * Persistent records have no pointers, so array growth cannot invalidate
 * the hash table. Hash buckets store one-based symbol indices. */
typedef struct TiDocument {
    uint32_t install, target, umbrella, version, current, compatibility, flags;
    uint32_t first_symbol, symbol_count, first_reexport, reexport_count, swift_abi;
} TiDocument;

typedef struct TiSymbol {
    uint32_t name, document, flags, install;
} TiSymbol;

typedef struct TiDirective {
    uint32_t raw, name, install, document, platform, start, end, compatibility, kind;
} TiDirective;

struct TbdIndex {
    uint32_t target, deployment;
    char *pool;
    uint32_t pool_n, pool_cap;
    TiDocument *docs;
    uint32_t doc_n, doc_cap;
    TiSymbol *syms;
    uint32_t sym_n, sym_cap;
    TiDirective *dirs;
    uint32_t dir_n, dir_cap;
    uint32_t *reexports;
    uint32_t reexport_n, reexport_cap;
    uint32_t *buckets;
    uint32_t bucket_n;
    bool skip_index;
};

/* Borrowed views of the compact records. */

size_t tbd_document_count(const TbdIndex *idx) { return idx ? idx->doc_n : 0; }
size_t tbd_symbol_count(const TbdIndex *idx) { return idx ? idx->sym_n : 0; }
size_t tbd_directive_count(const TbdIndex *idx) { return idx ? idx->dir_n : 0; }

bool tbd_document_at(const TbdIndex *idx, size_t i, TbdDocument *out) {
    if (!idx || !out || i >= idx->doc_n) return false;
    const TiDocument *d = &idx->docs[i];
    *out = (TbdDocument){
        .install_name = idx->pool + d->install, .target = idx->pool + d->target,
        .parent_umbrella = d->umbrella ? idx->pool + d->umbrella : NULL,
        .format_version = d->version, .current_version = d->current,
        .compatibility_version = d->compatibility, .flags = d->flags,
        .first_symbol = d->first_symbol, .symbol_count = d->symbol_count,
        .reexport_count = d->reexport_count, .swift_abi_version = d->swift_abi
    };
    return true;
}

bool tbd_symbol_at(const TbdIndex *idx, size_t i, TbdSymbol *out) {
    if (!idx || !out || i >= idx->sym_n) return false;
    const TiSymbol *s = &idx->syms[i];
    uint32_t install = s->install ? s->install : idx->docs[s->document].install;
    *out = (TbdSymbol){idx->pool + s->name, idx->pool + install, s->document, s->flags};
    return true;
}

bool tbd_directive_at(const TbdIndex *idx, size_t i, TbdDirective *out) {
    if (!idx || !out || i >= idx->dir_n) return false;
    const TiDirective *d = &idx->dirs[i];
    *out = (TbdDirective){
        .raw = idx->pool + d->raw, .name = d->name ? idx->pool + d->name : NULL,
        .install_name = d->install ? idx->pool + d->install : NULL,
        .document = d->document, .platform = d->platform, .start_version = d->start,
        .end_version = d->end, .compatibility_version = d->compatibility,
        .kind = (TbdDirectiveKind)d->kind
    };
    return true;
}

const char *tbd_reexport_at(const TbdIndex *idx, size_t document, size_t i) {
    if (!idx || document >= idx->doc_n) return NULL;
    const TiDocument *d = &idx->docs[document];
    if (i >= d->reexport_count) return NULL;
    return idx->pool + idx->reexports[d->first_reexport + i];
}

/* Hash long mangled names eight bytes at a time. Read little-endian words
 * so a cache has the same bucket order regardless of host or alignment. */
static uint32_t th_hash(const char *name, uint32_t scope) {
    const uint8_t *s = (const uint8_t *)name;
    size_t n = strlen(name);
    uint64_t h = (uint64_t)n ^ ((uint64_t)scope << 32);
    while (n >= 8) {
        uint64_t word = 0;
        for (unsigned i = 0; i < 8; i++) word |= (uint64_t)s[i] << (8 * i);
        h ^= word * UINT64_C(0x9e3779b185ebca87);
        h = ((h << 27) | (h >> 37)) * UINT64_C(0xc2b2ae3d27d4eb4f);
        s += 8;
        n -= 8;
    }
    for (unsigned i = 0; i < n; i++) h ^= (uint64_t)s[i] << (8 * i);
    h ^= h >> 33;
    h *= UINT64_C(0xff51afd7ed558ccd);
    h ^= h >> 33;
    h *= UINT64_C(0xc4ceb9fe1a85ec53);
    return (uint32_t)(h ^ (h >> 33));
}

static uint32_t th_slot(const TbdIndex *idx, const char *name, uint32_t scope) {
    uint32_t mask = idx->bucket_n - 1;
    uint32_t i = th_hash(name, scope) & mask;
    while (idx->buckets[i]) {
        const TiSymbol *s = &idx->syms[idx->buckets[i] - 1];
        if ((s->flags & TBD_UNDEFINED) == scope && !strcmp(name, idx->pool + s->name)) break;
        i = (i + 1) & mask;
    }
    return i;
}

static unsigned th_rank(uint32_t flags) {
    unsigned strength = (flags & (TBD_WEAK_DEF | TBD_WEAK_REF)) ? 0 : 2;
    return strength + !(flags & TBD_REEXPORTED);
}

/* The table is a deterministic function of the symbol stream. Grow before
 * inserting anything so an allocation failure leaves the old index intact. */
static TbdStatus ti_index_from(TbdIndex *idx, uint32_t first) {
    uint32_t n = idx->sym_n ? 8 : 0;
    while ((uint64_t)n * 7 < (uint64_t)idx->sym_n * 10) {
        if (n > UINT32_MAX / 2) return TBD_OVERFLOW;
        n *= 2;
    }
    if (n != idx->bucket_n) {
        uint32_t *next = n ? calloc(n, sizeof(*next)) : NULL;
        if (n && !next) return TBD_NO_MEMORY;
        free(idx->buckets);
        idx->buckets = next;
        idx->bucket_n = n;
        first = 0;
    } else if (!first && n) {
        memset(idx->buckets, 0, n * sizeof(*idx->buckets));
    }
    for (uint32_t i = first; i < idx->sym_n; i++) {
        const TiSymbol *s = &idx->syms[i];
        if (s->flags & TBD_HIDDEN) continue;
        uint32_t slot = th_slot(idx, idx->pool + s->name, s->flags & TBD_UNDEFINED);
        uint32_t old = idx->buckets[slot];
        if (!old || th_rank(s->flags) > th_rank(idx->syms[old - 1].flags))
            idx->buckets[slot] = i + 1;
    }
    return TBD_OK;
}

static bool th_lookup(const TbdIndex *idx, const char *name, uint32_t scope, TbdSymbol *out) {
    if (!idx || !idx->bucket_n || !name || !*name) return false;
    uint32_t found = idx->buckets[th_slot(idx, name, scope)];
    return found && (!out || tbd_symbol_at(idx, found - 1, out));
}

bool tbd_lookup_sym(const TbdIndex *idx, const char *name, TbdSymbol *out) {
    return th_lookup(idx, name, 0, out);
}

bool tbd_lookup_undefined(const TbdIndex *idx, const char *name, TbdSymbol *out) {
    return th_lookup(idx, name, TBD_UNDEFINED, out);
}

/* CACHE */

/* Cache v2 stores a fixed header, the string pool, then packed document,
 * symbol, directive, reexport and bucket arrays in declaration order.
 * Records consist solely of uint32_t fields. No input alignment is assumed. */
enum { TC_HEADER = 40, TC_VERSION = 2 };
_Static_assert(sizeof(TiDocument) == 12 * sizeof(uint32_t), "document cache layout");
_Static_assert(sizeof(TiSymbol) == 4 * sizeof(uint32_t), "symbol cache layout");
_Static_assert(sizeof(TiDirective) == 9 * sizeof(uint32_t), "directive cache layout");

static uint32_t tc_read(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void tc_write(uint8_t *p, uint32_t word) {
    for (unsigned i = 0; i < 4; i++) p[i] = (uint8_t)(word >> (8 * i));
}

/* The checksum at offset 36 covers the other header fields and payload.
 * Mix four little-endian words independently in the hot loop. */
static uint32_t tc_checksum(const uint8_t *data, size_t size) {
    const uint32_t prime = UINT32_C(16777619);
    uint32_t h = UINT32_C(2166136261);
    for (unsigned i = 0; i < 36; i += 4) h = (h ^ tc_read(data + i)) * prime;
    uint32_t a = h, b = 1, c = 2, d = 3;
    size_t i = TC_HEADER;
    for (; size - i >= 16; i += 16) {
        a = (a ^ tc_read(data + i)) * prime;
        b = (b ^ tc_read(data + i + 4)) * prime;
        c = (c ^ tc_read(data + i + 8)) * prime;
        d = (d ^ tc_read(data + i + 12)) * prime;
    }
    h = (((a * prime ^ b) * prime ^ c) * prime ^ d) * prime;
    for (; i < size; i++) h = (h ^ data[i]) * prime;
    return h;
}

static uint64_t tc_size(const TbdIndex *idx) {
    return (uint64_t)TC_HEADER + idx->pool_n + (uint64_t)idx->doc_n * sizeof(TiDocument) +
           (uint64_t)idx->sym_n * sizeof(TiSymbol) + (uint64_t)idx->dir_n * sizeof(TiDirective) +
           ((uint64_t)idx->reexport_n + idx->bucket_n) * sizeof(uint32_t);
}

static uint8_t *tc_pack(uint8_t *dst, const void *records, size_t bytes) {
    const unsigned char *src = records;
    for (size_t i = 0; i < bytes; i += 4) {
        uint32_t value;
        memcpy(&value, src + i, 4);
        tc_write(dst + i, value);
    }
    return dst + bytes;
}

static void *tc_unpack(const uint8_t **src, size_t bytes) {
    if (!bytes) return NULL;
    unsigned char *records = malloc(bytes);
    if (!records) return NULL;
    for (size_t i = 0; i < bytes; i += 4) {
        uint32_t value = tc_read(*src + i);
        memcpy(records + i, &value, 4);
    }
    *src += bytes;
    return records;
}

/* The upper two bits select a slot in a four-string ring. The low six
 * bits give the shared prefix length, extended by one byte at 63. Only
 * the suffix, including its terminator, follows. Slot zero is filled first.
 * A pool occupying its full original size is stored verbatim. */
static size_t tc_put_pool(uint8_t *dst, const TbdIndex *idx) {
    TpSpan recent[4] = {0};
    unsigned next = 0;
    size_t used = 0;
    for (size_t off = 1; off < idx->pool_n;) {
        const char *s = idx->pool + off;
        uint32_t len = (uint32_t)strlen(s);
        unsigned cap = len < 318 ? len : 318, best = 0, slot = 0;
        for (unsigned age = 1; age <= 4 && best < cap; age++) {
            unsigned k = (next - age) & 3;
            const char *prev = recent[k].data;
            unsigned limit = recent[k].len < cap ? recent[k].len : cap;
            if (limit <= best || prev[best] != s[best]) continue;
            unsigned j = 0;
            while (j + 8 <= limit && !memcmp(s + j, prev + j, 8)) j += 8;
            while (j < limit && s[j] == prev[j]) j++;
            if (j > best) { best = j; slot = k; }
        }
        /* Leave enough literal bytes to keep expansion within 8x even
         * for long runs of identical strings. Count the tag and NUL. */
        size_t minimum = (off + len) / 8 + 1;
        if (used < minimum && len - best + 2 < minimum - used)
            best = len + 2 - (uint32_t)(minimum - used);
        size_t tail = len - best + 1;
        if ((uint64_t)tail + 1 + (best >= 63) > idx->pool_n - used) goto raw;
        dst[used++] = (uint8_t)((slot << 6) | (best < 63 ? best : 63));
        if (best >= 63) dst[used++] = (uint8_t)(best - 63);
        memcpy(dst + used, s + best, tail);
        used += tail;
        recent[next] = (TpSpan){s, len};
        next = (next + 1) & 3;
        off += len + 1;
    }
    if (used < idx->pool_n) return used;
raw:
    memcpy(dst, idx->pool, idx->pool_n);
    return idx->pool_n;
}

static bool tc_get_pool(TbdIndex *idx, const uint8_t *p, size_t size) {
    if (size == idx->pool_n) {
        memcpy(idx->pool, p, size);
        for (size_t i = 1; i < size; i++)
            if (!p[i] && !p[i - 1]) return false;
        return true;
    }
    TpSpan recent[4] = {0};
    const uint8_t *end = p + size;
    size_t used = 1;
    unsigned next = 0;
    idx->pool[0] = 0;
    while (p < end) {
        TpSpan prev = recent[*p >> 6];
        unsigned prefix = *p++ & 63;
        if (prefix == 63) {
            if (p == end) return false;
            prefix += *p++;
        }
        if (prefix > prev.len || prefix >= idx->pool_n - used) return false;
        const uint8_t *nul = memchr(p, 0, (size_t)(end - p));
        if (!nul || (nul == p && !prefix)) return false;
        size_t tail = (size_t)(nul - p) + 1;
        if (tail > idx->pool_n - used - prefix) return false;
        char *s = idx->pool + used;
        if (prefix) memcpy(s, prev.data, prefix);
        memcpy(s + prefix, p, tail);
        recent[next] = (TpSpan){s, (uint32_t)(prefix + tail - 1)};
        next = (next + 1) & 3;
        used += prefix + tail;
        p = nul + 1;
    }
    return used == idx->pool_n;
}

static bool tc_string(const TbdIndex *idx, uint32_t offset) {
    return offset && offset < idx->pool_n && !idx->pool[offset - 1] && idx->pool[offset];
}

/* Once the pool is known to be terminated, a reference to a string start
 * can be checked in constant time, even when many records share a name. */
static bool tc_validate(const TbdIndex *idx) {
    if (idx->pool_n < 3 || idx->pool[0] || idx->pool[idx->pool_n - 1] ||
        idx->target != 1 || !tc_string(idx, idx->target)) return false;
    const char *separator = strchr(idx->pool + idx->target, '-');
    if (!separator || separator == idx->pool + idx->target || !separator[1]) return false;

    uint32_t symbols = 0, reexports = 0;
    for (uint32_t i = 0; i < idx->doc_n; i++) {
        const TiDocument *d = &idx->docs[i];
        if (!tc_string(idx, d->install) || !tc_string(idx, d->target) ||
            (d->umbrella && !tc_string(idx, d->umbrella)) || d->version < 3 || d->version > 5 ||
            (d->flags & ~(2u * TBD_SIMULATOR_SUPPORT - 1u)) ||
            d->first_symbol != symbols || d->symbol_count > idx->sym_n - symbols ||
            d->first_reexport != reexports || d->reexport_count > idx->reexport_n - reexports)
            return false;
        uint32_t end = symbols + d->symbol_count;
        for (; symbols < end; symbols++) {
            const TiSymbol *s = &idx->syms[symbols];
            if (s->document != i || !tc_string(idx, s->name) ||
                (s->install && !tc_string(idx, s->install)) ||
                (s->flags & ~(2u * TBD_PREVIOUS - 1u))) return false;
        }
        end = reexports + d->reexport_count;
        for (; reexports < end; reexports++)
            if (!tc_string(idx, idx->reexports[reexports])) return false;
    }
    if (symbols != idx->sym_n || reexports != idx->reexport_n) return false;
    for (uint32_t i = 0; i < idx->dir_n; i++) {
        const TiDirective *d = &idx->dirs[i];
        if (!tc_string(idx, d->raw) || (d->name && !tc_string(idx, d->name)) ||
            (d->install && !tc_string(idx, d->install)) ||
            d->document >= idx->doc_n || d->kind > TBD_LD_INSTALL_NAME) return false;
    }
    return true;
}

TbdStatus tbd_index_encode(const TbdIndex *idx, uint8_t **data, size_t *size) {
    if (data) *data = NULL;
    if (size) *size = 0;
    if (!data || !size || !idx) return TBD_INVALID_ARGUMENT;
    uint64_t total = tc_size(idx);
    if (total > SIZE_MAX) return TBD_OVERFLOW;
    uint8_t *buf = malloc((size_t)total);
    if (!buf) return TBD_NO_MEMORY;
    memcpy(buf, "TBDX", 4);
    tc_write(buf + 4, TC_VERSION);
    tc_write(buf + 8, idx->deployment);
    tc_write(buf + 12, idx->pool_n);
    tc_write(buf + 16, idx->doc_n);
    tc_write(buf + 20, idx->sym_n);
    tc_write(buf + 24, idx->dir_n);
    tc_write(buf + 28, idx->reexport_n);
    tc_write(buf + 32, idx->bucket_n);
    size_t packed = tc_put_pool(buf + TC_HEADER, idx);
    total -= idx->pool_n - packed;
    uint8_t *p = buf + TC_HEADER + packed;
    p = tc_pack(p, idx->docs, idx->doc_n * sizeof(*idx->docs));
    p = tc_pack(p, idx->syms, idx->sym_n * sizeof(*idx->syms));
    p = tc_pack(p, idx->dirs, idx->dir_n * sizeof(*idx->dirs));
    p = tc_pack(p, idx->reexports, idx->reexport_n * sizeof(*idx->reexports));
    tc_pack(p, idx->buckets, idx->bucket_n * sizeof(*idx->buckets));
    tc_write(buf + 36, tc_checksum(buf, (size_t)total));
    *data = buf;
    *size = (size_t)total;
    return TBD_OK;
}

TbdStatus tbd_index_decode(const void *data, size_t size, TbdIndex **out) {
    if (out) *out = NULL;
    if (!out || !data) return TBD_INVALID_ARGUMENT;
    const uint8_t *buf = data;
    if (size < TC_HEADER || memcmp(buf, "TBDX", 4)) return TBD_INVALID_FORMAT;
    if (tc_read(buf + 4) != TC_VERSION) return TBD_UNSUPPORTED_VERSION;
    TbdIndex header = {
        .target = 1, .deployment = tc_read(buf + 8), .pool_n = tc_read(buf + 12),
        .doc_n = tc_read(buf + 16), .sym_n = tc_read(buf + 20), .dir_n = tc_read(buf + 24),
        .reexport_n = tc_read(buf + 28), .bucket_n = tc_read(buf + 32)
    };
    /* Fixed-size tables leave exactly one possible encoded pool length.
     * Bound expansion before allocating, even for a recomputed checksum. */
    uint64_t fixed = tc_size(&header) - header.pool_n;
    if (header.pool_n < 3 || size <= fixed || size - fixed > header.pool_n)
        return TBD_INVALID_FORMAT;
    size_t packed = (size_t)(size - fixed);
    if (packed * UINT64_C(8) < header.pool_n ||
        (header.bucket_n & (header.bucket_n - 1)) ||
        tc_read(buf + 36) != tc_checksum(buf, size)) return TBD_INVALID_FORMAT;
    TbdIndex *idx = calloc(1, sizeof(*idx));
    if (!idx) return TBD_NO_MEMORY;
    *idx = header;
    idx->bucket_n = 0;
    idx->pool_cap = idx->pool_n;
    idx->doc_cap = idx->doc_n;
    idx->sym_cap = idx->sym_n;
    idx->dir_cap = idx->dir_n;
    idx->reexport_cap = idx->reexport_n;
    const uint8_t *p = buf + TC_HEADER;
    idx->pool = malloc(idx->pool_n);
    if (!idx->pool) { tbd_free(idx); return TBD_NO_MEMORY; }
    if (!tc_get_pool(idx, p, packed)) { tbd_free(idx); return TBD_INVALID_FORMAT; }
    p += packed;
    idx->docs = tc_unpack(&p, idx->doc_n * sizeof(*idx->docs));
    idx->syms = tc_unpack(&p, idx->sym_n * sizeof(*idx->syms));
    idx->dirs = tc_unpack(&p, idx->dir_n * sizeof(*idx->dirs));
    idx->reexports = tc_unpack(&p, idx->reexport_n * sizeof(*idx->reexports));
    if ((idx->doc_n && !idx->docs) || (idx->sym_n && !idx->syms) ||
        (idx->dir_n && !idx->dirs) || (idx->reexport_n && !idx->reexports)) {
        tbd_free(idx);
        return TBD_NO_MEMORY;
    }
    TbdStatus status = TBD_INVALID_FORMAT;
    if (!tc_validate(idx)) goto fail;
    if (header.bucket_n || idx->sym_n) {
        status = ti_index_from(idx, 0);
        if (status != TBD_OK) goto fail;
        status = TBD_INVALID_FORMAT;
        if (idx->bucket_n != header.bucket_n) goto fail;
        for (uint32_t i = 0; i < idx->bucket_n; i++, p += 4)
            if (idx->buckets[i] != tc_read(p)) goto fail;
    }
    *out = idx;
    return TBD_OK;
fail:
    tbd_free(idx);
    return status;
}

static TbdStatus ti_string(TbdIndex *idx, TpSpan s, uint32_t *offset);
static TbdStatus ti_add_directive(TbdIndex *idx, TiDirective dir);
static TbdStatus ti_add_symbol(TbdIndex *idx, TiSymbol sym);

/* DIRECTIVES */

static bool td_field(TpSpan *rest, TpSpan *field) {
    const char *end = memchr(rest->data, '$', rest->len);
    if (!end) return false;
    *field = (TpSpan){rest->data, (uint32_t)(end - rest->data)};
    rest->data = end + 1;
    rest->len -= field->len + 1;
    return true;
}

/* Split only the fixed fields. The symbol itself may contain dollar signs. */
static bool td_decode(TpSpan raw, TiDirective *d, TpSpan *install, TpSpan *name) {
    if (raw.len < 4 || memcmp(raw.data, "$ld$", 4)) return false;
    TpSpan rest = {raw.data + 4, raw.len - 4}, action;
    if (!td_field(&rest, &action)) return false;
    if (tp_eq(action, "previous")) {
        TpSpan compatibility, platform, start, end;
        if (!td_field(&rest, install) || !install->len ||
            !td_field(&rest, &compatibility) ||
            (compatibility.len && !tp_version(compatibility, &d->compatibility)) ||
            !td_field(&rest, &platform) || !tp_number(platform, UINT32_MAX, &d->platform) ||
            !d->platform || !td_field(&rest, &start) ||
            (start.len && !tp_version(start, &d->start)) ||
            !td_field(&rest, &end) || !tp_version(end, &d->end) || d->start > d->end)
            return false;
        if (!rest.len) return false;
        d->kind = TBD_LD_PREVIOUS;
        if (rest.data[rest.len - 1] == '$') --rest.len;
        if (!rest.len) return true; /* Empty name applies to every export. */
    } else {
        if (tp_eq(action, "hide")) d->kind = TBD_LD_HIDE;
        else if (tp_eq(action, "add")) d->kind = TBD_LD_ADD;
        else if (tp_eq(action, "weak")) d->kind = TBD_LD_WEAK;
        else if (tp_eq(action, "install_name")) d->kind = TBD_LD_INSTALL_NAME;
        else return false;
        TpSpan os;
        if (!td_field(&rest, &os) || os.len <= 2 || memcmp(os.data, "os", 2) ||
            !tp_version((TpSpan){os.data + 2, os.len - 2}, &d->start))
            return false;
        if (d->kind == TBD_LD_INSTALL_NAME) {
            *install = rest;
            return rest.len != 0;
        }
    }
    if (!rest.len || (rest.len >= 4 && !memcmp(rest.data, "$ld$", 4))) return false;
    *name = rest;
    return true;
}

static TbdStatus ti_join_len_p(TbdIndex *idx, TpParse *p, const char *prefix, size_t n, uint32_t soff, uint32_t slen, uint32_t *offset);

static TbdStatus ti_directive(TbdIndex *idx, TpParse *p, uint32_t document, TpSpan raw) {
    TiDirective d = {0};
    TpSpan install = {0}, name = {0};
    if (!td_decode(raw, &d, &install, &name)) d = (TiDirective){.kind = TBD_LD_OTHER};
    d.document = document;
    uint32_t raw_off = (uint32_t)(raw.data - p->text);
    uint32_t name_off = name.len ? (uint32_t)(name.data - p->text) : 0;
    uint32_t inst_off = install.len ? (uint32_t)(install.data - p->text) : 0;
    TbdStatus status = ti_join_len_p(idx, p, NULL, 0, raw_off, raw.len, &d.raw);
    if (status == TBD_OK && name.len) status = ti_join_len_p(idx, p, NULL, 0, name_off, name.len, &d.name);
    if (status == TBD_OK && d.kind != TBD_LD_OTHER && install.len)
        status = ti_join_len_p(idx, p, NULL, 0, inst_off, install.len, &d.install);
    return status == TBD_OK ? ti_add_directive(idx, d) : status;
}

static uint32_t td_platform(const char *target) {
    static const char *const names[] = {
        "", "macos", "ios", "tvos", "watchos", "bridgeos", "maccatalyst",
        "ios-simulator", "tvos-simulator", "watchos-simulator", "driverkit",
        "xros", "xros-simulator"
    };
    const char *os = strchr(target, '-');
    if (!os) return 0;
    ++os;
    for (uint32_t i = 1; i < sizeof(names) / sizeof(names[0]); ++i)
        if (!strcmp(os, names[i])) return i;
    if (!strcmp(os, "macosx")) return 1;
    if (!strcmp(os, "ios-macabi")) return 6;
    if (!strcmp(os, "visionos")) return 11;
    if (!strcmp(os, "visionos-simulator")) return 12;
    return 0;
}

static bool td_active(const TiDirective *d, uint32_t platform, uint32_t deployment) {
    if (d->kind == TBD_LD_PREVIOUS)
        return d->platform == platform && d->start <= deployment && deployment < d->end;
    return d->kind != TBD_LD_OTHER && d->start == deployment;
}

/* Fold applicable directives by name so duplicate definitions are all
 * updated during one pass over this document's symbols. */
typedef struct td_action {
    uint32_t name, flags, install;
    bool seen;
} td_action;

static td_action *td_slot(td_action *table, size_t capacity, const char *pool, uint32_t name) {
    uint32_t hash = UINT32_C(2166136261);
    for (const char *p = pool + name; *p; ++p)
        hash = (hash ^ (unsigned char)*p) * UINT32_C(16777619);
    size_t i = hash % capacity;
    while (table[i].name && strcmp(pool + table[i].name, pool + name))
        if (++i == capacity) i = 0;
    return &table[i];
}

static void td_apply(TiSymbol *sym, td_action *a, uint32_t library) {
    if (a && a->name) {
        a->seen = true;
        sym->flags |= a->flags;
        if (a->install) library = a->install;
    }
    if (library) {
        sym->install = library;
        sym->flags |= TBD_PREVIOUS;
    }
}

static TbdStatus ti_apply_directives(TbdIndex *idx, uint32_t document, uint32_t first_dir) {
    if (!idx->deployment || first_dir == idx->dir_n) return TBD_OK;
    uint32_t platform = td_platform(idx->pool + idx->target);
    uint32_t library = 0;
    uint64_t active = 0;
    for (uint32_t i = first_dir; i < idx->dir_n; ++i) {
        const TiDirective *d = &idx->dirs[i];
        if (!td_active(d, platform, idx->deployment)) continue;
        if (d->name) ++active;
        else library = d->install;
    }
    if (!active && !library) return TBD_OK;
    if (active * 2 > SIZE_MAX / sizeof(td_action)) return TBD_OVERFLOW;
    size_t capacity = (size_t)(active * 2);
    td_action *table = capacity ? calloc(capacity, sizeof(*table)) : NULL;
    if (capacity && !table) return TBD_NO_MEMORY;
    for (uint32_t i = first_dir; i < idx->dir_n; ++i) {
        const TiDirective *d = &idx->dirs[i];
        if (!d->name || !td_active(d, platform, idx->deployment)) continue;
        td_action *a = td_slot(table, capacity, idx->pool, d->name);
        a->name = d->name;
        switch (d->kind) {
        case TBD_LD_PREVIOUS: a->install = d->install; break;
        case TBD_LD_HIDE: a->flags |= TBD_HIDDEN; break;
        case TBD_LD_ADD: a->flags &= ~TBD_HIDDEN; break;
        case TBD_LD_WEAK: a->flags |= TBD_WEAK_DEF; break;
        }
    }
    for (uint32_t i = idx->docs[document].first_symbol; i < idx->sym_n; ++i) {
        TiSymbol *sym = &idx->syms[i];
        if (sym->flags & TBD_UNDEFINED) continue;
        td_action *a = table ? td_slot(table, capacity, idx->pool, sym->name) : NULL;
        td_apply(sym, a, library);
    }
    if (!table) return TBD_OK;
    TbdStatus status = TBD_OK;
    for (uint32_t i = first_dir; i < idx->dir_n; ++i) {
        const TiDirective *d = &idx->dirs[i];
        if (d->kind != TBD_LD_ADD || d->start != idx->deployment) continue;
        td_action *a = td_slot(table, capacity, idx->pool, d->name);
        if (!a->seen) {
            TiSymbol sym = {.name = a->name, .document = document};
            td_apply(&sym, a, library);
            status = ti_add_symbol(idx, sym);
            if (status != TBD_OK) break;
        }
    }
    free(table);
    return status;
}

/* SYMBOL TABLE */

#define TI_TRY(expr) do { TbdStatus result_ = (expr); if (result_ != TBD_OK) return result_; } while (0)

#define TI_APPEND(idx, field, prefix, value) do {                                      \
    if ((idx)->prefix##_n == (idx)->prefix##_cap) {                                   \
        if ((idx)->prefix##_n == UINT32_MAX) return TBD_OVERFLOW;                     \
        TbdStatus error_;                                                             \
        void *ptr_ = tp_grow((idx)->field, &(idx)->prefix##_cap, (idx)->prefix##_n + 1, \
                             sizeof(*(idx)->field), &error_);                         \
        if (!ptr_) return error_;                                                     \
        (idx)->field = ptr_;                                                          \
    }                                                                                 \
    (idx)->field[(idx)->prefix##_n++] = (value);                                      \
} while (0)

static TbdStatus ti_add_symbol(TbdIndex *idx, TiSymbol sym) {
    TI_APPEND(idx, syms, sym, sym);
    return TBD_OK;
}

static TbdStatus ti_add_directive(TbdIndex *idx, TiDirective dir) {
    TI_APPEND(idx, dirs, dir, dir);
    return TBD_OK;
}

/* Join the optional runtime spelling prefix and name in a single allocation.
 * Inputs come from the parser, never from the moving string pool. */
static TbdStatus ti_join_len_p(TbdIndex *idx, TpParse *p, const char *prefix, size_t n, uint32_t soff, uint32_t slen, uint32_t *offset) {
    if (!slen) return TBD_INVALID_FORMAT;
    uint64_t need = (uint64_t)idx->pool_n + n + slen + 1;
    if (need > UINT32_MAX) return TBD_OVERFLOW;
    if (need > idx->pool_cap) {
        TbdStatus status;
        bool alias = p && idx->pool == p->text;
        char *next = tp_grow(idx->pool, &idx->pool_cap, (uint32_t)need, 1, &status);
        if (!next) return status;
        idx->pool = next;
        if (alias) p->text = next;
    }
    char *dst = idx->pool + idx->pool_n;
    if (n) memcpy(dst, prefix, n);
    memcpy(dst + n, p->text + soff, slen);
    dst[n + slen] = 0;
    *offset = idx->pool_n;
    idx->pool_n = (uint32_t)need;
    return TBD_OK;
}

static TbdStatus ti_join_len(TbdIndex *idx, const char *prefix, size_t n, TpSpan s, uint32_t *offset) {
    if (!s.len) return TBD_INVALID_FORMAT;
    uint64_t need = (uint64_t)idx->pool_n + n + s.len + 1;
    if (need > UINT32_MAX) return TBD_OVERFLOW;
    if (need > idx->pool_cap) {
        TbdStatus status;
        char *next = tp_grow(idx->pool, &idx->pool_cap, (uint32_t)need, 1, &status);
        if (!next) return status;
        idx->pool = next;
    }
    char *dst = idx->pool + idx->pool_n;
    if (n) memcpy(dst, prefix, n);
    memcpy(dst + n, s.data, s.len);
    dst[n + s.len] = 0;
    *offset = idx->pool_n;
    idx->pool_n = (uint32_t)need;
    return TBD_OK;
}

static TbdStatus ti_join(TbdIndex *idx, const char *prefix, TpSpan s, uint32_t *offset) {
    return ti_join_len(idx, prefix, prefix ? strlen(prefix) : 0, s, offset);
}

static TbdStatus ti_string(TbdIndex *idx, TpSpan s, uint32_t *offset) {
    return ti_join(idx, NULL, s, offset);
}

TbdIndex *tbd_create(const char *target, uint32_t deployment_version) {
    if (!target || !*target || *target == '-') return NULL;
    const char *sep = strchr(target, '-');
    if (!sep || !sep[1]) return NULL;
    char *normalized = NULL;
    if (!strncmp(sep, "-apple-", 7) && sep[7]) {
        size_t arch_len = (size_t)(sep - target);
        size_t os_len = strlen(sep + 7);
        normalized = malloc(arch_len + 1 + os_len + 1);
        if (!normalized) return NULL;
        memcpy(normalized, target, arch_len);
        normalized[arch_len] = '-';
        memcpy(normalized + arch_len + 1, sep + 7, os_len + 1);
        target = normalized;
    }
    size_t n = strlen(target);
    if (n > UINT32_MAX - 2) {
        free(normalized);
        return NULL;
    }
    TbdIndex *idx = calloc(1, sizeof(*idx));
    if (!idx) {
        free(normalized);
        return NULL;
    }
    idx->deployment = deployment_version;
    idx->pool_n = 1;
    TbdStatus st = ti_string(idx, (TpSpan){target, (uint32_t)n}, &idx->target);
    free(normalized);
    if (st != TBD_OK) {
        tbd_free(idx);
        return NULL;
    }
    idx->pool[0] = 0;
    return idx;
}

void tbd_set_skip_index(TbdIndex *idx, bool skip) {
    if (idx) idx->skip_index = skip;
}

void tbd_free(TbdIndex *idx) {
    if (!idx) return;
    free(idx->pool);
    free(idx->docs);
    free(idx->syms);
    free(idx->dirs);
    free(idx->reexports);
    free(idx->buckets);
    free(idx);
}

const char *tbd_status_string(TbdStatus status) {
    switch (status) {
    case TBD_OK: return "success";
    case TBD_INVALID_ARGUMENT: return "invalid argument";
    case TBD_INVALID_FORMAT: return "malformed stub or index";
    case TBD_UNSUPPORTED_VERSION: return "unsupported stub or index version";
    case TBD_NO_TARGET: return "no matching target";
    case TBD_NO_MEMORY: return "allocation failed";
    case TBD_OVERFLOW: return "stub exceeds index size limit";
    case TBD_IO_ERROR: return "cannot read stub file";
    }
    return "unknown stub error";
}

/* TARGETS */

typedef struct TiRead {
    TpParse *p;
    TbdIndex *idx;
    uint32_t root, version, document;
    /* Points into parser storage, unaffected by string pool growth. */
    TpSpan selected;
    uint32_t sel_off, sel_len;
    bool zero_copy;
} TiRead;

static TbdStatus ti_bad(TiRead *r, uint32_t at) {
    r->p->error = r->p->nodes[at].off;
    return TBD_INVALID_FORMAT;
}

static bool ti_same(TpSpan a, TpSpan b) {
    return a.len == b.len && (!a.len || !memcmp(a.data, b.data, a.len));
}

static bool ti_platform3(TpSpan platform, const char *requested, TpSpan arch) {
    if (tp_eq(platform, "macosx")) return !strcmp(requested, "macos");
    if (tp_eq(platform, "zippered"))
        return !strcmp(requested, "macos") || !strcmp(requested, "maccatalyst");
    if (tp_eq(platform, "iosmac")) return !strcmp(requested, "maccatalyst");
    if ((tp_eq(arch, "i386") || tp_eq(arch, "x86_64")) &&
        (tp_eq(platform, "ios") || tp_eq(platform, "watchos") || tp_eq(platform, "tvos")))
        return !strncmp(requested, platform.data, platform.len) &&
               !strcmp(requested + platform.len, "-simulator");
    return tp_eq(platform, requested);
}

/* Prefer the exact target across the entire document. Some arm64 stubs
 * publish a single compatible arm64e slice. Keep platform and environment
 * identical when considering that fallback. */
static TbdStatus ti_select(TiRead *r) {
    TpParse *p = r->p;
    const char *wanted = r->idx->pool + r->idx->target;
    const char *dash = strchr(wanted, '-');
    if (!dash || dash == wanted || !dash[1]) return ti_bad(r, r->root);
    TpSpan want_arch = {wanted, (uint32_t)(dash - wanted)};
    uint32_t list = tp_get(p, r->root, r->version == 3 ? "archs" :
                           r->version == 4 ? "targets" : "target_info");
    if (!list || p->nodes[list].kind != TP_LIST || p->nodes[list].end == list + 1)
        return ti_bad(r, list ? list : r->root);
    TpSpan platform = {0};
    if (r->version == 3) {
        uint32_t key = tp_get(p, r->root, "platform");
        if (!key || !p->nodes[key].len) return ti_bad(r, r->root);
        platform = tp_span(p, key);
    }
    int best = 0;
    TP_EACH(p, list, i) {
        uint32_t key = r->version == 5 ? tp_get(p, i, "target") : i;
        if (!key || p->nodes[key].kind != TP_SCALAR || !p->nodes[key].len) return ti_bad(r, i);
        TpSpan value = tp_span(p, key), arch = value;
        if (r->version == 3) {
            if (!ti_platform3(platform, dash + 1, arch)) continue;
        } else {
            const char *sep = memchr(value.data, '-', value.len);
            if (!sep || sep == value.data) return ti_bad(r, i);
            arch.len = (uint32_t)(sep - value.data);
            if (!tp_eq((TpSpan){sep, value.len - arch.len}, dash)) continue;
        }
        int rank = ti_same(arch, want_arch) ? 3 : 0;
        if (!rank && tp_eq(want_arch, "arm64")) {
            if (tp_eq(arch, "arm64e")) rank = 2;
            else if (tp_eq(arch, "arm64e.x1")) rank = 1;
        }
        if (rank > best) { r->selected = value; r->sel_off = p->nodes[key].off; r->sel_len = p->nodes[key].len; best = rank; }
    }
    return best ? TBD_OK : TBD_NO_TARGET;
}

/* Group selection is exact once a slice has been chosen. In v5 a missing
 * targets list means the group is shared by every slice of this library. */
static TbdStatus ti_group(TiRead *r, uint32_t group, bool *matches) {
    TpParse *p = r->p;
    if (p->nodes[group].kind != TP_MAP) return ti_bad(r, group);
    uint32_t list = tp_get(p, group, r->version == 3 ? "archs" : "targets");
    *matches = !list;
    if (!list) return TBD_OK;
    if (p->nodes[list].kind != TP_LIST) return ti_bad(r, list);
    TP_EACH(p, list, i) {
        if (p->nodes[i].kind != TP_SCALAR || !p->nodes[i].len) return ti_bad(r, i);
        TpSpan sel = r->zero_copy ? (TpSpan){p->text + r->sel_off, r->sel_len} : r->selected;
        if (ti_same(tp_span(p, i), sel)) *matches = true;
    }
    return TBD_OK;
}

/* v5 puts target-specific scalar values in arrays of mappings. Earlier
 * versions use simple fields except for the v4 parent umbrella. */
static TbdStatus ti_field(TiRead *r, const char *key, const char *field, uint32_t *out) {
    TpParse *p = r->p;
    uint32_t value = tp_get(p, r->root, key);
    *out = 0;
    if (!value) return TBD_OK;
    if (!field) {
        if (!p->nodes[value].len) return ti_bad(r, value);
        *out = value;
        return TBD_OK;
    }
    if (p->nodes[value].kind != TP_LIST) return ti_bad(r, value);
    TP_EACH(p, value, i) {
        bool matches;
        TI_TRY(ti_group(r, i, &matches));
        if (!matches) continue;
        uint32_t member = tp_get(p, i, field);
        if (!member || !p->nodes[member].len || *out ||
            (p->nodes[member].kind != TP_SCALAR && strcmp(field, "abi"))) return ti_bad(r, i);
        *out = member;
    }
    return TBD_OK;
}

static TbdStatus ti_flags(TiRead *r, uint32_t list, uint32_t *flags) {
    TpParse *p = r->p;
    if (!list || p->nodes[list].kind != TP_LIST) return ti_bad(r, list);
    TP_EACH(p, list, i) {
        TpSpan value = tp_span(p, i);
        if (p->nodes[i].kind != TP_SCALAR || !value.len) return ti_bad(r, i);
        if (tp_eq(value, "flat_namespace")) *flags |= TBD_FLAT_NAMESPACE;
        else if (tp_eq(value, "not_app_extension_safe")) *flags |= TBD_NOT_APP_EXTENSION_SAFE;
        else if (tp_eq(value, "installapi")) *flags |= TBD_INSTALLAPI;
        else if (tp_eq(value, "not_for_dyld_shared_cache") || tp_eq(value, "not_for_shared_cache"))
            *flags |= TBD_NOT_FOR_SHARED_CACHE;
        else if (tp_eq(value, "sim_support") || tp_eq(value, "simulator_support"))
            *flags |= TBD_SIMULATOR_SUPPORT;
    }
    return TBD_OK;
}

static TbdStatus ti_string_r(TiRead *r, uint32_t node, uint32_t *offset);

static TbdStatus ti_metadata(TiRead *r, TiDocument *d) {
    TpParse *p = r->p;
    TbdIndex *idx = r->idx;
    bool json = r->version == 5;
    uint32_t value = 0;
    d->version = r->version;
    d->current = d->compatibility = TBD_VERSION(1, 0, 0);
    d->first_symbol = idx->sym_n;
    d->first_reexport = idx->reexport_n;
    if (r->version == 3) {
        d->target = idx->target;
        const char *wanted = idx->pool + idx->target;
        const char *suffix = strchr(wanted, '-');
        if (!ti_same(r->selected, (TpSpan){wanted, (uint32_t)(suffix - wanted)})) {
            size_t n = strlen(suffix);
            if (n > UINT32_MAX - r->selected.len) return TBD_OVERFLOW;
            char *name = malloc(n + r->selected.len);
            if (!name) return TBD_NO_MEMORY;
            memcpy(name, r->selected.data, r->selected.len);
            memcpy(name + r->selected.len, suffix, n);
            TbdStatus status = ti_string(idx, (TpSpan){name, (uint32_t)n + r->selected.len},
                                         &d->target);
            free(name);
            if (status != TBD_OK) return status;
        }
    } else {
        TpSpan sel = r->zero_copy ? (TpSpan){p->text + r->sel_off, r->sel_len} : r->selected;
        TI_TRY(ti_join_len_p(idx, p, NULL, 0, (uint32_t)(sel.data - p->text), sel.len, &d->target));
    }
    TI_TRY(ti_field(r, json ? "install_names" : "install-name", json ? "name" : NULL, &value));
    if (!value) return ti_bad(r, r->root);
    TI_TRY(ti_string_r(r, value, &d->install));
    TI_TRY(ti_field(r, json ? "current_versions" : "current-version", json ? "version" : NULL,
                    &value));
    if (value && !tp_version(tp_span(p, value), &d->current)) return ti_bad(r, value);
    TI_TRY(ti_field(r, json ? "compatibility_versions" : "compatibility-version",
                    json ? "version" : NULL, &value));
    if (value && !tp_version(tp_span(p, value), &d->compatibility)) return ti_bad(r, value);
    TI_TRY(ti_field(r, json ? "swift_abi" : "swift-abi-version", json ? "abi" : NULL, &value));
    if (value && !tp_number(tp_span(p, value), UINT32_MAX, &d->swift_abi)) return ti_bad(r, value);
    TI_TRY(ti_field(r, json ? "parent_umbrellas" : "parent-umbrella",
                    r->version == 3 ? NULL : "umbrella", &value));
    if (value) TI_TRY(ti_string_r(r, value, &d->umbrella));
    uint32_t flags = tp_get(p, r->root, "flags");
    if (!flags) return TBD_OK;
    if (!json) return ti_flags(r, flags, &d->flags);
    if (p->nodes[flags].kind != TP_LIST) return ti_bad(r, flags);
    TP_EACH(p, flags, i) {
        bool matches;
        TI_TRY(ti_group(r, i, &matches));
        if (matches) TI_TRY(ti_flags(r, tp_get(p, i, "attributes"), &d->flags));
    }
    return TBD_OK;
}

static TbdStatus ti_libraries(TiRead *r, uint32_t list) {
    TpParse *p = r->p;
    if (!list || p->nodes[list].kind != TP_LIST) return ti_bad(r, list);
    TbdIndex *idx = r->idx;
    TP_EACH(p, list, i) {
        if (p->nodes[i].kind != TP_SCALAR || !p->nodes[i].len) return ti_bad(r, i);
        uint32_t name;
        TI_TRY(ti_string_r(r, i, &name));
        TI_APPEND(idx, reexports, reexport, name);
    }
    return TBD_OK;
}

static TbdStatus ti_string_r(TiRead *r, uint32_t node, uint32_t *offset) {
    const TpNode *nd = &r->p->nodes[node];
    if (r->zero_copy) {
        if (nd->off > 0 && nd->off < r->p->size) {
            r->p->text[nd->off + nd->len] = 0;
            *offset = nd->off;
            return TBD_OK;
        }
    }
    return ti_join_len_p(r->idx, r->p, NULL, 0, nd->off, nd->len, offset);
}

static TbdStatus ti_emit(TiRead *r, uint32_t node, const char *prefix, size_t prefix_len, uint32_t flags) {
    TiSymbol sym = {.document = r->document, .flags = flags};
    const TpNode *nd = &r->p->nodes[node];
    if (r->zero_copy && !prefix_len && nd->off > 0 && nd->off < r->p->size) {
        r->p->text[nd->off + nd->len] = 0;
        sym.name = nd->off;
        return ti_add_symbol(r->idx, sym);
    }
    TI_TRY(ti_join_len_p(r->idx, r->p, prefix, prefix_len, nd->off, nd->len, &sym.name));
    return ti_add_symbol(r->idx, sym);
}

static bool ti_class_declared(const TiRead *r, uint32_t map, TpSpan name) {
    TpParse *p = r->p;
    uint32_t classes = tp_get(p, map, r->version == 5 ? "objc_class" : "objc-classes");
    if (!classes) return false;
    TP_EACH(p, classes, i)
        if (ti_same(tp_span(p, i), name)) return true;
    return false;
}

/* Normalize v3/v4 lists and v5 data/text subgroups to linker spellings. */
static TbdStatus ti_symbols(TiRead *r, uint32_t map, uint32_t scope) {
    TpParse *p = r->p;
    if (p->nodes[map].kind != TP_MAP) return ti_bad(r, map);
    for (uint32_t key = map + 1; key < p->nodes[map].end; key = p->nodes[key + 1].end) {
        TpSpan kind = tp_span(p, key);
        uint32_t list = key + 1, flags = scope;
        const char *prefix = NULL;
        size_t prefix_len = 0;
        if (tp_eq(kind, "symbols") || tp_eq(kind, "global")) {
            /* fast path: most symbol lists */
        } else if (tp_eq(kind, "re-exports")) {
            TI_TRY(ti_libraries(r, list));
            continue;
        } else if (tp_eq(kind, "weak-symbols") || tp_eq(kind, "weak")) {
            flags |= (scope & TBD_UNDEFINED) ? TBD_WEAK_REF : TBD_WEAK_DEF;
        } else if (tp_eq(kind, "weak-def-symbols") || tp_eq(kind, "weak_def")) {
            flags |= TBD_WEAK_DEF;
        } else if (tp_eq(kind, "weak-ref-symbols") || tp_eq(kind, "weak_ref")) {
            flags |= TBD_WEAK_REF | TBD_UNDEFINED;
        } else if (tp_eq(kind, "thread-local-symbols") || tp_eq(kind, "thread_local")) {
            flags |= TBD_THREAD_LOCAL;
        } else if (tp_eq(kind, "objc-classes") || tp_eq(kind, "objc_class")) {
            flags |= TBD_OBJC_CLASS;
            prefix = "_OBJC_CLASS_$_";
            prefix_len = 14;
        } else if (tp_eq(kind, "objc-ivars") || tp_eq(kind, "objc_ivar")) {
            flags |= TBD_OBJC_IVAR;
            prefix = "_OBJC_IVAR_$_";
            prefix_len = 13;
        } else if (tp_eq(kind, "objc-eh-types") || tp_eq(kind, "objc_eh_type")) {
            flags |= TBD_OBJC_EH_TYPE;
            prefix = "_OBJC_EHTYPE_$_";
            prefix_len = 15;
        } else {
            continue;
        }
        if (p->nodes[list].kind != TP_LIST) return ti_bad(r, list);
        TP_EACH(p, list, i) {
            TpSpan name = tp_span(p, i);
            if (p->nodes[i].kind != TP_SCALAR || !name.len) return ti_bad(r, i);
            if (!prefix && name.len >= 4 && !memcmp(name.data, "$ld$", 4)) {
                TI_TRY(ti_directive(r->idx, r->p, r->document, name));
                continue;
            }
            TI_TRY(ti_emit(r, i, prefix, prefix_len, flags));
            if (flags & TBD_OBJC_CLASS) {
                TI_TRY(ti_emit(r, i, "_OBJC_METACLASS_$_", 18, scope | TBD_OBJC_METACLASS));
            } else if ((flags & TBD_OBJC_EH_TYPE) && !ti_class_declared(r, map, tp_span(p, i))) {
                /* An exception type also exports its class and metaclass. */
                TI_TRY(ti_emit(r, i, "_OBJC_CLASS_$_", 14, scope | TBD_OBJC_CLASS));
                TI_TRY(ti_emit(r, i, "_OBJC_METACLASS_$_", 18, scope | TBD_OBJC_METACLASS));
            }
        }
    }
    return TBD_OK;
}

static TbdStatus ti_groups(TiRead *r, const char *key, uint32_t scope, bool libraries) {
    TpParse *p = r->p;
    uint32_t list = tp_get(p, r->root, key);
    if (!list) return TBD_OK;
    if (p->nodes[list].kind != TP_LIST) return ti_bad(r, list);
    TP_EACH(p, list, i) {
        bool matches;
        TI_TRY(ti_group(r, i, &matches));
        if (!matches) continue;
        if (libraries) {
            uint32_t names = tp_get(p, i, r->version == 5 ? "names" : "libraries");
            TI_TRY(ti_libraries(r, names));
        } else if (r->version == 5) {
            uint32_t data = tp_get(p, i, "data"), text = tp_get(p, i, "text");
            if (data) TI_TRY(ti_symbols(r, data, scope | TBD_DATA));
            if (text) TI_TRY(ti_symbols(r, text, scope | TBD_TEXT));
        } else {
            TI_TRY(ti_symbols(r, i, scope));
        }
    }
    return TBD_OK;
}

static TbdStatus ti_document(TbdIndex *idx, TpParse *p, uint32_t root, uint32_t version, bool zero_copy) {
    TiRead r = {.p = p, .idx = idx, .root = root, .version = version, .document = idx->doc_n, .zero_copy = zero_copy};
    TbdStatus status = ti_select(&r);
    if (status == TBD_NO_TARGET) return TBD_OK;
    if (status != TBD_OK) return status;
    TiDocument d = {0};
    TI_TRY(ti_metadata(&r, &d));
    TI_APPEND(idx, docs, doc, d);
    uint32_t first_dir = idx->dir_n;
    bool json = version == 5;
    TI_TRY(ti_groups(&r, json ? "reexported_libraries" : "reexported-libraries", 0, true));
    TI_TRY(ti_groups(&r, json ? "exported_symbols" : "exports", 0, false));
    TI_TRY(ti_groups(&r, json ? "reexported_symbols" : "reexports", TBD_REEXPORTED, false));
    TI_TRY(ti_groups(&r, json ? "undefined_symbols" : "undefineds", TBD_UNDEFINED, false));
    TI_TRY(ti_apply_directives(idx, r.document, first_dir));
    idx->docs[r.document].symbol_count = idx->sym_n - d.first_symbol;
    idx->docs[r.document].reexport_count = idx->reexport_n - d.first_reexport;
    return TBD_OK;
}

static TbdStatus ti_documents(TbdIndex *idx, TpParse *p, bool zero_copy) {
    uint32_t previous = idx->doc_n;
    for (uint32_t root = 0; root < p->count; root = p->nodes[root].end) {
        uint32_t version = p->nodes[root].version;
        bool json = version == 5;
        uint32_t field = tp_get(p, root, json ? "tapi_tbd_version" : "tbd-version");
        p->error = p->nodes[field ? field : root].off;
        if (field) {
            uint32_t number;
            if (!tp_number(tp_span(p, field), UINT32_MAX, &number)) return TBD_INVALID_FORMAT;
            if ((version && number != version) || (!json && number != 3 && number != 4))
                return TBD_UNSUPPORTED_VERSION;
            version = number;
        } else if (json) return TBD_INVALID_FORMAT;
        else if (!version && tp_get(p, root, "archs")) version = 3;
        if (!version) return TBD_INVALID_FORMAT;
        if (json) {
            uint32_t library = tp_get(p, root, "main_library");
            if (!library) return TBD_INVALID_FORMAT;
            TI_TRY(ti_document(idx, p, library, 5, zero_copy));
            uint32_t list = tp_get(p, root, "libraries");
            if (list) {
                if (p->nodes[list].kind != TP_LIST) return TBD_INVALID_FORMAT;
                TP_EACH(p, list, i) TI_TRY(ti_document(idx, p, i, 5, zero_copy));
            }
        } else {
            TI_TRY(ti_document(idx, p, root, version, zero_copy));
        }
    }
    return previous == idx->doc_n ? TBD_NO_TARGET : TBD_OK;
}

/* INPUT */

/* Fast single-pass streaming parser for YAML v4 SDK stubs.
 * Avoids allocating TpNode DOM trees for large symbol lists and NUL-terminates
 * unprefixed symbols directly inside the adopted text buffer.
 * Returns: 1 = parsed, 0 = fall back to full parser, -1 = no matching target. */
static inline const char *ys_skip_ws(const char *p, const char *end) {
    while (p < end && (*p == ' ' || *p == '\t')) p++;
    return p;
}

static inline const char *ys_skip_flow(const char *p, const char *end) {
    /* Fast skip for long 23-space YAML indentation runs. */
    while ((size_t)(end - p) >= 8) {
        uint64_t w;
        memcpy(&w, p, 8);
        if (w == UINT64_C(0x2020202020202020)) { p += 8; continue; }
        break;
    }
    while (p < end) {
        unsigned char c = (unsigned char)*p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') p++;
        else break;
    }
    return p;
}

static inline bool ys_plain_stop(unsigned char c) {
    return c == ',' || c == ']' || c == '}' || c == '\n' || c == '\r' ||
           c == ' ' || c == '\t' || c == '#' || c == '[' || c == '{' ||
           c == '"' || c == '\'' || c == 0;
}

static bool ys_read_scalar(char **pp, const char *end, uint32_t *out_off, uint32_t *out_len, char *base, bool flow) {
    char *p = *pp;
    if (p >= end) return false;
    char c = *p;
    if (c == '\'' || c == '"') {
        char q = c;
        char *start = ++p;
        const uint64_t ones = UINT64_C(0x0101010101010101), high = ones << 7;
        while ((size_t)(end - p) >= 8) {
            uint64_t w;
            memcpy(&w, p, 8);
            uint64_t stop = ((w ^ (ones * (uint8_t)q)) - ones) | w | (w - ones * 32);
            if (q == '"') stop |= (w ^ (ones * '\\')) - ones;
            if (stop & high) break;
            p += 8;
        }
        while (p < end && *p != q) {
            if ((uint8_t)*p < 0x20 || (uint8_t)*p >= 0x7f) return false;
            if (q == '"' && *p == '\\') return false;
            p++;
        }
        if (p >= end || *p != q) return false;
        if (q == '\'' && p + 1 < end && p[1] == '\'') return false;
        *out_off = (uint32_t)(start - base);
        *out_len = (uint32_t)(p - start);
        *pp = p + 1;
        return *out_len > 0;
    }
    char *start = p;
    if (flow) {
        while (p < end && !ys_plain_stop((unsigned char)*p)) p++;
        if (p == start || *p == '#' || *p == '[' || *p == '{' || *p == '"' || *p == '\'') return false;
    } else {
        while (p < end && *p != '\n' && *p != '\r' && *p != '#') p++;
        if (p < end && *p == '#') return false;
        while (p > start && (p[-1] == ' ' || p[-1] == '\t')) p--;
    }
    *out_off = (uint32_t)(start - base);
    *out_len = (uint32_t)(p - start);
    *pp = p;
    return *out_len > 0;
}

static bool ys_target_match_rank(TpSpan val, TpSpan want_arch, const char *want_suffix, int *out_rank) {
    const char *sep = memchr(val.data, '-', val.len);
    if (!sep || sep == val.data) return false;
    TpSpan arch = {val.data, (uint32_t)(sep - val.data)};
    if (!tp_eq((TpSpan){sep, val.len - arch.len}, want_suffix)) { *out_rank = 0; return true; }
    int rank = (arch.len == want_arch.len && !memcmp(arch.data, want_arch.data, arch.len)) ? 3 : 0;
    if (!rank && tp_eq(want_arch, "arm64")) {
        if (tp_eq(arch, "arm64e")) rank = 2;
        else if (tp_eq(arch, "arm64e.x1")) rank = 1;
    }
    *out_rank = rank;
    return true;
}

static bool ys_skip_line_end(char **pp, const char *end) {
    char *p = (char *)ys_skip_ws(*pp, end);
    if (p < end && *p == '#') {
        while (p < end && *p != '\n' && *p != '\r') p++;
    }
    if (p < end && *p != '\n' && *p != '\r') return false;
    while (p < end && (*p == '\n' || *p == '\r')) p++;
    *pp = p;
    return true;
}

static bool ys_emit_flow_list(TbdIndex *idx, char **text_ptr, size_t *pos_ptr, size_t size,
                              uint32_t doc_idx, uint32_t flags, const char *prefix, size_t prefix_len,
                              bool is_reexport, bool emit) {
    char *base = *text_ptr;
    const char *end = base + size;
    char *p = (char *)ys_skip_flow(base + *pos_ptr, end);
    if (p >= end || *p != '[') return false;
    p++;
    p = (char *)ys_skip_flow(p, end);
    if (p < end && *p == ']') { *pos_ptr = (size_t)(p + 1 - base); return true; }
    for (;;) {
        uint32_t off = 0, len = 0;
        if (!ys_read_scalar(&p, end, &off, &len, base, true)) return false;
        /* Check and step past ',' or ']' BEFORE NUL-terminating plain scalars in place. */
        p = (char *)ys_skip_flow(p, end);
        bool at_end = (p < end && *p == ']');
        if (!at_end && (p >= end || *p != ',')) return false;
        p = at_end ? p + 1 : (char *)ys_skip_flow(p + 1, end);
        if (emit) {
            size_t rel_p = (size_t)(p - base);
            if (is_reexport) {
                base[off + len] = 0;
                if (idx->reexport_n == idx->reexport_cap) {
                    TbdStatus st;
                    uint32_t *nr = tp_grow(idx->reexports, &idx->reexport_cap, idx->reexport_n + 1, sizeof(uint32_t), &st);
                    if (!nr) return false;
                    idx->reexports = nr;
                }
                idx->reexports[idx->reexport_n++] = off;
            } else if (!prefix_len && len >= 4 && !memcmp(base + off, "$ld$", 4)) {
                TiDirective d = {0};
                TpSpan raw = {base + off, len}, install = {0}, name = {0};
                if (!td_decode(raw, &d, &install, &name)) d = (TiDirective){.kind = TBD_LD_OTHER};
                d.document = doc_idx;
                uint32_t name_off = name.len ? (uint32_t)(name.data - base) : 0;
                uint32_t inst_off = install.len ? (uint32_t)(install.data - base) : 0;
                /* Use a tiny TpParse shim so realloc keeps base synced. */
                TpParse shim = {.text = base, .size = (uint32_t)size};
                if (ti_join_len_p(idx, &shim, NULL, 0, off, len, &d.raw) != TBD_OK) return false;
                if (name.len && ti_join_len_p(idx, &shim, NULL, 0, name_off, name.len, &d.name) != TBD_OK) { *text_ptr = shim.text; return false; }
                if (d.kind != TBD_LD_OTHER && install.len &&
                    ti_join_len_p(idx, &shim, NULL, 0, inst_off, install.len, &d.install) != TBD_OK) { *text_ptr = shim.text; return false; }
                base = shim.text;
                *text_ptr = base;
                end = base + size;
                p = base + rel_p;
                if (ti_add_directive(idx, d) != TBD_OK) return false;
            } else if (!prefix_len) {
                base[off + len] = 0;
                if (idx->sym_n == idx->sym_cap) {
                    TbdStatus st;
                    TiSymbol *ns = tp_grow(idx->syms, &idx->sym_cap, idx->sym_n + 1, sizeof(TiSymbol), &st);
                    if (!ns) return false;
                    idx->syms = ns;
                }
                idx->syms[idx->sym_n++] = (TiSymbol){.name = off, .document = doc_idx, .flags = flags};
            } else {
                TpParse shim = {.text = base, .size = (uint32_t)size};
                uint32_t soff = 0;
                if (ti_join_len_p(idx, &shim, prefix, prefix_len, off, len, &soff) != TBD_OK) { *text_ptr = shim.text; return false; }
                base = shim.text;
                *text_ptr = base;
                end = base + size;
                p = base + rel_p;
                if (idx->sym_n == idx->sym_cap) {
                    TbdStatus st;
                    TiSymbol *ns = tp_grow(idx->syms, &idx->sym_cap, idx->sym_n + 1, sizeof(TiSymbol), &st);
                    if (!ns) return false;
                    idx->syms = ns;
                }
                idx->syms[idx->sym_n++] = (TiSymbol){.name = soff, .document = doc_idx, .flags = flags};
                if (flags & TBD_OBJC_CLASS) {
                    uint32_t moff = 0;
                    if (ti_join_len_p(idx, &shim, "_OBJC_METACLASS_$_", 18, off, len, &moff) != TBD_OK) { *text_ptr = shim.text; return false; }
                    base = shim.text;
                    *text_ptr = base;
                    end = base + size;
                    p = base + rel_p;
                    if (idx->sym_n == idx->sym_cap) {
                        TbdStatus st;
                        TiSymbol *ns = tp_grow(idx->syms, &idx->sym_cap, idx->sym_n + 1, sizeof(TiSymbol), &st);
                        if (!ns) return false;
                        idx->syms = ns;
                    }
                    idx->syms[idx->sym_n++] = (TiSymbol){.name = moff, .document = doc_idx, .flags = (flags & (TBD_UNDEFINED | TBD_REEXPORTED)) | TBD_OBJC_METACLASS};
                }
            }
        }
        if (at_end) { *pos_ptr = (size_t)(p - base); return true; }
    }
}

static bool ys_read_targets_list(char **text_ptr, size_t *pos_ptr, size_t size,
                                 TpSpan want_arch, const char *want_suffix,
                                 const char *sel_match, size_t sel_len,
                                 bool doc_mode, char *out_sel, size_t *out_sel_len,
                                 int *out_best_rank, bool *out_matched) {
    char *base = *text_ptr;
    const char *end = base + size;
    char *p = (char *)ys_skip_flow(base + *pos_ptr, end);
    if (p >= end || *p != '[') return false;
    p++;
    p = (char *)ys_skip_flow(p, end);
    if (p >= end || *p == ']') return false;
    bool matched = false;
    int best = 0;
    for (;;) {
        uint32_t off = 0, len = 0;
        if (!ys_read_scalar(&p, end, &off, &len, base, true)) return false;
        TpSpan sp = {base + off, len};
        if (doc_mode) {
            int rank = 0;
            if (!ys_target_match_rank(sp, want_arch, want_suffix, &rank)) return false;
            if (rank > best) {
                if (len >= 64) return false;
                memcpy(out_sel, sp.data, len);
                out_sel[len] = 0;
                *out_sel_len = len;
                best = rank;
            }
        } else if (len == sel_len && !memcmp(sp.data, sel_match, len)) {
            matched = true;
        }
        p = (char *)ys_skip_flow(p, end);
        if (p < end && *p == ']') {
            *pos_ptr = (size_t)(p + 1 - base);
            if (doc_mode) *out_best_rank = best;
            else *out_matched = matched;
            return true;
        }
        if (p >= end || *p != ',') return false;
        p = (char *)ys_skip_flow(p + 1, end);
    }
}

/* Returns: 1 = success, 0 = fall back to full TpNode parser. */
static int tbd_stream_yaml4(TbdIndex *idx, char **text_ptr, const void *orig_data, size_t size) {
    char *base = *text_ptr;
    if (size < 32 || memcmp(base, "--- !tapi-tbd", 13) != 0) return 0;

    const char *wanted = idx->pool + idx->target;
    const char *dash = strchr(wanted, '-');
    if (!dash || dash == wanted || !dash[1]) return 0;
    TpSpan want_arch = {wanted, (uint32_t)(dash - wanted)};

    /* Adopt text buffer into idx->pool up front (restored on fallback!). */
    char *saved_pool = idx->pool;
    uint32_t saved_pool_cap = idx->pool_cap, saved_target = idx->target, saved_pool_n = idx->pool_n;
    size_t tail_cap = size + 4 + idx->pool_n + size / 8u + 4096u;
    if (tail_cap >= UINT32_MAX) return 0;
    char *adopted = realloc(base, tail_cap);
    if (!adopted) return 0;
    base = adopted;
    *text_ptr = base;
    uint32_t tbase = (uint32_t)(size + 4);
    memcpy(base + tbase, saved_pool, saved_pool_n);
    idx->pool = base;
    idx->pool_cap = (uint32_t)tail_cap;
    idx->target = tbase + saved_target;
    idx->pool_n = tbase + saved_pool_n;

    /* Pre-size syms array from byte length to avoid realloc churn. */
    uint64_t est_syms = size / 48u + 64u;
    if (est_syms > idx->sym_cap && est_syms < UINT32_MAX / 2) {
        TiSymbol *ns = realloc(idx->syms, (size_t)est_syms * sizeof(TiSymbol));
        if (ns) { idx->syms = ns; idx->sym_cap = (uint32_t)est_syms; }
    }

    size_t pos = 0;
    uint32_t doc_idx = 0;
    uint32_t first_dir = 0;
    bool doc_added = false;
    bool got_ver = false, got_targets = false, got_install = false;
    TiDocument doc = {.version = 4, .current = TBD_VERSION(1, 0, 0), .compatibility = TBD_VERSION(1, 0, 0)};
    char sel[64] = {0};
    size_t sel_len = 0;
    int best_rank = 0;
    enum { SEC_NONE, SEC_REEXP, SEC_EXP, SEC_REEXPSYM, SEC_UNDEF, SEC_SKIP } sec = SEC_NONE;
    bool grp_active = false, grp_has_targets = false;
    uint32_t grp_scope = 0;
    char cur_key[64];

    for (;;) {
        const char *end = base + size;
        char *line = base + pos;
        while (line < end && (*line == '\n' || *line == '\r')) line++;
        if (line >= end) break;
        char *ws = (char *)ys_skip_ws(line, end);
        if (ws >= end) break;
        if (*ws == '\n' || *ws == '\r' || *ws == '#') {
            while (ws < end && *ws != '\n' && *ws != '\r') ws++;
            pos = (size_t)(ws - base);
            continue;
        }
        uint32_t indent = (uint32_t)(ws - line);
        if (indent == 0 && (size_t)(end - ws) >= 3 &&
            (!memcmp(ws, "...", 3) && (ws + 3 == end || ws[3] == '\n' || ws[3] == '\r' || ws[3] == ' ' || ws[3] == '\t'))) {
            pos = (size_t)(ws + 3 - base);
            char *ep = base + pos;
            if (!ys_skip_line_end(&ep, end)) goto fallback;
            pos = (size_t)(ep - base);
            continue;
        }
        if (indent == 0 && (size_t)(end - ws) >= 3 && !memcmp(ws, "---", 3)) {
            /* Finalize previous document if one is open. */
            if (got_ver || got_targets || got_install) {
                if (!got_ver || !got_targets || !got_install) goto fallback;
                if (!doc_added) {
                    if (ti_join_len(idx, NULL, 0, (TpSpan){sel, (uint32_t)sel_len}, &doc.target) != TBD_OK) goto fallback;
                    base = idx->pool; *text_ptr = base; end = base + size;
                    doc.first_symbol = idx->sym_n;
                    doc.first_reexport = idx->reexport_n;
                    if (idx->doc_n == idx->doc_cap) {
                        TbdStatus st;
                        TiDocument *nd = tp_grow(idx->docs, &idx->doc_cap, idx->doc_n + 1, sizeof(TiDocument), &st);
                        if (!nd) goto fallback;
                        idx->docs = nd;
                    }
                    idx->docs[idx->doc_n++] = doc;
                }
                if (ti_apply_directives(idx, doc_idx, first_dir) != TBD_OK) goto fallback;
                idx->docs[doc_idx].symbol_count = idx->sym_n - idx->docs[doc_idx].first_symbol;
                idx->docs[doc_idx].reexport_count = idx->reexport_n - idx->docs[doc_idx].first_reexport;
                doc_idx = idx->doc_n;
            }
            /* Re-read ws after potential realloc */
            pos = (size_t)(ws - line) + (size_t)(line - base);
            ws = base + pos;
            if ((size_t)(end - ws) < 13 || memcmp(ws, "--- !tapi-tbd", 13) != 0) goto fallback;
            pos += 13;
            if (pos + 3 <= size && !memcmp(base + pos, "-v4", 3)) pos += 3;
            if (pos >= size || (base[pos] != ' ' && base[pos] != '\t' && base[pos] != '\n' && base[pos] != '\r')) goto fallback;
            char *lp = base + pos;
            if (!ys_skip_line_end(&lp, end)) goto fallback;
            pos = (size_t)(lp - base);
            first_dir = idx->dir_n;
            doc_added = false;
            got_ver = got_targets = got_install = false;
            doc = (TiDocument){.version = 4, .current = TBD_VERSION(1, 0, 0), .compatibility = TBD_VERSION(1, 0, 0)};
            sel_len = 0; best_rank = 0;
            sec = SEC_NONE; grp_active = grp_has_targets = false; grp_scope = 0;
            continue;
        }

        bool is_dash = (ws[0] == '-' && ws + 1 < end && (ws[1] == ' ' || ws[1] == '\t'));
        if (indent == 0 && !is_dash) {
            sec = SEC_NONE;
            grp_active = false;
            char *kp = ws;
            while (kp < end && *kp != ':' && *kp != '\n' && *kp != '\r') kp++;
            if (kp >= end || *kp != ':') goto fallback;
            size_t klen = (size_t)(kp - ws);
            while (klen && (ws[klen - 1] == ' ' || ws[klen - 1] == '\t')) klen--;
            if (klen == 0 || klen >= sizeof(cur_key)) goto fallback;
            memcpy(cur_key, ws, klen);
            cur_key[klen] = 0;
            char *vp = (char *)ys_skip_ws(kp + 1, end);

            if (!strcmp(cur_key, "tbd-version")) {
                uint32_t off = 0, len = 0;
                if (!ys_read_scalar(&vp, end, &off, &len, base, false)) goto fallback;
                uint32_t v = 0;
                if (!tp_number((TpSpan){base + off, len}, UINT32_MAX, &v) || v != 4) goto fallback;
                got_ver = true;
                if (!ys_skip_line_end(&vp, end)) goto fallback;
                pos = (size_t)(vp - base);
            } else if (!strcmp(cur_key, "targets")) {
                size_t vpos = (size_t)(vp - base);
                if (!ys_read_targets_list(&base, &vpos, size, want_arch, dash, NULL, 0, true, sel, &sel_len, &best_rank, NULL)) goto fallback;
                *text_ptr = base; end = base + size;
                if (best_rank == 0) goto fallback; /* let full parser return TBD_NO_TARGET cleanly */
                got_targets = true;
                vp = base + vpos;
                if (!ys_skip_line_end(&vp, end)) goto fallback;
                pos = (size_t)(vp - base);
            } else if (!strcmp(cur_key, "install-name")) {
                uint32_t off = 0, len = 0;
                if (!ys_read_scalar(&vp, end, &off, &len, base, false)) goto fallback;
                base[off + len] = 0;
                doc.install = off;
                got_install = true;
                if (!ys_skip_line_end(&vp, end)) goto fallback;
                pos = (size_t)(vp - base);
            } else if (!strcmp(cur_key, "current-version")) {
                uint32_t off = 0, len = 0;
                if (!ys_read_scalar(&vp, end, &off, &len, base, false)) goto fallback;
                if (!tp_version((TpSpan){base + off, len}, &doc.current)) goto fallback;
                if (!ys_skip_line_end(&vp, end)) goto fallback;
                pos = (size_t)(vp - base);
            } else if (!strcmp(cur_key, "compatibility-version")) {
                uint32_t off = 0, len = 0;
                if (!ys_read_scalar(&vp, end, &off, &len, base, false)) goto fallback;
                if (!tp_version((TpSpan){base + off, len}, &doc.compatibility)) goto fallback;
                if (!ys_skip_line_end(&vp, end)) goto fallback;
                pos = (size_t)(vp - base);
            } else if (!strcmp(cur_key, "swift-abi-version")) {
                uint32_t off = 0, len = 0;
                if (!ys_read_scalar(&vp, end, &off, &len, base, false)) goto fallback;
                if (!tp_number((TpSpan){base + off, len}, UINT32_MAX, &doc.swift_abi)) goto fallback;
                if (!ys_skip_line_end(&vp, end)) goto fallback;
                pos = (size_t)(vp - base);
            } else if (!strcmp(cur_key, "parent-umbrella")) {
                goto fallback;
            } else if (!strcmp(cur_key, "flags")) {
                if (vp >= end || *vp != '[') goto fallback;
                vp++;
                vp = (char *)ys_skip_flow(vp, end);
                while (vp < end && *vp != ']') {
                    uint32_t off = 0, len = 0;
                    if (!ys_read_scalar(&vp, end, &off, &len, base, true)) goto fallback;
                    TpSpan fl = {base + off, len};
                    if (tp_eq(fl, "flat_namespace")) doc.flags |= TBD_FLAT_NAMESPACE;
                    else if (tp_eq(fl, "not_app_extension_safe")) doc.flags |= TBD_NOT_APP_EXTENSION_SAFE;
                    else if (tp_eq(fl, "installapi")) doc.flags |= TBD_INSTALLAPI;
                    else if (tp_eq(fl, "not_for_dyld_shared_cache") || tp_eq(fl, "not_for_shared_cache")) doc.flags |= TBD_NOT_FOR_SHARED_CACHE;
                    else if (tp_eq(fl, "sim_support") || tp_eq(fl, "simulator_support")) doc.flags |= TBD_SIMULATOR_SUPPORT;
                    vp = (char *)ys_skip_flow(vp, end);
                    if (vp < end && *vp == ',') vp = (char *)ys_skip_flow(vp + 1, end);
                    else if (vp < end && *vp != ']') goto fallback;
                }
                if (vp >= end || *vp != ']') goto fallback;
                vp++;
                if (!ys_skip_line_end(&vp, end)) goto fallback;
                pos = (size_t)(vp - base);
            } else if (!strcmp(cur_key, "reexported-libraries")) {
                sec = SEC_REEXP;
                if (!ys_skip_line_end(&vp, end)) goto fallback;
                pos = (size_t)(vp - base);
            } else if (!strcmp(cur_key, "exports")) {
                sec = SEC_EXP; grp_scope = 0;
                if (!ys_skip_line_end(&vp, end)) goto fallback;
                pos = (size_t)(vp - base);
            } else if (!strcmp(cur_key, "reexports")) {
                sec = SEC_REEXPSYM; grp_scope = TBD_REEXPORTED;
                if (!ys_skip_line_end(&vp, end)) goto fallback;
                pos = (size_t)(vp - base);
            } else if (!strcmp(cur_key, "undefineds")) {
                sec = SEC_UNDEF; grp_scope = TBD_UNDEFINED;
                if (!ys_skip_line_end(&vp, end)) goto fallback;
                pos = (size_t)(vp - base);
            } else if (!strcmp(cur_key, "allowable-clients") || !strcmp(cur_key, "uuids")) {
                sec = SEC_SKIP;
                if (!ys_skip_line_end(&vp, end)) goto fallback;
                pos = (size_t)(vp - base);
            } else {
                goto fallback;
            }
            continue;
        }

        if (sec == SEC_SKIP) {
            char *nl = memchr(ws, '\n', (size_t)(end - ws));
            pos = nl ? (size_t)(nl + 1 - base) : size;
            continue;
        }
        if (sec == SEC_NONE) goto fallback;
        if (!got_ver || !got_targets || !got_install) goto fallback;
        if (!doc_added) {
            size_t ws_rel = (size_t)(ws - base);
            if (ti_join_len(idx, NULL, 0, (TpSpan){sel, (uint32_t)sel_len}, &doc.target) != TBD_OK) goto fallback;
            base = idx->pool; *text_ptr = base; end = base + size;
            ws = base + ws_rel;
            doc.first_symbol = idx->sym_n;
            doc.first_reexport = idx->reexport_n;
            if (idx->doc_n == idx->doc_cap) {
                TbdStatus st;
                TiDocument *nd = tp_grow(idx->docs, &idx->doc_cap, idx->doc_n + 1, sizeof(TiDocument), &st);
                if (!nd) goto fallback;
                idx->docs = nd;
            }
            idx->docs[idx->doc_n++] = doc;
            doc_added = true;
        }
        if (is_dash) {
            grp_active = false;
            grp_has_targets = false;
            ws = (char *)ys_skip_ws(ws + 1, end);
        }
        char *kp = ws;
        while (kp < end && *kp != ':' && *kp != '\n' && *kp != '\r') kp++;
        if (kp >= end || *kp != ':') goto fallback;
        size_t klen = (size_t)(kp - ws);
        while (klen && (ws[klen - 1] == ' ' || ws[klen - 1] == '\t')) klen--;
        if (klen == 0 || klen >= sizeof(cur_key)) goto fallback;
        memcpy(cur_key, ws, klen);
        cur_key[klen] = 0;
        char *vp = (char *)ys_skip_ws(kp + 1, end);
        size_t vpos = (size_t)(vp - base);

        if (!strcmp(cur_key, "targets")) {
            if (!ys_read_targets_list(&base, &vpos, size, want_arch, dash, sel, sel_len, false, NULL, NULL, NULL, &grp_active)) goto fallback;
            *text_ptr = base; end = base + size;
            grp_has_targets = true;
            vp = base + vpos;
            if (!ys_skip_line_end(&vp, end)) goto fallback;
            pos = (size_t)(vp - base);
        } else if (sec == SEC_REEXP) {
            if (!strcmp(cur_key, "libraries")) {
                if (!grp_has_targets) goto fallback;
                if (!ys_emit_flow_list(idx, &base, &vpos, size, doc_idx, 0, NULL, 0, true, grp_active)) goto fallback;
                *text_ptr = base; end = base + size;
                vp = base + vpos;
                if (!ys_skip_line_end(&vp, end)) goto fallback;
                pos = (size_t)(vp - base);
            } else {
                goto fallback;
            }
        } else {
            if (!grp_has_targets) goto fallback;
            uint32_t fl = grp_scope;
            const char *pfx = NULL;
            size_t pfx_len = 0;
            bool is_reexp = false;
            if (!strcmp(cur_key, "symbols")) {
            } else if (!strcmp(cur_key, "weak-symbols")) {
                fl |= (grp_scope & TBD_UNDEFINED) ? TBD_WEAK_REF : TBD_WEAK_DEF;
            } else if (!strcmp(cur_key, "weak-def-symbols")) {
                fl |= TBD_WEAK_DEF;
            } else if (!strcmp(cur_key, "weak-ref-symbols")) {
                fl |= TBD_WEAK_REF | TBD_UNDEFINED;
            } else if (!strcmp(cur_key, "thread-local-symbols")) {
                fl |= TBD_THREAD_LOCAL;
            } else if (!strcmp(cur_key, "objc-classes")) {
                fl |= TBD_OBJC_CLASS; pfx = "_OBJC_CLASS_$_"; pfx_len = 14;
            } else if (!strcmp(cur_key, "objc-ivars")) {
                fl |= TBD_OBJC_IVAR; pfx = "_OBJC_IVAR_$_"; pfx_len = 13;
            } else if (!strcmp(cur_key, "re-exports")) {
                is_reexp = true;
            } else {
                goto fallback; /* objc-eh-types or unknown key */
            }
            if (!ys_emit_flow_list(idx, &base, &vpos, size, doc_idx, fl, pfx, pfx_len, is_reexp, grp_active)) goto fallback;
            *text_ptr = base; end = base + size;
            vp = base + vpos;
            if (!ys_skip_line_end(&vp, end)) goto fallback;
            pos = (size_t)(vp - base);
        }
    }
    if (!got_ver || !got_targets || !got_install) goto fallback;
    if (!doc_added) {
        if (ti_join_len(idx, NULL, 0, (TpSpan){sel, (uint32_t)sel_len}, &doc.target) != TBD_OK) goto fallback;
        base = idx->pool; *text_ptr = base;
        doc.first_symbol = idx->sym_n;
        doc.first_reexport = idx->reexport_n;
        if (idx->doc_n == idx->doc_cap) {
            TbdStatus st;
            TiDocument *nd = tp_grow(idx->docs, &idx->doc_cap, idx->doc_n + 1, sizeof(TiDocument), &st);
            if (!nd) goto fallback;
            idx->docs = nd;
        }
        idx->docs[idx->doc_n++] = doc;
    }
    if (ti_apply_directives(idx, doc_idx, first_dir) != TBD_OK) goto fallback;
    idx->docs[doc_idx].symbol_count = idx->sym_n - idx->docs[doc_idx].first_symbol;
    idx->docs[doc_idx].reexport_count = idx->reexport_n - idx->docs[doc_idx].first_reexport;
    free(saved_pool);
    *text_ptr = NULL;
    return 1;

fallback:
    if (orig_data) memcpy(base, orig_data, size);
    idx->pool = saved_pool;
    idx->pool_cap = saved_pool_cap;
    idx->target = saved_target;
    idx->pool_n = saved_pool_n;
    idx->doc_n = 0;
    idx->sym_n = 0;
    idx->dir_n = 0;
    idx->reexport_n = 0;
    *text_ptr = base;
    return 0;
}

/* The parsers decode strings in place and keep offsets into this buffer. */
static TbdStatus tf_parse(TbdIndex *idx, char **text_ptr, const void *orig_data, size_t size, size_t *error_offset, bool can_adopt) {
    char *text = *text_ptr;
    memset(text + size, 0, 4);
    const char *nul = memchr(text, 0, size);
    if (nul) {
        if (error_offset) *error_offset = (size_t)(nul - text);
        return TBD_INVALID_FORMAT;
    }

    if (can_adopt && orig_data && idx->skip_index && !idx->doc_n && !idx->sym_n &&
        !idx->dir_n && !idx->reexport_n && size >= 512 &&
        tbd_stream_yaml4(idx, text_ptr, orig_data, size) == 1) {
        return TBD_OK;
    }
    text = *text_ptr;
    TpParse p = {.text = text, .size = (uint32_t)size};
    if (size >= 1024) {
        size_t est_nodes = size / 24;
        if (est_nodes < 64) est_nodes = 64;
        if (est_nodes < UINT32_MAX / 2) {
            p.nodes = malloc(est_nodes * sizeof(TpNode));
            if (p.nodes) p.cap = (uint32_t)est_nodes;
        }
    }
    uint32_t first = size >= 3 && !memcmp(text, "\xef\xbb\xbf", 3) ? 3 : 0;
    tj_skip(&p, &first);
    bool parsed = text[first] == '{' ? tp_json(&p) : tp_yaml(&p);
    TbdStatus status = p.status;
    if (parsed) {
        /* Save only the logical lengths. Appending may relocate any array.
         * Publish new symbols to the hash table after all documents succeed. */
        uint32_t pool = idx->pool_n, docs = idx->doc_n, symbols = idx->sym_n;
        uint32_t dirs = idx->dir_n, reexports = idx->reexport_n;
        bool zero_copy = can_adopt && idx->skip_index && !idx->doc_n && !idx->sym_n &&
                         !idx->dir_n && !idx->reexport_n && size >= 1024 &&
                         (uint64_t)size + idx->pool_n + 64u < UINT32_MAX;
        char *saved_pool = NULL;
        uint32_t saved_pool_cap = 0, saved_target = idx->target;
        if (zero_copy) {
            size_t tail_cap = size + 4 + idx->pool_n + size / 8u + 4096u;
            char *adopted = realloc(text, tail_cap);
            if (!adopted) { zero_copy = false; }
            else {
                text = adopted;
                *text_ptr = text;
                p.text = text;
                saved_pool = idx->pool;
                saved_pool_cap = idx->pool_cap;
                uint32_t base = (uint32_t)(size + 4);
                memcpy(text + base, saved_pool, idx->pool_n);
                idx->pool = text;
                idx->pool_cap = (uint32_t)tail_cap;
                idx->target = base + saved_target;
                idx->pool_n = base + pool;
            }
        } else if (size >= 1024) {
            uint64_t est_pool = (uint64_t)idx->pool_n + (size * 3u) / 4u + 64u;
            if (est_pool > idx->pool_cap && est_pool < UINT32_MAX) {
                char *np = realloc(idx->pool, (size_t)est_pool);
                if (np) { idx->pool = np; idx->pool_cap = (uint32_t)est_pool; }
            }
        }
        if (size >= 1024) {
            uint64_t est_syms = (uint64_t)idx->sym_n + size / 64u + 64u;
            if (est_syms > idx->sym_cap && est_syms < UINT32_MAX / 2) {
                TiSymbol *ns = realloc(idx->syms, (size_t)est_syms * sizeof(TiSymbol));
                if (ns) { idx->syms = ns; idx->sym_cap = (uint32_t)est_syms; }
            }
        }
        status = ti_documents(idx, &p, zero_copy);
        if (status == TBD_OK && !idx->skip_index) status = ti_index_from(idx, symbols);
        if (status != TBD_OK) {
            if (zero_copy) {
                idx->pool = saved_pool;
                idx->pool_cap = saved_pool_cap;
                idx->target = saved_target;
            }
            idx->pool_n = pool;
            idx->doc_n = docs;
            idx->sym_n = symbols;
            idx->dir_n = dirs;
            idx->reexport_n = reexports;
        } else if (zero_copy) {
            free(saved_pool);
            *text_ptr = NULL;
        }
        /* Keep *text_ptr synced if ti_join_len_p reallocated while failing. */
        if (zero_copy && status != TBD_OK) *text_ptr = p.text;
    } else if (status == TBD_OK) {
        status = TBD_INVALID_FORMAT;
    }
    if (error_offset && (status == TBD_INVALID_FORMAT || status == TBD_UNSUPPORTED_VERSION))
        *error_offset = p.error;
    free(p.nodes);
    return status;
}

TbdStatus tbd_parse(TbdIndex *idx, const void *data, size_t size, size_t *error_offset) {
    if (error_offset) *error_offset = 0;
    if (!idx || !data) return TBD_INVALID_ARGUMENT;
    if (size >= UINT32_MAX - 4u) return TBD_OVERFLOW;
    char *text = malloc(size + 4);
    if (!text) return TBD_NO_MEMORY;
    memcpy(text, data, size);
    TbdStatus status = tf_parse(idx, &text, data, size, error_offset, true);
    free(text);
    return status;
}

static TbdStatus tf_read(FILE *file, char **text, size_t *size) {
    if (fseek(file, 0, SEEK_END)) return TBD_IO_ERROR;
    long length = ftell(file);
    if (length < 0) return TBD_IO_ERROR;
    if ((uintmax_t)length >= UINT32_MAX - 4u) return TBD_OVERFLOW;
    if (fseek(file, 0, SEEK_SET)) return TBD_IO_ERROR;
    *size = (size_t)length;
    *text = malloc(*size + 4);
    if (!*text) return TBD_NO_MEMORY;
    if (fread(*text, 1, *size, file) != *size || fgetc(file) != EOF || ferror(file))
        return TBD_IO_ERROR;
    return TBD_OK;
}

TbdStatus tbd_parse_file(TbdIndex *idx, const char *path, size_t *error_offset) {
    if (error_offset) *error_offset = 0;
    if (!idx || !path || !*path) return TBD_INVALID_ARGUMENT;
    FILE *file = fopen(path, "rb");
    if (!file) return TBD_IO_ERROR;
    char *text = NULL;
    size_t size = 0;
    TbdStatus status = tf_read(file, &text, &size);
    if (fclose(file) && status == TBD_OK) status = TBD_IO_ERROR;
    if (status == TBD_OK) status = tf_parse(idx, &text, NULL, size, error_offset, true);
    free(text);
    return status;
}
