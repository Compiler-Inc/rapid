/*
 * em_enum.c: enums. How the cases are told apart is in TlEnum for a layout known here; for all others the runtime knows.
 */
#include "em_value.h"
#include "em_regalloc.h"

/* ---- Bits that belong to enums around a payload ---- */

uint64_t ev_clear_mask(EmMem from, uint32_t size, const EvClear *clear) {
    uint64_t mask = 0;
    for (; clear; clear = clear->outer) {
        for (uint32_t i = 0; i < clear->of->bit_count; i++) {
            const TlBits *b = &clear->of->bits[i];
            int64_t by = clear->base + (int64_t)b->offset - from.offset;    /* bytes from here to the tag's window */
            if (by >= (int64_t)size || by <= -(int64_t)b->size) continue;
            mask |= by >= 0 ? b->mask << (by * 8) : b->mask >> (-by * 8);
        }
    }
    return size == 8 ? mask : mask & ((UINT64_C(1) << size * 8u) - 1u);
}

static void and_const(EmFn *e, int to, int from, uint64_t mask) {
    em_const(e, 11, mask);
    em_word(e, 0x8A000000u | 11u << 16 | (uint32_t)from << 5 | (uint32_t)to);
}

void ev_load_clean(EmFn *e, int reg, EmMem from, uint32_t size, const EvClear *clear) {
    uint64_t tag = ev_clear_mask(from, size, clear);
    em_load(e, reg, from, size);
    if (tag) and_const(e, reg, reg, ~tag);
}

/* Sets the bits of `mask` in the window at `at` to `value`. Uses x9 to x11. */
static void write_bits(EmFn *e, EmMem at, uint32_t size, uint64_t mask, uint64_t value) {
    uint64_t all = size == 8 ? UINT64_MAX : (UINT64_C(1) << size * 8u) - 1u;
    if (mask != all) {
        em_load(e, 9, at, size);
        and_const(e, 9, 9, ~mask);
        if (value) {
            em_const(e, 10, value);
            em_word(e, 0xAA000000u | 10u << 16 | 9u << 5 | 9u);              /* orr */
        }
    } else {
        em_const(e, 9, value);
    }
    em_store(e, 9, at, size);
}

void ev_clear_tag(EmFn *e, const TlCase *c, EmMem value, uint32_t size) {
    for (uint32_t i = 0; i < c->bit_count; i++) {
        const TlBits *b = &c->bits[i];
        if (b->offset + b->size <= size) {
            write_bits(e, em_at(value, b->offset), b->size, b->mask, 0);
            continue;
        }
        for (uint32_t k = 0; k < b->size && b->offset + k < size; k++) {
            uint64_t mask = b->mask >> (k * 8u) & 0xFFu;
            if (mask) write_bits(e, em_at(value, b->offset + k), 1, mask, 0);
        }
    }
}

/* ---- Which case, if the layout is known ---- */

static void compare_const(EmFn *e, int reg, uint64_t value) {
    if (value < 4096) {
        em_word(e, 0xF100001Fu | (uint32_t)value << 10 | (uint32_t)reg << 5);
        return;
    }
    em_const(e, 11, value);
    em_word(e, 0xEB00001Fu | 11u << 16 | (uint32_t)reg << 5);
}

static void jump_if(EmFn *e, int reg, uint64_t value, bool equal, int label) {
    if (!value) {
        em_jump_zero(e, reg, true, equal, label);
        return;
    }
    compare_const(e, reg, value);
    em_jump_cond(e, equal ? EV_EQ : EV_NE, label);
}

/* x10: the bits of `b` in the value (loaded from `value`, or extracted from `src_reg` if > 0). */
static void load_bits_from(EmFn *e, int src_reg, EmMem value, const TlBits *b, const EvClear *clear) {
    uint64_t all = b->size == 8 ? UINT64_MAX : (UINT64_C(1) << b->size * 8u) - 1u;
    uint64_t keep = b->mask & ~ev_clear_mask(em_at(value, b->offset), b->size, clear);
    if (src_reg > 0 && b->offset + b->size <= 8u) {
        unsigned lsb = b->offset * 8u;
        unsigned width = b->size * 8u;
        if (lsb == 0 && width == 64u) {
            ev_move(e, 10, src_reg);
        } else {
            em_word(e, 0xD3400000u | (lsb << 16) | ((lsb + width - 1u) << 10) |
                       ((uint32_t)src_reg << 5) | 10u); /* ubfx x10, x(src_reg), #lsb, #width */
        }
    } else {
        em_load(e, 10, em_at(value, b->offset), b->size);
    }
    if ((keep & all) != all) and_const(e, 10, 10, keep);
}

static void test_case_from(EmFn *e, const TlCase *c, int src_reg, EmMem value, const EvClear *clear, int label) {
    if (!c->bit_count) {
        em_jump(e, label);
        return;
    }
    int no = c->bit_count > 1 ? em_label(e) : 0;
    for (uint32_t i = 0; i < c->bit_count; i++) {
        bool last = i + 1 == c->bit_count;
        load_bits_from(e, src_reg, value, &c->bits[i], clear);
        jump_if(e, 10, c->bits[i].value, last, last ? label : no);
    }
    if (c->bit_count > 1) em_place(e, no);
}

/* One group of bits tells all cases apart, as in every enum without payloads. */
static bool has_one_tag(const TlEnum *en) {
    const TlBits *first = en->case_count > 1 ? en->cases[0].bits : NULL;
    for (uint32_t i = 0; i < en->case_count; i++) {
        const TlCase *c = &en->cases[i];
        if (!first || c->bit_count != 1) return false;
        if (c->bits->offset != first->offset || c->bits->size != first->size || c->bits->mask != first->mask) return false;
    }
    return first != NULL;
}

/* The label shared by the most cases, so that a switch over a few of many cases does not name the others. */
static int common_label(const TlEnum *en, const int *labels, uint32_t *out_count) {
    int best = labels[en->case_count - 1];
    uint32_t best_count = 0;
    for (uint32_t i = 0; i < en->case_count; i++) {
        uint32_t count = 0;
        for (uint32_t j = i; j < en->case_count; j++) {
            if (labels[j] == labels[i]) count++;
        }
        if (count > best_count) {
            best_count = count;
            best = labels[i];
        }
    }
    if (out_count) *out_count = best_count;
    return best;
}

/* Overlap-aware disjointness between a single bit constraint `a` and a case `d` under `clear`. */
static bool bit_disjoint_from_case(const TlBits *a, EmMem value, const EvClear *clear, const TlCase *d) {
    EmMem at_a = em_at(value, a->offset);
    uint64_t am_all = a->size == 8 ? UINT64_MAX : (UINT64_C(1) << (a->size * 8u)) - 1u;
    uint64_t am_eff = a->mask & ~ev_clear_mask(at_a, a->size, clear) & am_all;
    if (!am_eff) return false;
    for (uint32_t j = 0; j < d->bit_count; j++) {
        const TlBits *b = &d->bits[j];
        uint32_t start = a->offset > b->offset ? a->offset : b->offset;
        uint32_t end_a = a->offset + a->size, end_b = b->offset + b->size;
        uint32_t end = end_a < end_b ? end_a : end_b;
        if (start >= end) continue;
        uint32_t len = end - start;
        uint64_t win = len == 8 ? UINT64_MAX : (UINT64_C(1) << (len * 8u)) - 1u;
        uint64_t bm_eff = b->mask & ~ev_clear_mask(em_at(value, b->offset), b->size, clear);
        uint64_t am = am_eff >> ((start - a->offset) * 8u);
        uint64_t av = a->value >> ((start - a->offset) * 8u);
        uint64_t bm = bm_eff >> ((start - b->offset) * 8u);
        uint64_t bv = b->value >> ((start - b->offset) * 8u);
        if (((av ^ bv) & am & bm & win) != 0) return true;
    }
    return false;
}

/* True if every other live case has all bits covered by `a` constrained to zero. */
static bool bit_zero_in_all_others(const TlEnum *en, uint32_t self_tag, const TlBits *a,
                                   EmMem value, const EvClear *clear, const uint32_t *by_tag,
                                   const int *labels, int self_label, bool only_lower) {
    EmMem at_a = em_at(value, a->offset);
    uint64_t am_all = a->size == 8 ? UINT64_MAX : (UINT64_C(1) << (a->size * 8u)) - 1u;
    uint64_t am_eff = a->mask & ~ev_clear_mask(at_a, a->size, clear) & am_all;
    if (!am_eff || (a->value & am_eff) == 0) return false;
    uint32_t limit = only_lower ? self_tag : en->case_count;
    for (uint32_t t = 0; t < limit; t++) {
        if (t == self_tag) continue;
        uint32_t idx = by_tag[t];
        if (labels && labels[idx] == self_label) continue;
        const TlCase *d = &en->cases[idx];
        uint64_t covered_zero = 0;
        for (uint32_t j = 0; j < d->bit_count; j++) {
            const TlBits *b = &d->bits[j];
            uint32_t start = a->offset > b->offset ? a->offset : b->offset;
            uint32_t end_a = a->offset + a->size, end_b = b->offset + b->size;
            uint32_t end = end_a < end_b ? end_a : end_b;
            if (start >= end) continue;
            uint32_t len = end - start;
            uint64_t win = len == 8 ? UINT64_MAX : (UINT64_C(1) << (len * 8u)) - 1u;
            uint64_t bm_eff = b->mask & ~ev_clear_mask(em_at(value, b->offset), b->size, clear);
            uint64_t shift_a = (start - a->offset) * 8u;
            uint64_t shift_b = (start - b->offset) * 8u;
            uint64_t overlap = (am_eff >> shift_a) & (bm_eff >> shift_b) & win;
            if (((b->value >> shift_b) & overlap) != 0) return false;
            covered_zero |= overlap << shift_a;
        }
        if ((covered_zero & am_eff) != am_eff) return false;
    }
    return true;
}

/* Finds a single TlBits constraint on case `self_tag` that distinguishes it from every
 * other live case going to a different label. Prefers trailing tag bytes (offset >= payload_size). */
static const TlBits *find_unique_piece(const TlEnum *en, uint32_t self_tag, EmMem value,
                                       const EvClear *clear, const uint32_t *by_tag,
                                       const int *labels, int self_label, bool only_lower) {
    const TlCase *c = &en->cases[by_tag[self_tag]];
    if (c->bit_count <= 1) return NULL;
    uint32_t limit = only_lower ? self_tag : en->case_count;
    for (uint32_t k = c->bit_count; k-- > 0;) {
        const TlBits *a = &c->bits[k];
        bool ok = true;
        for (uint32_t t = 0; t < limit && ok; t++) {
            if (t == self_tag) continue;
            uint32_t idx = by_tag[t];
            if (labels && labels[idx] == self_label) continue;
            if (!bit_disjoint_from_case(a, value, clear, &en->cases[idx])) ok = false;
        }
        if (ok) return a;
    }
    return NULL;
}

static void test_case_min_from(EmFn *e, const TlEnum *en, uint32_t self_tag, int src_reg, EmMem value,
                               const EvClear *clear, const uint32_t *by_tag, const int *labels,
                               bool only_lower, int label) {
    const TlCase *c = &en->cases[by_tag[self_tag]];
    const TlBits *one = find_unique_piece(en, self_tag, value, clear, by_tag, labels, label, only_lower);
    if (one) {
        load_bits_from(e, src_reg, value, one, clear);
        if (bit_zero_in_all_others(en, self_tag, one, value, clear, by_tag, labels, label, only_lower)) {
            em_jump_zero(e, 10, true, false, label);
        } else {
            jump_if(e, 10, one->value, true, label);
        }
        return;
    }
    if (c->bit_count == 1 &&
        bit_zero_in_all_others(en, self_tag, &c->bits[0], value, clear, by_tag, labels, label, only_lower)) {
        load_bits_from(e, src_reg, value, &c->bits[0], clear);
        em_jump_zero(e, 10, true, false, label);
        return;
    }
    test_case_from(e, c, src_reg, value, clear, label);
}

/* If `first`'s effective mask is a contiguous bitfield, returns true with shift & width. */
static bool tag_bitfield(const TlBits *first, EmMem value, const EvClear *clear,
                         uint64_t *eff_mask_out, uint64_t *all_out,
                         unsigned *shift_out, unsigned *width_out) {
    EmMem at = em_at(value, first->offset);
    uint64_t all = first->size == 8 ? UINT64_MAX : (UINT64_C(1) << (first->size * 8u)) - 1u;
    uint64_t eff_mask = first->mask & ~ev_clear_mask(at, first->size, clear) & all;
    if (!eff_mask) return false;
    unsigned shift = (unsigned)__builtin_ctzll(eff_mask);
    uint64_t smask = eff_mask >> shift;
    if (smask != UINT64_MAX && (smask & (smask + 1u)) != 0) return false;
    *eff_mask_out = eff_mask;
    *all_out = all;
    *shift_out = shift;
    *width_out = smask == UINT64_MAX ? 64u : (unsigned)__builtin_ctzll(smask + 1u);
    return true;
}

static void load_shifted_tag_from(EmFn *e, int src_reg, EmMem value, const TlBits *first,
                                  uint64_t eff_mask, uint64_t all, unsigned shift, unsigned width) {
    if (src_reg > 0 && first->offset + first->size <= 8u) {
        unsigned lsb = first->offset * 8u + shift;
        if (lsb == 0 && width == 64u) {
            ev_move(e, 10, src_reg);
        } else {
            em_word(e, 0xD3400000u | (lsb << 16) | ((lsb + width - 1u) << 10) |
                       ((uint32_t)src_reg << 5) | 10u); /* ubfx x10, x(src_reg), #lsb, #width */
        }
        return;
    }
    em_load(e, 10, em_at(value, first->offset), first->size);
    if ((shift != 0 || eff_mask != all) && width < 64u) {
        em_word(e, 0xD3400000u | ((uint32_t)shift << 16) |
                   ((uint32_t)(shift + width - 1u) << 10) | (10u << 5) | 10u); /* ubfx */
    }
}

/* Inline PC-relative branch sled for dense single-tag enums (0 relocations, 0 D-cache loads).
 * Supports contiguous shifted tag masks (such as spare bits in pointer payloads). */
static bool try_jump_table_by_tag_from(EmFn *e, const TlEnum *en, int src_reg, EmMem value,
                                       const EvClear *clear, const int *labels) {
    if (e->frame == EM_ASYNC || !e->cx || !e->cx->options ||
        e->cx->options->optimize == ONE_LEVEL_NONE)
        return false;
    if (!en || en->case_count < 6u || en->case_count > 512u) return false;
    const TlBits *first = en->cases[0].bits;
    uint64_t eff_mask = 0, all = 0;
    unsigned shift = 0, width = 0;
    if (!tag_bitfield(first, value, clear, &eff_mask, &all, &shift, &width)) return false;
    uint64_t min_v = UINT64_MAX, max_v = 0;
    for (uint32_t i = 0; i < en->case_count; i++) {
        uint64_t v = (en->cases[i].bits[0].value & eff_mask) >> shift;
        if (v < min_v) min_v = v;
        if (v > max_v) max_v = v;
    }
    if (max_v < min_v || max_v - min_v >= 512u) return false;
    /* Skip jump table if any two cases share a masked value, or if an outer enum
     * cleared part of the tag bits. */
    if ((first->mask & all) != eff_mask) return false;
    uint32_t span = (uint32_t)(max_v - min_v + 1u);
    if (span < 6u || (uint64_t)en->case_count * 2u < span) return false;
    int other = common_label(en, labels, NULL);
    uint32_t non_other = 0, distinct = 1;
    for (uint32_t i = 0; i < en->case_count; i++) {
        if (labels[i] == other) continue;
        non_other++;
        bool seen = false;
        for (uint32_t j = 0; j < i; j++) {
            if (labels[j] == labels[i]) { seen = true; break; }
        }
        if (!seen) distinct++;
    }
    if (non_other < 4u || distinct < 4u) return false;
    int *slots = ONE_NEW_N(e->cx->scratch, int, span);
    for (uint32_t k = 0; k < span; k++) slots[k] = other;
    for (uint32_t i = 0; i < en->case_count; i++) {
        uint64_t v = (en->cases[i].bits[0].value & eff_mask) >> shift;
        slots[v - min_v] = labels[i];
    }
    load_shifted_tag_from(e, src_reg, value, first, eff_mask, all, shift, width);
    if (min_v) {
        em_const(e, 11, min_v);
        em_word(e, 0xCB000000u | 11u << 16 | 10u << 5 | 10u); /* sub x10, x10, x11 */
    }
    if (span > en->case_count) {
        compare_const(e, 10, span - 1u);
        em_jump_cond(e, 8 /* hi */, other);
    }
    em_word(e, 0x1000006Bu); /* adr x11, #12 */
    em_word(e, 0x8B0A096Bu); /* add x11, x11, x10, lsl #2 */
    em_word(e, 0xD61F0160u); /* br  x11 */
    for (uint32_t k = 0; k < span; k++) em_jump_fixed(e, slots[k]);
    return true;
}

static void jump_by_tag_from(EmFn *e, const TlEnum *en, int src_reg, EmMem value,
                             const EvClear *clear, const int *labels) {
    if (try_jump_table_by_tag_from(e, en, src_reg, value, clear, labels)) return;
    int other = common_label(en, labels, NULL);
    const TlBits *first = en->cases[0].bits;
    uint64_t eff_mask = 0, all = 0;
    unsigned shift = 0, width = 0;
    if (tag_bitfield(first, value, clear, &eff_mask, &all, &shift, &width) &&
        (shift != 0 || eff_mask != all)) {
        load_shifted_tag_from(e, src_reg, value, first, eff_mask, all, shift, width);
        for (uint32_t i = 0; i < en->case_count; i++) {
            if (labels[i] != other)
                jump_if(e, 10, (en->cases[i].bits->value & eff_mask) >> shift, true, labels[i]);
        }
        em_jump(e, other);
        return;
    }
    load_bits_from(e, src_reg, value, first, clear);
    for (uint32_t i = 0; i < en->case_count; i++) {
        if (labels[i] != other) jump_if(e, 10, en->cases[i].bits->value, true, labels[i]);
    }
    em_jump(e, other);
}

/* The index of the case with each number. The numbers have to be 0, 1, 2 and so on. */
static const uint32_t *cases_by_tag(EmFn *e, const TlEnum *en) {
    uint32_t *by_tag = ONE_NEW_N(e->cx->scratch, uint32_t, en->case_count);
    for (uint32_t i = 0; i < en->case_count; i++) by_tag[i] = UINT32_MAX;
    for (uint32_t i = 0; i < en->case_count; i++) {
        uint32_t tag = en->cases[i].tag;
        if (tag >= en->case_count || by_tag[tag] != UINT32_MAX) {
            ev_refuse(e, ONE_WHY_BUG, ONE_CAP_ENUMS, "the numbers of the cases of an enum have gaps");
            return NULL;
        }
        by_tag[tag] = i;
    }
    return by_tag;
}

/* Whether `high`, whose number is one higher, differs from `low` only in piece *piece, by one. *piece UINT32_MAX: any piece. */
static bool follows(const TlCase *high, const TlCase *low, uint32_t *piece) {
    if (!low->bit_count || high->bit_count != low->bit_count) return false;
    uint32_t at = *piece;
    for (uint32_t i = 0; i < low->bit_count; i++) {
        const TlBits *a = &high->bits[i], *b = &low->bits[i];
        if (a->offset != b->offset || a->size != b->size || a->mask != b->mask) return false;
        if (a->value == b->value) continue;
        if (a->value != b->value + 1 || (at != UINT32_MAX && at != i)) return false;
        at = i;
    }
    *piece = at;
    return at != UINT32_MAX;
}

/* `count` cases from `low` up, which differ in one piece only: one comparison for all of them. */
static void test_run_from(EmFn *e, const TlCase *low, uint32_t count, uint32_t piece,
                          int src_reg, EmMem value, const EvClear *clear, int label) {
    int no = em_label(e);
    for (uint32_t i = 0; i < low->bit_count; i++) {
        if (i == piece) continue;
        load_bits_from(e, src_reg, value, &low->bits[i], clear);
        jump_if(e, 10, low->bits[i].value, false, no);
    }
    load_bits_from(e, src_reg, value, &low->bits[piece], clear);
    if (low->bits[piece].value) {
        em_const(e, 11, low->bits[piece].value);
        em_word(e, 0xCB000000u | 11u << 16 | 10u << 5 | 10u);                /* sub x10, x10, x11 */
    }
    compare_const(e, 10, count - 1);
    em_jump_cond(e, EV_LS, label);
    em_place(e, no);
}

/* True if no bit pattern can satisfy both c's and d's explicit bit constraints. */
static bool cases_disjoint(const TlCase *c, const TlCase *d) {
    for (uint32_t i = 0; i < c->bit_count; i++) {
        const TlBits *a = &c->bits[i];
        for (uint32_t j = 0; j < d->bit_count; j++) {
            const TlBits *b = &d->bits[j];
            uint32_t start = a->offset > b->offset ? a->offset : b->offset;
            uint32_t end_a = a->offset + a->size, end_b = b->offset + b->size;
            uint32_t end = end_a < end_b ? end_a : end_b;
            if (start >= end) continue;
            uint64_t am = a->mask >> ((start - a->offset) * 8u);
            uint64_t av = a->value >> ((start - a->offset) * 8u);
            uint64_t bm = b->mask >> ((start - b->offset) * 8u);
            uint64_t bv = b->value >> ((start - b->offset) * 8u);
            uint32_t len = end - start;
            uint64_t win = len == 8 ? UINT64_MAX : (UINT64_C(1) << (len * 8u)) - 1u;
            if (((av ^ bv) & am & bm & win) != 0) return true;
        }
    }
    return false;
}

/* True if testing case `idx` before all lower-or-equal-tag cases going to `other` cannot falsely match any other label. */
static bool can_skip_common(const TlEnum *en, const int *labels, int other) {
    for (uint32_t i = 0; i < en->case_count; i++) {
        if (labels[i] == other) continue;
        if (!en->cases[i].bit_count) return false;
        for (uint32_t j = 0; j < en->case_count; j++) {
            if (labels[j] == labels[i] || en->cases[j].tag < en->cases[i].tag) continue;
            if (!cases_disjoint(&en->cases[i], &en->cases[j])) return false;
        }
    }
    return true;
}

/* From the highest number down. The first payload case may have no bits of its own, being whatever the others are not, and a
 * case that took a value the payload never has says nothing about the bytes behind it, which those of higher numbers use. */
static void enum_jump_from(EmFn *e, const TlEnum *en, int src_reg, EmMem value,
                           const EvClear *clear, const int *labels) {
    if (!en->case_count) {                         /* no value of this type exists */
        em_word(e, 0xD4200020u);
        return;
    }
    bool same = true;
    for (uint32_t i = 1; i < en->case_count; i++) same &= labels[i] == labels[0];
    if (same) {
        em_jump(e, labels[0]);
        return;
    }
    if (has_one_tag(en)) {
        jump_by_tag_from(e, en, src_reg, value, clear, labels);
        return;
    }
    const uint32_t *by_tag = cases_by_tag(e, en);
    if (!by_tag) return;
    uint32_t other_count = 0;
    int other = !clear ? common_label(en, labels, &other_count) : 0;
    if (!clear && other_count > 1 && can_skip_common(en, labels, other)) {
        for (uint32_t tag = en->case_count; tag-- > 0;) {
            const TlCase *c = &en->cases[by_tag[tag]];
            int label = labels[by_tag[tag]];
            if (label == other) continue;
            uint32_t count = 1, piece = UINT32_MAX;
            while (tag > 0 && labels[by_tag[tag - 1]] == label && follows(c, &en->cases[by_tag[tag - 1]], &piece)) {
                c = &en->cases[by_tag[--tag]];
                count++;
            }
            if (count > 1) test_run_from(e, c, count, piece, src_reg, value, NULL, label);
            else test_case_min_from(e, en, tag, src_reg, value, NULL, by_tag, labels, false, label);
        }
        em_jump(e, other);
        return;
    }
    for (uint32_t tag = en->case_count - 1; tag; tag--) {
        const TlCase *c = &en->cases[by_tag[tag]];
        int label = labels[by_tag[tag]];
        uint32_t count = 1, piece = UINT32_MAX;
        while (tag > 1 && labels[by_tag[tag - 1]] == label && follows(c, &en->cases[by_tag[tag - 1]], &piece)) {
            c = &en->cases[by_tag[--tag]];
            count++;
        }
        if (count > 1) test_run_from(e, c, count, piece, src_reg, value, clear, label);
        else test_case_min_from(e, en, tag, src_reg, value, clear, by_tag, labels, true, label);
    }
    em_jump(e, labels[by_tag[0]]);
}

void ev_enum_jump(EmFn *e, const TlEnum *en, EmMem value, const EvClear *clear, const int *labels) {
    enum_jump_from(e, en, 0, value, clear, labels);
}

/* ---- Which case, if only the runtime knows ---- */

typedef struct Dynamic {
    DclList cases;
    uint32_t *tags;                /* by index in `cases`: payload cases first, then the others */
    uint32_t payloads, empties;
    const Dcl *payload;            /* the only case with one, if it lies in the enum as it is; else NULL */
    bool of_library;               /* no `tags`: the library that has the enum says the number of each case */
} Dynamic;

/* Whether the case counts as one with payload: what has no bits in the declaration does not. */
static bool has_payload(EmFn *e, const Dcl *type, const Dcl *c, bool *yes) {
    const DclParam *params;
    uint32_t count;
    const GenSig *sig;
    if (!dcl_params(e->cx, c, &params, &count) || !dcl_sig(e->cx, type, &sig)) return false;
    *yes = count != 0;
    if (!count || ((c->flags | type->flags) & DCL_F_INDIRECT)) return true;
    const Ty *declared = ty_of_member(e->cx, dcl_self_type(e->cx, type), c, sig);
    if (!ty_known(declared)) return false;
    const TlInfo *info = tl_info(e->cx, tl_lower(e->cx, declared, tl_opaque()), sig);
    if (!info || !info->is.known) return false;
    *yes = !info->fixed || info->size != 0;
    return true;
}

static bool dynamic_enum(EmFn *e, const Ty *t, Dynamic *d) {
    const Dcl *type = ty_decl(t);
    *d = (Dynamic){0};
    if (!type || type->kind != DCL_ENUM || !dcl_cases(e->cx, type, &d->cases)) {
        return ev_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_ENUMS, "cases of an enum are not known");
    }
    if ((type->flags & DCL_F_RESILIENT) && dcl_module_of(type) != dcl_this_module(e->cx)) {
        d->of_library = true;
        return true;
    }
    bool *with = ONE_NEW_N(e->cx->scratch, bool, d->cases.count);
    for (uint32_t i = 0; i < d->cases.count; i++) {
        if (!has_payload(e, type, d->cases.items[i], &with[i])) {
            return ev_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_ENUMS, "payload of an enum case is not known");
        }
        if (with[i] && !d->payloads++) d->payload = d->cases.items[i];
    }
    if (d->payloads != 1 || ((d->payload->flags | type->flags) & DCL_F_INDIRECT)) d->payload = NULL;
    d->tags = ONE_NEW_N(e->cx->scratch, uint32_t, d->cases.count);
    uint32_t payload = 0;
    for (uint32_t i = 0; i < d->cases.count; i++) d->tags[i] = with[i] ? payload++ : d->payloads + d->empties++;
    return true;
}

/* Declarations are numbered in the order of the source, so the cases are sorted by that. If an enum is not, all are looked at. */
static bool find_case(const DclList *cases, const Dcl *c, uint32_t *at) {
    uint32_t low = 0, high = cases->count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (cases->items[middle]->id < c->id) low = middle + 1;
        else high = middle;
    }
    if (low == cases->count || cases->items[low] != c) low = 0;
    while (low < cases->count && cases->items[low] != c) low++;
    *at = low;
    return low < cases->count;
}

/* Metadata of the only payload: its witnesses tell the case of an enum around it. In all other cases the enum is asked. */
static bool payload_metadata(EmFn *e, int reg, const Ty *t, const Dynamic *d) {
    const Ty *payload = ty_of_member(e->cx, t, d->payload, e->f->generics);
    if (!ty_known(payload)) return ev_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_ENUMS, "payload of an enum case is not known");
    return ev_metadata(e, reg, payload);
}

static bool dynamic_tag(EmFn *e, const Ty *t, const Dynamic *d, EmMem value, int reg) {
    if (!ev_pin(e, &value)) return false;
    if (d->payload) {
        if (!payload_metadata(e, 2, t, d)) return false;
        em_const(e, 1, d->empties);
        em_lea(e, 0, value);
        ev_call_witness(e, 2, EV_VW_GET_SINGLE);
    } else {
        if (!ev_metadata(e, 1, t)) return false;
        em_lea(e, 0, value);
        ev_call_witness(e, 1, EV_VW_GET_TAG);
    }
    em_word(e, 0x2A0003E0u | (uint32_t)reg);        /* mov w(reg), w0: clears the upper half */
    return true;
}

/* The number of case `at`, from the variable that the library has for it. */
static bool dynamic_number(EmFn *e, int reg, const Dynamic *d, uint32_t at) {
    if (!d->of_library) {
        em_const(e, reg, d->tags[at]);
        return true;
    }
    const char *symbol = sym_enum_case(e->cx, d->cases.items[at]);
    if (!symbol) return ev_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_ENUMS, "the symbol of the number of a case is not known");
    em_symbol(e, reg, symbol, false);
    em_load(e, reg, (EmMem){(uint8_t)reg, 0}, 4);
    return true;
}

static bool dynamic_inject(EmFn *e, const Ty *t, const Dynamic *d, uint32_t at, EmMem value) {
    if (!ev_pin(e, &value)) return false;
    if (d->payload) {
        if (!payload_metadata(e, 3, t, d)) return false;
        em_const(e, 2, d->empties);
        em_const(e, 1, d->tags[at]);
        em_lea(e, 0, value);
        ev_call_witness(e, 3, EV_VW_STORE_SINGLE);
    } else {
        if (!ev_metadata(e, 2, t) || !dynamic_number(e, 1, d, at)) return false;
        em_lea(e, 0, value);
        ev_call_witness(e, 2, EV_VW_INJECT);
    }
    return true;
}

/* ---- em.h ---- */

static const TlEnum *known_layout(EmFn *e, const Ty *t) { return tl_enum(e->cx, t, e->f->generics); }

/* The bits themselves are the case numbers. */
static bool tag_is_number(const TlEnum *en) {
    if (!has_one_tag(en) || (en->cases[0].bits->mask & 1u) == 0) return false;
    for (uint32_t i = 0; i < en->case_count; i++) if (en->cases[i].bits->value != en->cases[i].tag) return false;
    return true;
}

static bool enum_tag_from(EmFn *e, const Ty *t, int src_reg, EmMem value, int reg) {
    const TlEnum *en = known_layout(e, t);
    if (!en) {
        if (src_reg > 0) {
            return ev_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_ENUMS, "dynamic enum cannot be register-homed");
        }
        Dynamic d;
        return dynamic_enum(e, t, &d) && dynamic_tag(e, t, &d, value, reg);
    }
    if (en->open) return ev_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_ENUMS, "the number of a case of a C enum among its cases");
    if (en->case_count == 1) {
        em_const(e, reg, en->cases[0].tag);
        return true;
    }
    if (tag_is_number(en)) {
        load_bits_from(e, src_reg, value, en->cases[0].bits, NULL);
        ev_move(e, reg, 10);
        return true;
    }
    const uint32_t *by_tag = cases_by_tag(e, en);
    if (!by_tag) return false;
    int done = em_label(e);
    for (uint32_t tag = en->case_count - 1; tag; tag--) {
        const TlCase *c = &en->cases[by_tag[tag]];
        uint32_t count = 1, piece = UINT32_MAX;
        while (tag > 1 && follows(c, &en->cases[by_tag[tag - 1]], &piece)) {
            c = &en->cases[by_tag[--tag]];
            count++;
        }
        if (count > 1) {
            int no = em_label(e);
            for (uint32_t k = 0; k < c->bit_count; k++) {
                if (k == piece) continue;
                load_bits_from(e, src_reg, value, &c->bits[k], NULL);
                jump_if(e, 10, c->bits[k].value, false, no);
            }
            load_bits_from(e, src_reg, value, &c->bits[piece], NULL);
            if (c->bits[piece].value) {
                em_const(e, 11, c->bits[piece].value);
                em_word(e, 0xCB000000u | 11u << 16 | 10u << 5 | 10u);        /* sub x10, x10, x11 */
            }
            int hit = em_label(e);
            compare_const(e, 10, count - 1);
            em_jump_cond(e, EV_LS, hit);
            em_jump(e, no);
            em_place(e, hit);
            if (c->tag) {
                em_const(e, 11, c->tag);
                em_word(e, 0x8B000000u | 11u << 16 | 10u << 5 | 10u);        /* add x10, x10, x11 */
            }
            ev_move(e, reg, 10);
            em_jump(e, done);
            em_place(e, no);
        } else {
            int hit = em_label(e), next = em_label(e);
            test_case_min_from(e, en, tag, src_reg, value, NULL, by_tag, NULL, true, hit);
            em_jump(e, next);
            em_place(e, hit);
            em_const(e, reg, c->tag);
            em_jump(e, done);
            em_place(e, next);
        }
    }
    em_const(e, reg, en->cases[by_tag[0]].tag);
    em_place(e, done);
    return true;
}

bool em_enum_tag(EmFn *e, const Ty *t, EmMem value, int reg) {
    return enum_tag_from(e, t, 0, value, reg);
}

/* As find_case. */
static const TlCase *case_of(const TlEnum *en, const Dcl *c) {
    uint32_t low = 0, high = en->case_count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (en->cases[middle].decl->id < c->id) low = middle + 1;
        else high = middle;
    }
    if (low < en->case_count && en->cases[low].decl == c) return &en->cases[low];
    for (uint32_t i = 0; i < en->case_count; i++) if (en->cases[i].decl == c) return &en->cases[i];
    return NULL;
}

static bool no_such_case(EmFn *e) {
    return ev_refuse(e, ONE_WHY_BUG, ONE_CAP_ENUMS, "a case does not belong to the enum");
}

/* `payload`: bytes that are set already; the rest up to the end of the value becomes zero, as in stock code. */
static void inject_known(EmFn *e, const TlCase *c, EmMem value, uint32_t payload, uint32_t size) {
    if (payload < size) ev_zero(e, em_at(value, payload), size - payload);
    for (uint32_t i = 0; i < c->bit_count; i++) {
        const TlBits *b = &c->bits[i];
        write_bits(e, em_at(value, b->offset), b->size, b->mask, b->value);
    }
}

bool em_enum_inject(EmFn *e, const Ty *t, const Dcl *the_case, EmMem value) {
    const TlEnum *en = known_layout(e, t);
    if (en) {
        const TlInfo *info = ev_info(e, t);
        const TlCase *c = case_of(en, the_case);
        if (!info) return false;
        if (!c) return no_such_case(e);
        const TlInfo *payload = c->payload ? ev_info(e, c->payload) : NULL;
        if (c->payload && !payload) return false;
        inject_known(e, c, value, payload ? payload->size : 0, info->size);
        return true;
    }
    Dynamic d;
    uint32_t at;
    if (!dynamic_enum(e, t, &d)) return false;
    if (!find_case(&d.cases, the_case, &at)) return no_such_case(e);
    return dynamic_inject(e, t, &d, at, value);
}

/* ---- Handlers: one case ---- */

bool em_op_enum(EmFn *e, const IrInst *i) {
    const IrValue *result = i->results[0];
    uint32_t size = ev_size(e, result);
    if (!size) return true;          /* a single case without bits */
    int rh = em_reg_of(e, result);
    if (rh) {
        if (i->operand_count || size > 8u) {
            return ev_refuse(e, ONE_WHY_BUG, ONE_CAP_ENUMS,
                             "register-homed enum instruction has a payload or exceeds 8 bytes");
        }
        const TlEnum *en = known_layout(e, result->ty);
        const TlCase *c = en ? case_of(en, i->at.decl) : NULL;
        if (!c) return no_such_case(e);
        uint64_t val = 0;
        for (uint32_t k = 0; k < c->bit_count; k++) {
            const TlBits *b = &c->bits[k];
            if (b->offset + b->size > size) {
                return ev_refuse(e, ONE_WHY_BUG, ONE_CAP_ENUMS,
                                 "register-homed enum case bits exceed value size");
            }
            uint64_t all = b->size == 8u ? UINT64_MAX : (UINT64_C(1) << (b->size * 8u)) - 1u;
            uint64_t m = (b->mask & all) << (b->offset * 8u);
            uint64_t v = (b->value & b->mask & all) << (b->offset * 8u);
            val = (val & ~m) | v;
        }
        em_const(e, rh, val);
        return em_ok(e);
    }
    EmMem home = em_home(e, result);
    if (i->operand_count) {
        int sr = em_reg_of(e, i->operands[0]);
        uint32_t psize = e->homes[i->operands[0]->id].size;
        if (sr && psize && psize <= size) em_store(e, sr, home, psize);
        else if (sr) return ev_refuse(e, ONE_WHY_BUG, ONE_CAP_ENUMS,
                                      "register-homed enum payload exceeds result size");
        else ev_value_to(e, home, i->operands[0]);
    }
    return em_enum_inject(e, result->ty, i->at.decl, home) && em_ok(e);
}

bool em_op_init_enum_data_addr(EmFn *e, const IrInst *i) {
    em_get_addr(e, 9, i->operands[0]);
    em_put(e, 9, i->results[0]);
    return em_ok(e);
}

bool em_op_inject_enum_addr(EmFn *e, const IrInst *i) {
    const IrValue *addr = i->operands[0];
    em_get_addr(e, 12, addr);
    return em_enum_inject(e, addr->ty, i->at.decl, (EmMem){12, 0}) && em_ok(e);
}

bool em_op_unchecked_enum_data(EmFn *e, const IrInst *i) {
    const IrValue *from = i->operands[0], *result = i->results[0];
    uint32_t size = ev_size(e, result);
    if (!size) return true;
    const TlEnum *en = known_layout(e, from->ty);
    const TlCase *c = en ? case_of(en, i->at.decl) : NULL;
    if (!c) return no_such_case(e);
    EmMem home = em_home(e, result);
    ev_value_from(e, result, em_home(e, from));
    ev_clear_tag(e, c, home, size);
    return em_ok(e);
}

static bool take_dynamic_payload(EmFn *e, const IrInst *i) {
    const IrValue *addr = i->operands[0];
    Dynamic d;
    if (!dynamic_enum(e, addr->ty, &d)) return false;
    if (!d.payload) {
        if (!ev_metadata(e, 1, addr->ty)) return false;
        em_get_addr(e, 0, addr);
        ev_call_witness(e, 1, EV_VW_PROJECT);
    }
    em_get_addr(e, 9, addr);
    em_put(e, 9, i->results[0]);
    return em_ok(e);
}

bool em_op_take_enum_data_addr(EmFn *e, const IrInst *i) {
    const IrValue *addr = i->operands[0];
    const TlEnum *en = known_layout(e, addr->ty);
    if (!en) return take_dynamic_payload(e, i);
    const TlCase *c = case_of(en, i->at.decl);
    if (!c) return no_such_case(e);
    const TlInfo *payload = c->payload ? ev_info(e, c->payload) : NULL;
    em_get_addr(e, 12, addr);
    if (payload) ev_clear_tag(e, c, (EmMem){12, 0}, payload->size);
    em_put(e, 12, i->results[0]);
    return em_ok(e);
}

/* Nothing is taken out, so no bit of the payload may belong to the enum. */
bool em_op_unchecked_inplace_enum_data_addr(EmFn *e, const IrInst *i) {
    const IrValue *addr = i->operands[0];
    const TlEnum *en = known_layout(e, addr->ty);
    if (en) {
        const TlCase *c = case_of(en, i->at.decl);
        if (!c) return no_such_case(e);
        const TlInfo *payload = c->payload ? ev_info(e, c->payload) : NULL;
        for (uint32_t k = 0; payload && k < c->bit_count; k++) {
            if (c->bits[k].offset >= payload->size) continue;
            return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_ENUMS, i, "a payload with bits of the enum in it is looked at in place");
        }
    } else {                                       /* the runtime puts the number of the case behind the payloads */
        Dynamic d;
        if (!dynamic_enum(e, addr->ty, &d)) return false;
        if (d.of_library) {
            return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_ENUMS, i, "a payload in an enum of a library is looked at in place");
        }
    }
    em_get_addr(e, 9, addr);
    em_put(e, 9, i->results[0]);
    return em_ok(e);
}

/* The payload of an indirect case is in a box: behind the header, as its alignment demands. */
bool em_op_project_enum_box(EmFn *e, const IrInst *i) {
    const IrValue *result = i->results[0];
    const TlInfo *info = ev_info(e, result->ty);
    if (!info) return false;
    em_load(e, 0, em_home(e, i->operands[0]), 8);
    if (info->fixed) {
        uint32_t align = info->align > EV_OBJECT_HEADER ? info->align : EV_OBJECT_HEADER;
        em_lea(e, 0, (EmMem){0, align});
    } else {
        em_runtime(e, "swift_projectBox");
    }
    em_put(e, 0, result);
    return em_ok(e);
}

/* ---- Handlers: choosing by the case ---- */

/* An enum of C: a number that no case has goes to `other`, like the cases that are not in the list. */
static void jump_by_number_from(EmFn *e, const TlEnum *en, int src_reg, EmMem value, const int *by_case, int other) {
    load_bits_from(e, src_reg, value, en->cases[0].bits, NULL);
    for (uint32_t c = 0; c < en->case_count; c++) {
        if (by_case[c] != other) jump_if(e, 10, en->cases[c].bits->value, true, by_case[c]);
    }
    em_jump(e, other);
}

static bool has_default(const IrInst *i) {
    for (uint32_t k = 0; k < i->at.case_count; k++) if (i->at.cases[k].is_default) return true;
    return false;
}

/* x9: the number of the case that the value has. */
static bool jump_if_case(EmFn *e, const Dynamic *d, uint32_t at, int label) {
    if (!d->of_library) {
        jump_if(e, 9, d->tags[at], true, label);
        return true;
    }
    if (!dynamic_number(e, 10, d, at)) return false;
    em_word(e, 0x6B0A013Fu);                       /* cmp w9, w10 */
    em_jump_cond(e, EV_EQ, label);
    return true;
}

/* Jumps to labels[k] for the case number k of the instruction's list. */
static bool jump_to_choices_from(EmFn *e, const IrInst *i, const Ty *t, int src_reg, EmMem value, const int *labels) {
    const TlEnum *en = known_layout(e, t);
    uint32_t count = i->at.case_count;
    if (!count) return ev_refuse(e, ONE_WHY_BUG, ONE_CAP_ENUMS, "a switch without cases");
    int other = labels[count - 1];                 /* without a default the last one, since the list is complete */
    for (uint32_t k = 0; k < count; k++) if (i->at.cases[k].is_default) other = labels[k];
    if (en) {
        int *by_case = ONE_NEW_N(e->cx->scratch, int, en->case_count);
        for (uint32_t c = 0; c < en->case_count; c++) by_case[c] = other;
        for (uint32_t k = 0; k < count; k++) {
            if (i->at.cases[k].is_default) continue;
            const TlCase *c = case_of(en, i->at.cases[k].decl);
            if (!c) return no_such_case(e);
            by_case[c - en->cases] = labels[k];
        }
        if (en->open) jump_by_number_from(e, en, src_reg, value, by_case, other);
        else enum_jump_from(e, en, src_reg, value, NULL, by_case);
        return true;
    }
    if (src_reg > 0) {
        return ev_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_ENUMS, "dynamic enum cannot be register-homed");
    }
    Dynamic d;
    if (!dynamic_enum(e, t, &d)) return false;
    if (d.of_library && !has_default(i)) {
        return ev_refuse(e, ONE_WHY_BUG, ONE_CAP_ENUMS, "a switch over an enum that can grow has no default");
    }
    if (!dynamic_tag(e, t, &d, value, 9)) return false;
    for (uint32_t k = 0; k < count; k++) {
        uint32_t at;
        if (i->at.cases[k].is_default || labels[k] == other) continue;
        if (!find_case(&d.cases, i->at.cases[k].decl, &at)) return no_such_case(e);
        if (!jump_if_case(e, &d, at, labels[k])) return false;
    }
    em_jump(e, other);
    return true;
}

static int *new_labels(EmFn *e, uint32_t count) {
    int *labels = ONE_NEW_N(e->cx->scratch, int, count);
    for (uint32_t k = 0; k < count; k++) labels[k] = em_label(e);
    return labels;
}

static bool int_lit_u64(const IrValue *v, uint64_t *out) {
    if (!v || !v->def || v->def->op != IR_INTEGER_LITERAL_OP || v->is_addr) return false;
    StrView s = v->def->at.text;
    if (!s.ptr || !s.len) return false;
    uint64_t val = 0;
    for (uint32_t k = 0; k < s.len; k++) {
        unsigned d = (unsigned)(s.ptr[k] - '0');
        if (d > 9u || val > (UINT64_MAX - d) / 10u) return false;
        val = val * 10u + d;
    }
    *out = val;
    return true;
}

static bool select_enum_returns_tag(EmFn *e, const IrInst *i, const TlEnum *en) {
    if (i->at.case_count < 2 || !en || en->open) return false;
    const Ty *rt = i->results[0]->ty;
    if (!rt || rt->kind != TY_BUILTIN || (!sv_eq_cstr(rt->as.builtin, "Int32") && !sv_eq_cstr(rt->as.builtin, "Int64"))) {
        return false;
    }
    bool *seen = ONE_NEW_N(e->cx->scratch, bool, en->case_count);
    for (uint32_t k = 0; k < i->at.case_count; k++) {
        if (i->at.cases[k].is_default) return false;
        const TlCase *c = case_of(en, i->at.cases[k].decl);
        uint64_t val = 0;
        if (!c || seen[c - en->cases] || !int_lit_u64(i->operands[k + 1], &val) || val != c->tag) return false;
        seen[c - en->cases] = true;
    }
    for (uint32_t c = 0; c < en->case_count; c++) if (!seen[c]) return false;
    return true;
}

static bool select_case(EmFn *e, const IrInst *i, int src_reg, EmMem value) {
    if (select_enum_returns_tag(e, i, known_layout(e, i->operands[0]->ty))) {
        if (!enum_tag_from(e, i->operands[0]->ty, src_reg, value, 9)) return false;
        em_put(e, 9, i->results[0]);
        return em_ok(e);
    }
    int *labels = new_labels(e, i->at.case_count), done = em_label(e);
    if (!jump_to_choices_from(e, i, i->operands[0]->ty, src_reg, value, labels)) return false;
    uint32_t rsize = ev_size(e, i->results[0]);
    int dr = em_reg_of(e, i->results[0]);
    for (uint32_t k = 0; k < i->at.case_count; k++) {
        em_place(e, labels[k]);
        const IrValue *op = i->operands[k + 1];
        int sr = em_reg_of(e, op);
        if (sr && dr) em_regalloc_mov(e, dr, sr);
        else if (sr) em_store(e, sr, em_home(e, i->results[0]), rsize);
        else ev_value_from(e, i->results[0], em_home(e, op));
        em_jump(e, done);
    }
    em_place(e, done);
    return em_ok(e);
}

bool em_op_select_enum(EmFn *e, const IrInst *i) {
    if (!ev_size(e, i->results[0])) return true;
    const IrValue *v = i->operands[0];
    int sr = ev_size(e, v) ? em_reg_of(e, v) : 0;
    EmMem mem = (!sr && ev_size(e, v)) ? em_home(e, v) : (EmMem){EV_FP, 0};
    return select_case(e, i, sr, mem);
}

bool em_op_select_enum_addr(EmFn *e, const IrInst *i) {
    if (!ev_size(e, i->results[0])) return true;
    em_get_addr(e, 12, i->operands[0]);
    return select_case(e, i, 0, (EmMem){12, 0});
}

static bool switch_edge_is_empty(const EmFn *e, const IrInst *term, uint32_t index) {
    if (e->frame == EM_ASYNC || !e->labels || index >= term->at.succ_count) return false;
    const IrSucc *s = &term->at.succs[index];
    const IrBlock *to = s->block;
    if (!to || to->id >= e->f->block_count || s->count != to->params.count) return false;
    for (uint32_t k = 0; k < s->count; ++k) {
        const IrValue *dst = to->params.items[k];
        const IrValue *src = term->operands[s->first + k];
        const EmHome *d = &e->homes[dst->id];
        if (d->kind != EM_HOME_NONE && src != dst) {
            int dr = em_reg_of(e, dst), sr = em_reg_of(e, src);
            if (dr && sr && dr == sr) continue;
            int dfr = em_fp_reg_of(e, dst), sfr = em_fp_reg_of(e, src);
            if (dfr && sfr && dfr == sfr) continue;
            return false;
        }
    }
    return true;
}

bool em_op_switch_enum_addr(EmFn *e, const IrInst *i) {
    int *labels = new_labels(e, i->at.succ_count);
    bool *direct = ONE_NEW_N(e->cx->scratch, bool, i->at.succ_count);
    for (uint32_t k = 0; k < i->at.succ_count; k++) {
        if (switch_edge_is_empty(e, i, k)) {
            labels[k] = e->labels[i->at.succs[k].block->id];
            direct[k] = true;
        }
    }
    em_get_addr(e, 12, i->operands[0]);
    if (!jump_to_choices_from(e, i, i->operands[0]->ty, 0, (EmMem){12, 0}, labels)) return false;
    bool ok = true;
    for (uint32_t k = 0; k < i->at.succ_count; k++) {
        if (direct[k]) continue;
        em_place(e, labels[k]);
        ok &= em_edge(e, i, k);
    }
    return ok && em_ok(e);
}

/* ---- What a terminator hands on ---- */

static bool share_bytes(const EmHome *a, const EmHome *b) {
    if (a->kind != EM_HOME_SLOT || b->kind != EM_HOME_SLOT) return false;
    return a->offset < b->offset + b->size && b->offset < a->offset + a->size;
}

/* The operands of the edge are moved by em_edge, after this. One that lies where the parameter goes would be lost: a loop
 * that hands an old payload on while it takes a new one. */
bool ev_provide(EmFn *e, const IrInst *term, uint32_t index, EmMem from) {
    const IrSucc *succ = &term->at.succs[index];
    if (succ->block->params.count == succ->count) return true;
    const IrValue *to = succ->block->params.items[0];
    for (uint32_t k = 0; k < succ->count; k++) {
        if (share_bytes(&e->homes[to->id], &e->homes[term->operands[succ->first + k]->id])) {
            return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_CONTROL, term, "an edge replaces a value that it also hands on");
        }
    }
    ev_value_from(e, to, from);
    return true;
}

static bool provide_case(EmFn *e, const IrInst *i, uint32_t k, const TlEnum *en, int src_reg, EmMem value) {
    const IrSucc *succ = &i->at.succs[k];
    if (succ->block->params.count != succ->count && src_reg > 0) {
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_ENUMS, i,
                         "register-homed enum switch provides an unexpected payload parameter");
    }
    if (!ev_provide(e, i, k, value)) return false;
    if (i->at.cases[k].is_default || succ->block->params.count == succ->count) return true;
    const TlCase *c = case_of(en, i->at.cases[k].decl);
    const IrValue *to = succ->block->params.items[0];
    if (c && ev_size(e, to)) ev_clear_tag(e, c, em_home(e, to), ev_size(e, to));
    return true;
}

bool em_op_switch_enum(EmFn *e, const IrInst *i) {
    const IrValue *v = i->operands[0];
    int sr = ev_size(e, v) ? em_reg_of(e, v) : 0;
    EmMem value = (!sr && ev_size(e, v)) ? em_home(e, v) : (EmMem){EV_FP, 0};
    const TlEnum *en = known_layout(e, v->ty);
    if (!en) return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_ENUMS, i, "layout of an enum is not known");
    int *labels = new_labels(e, i->at.succ_count);
    bool *direct = ONE_NEW_N(e->cx->scratch, bool, i->at.succ_count);
    for (uint32_t k = 0; k < i->at.succ_count; k++) {
        if (switch_edge_is_empty(e, i, k)) {
            labels[k] = e->labels[i->at.succs[k].block->id];
            direct[k] = true;
        }
    }
    if (!jump_to_choices_from(e, i, v->ty, sr, value, labels)) return false;
    bool ok = true;
    for (uint32_t k = 0; k < i->at.succ_count; k++) {
        if (direct[k]) continue;
        em_place(e, labels[k]);
        ok &= provide_case(e, i, k, en, sr, value) && em_edge(e, i, k);
    }
    return ok && em_ok(e);
}
