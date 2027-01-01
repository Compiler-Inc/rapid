/*
 * gate_code.c: a branch without a relocation stays inside its function, and nothing runs off the end of one.
 */
#include "gate_internal.h"

typedef struct Code {
    const GateObj *o;
    const GateSect *s;
    const uint8_t *linked;         /* a bit for every word that has a relocation */
    const uint8_t *data;           /* a bit for every word that is data in code */
    const GateSpan *span;
    GateWhy *why;
} Code;

static bool bit(const uint8_t *bits, uint32_t word) { return (bits[word / 8u] >> word % 8u) & 1u; }

static int64_t field(uint32_t w, unsigned low, unsigned bits) {
    uint32_t v = (w >> low) & ((1u << bits) - 1u);
    return (int64_t)v - ((v >> (bits - 1u)) ? INT64_C(1) << bits : 0);
}

typedef enum Kind { PLAIN = 0, JUMP, CALL, MAYBE, NEAR_DATA, PAGE } Kind;

/* What the instruction does with a distance that is written into it. */
static Kind kind_of(uint32_t w, int64_t *distance) {
    *distance = 0;
    if ((w & 0x7C000000u) == 0x14000000u) {
        *distance = field(w, 0, 26) * 4;
        return w >> 31 ? CALL : JUMP;
    }
    if ((w & 0xFF000000u) == 0x54000000u || (w & 0x7E000000u) == 0x34000000u) {   /* b.cond, cbz */
        *distance = field(w, 5, 19) * 4;
        return MAYBE;
    }
    if ((w & 0x7E000000u) == 0x36000000u) {                                       /* tbz */
        *distance = field(w, 5, 14) * 4;
        return MAYBE;
    }
    if ((w & 0x3B000000u) == 0x18000000u) {                                       /* load from a place nearby */
        *distance = field(w, 5, 19) * 4;
        return NEAR_DATA;
    }
    if ((w & 0x9F000000u) == 0x10000000u) {                                       /* adr */
        *distance = field(w, 5, 19) * 4 + (int64_t)((w >> 29) & 3u);
        return NEAR_DATA;
    }
    return (w & 0x9F000000u) == 0x90000000u ? PAGE : PLAIN;
}

static bool is_return(uint32_t w) { return (w & 0xFFFFFC1Fu) == 0xD65F0000u; }
static bool is_far_jump(uint32_t w) { return (w & 0xFFFFFC1Fu) == 0xD61F0000u; }
static bool is_trap(uint32_t w) { return (w & 0xFFE0001Fu) == 0xD4200000u; }

static bool check_word(const Code *c, uint32_t at) {
    uint32_t w = gate_u32(c->s, at);
    const char *symbol = c->span->symbol;
    if (!w) return gate_fail(c->why, symbol, "a function has a word that was never written");
    int64_t distance;
    Kind k = kind_of(w, &distance);
    if (k == PLAIN || bit(c->linked, at / 4u)) return true;
    if (k == PAGE) return gate_fail(c->why, symbol, "an address is taken without a relocation");
    int64_t to = (int64_t)at + distance;
    /* the stock assembler resolves a call of the function itself */
    if (k == CALL)
        return (!c->span->strict && to == c->span->start) || gate_fail(c->why, symbol, "a call has no relocation");
    if (to < c->span->start || to >= c->span->end)
        return gate_fail(c->why, symbol, k == NEAR_DATA ? "code reads past its function" : "a branch leaves its function");
    if (k == MAYBE && !distance && c->span->strict) return gate_fail(c->why, symbol, "a branch was never given its goal");
    if (k != NEAR_DATA && bit(c->data, (uint32_t)to / 4u)) return gate_fail(c->why, symbol, "a branch leads into data");
    return true;
}

static bool check_end(const Code *c) {
    uint32_t at = c->span->end - 4u;
    while (at > c->span->start && (bit(c->data, at / 4u) || gate_u32(c->s, at) == 0xD503201Fu)) at -= 4u;   /* nop */
    uint32_t w = gate_u32(c->s, at);
    int64_t distance;
    Kind k = kind_of(w, &distance);
    if (is_return(w) || is_far_jump(w) || is_trap(w) || k == JUMP) return true;
    if (k == CALL && !c->span->strict) return true;
    return gate_fail(c->why, c->span->symbol, "a function has no end");
}

static bool check_padding(const Code *c) {
    for (uint32_t at = c->span->start; at < c->span->end; at++)
        if (c->s->data[at] && (at % 4u || at + 4u > c->span->end || gate_u32(c->s, at) != 0xD503201Fu)) {
            return gate_fail(c->why, NULL, "padding between functions holds something");
        } else if (c->s->data[at]) {
            at += 3u;
        }
    return true;
}

static bool check_span(const Code *c) {
    const GateSpan *f = c->span;
    if (!f->code) return true;
    if (!f->symbol) return check_padding(c);
    if (f->start >= f->end || f->start % 4u || f->end % 4u || f->end > c->s->size)
        return gate_fail(c->why, f->symbol, "a function has an impossible size");
    for (uint32_t at = f->start; at < f->end; at += 4u)
        if (!bit(c->data, at / 4u) && !check_word(c, at)) return false;
    return check_end(c);
}

static void mark(uint8_t *bits, uint32_t from, uint32_t to) {
    for (uint32_t word = from / 4u; word * 4u < to; word++) bits[word / 8u] |= (uint8_t)(1u << word % 8u);
}

static bool marks_of(Arena *arena, const GateObj *o, const GateSect *s, Code *c) {
    size_t size = (size_t)s->size / 32u + 1u;
    uint8_t *linked = arena_alloc_zero(arena, size, 1), *data = arena_alloc_zero(arena, size, 1);
    if (!linked || !data) return false;
    for (uint32_t i = 0; i < s->reloc_count; i++) {
        uint32_t at = (uint32_t)gate_reloc(s, i).r_address;
        if (at < s->size) mark(linked, at, at + 1u);
    }
    for (uint32_t i = 0; i < o->in_code_count; i++) {
        uint64_t at = o->in_code[i].offset, end = at + o->in_code[i].length;
        if (at >= s->address && end <= s->address + s->size)
            mark(data, (uint32_t)(at - s->address), (uint32_t)(end - s->address));
    }
    c->linked = linked;
    c->data = data;
    return true;
}

bool gate_check_code(Arena *arena, const GateObj *o, const GateSpan *spans, uint32_t count, GateWhy *why) {
    Code c = {.o = o, .why = why};
    for (uint32_t i = 0; i < count; i++) {
        const GateSect *s = &o->sections[spans[i].section];
        if (!s->code || !s->data) continue;
        if (s->size % 4u) return gate_fail(why, spans[i].symbol, "code does not end with a whole instruction");
        if (c.s != s) {
            c.s = s;
            if (!marks_of(arena, o, s, &c)) return gate_fail(why, NULL, "out of memory");
        }
        c.span = &spans[i];
        if (!check_span(&c)) return false;
    }
    return true;
}
