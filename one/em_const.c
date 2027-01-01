#include "em_internal.h"
#include "em_regalloc.h"
#include "em_regcache.h"

/* Encode a 64-bit ARM64 logical bitmask immediate (N:immr:imms in bits 22:10). */
static bool encode_logical_imm64(uint64_t val, uint32_t *out) {
    if (val == 0 || val == ~UINT64_C(0)) return false;
    unsigned esize = 64;
    while (esize > 2) {
        unsigned half = esize / 2;
        uint64_t mask = (UINT64_C(1) << half) - 1u;
        if (((val ^ (val >> half)) & mask) != 0) break;
        esize = half;
    }
    uint64_t elem_mask = esize == 64 ? ~UINT64_C(0) : (UINT64_C(1) << esize) - 1u;
    uint64_t elem = val & elem_mask;
    /* A valid element is a single non-empty cyclic run of 1-bits, so it has
     * exactly one 0->1 transition when rotating toward MSB. */
    uint64_t lrot1 = ((elem << 1) | (elem >> (esize - 1))) & elem_mask;
    uint64_t starts = elem & ~lrot1;
    if (!starts || (starts & (starts - 1u)) != 0) return false;
    unsigned start_bit = 0;
    while (((starts >> start_bit) & 1u) == 0) start_bit++;
    unsigned ones = 0;
    for (uint64_t tmp = elem; tmp; tmp &= tmp - 1u) ones++;
    uint32_t N = esize == 64 ? 1u : 0u;
    uint32_t immr = (esize - start_bit) & (esize - 1u);
    uint32_t imms = ((uint32_t)(~(esize * 2u - 1u)) & 0x3Fu) | (ones - 1u);
    *out = (N << 22) | (immr << 16) | (imms << 10);
    return true;
}

void em_const(EmFn *e, int reg, uint64_t value) {
    if ((unsigned)reg >= 31 || reg == 18) {
        one_refuse(e->cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, one_no_loc(),
                   "invalid integer constant register");
        return;
    }
    if (em_regcache_const(e, reg, value)) return;
    /* Prefer single-instruction MOVZ/MOVN, then ORR (logical immediate), before MOVZ+MOVK. */
    unsigned zeros = 0, ones = 0;
    for (unsigned i = 0; i < 4; ++i) {
        uint16_t part = (uint16_t)(value >> (16 * i));
        zeros += part == 0;
        ones += part == UINT16_MAX;
    }
    if (zeros < 3 && ones < 3) {
        uint32_t imm;
        if (encode_logical_imm64(value, &imm)) {
            em_word(e, 0xB20003E0u | imm | (uint32_t)reg);
            em_regcache_did_const(e, reg, value);
            return;
        }
    }
    bool invert = ones > zeros, first = true;
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t part = (uint16_t)(value >> (16 * i));
        if (part == (invert ? UINT16_MAX : 0) && !(first && i == 3)) continue;
        uint32_t op = first ? (invert ? 0x92800000u : 0xd2800000u) : 0xf2800000u;
        if (first && invert) part ^= UINT16_MAX;
        em_word(e, op | i << 21 | part << 5 | (uint32_t)reg);
        first = false;
    }
    em_regcache_did_const(e, reg, value);
}

static const EmHome *literal_home(EmFn *e, const IrInst *i) {
    const IrValue *v = i->result_count == 1 && i->results ? i->results[0] : NULL;
    if (!v || v->is_addr || !e->f || !e->homes || v->id >= e->f->value_count) {
        em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "invalid literal destination");
        return NULL;
    }
    const EmHome *h = &e->homes[v->id];
    if (h->kind != EM_HOME_NONE && (h->kind != EM_HOME_SLOT || !h->size)) {
        em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "literal has no value slot");
        return NULL;
    }
    return h;
}

/* Convert decimal directly to little-endian bytes, including values wider
 * than the host integer types. Only significant bytes take part in a step. */
static bool decimal(StrView text, uint8_t *bytes, uint32_t size, bool bit) {
    if (!text.ptr || !text.len) return false;
    bool negative = text.ptr[0] == '-';
    uint32_t start = negative || text.ptr[0] == '+';
    if (start == text.len) return false;
    uint32_t used = 0;
    for (uint32_t i = start; i < text.len; ++i) {
        unsigned carry = (unsigned)(text.ptr[i] - '0');
        if (carry > 9) return false;
        for (uint32_t j = 0; j < used; ++j) {
            carry += 10u * bytes[j];
            bytes[j] = (uint8_t)carry;
            carry >>= 8;
        }
        if (carry) {
            if (used == size) return false;
            bytes[used++] = (uint8_t)carry;
        }
    }
    if (bit) return used <= 1 && bytes[0] <= 1;
    if (negative && used) {
        unsigned carry = 1;
        for (uint32_t j = 0; j < size; ++j) {
            carry += bytes[j] ^ 255u;
            bytes[j] = (uint8_t)carry;
            carry >>= 8;
        }
        if (!(bytes[size - 1] & 128)) return false;
    }
    return true;
}

static const char *pool_literal(EmFn *e, StrView bytes, IrStrKind kind);
#define POOL_WORDS ((IrStrKind)(IR_STR_BYTES + 1))       /* no string: words of a number, aligned as such */

/* A number of any size, as stock writes it: a pointer to its words, lowest first, and `bits << 8 | is negative`. The bits
 * are the fewest that hold it with its sign: 1 for 0 and -1, 3 for 2 and -3, 66 for the 64th power of 2. */
static const struct {
    const char *symbol;
    uint32_t size;
    bool is_fp;
    bool is_bit;
} kFoldedLiterals[] = {
    {"$sSi22_builtinIntegerLiteralSiBI_tcfC",      8, false, false},
    {"$sSu22_builtinIntegerLiteralSuBI_tcfC",      8, false, false},
    {"$ss4Int8V22_builtinIntegerLiteralABBI_tcfC", 1, false, false},
    {"$ss5Int16V22_builtinIntegerLiteralABBI_tcfC",2, false, false},
    {"$ss5Int32V22_builtinIntegerLiteralABBI_tcfC",4, false, false},
    {"$ss5Int64V22_builtinIntegerLiteralABBI_tcfC",8, false, false},
    {"$ss5UInt8V22_builtinIntegerLiteralABBI_tcfC",1, false, false},
    {"$ss6UInt16V22_builtinIntegerLiteralABBI_tcfC",2, false, false},
    {"$ss6UInt32V22_builtinIntegerLiteralABBI_tcfC",4, false, false},
    {"$ss6UInt64V22_builtinIntegerLiteralABBI_tcfC",8, false, false},
    {"$sSb22_builtinBooleanLiteralSbBi1__tcfC",    1, false, true},
    {"$sSd20_builtinFloatLiteralSdBf64__tcfC",     8, true,  false},
    {"$sSf20_builtinFloatLiteralSfBf32__tcfC",     4, true,  false},
};

static bool find_folded_literal(const char *sym, uint32_t *size, bool *is_fp, bool *is_bit) {
    if (!sym || sym[0] != '$') return false;
    for (size_t k = 0; k < sizeof(kFoldedLiterals) / sizeof(kFoldedLiterals[0]); ++k) {
        if (strcmp(sym, kFoldedLiterals[k].symbol) == 0) {
            if (size) *size = kFoldedLiterals[k].size;
            if (is_fp) *is_fp = kFoldedLiterals[k].is_fp;
            if (is_bit) *is_bit = kFoldedLiterals[k].is_bit;
            return true;
        }
    }
    return false;
}

static bool decode_folded_literal(const IrInst *i, uint32_t *out_size, uint64_t *out_val, bool *out_is_fp) {
    if (!i || i->op != IR_APPLY_OP || i->result_count != 1 || ir_own_operands(i) != 3) return false;
    const IrValue *target = i->operands[0];
    if (!target || !target->def || target->def->op != IR_FUNCTION_REF_OP || !target->def->at.func)
        return false;
    uint32_t size = 0;
    bool is_fp = false, is_bit = false;
    if (!find_folded_literal(target->def->at.func->symbol, &size, &is_fp, &is_bit)) return false;
    const IrValue *lit_v = i->operands[1];
    if (!lit_v || !lit_v->def) return false;
    const IrInst *lit = lit_v->def;
    uint64_t val = 0;
    if (is_fp) {
        if (lit->op != IR_FLOAT_LITERAL_OP) return false;
        val = lit->at.number;
        if (size == 4 && (val >> 16) == 0xFFFFu) val = (uint64_t)(int64_t)(int32_t)val;
    } else {
        if (lit->op != IR_INTEGER_LITERAL_OP) return false;
        uint8_t bytes[8] = {0};
        if (!decimal(lit->at.text, bytes, size, is_bit)) return false;
        for (uint32_t j = 0; j < size; ++j) val |= (uint64_t)bytes[j] << (8 * j);
        if (size == 4 && (val >> 16) == 0xFFFFu) val = (uint64_t)(int64_t)(int32_t)val;
    }
    if (out_size) *out_size = size;
    if (out_val) *out_val = val;
    if (out_is_fp) *out_is_fp = is_fp;
    return true;
}

static bool encode_fp_imm8(uint64_t bits, uint32_t size, uint32_t *imm8_out);

bool em_can_fold_literal_apply(const EmFn *e, const IrInst *i) {
    uint32_t size = 0;
    if (!e || !e->homes || !e->f || !decode_folded_literal(i, &size, NULL, NULL)) return false;
    const IrValue *res = i->results[0];
    if (!res || res->is_addr || res->id >= e->f->value_count) return false;
    const EmHome *h = &e->homes[res->id];
    return h->kind == EM_HOME_SLOT && h->size == size;
}

static bool all_uses_are_fp_two_fmul(const EmFn *e, const IrValue *v, uint32_t size, int depth) {
    if (!e || !e->f || !v || !v->uses || depth > 4 || e->f->block_count > 64) return false;
    uint32_t seen = 0, total = 0;
    for (uint32_t b = 0; b < e->f->blocks.count; ++b) {
        const IrBlock *bb = e->f->blocks.items[b];
        if (!bb) continue;
        for (const IrInst *p = bb->first; p; p = p->next) {
            if (++total > 512) return false;
            uint32_t hits = 0;
            for (uint32_t k = 0; k < p->operand_count; ++k)
                if (p->operands[k] == v) hits++;
            if (!hits) continue;
            if (hits != 1) return false;
            if (p->op == IR_DEBUG_VALUE_OP || p->op == IR_FIX_LIFETIME_OP ||
                p->op == IR_END_LIFETIME_OP || p->op == IR_END_BORROW_OP) {
                seen += hits;
                continue;
            }
            if ((p->op == IR_STRUCT_EXTRACT_OP || p->op == IR_TUPLE_EXTRACT_OP ||
                 p->op == IR_COPY_VALUE_OP || p->op == IR_MOVE_VALUE_OP ||
                 p->op == IR_BEGIN_BORROW_OP || p->op == IR_UNCHECKED_OWNERSHIP_OP) &&
                p->operand_count == 1 && p->result_count == 1 && p->results[0]) {
                if (!p->results[0]->uses || !all_uses_are_fp_two_fmul(e, p->results[0], size, depth + 1))
                    return false;
                seen += hits;
                continue;
            }
            if (p->op == IR_BUILTIN_OP && p->operand_count == 2 && p->result_count == 1 &&
                ir_find_builtin(p->at.text) == IR_BI_FMUL && p->operands[0] != p->operands[1]) {
                const char *want = size == 8 ? "FPIEEE64" : "FPIEEE32";
                const IrValue *res_v = p->results[0];
                if (v->ty && ty_is(v->ty, TY_BUILTIN) && sv_eq_cstr(v->ty->as.builtin, want) &&
                    res_v && res_v->ty && ty_is(res_v->ty, TY_BUILTIN) &&
                    sv_eq_cstr(res_v->ty->as.builtin, want)) {
                    seen += hits;
                    continue;
                }
            }
            return false;
        }
    }
    return seen == v->uses;
}

bool em_try_fold_literal_apply(EmFn *e, const IrInst *i) {
    uint32_t size = 0;
    uint64_t val = 0;
    bool is_fp = false;
    if (!e || !e->homes || !e->f || !decode_folded_literal(i, &size, &val, &is_fp)) return false;
    const IrValue *res = i->results[0];
    if (!res || res->is_addr || res->id >= e->f->value_count) return false;
    const EmHome *h = &e->homes[res->id];
    if (h->kind != EM_HOME_SLOT || h->size != size) return false;
    if (!res->uses) return em_ok(e);
    if (is_fp && (size == 4 || size == 8)) {
        uint64_t two_bits = (size == 8) ? UINT64_C(0x4000000000000000) : UINT64_C(0x40000000);
        uint64_t cmp_bits = (size == 8) ? val : (uint64_t)(uint32_t)val;
        if (cmp_bits == two_bits && all_uses_are_fp_two_fmul(e, res, size, 0))
            return em_ok(e);
        uint32_t imm8 = 0;
        bool has_imm8 = encode_fp_imm8(val, size, &imm8);
        int frh = em_fp_reg_of(e, res);
        if (frh) {
            if (!val) em_word(e, (size == 8 ? 0x9e6703e0u : 0x1e2703e0u) | (uint32_t)frh);
            else if (has_imm8) em_word(e, (size == 8 ? 0x1e601000u : 0x1e201000u) | (imm8 << 13) | (uint32_t)frh);
            else {
                em_const(e, 16, val);
                em_word(e, (size == 8 ? 0x9e670200u : 0x1e270200u) | (uint32_t)frh);
            }
            return em_ok(e);
        }
        if (has_imm8) {
            em_word(e, (size == 8 ? 0x1e601000u : 0x1e201000u) | (imm8 << 13)); /* fmov d0/s0, #imm8 */
            em_store_fp(e, 0, em_home(e, res), size);
            return em_ok(e);
        }
    }
    int rh = em_reg_of(e, res);
    if (rh) {
        uint64_t mask = em_regalloc_is_int1(e, res) ? 1u : (size >= 8 ? ~UINT64_C(0) : ((UINT64_C(1) << (size * 8)) - 1u));
        em_const(e, rh, val & mask);
        return em_ok(e);
    }
    if (val) em_const(e, 16, val);
    em_store(e, val ? 16 : 31, em_home(e, res), size);
    return em_ok(e);
}

static bool all_uses_are_folded_literal_inits(const EmFn *e, const IrValue *v) {
    if (!e || !e->f || !v || !v->uses || e->f->block_count > 64) return false;
    uint32_t seen = 0, total = 0;
    for (uint32_t b = 0; b < e->f->blocks.count; ++b) {
        const IrBlock *bb = e->f->blocks.items[b];
        if (!bb) continue;
        for (const IrInst *p = bb->first; p; p = p->next) {
            if (++total > 512) return false;
            uint32_t hits = 0;
            for (uint32_t k = 0; k < p->operand_count; ++k)
                if (p->operands[k] == v) hits++;
            if (!hits) continue;
            if (hits != 1 || p->op != IR_APPLY_OP || p->operands[1] != v || !em_can_fold_literal_apply(e, p))
                return false;
            seen += hits;
            if (seen == v->uses) return true;
        }
    }
    return seen == v->uses;
}

static bool wide_literal(EmFn *e, const IrInst *i) {
    if (!i->results[0]->uses || all_uses_are_folded_literal_inits(e, i->results[0])) return em_ok(e);
    uint32_t size = i->at.text.len / 16u * 8u + 16u;        /* a digit is less than four bits */
    uint8_t *bytes = ONE_NEW_N(e->cx->scratch, uint8_t, size);
    if (!decimal(i->at.text, bytes, size, false) || size >= 1u << 20)
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "invalid integer literal");
    unsigned sign = bytes[size - 1] >> 7;
    uint32_t bits = size * 8u - 1u;
    while (bits && (bytes[(bits - 1u) / 8u] >> ((bits - 1u) % 8u) & 1u) == sign) bits--;
    bits++;
    const char *symbol = pool_literal(e, sv_make((const char *)bytes, (bits + 63u) / 64u * 8u), POOL_WORDS);
    if (!symbol) return false;
    EmMem dest = em_home(e, i->results[0]);
    em_symbol(e, 16, symbol, true);
    em_store(e, 16, dest, 8);
    em_const(e, 16, (uint64_t)bits << 8 | sign);
    em_store(e, 16, em_at(dest, 8), 8);
    return em_ok(e);
}

static bool is_single_insn_const(uint64_t value) {
    unsigned zeros = 0, ones = 0;
    for (unsigned i = 0; i < 4; ++i) {
        uint16_t part = (uint16_t)(value >> (16 * i));
        zeros += part == 0;
        ones += part == UINT16_MAX;
    }
    if (zeros >= 3 || ones >= 3) return true;
    uint32_t imm;
    return encode_logical_imm64(value, &imm);
}

static bool is_fp_builtin(const IrValue *v) {
    return v && v->ty && ty_is(v->ty, TY_BUILTIN) && sv_starts_with_cstr(v->ty->as.builtin, "FPIEEE");
}

static bool is_trivial_fixed_lit(const EmFn *e, const Ty *t) {
    const TlInfo *info = tl_info(e->cx, t, e->f->generics);
    return info && info->is.known && info->fixed && info->is.trivial && info->size <= 64;
}

static bool safe_inter_op(const EmFn *e, const IrInst *p) {
    switch (p->op) {
    case IR_DEBUG_VALUE_OP: case IR_FIX_LIFETIME_OP:
    case IR_END_BORROW_OP: case IR_END_LIFETIME_OP: case IR_BIND_MEMORY_OP:
    case IR_INTEGER_LITERAL_OP: case IR_FLOAT_LITERAL_OP:
        return true;
    case IR_STRUCT_OP: case IR_TUPLE_OP:
    case IR_STRUCT_EXTRACT_OP: case IR_TUPLE_EXTRACT_OP:
    case IR_DESTRUCTURE_STRUCT_OP: case IR_DESTRUCTURE_TUPLE_OP:
    case IR_MOVE_VALUE_OP: case IR_BEGIN_BORROW_OP:
    case IR_UNCHECKED_OWNERSHIP_OP: case IR_MARK_DEPENDENCE_OP:
        for (uint32_t k = 0; k < p->operand_count; ++k)
            if (p->operands[k]->is_addr || !is_trivial_fixed_lit(e, p->operands[k]->ty)) return false;
        for (uint32_t k = 0; k < p->result_count; ++k)
            if (p->results[k]->is_addr || em_fp_reg_of(e, p->results[k]) ||
                !is_trivial_fixed_lit(e, p->results[k]->ty)) return false;
        return true;
    default:
        return false;
    }
}

/* True if `v` (a scalar power-of-2 literal in an EM_SYNC frame) is strictly
 * consumed by regcache-aware ops in the same basic block before any barrier,
 * branch, call, or address-escape that could clear cached frame slots. */
static bool literal_only_cached_use(const EmFn *e, const IrInst *lit, const IrValue *v, uint32_t size, bool fp) {
    if (!e || e->frame != EM_SYNC || !v || !v->uses) return false;
    if (size != 1 && size != 2 && size != 4 && size != 8) return false;
    if (e->plan && e->plan->dynamic_sp) return false;
    uint32_t seen = 0, steps = 0;
    for (const IrInst *p = lit->next; p && steps < 12; p = p->next, ++steps) {
        uint32_t hits = 0;
        for (uint32_t k = 0; k < p->operand_count; ++k)
            if (p->operands[k] == v) hits++;
        if (hits) {
            if (p->op == IR_STORE_OP) {
                if (fp || hits != 1 || p->operand_count < 2 || p->operands[0] != v || p->operands[1] == v ||
                    !is_trivial_fixed_lit(e, v->ty))
                    return false;
                return seen + hits == v->uses;
            }
            if (p->op == IR_COND_BR_OP || p->op == IR_SWITCH_VALUE_OP) {
                if (fp || hits != 1 || p->operand_count < 1 || p->operands[0] != v) return false;
                return seen + hits == v->uses;
            }
            if (p->op == IR_RETURN_OP) {
                if (fp || is_fp_builtin(v)) return false;
                return seen + hits == v->uses;
            }
            if (p->op == IR_BUILTIN_OP) {
                if (fp || is_fp_builtin(v)) return false;
                IrBuiltin id = ir_find_builtin(p->at.text);
                if (id < IR_BI_ADD || id > IR_BI_CMP ||
                    ir_builtins[id].who != IR_BI_EMIT || (ir_builtins[id].flags & IR_BIF_CALL))
                    return false;
                return seen + hits == v->uses;
            }
            if (!safe_inter_op(e, p)) return false;
            seen += hits;
            if (seen == v->uses) return true;
        } else {
            if (!safe_inter_op(e, p)) return false;
        }
    }
    return false;
}

bool em_op_integer_literal(EmFn *e, const IrInst *i) {
    const EmHome *h = literal_home(e, i);
    if (!h) return false;
    if (h->kind == EM_HOME_NONE || !i->results[0]->uses) return em_ok(e);
    const IrValue *v = i->results[0];
    const Ty *type = i->at.ty ? i->at.ty : v->ty;
    if (ty_is(type, TY_BUILTIN) && sv_eq_cstr(type->as.builtin, "IntLiteral")) return wide_literal(e, i);
    bool bit = ty_is(type, TY_BUILTIN) && sv_eq_cstr(type->as.builtin, "Int1");
    uint8_t small[16] = {0};
    uint8_t *bytes = h->size <= sizeof small ? small : ONE_NEW_N(e->cx->scratch, uint8_t, h->size);
    if (!decimal(i->at.text, bytes, h->size, bit))
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "invalid or out-of-range integer literal");
    if (h->size == 1 || h->size == 2 || h->size == 4 || h->size == 8) {
        uint64_t value = 0;
        for (uint32_t j = 0; j < h->size; ++j) value |= (uint64_t)bytes[j] << (8 * j);
        if (em_literal_all_inline_imm(e, i, v)) return em_ok(e);
        if (all_uses_are_folded_literal_inits(e, v)) return em_ok(e);
        int rh = em_reg_of(e, v);
        if (rh) {
            em_const(e, rh, bit ? (value & 1u) : value);
            return em_ok(e);
        }
        EmMem dest = em_home(e, v);
        if (h->size == 4 && (value >> 16) == 0xFFFFu) value = (uint64_t)(int64_t)(int32_t)value;
        if ((!value || is_single_insn_const(value)) &&
            literal_only_cached_use(e, i, v, h->size, is_fp_builtin(v)) &&
            em_regcache_virtual_const(e, dest, h->size, value))
            return em_ok(e);
        if (value) em_const(e, 16, value);
        em_store(e, value ? 16 : 31, dest, h->size);
        return em_ok(e);
    }
    EmMem dest = em_home(e, v);
    for (uint32_t pos = 0; pos < h->size;) {
        uint32_t left = h->size - pos;
        if (left >= 16 && em_pair_ok(em_at(dest, pos))) {
            bool all_zero = true;
            for (uint32_t j = 0; j < 16; ++j)
                if (bytes[pos + j]) { all_zero = false; break; }
            if (all_zero) {
                EmMem dm = em_at(dest, pos);
                em_regcache_emit_store_word(e, dm, 16, em_pair_word(0xa9000000u, 31, 31, dm));
                em_regcache_did_store(e, 31, dm, 8);
                em_regcache_did_store(e, 31, em_at(dm, 8), 8);
                pos += 16;
                continue;
            }
        }
        uint32_t n = left >= 8 ? 8 : left >= 4 ? 4 : left >= 2 ? 2 : 1;
        uint64_t value = 0;
        for (uint32_t j = 0; j < n; ++j) value |= (uint64_t)bytes[pos + j] << (8 * j);
        if (n == 4 && (value >> 16) == 0xFFFFu) value = (uint64_t)(int64_t)(int32_t)value;
        if (value) em_const(e, 16, value);
        em_store(e, value ? 16 : 31, em_at(dest, pos), n);
        pos += n;
    }
    return em_ok(e);
}

/* Encode an IEEE-754 Float (32-bit) or Double (64-bit) constant as an ARM64
 * scalar FMOV #imm8 immediate. Returns false for -0.0, NaNs, infinities, and
 * values outside the 8-bit FP immediate range so exact bit patterns stay intact. */
static bool encode_fp_imm8(uint64_t bits, uint32_t size, uint32_t *imm8_out) {
    if (size == 8) {
        if ((bits & ((UINT64_C(1) << 48) - 1u)) != 0u) return false;
        uint32_t sign = (uint32_t)(bits >> 63) & 1u;
        uint32_t exp = (uint32_t)(bits >> 52) & 0x7ffu;
        uint32_t exp_hi = exp >> 2;
        if (exp_hi != 0x0ffu && exp_hi != 0x100u) return false;
        uint32_t b = (exp_hi == 0x0ffu) ? 1u : 0u;
        uint32_t cd = exp & 3u;
        uint32_t efgh = (uint32_t)(bits >> 48) & 0xfu;
        *imm8_out = (sign << 7) | (b << 6) | (cd << 4) | efgh;
        return true;
    }
    if (size == 4) {
        uint32_t b32 = (uint32_t)bits;
        if ((b32 & ((1u << 19) - 1u)) != 0u) return false;
        uint32_t sign = (b32 >> 31) & 1u;
        uint32_t exp = (b32 >> 23) & 0xffu;
        uint32_t exp_hi = exp >> 2;
        if (exp_hi != 0x1fu && exp_hi != 0x20u) return false;
        uint32_t b = (exp_hi == 0x1fu) ? 1u : 0u;
        uint32_t cd = exp & 3u;
        uint32_t efgh = (b32 >> 19) & 0xfu;
        *imm8_out = (sign << 7) | (b << 6) | (cd << 4) | efgh;
        return true;
    }
    return false;
}

bool em_op_float_literal(EmFn *e, const IrInst *i) {
    const EmHome *h = literal_home(e, i);
    if (!h) return false;
    if (h->kind == EM_HOME_NONE || !i->results[0]->uses) return em_ok(e);
    if (h->size != 2 && h->size != 4 && h->size != 8)
        return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, i, "unsupported floating literal width");
    /* Preserve the exact bits of NaNs and signed zero. */
    uint64_t bits = i->at.number;
    if (h->size == 4 && (bits >> 16) == 0xFFFFu) bits = (uint64_t)(int64_t)(int32_t)bits;
    if (all_uses_are_folded_literal_inits(e, i->results[0])) return em_ok(e);
    if (h->size == 4 || h->size == 8) {
        uint64_t two_bits = (h->size == 8) ? UINT64_C(0x4000000000000000) : UINT64_C(0x40000000);
        uint64_t cmp_bits = (h->size == 8) ? bits : (uint64_t)(uint32_t)bits;
        if (cmp_bits == two_bits && all_uses_are_fp_two_fmul(e, i->results[0], h->size, 0))
            return em_ok(e);
    }
    uint32_t imm8 = 0;
    bool has_imm8 = (h->size == 4 || h->size == 8) && encode_fp_imm8(bits, h->size, &imm8);
    int frh = em_fp_reg_of(e, i->results[0]);
    if (frh && (h->size == 4 || h->size == 8)) {
        if (!bits) {
            em_word(e, (h->size == 8 ? 0x9e6703e0u : 0x1e2703e0u) | (uint32_t)frh);
        } else if (has_imm8) {
            em_word(e, (h->size == 8 ? 0x1e601000u : 0x1e201000u) | (imm8 << 13) | (uint32_t)frh);
        } else {
            em_const(e, 16, bits);
            em_word(e, (h->size == 8 ? 0x9e670200u : 0x1e270200u) | (uint32_t)frh);
        }
        return em_ok(e);
    }
    if ((!bits || is_single_insn_const(bits)) &&
        literal_only_cached_use(e, i, i->results[0], h->size, true) &&
        em_regcache_virtual_const(e, em_home(e, i->results[0]), h->size, bits))
        return em_ok(e);
    if (has_imm8) {
        em_word(e, (h->size == 8 ? 0x1e601000u : 0x1e201000u) | (imm8 << 13)); /* fmov d0/s0, #imm8 */
        em_store_fp(e, 0, em_home(e, i->results[0]), h->size);
        return em_ok(e);
    }
    em_const(e, 16, bits);
    em_put(e, 16, i->results[0]);
    return em_ok(e);
}

/* Keep symbol indices, not pointers into the growable section or into a
 * function's scratch arena. The emitted bytes are the keys of the pool. */
typedef struct EmLiteral {
    struct EmLiteral *next;
    uint64_t hash;
    uint32_t length;
    IrStrKind kind;
    int sym;
} EmLiteral;

struct EmConstPool {
    EmLiteral **buckets;
    size_t capacity, count, serial;
};

static void grow_pool(Arena *a, struct EmConstPool *p) {
    size_t n = p->capacity ? 2 * p->capacity : 16;
    EmLiteral **buckets = ONE_NEW_N(a, EmLiteral *, n);
    for (size_t k = 0; k < p->capacity; ++k) {
        for (EmLiteral *entry = p->buckets[k], *next; entry; entry = next) {
            next = entry->next;
            size_t slot = entry->hash & (n - 1);
            entry->next = buckets[slot];
            buckets[slot] = entry;
        }
    }
    p->capacity = n;
    p->buckets = buckets;
}

static const char *pool_literal(EmFn *e, StrView bytes, IrStrKind kind) {
    EmModule *em = e->em;
    MeBuilder *m = em->me;
    Arena *a = e->cx->arena;
    if (!em->strings) em->strings = ONE_NEW(a, struct EmConstPool);
    struct EmConstPool *p = em->strings;
    if (p->count == p->capacity) grow_pool(a, p);

    bool terminated = kind < IR_STR_BYTES;
    bool cstring = terminated;
    uint64_t hash = UINT64_C(14695981039346656037) ^ kind;
    for (uint32_t k = 0; k < bytes.len; ++k) {
        uint8_t c = (uint8_t)bytes.ptr[k];
        if (!c) cstring = false;
        hash = (hash ^ c) * UINT64_C(1099511628211);
    }
    EmLiteral **slot = &p->buckets[hash & (p->capacity - 1)];
    for (EmLiteral *it = *slot; it; it = it->next) {
        if (it->hash != hash || it->kind != kind || it->length != bytes.len) continue;
        const MeSym *s = &m->syms[it->sym];
        if (!bytes.len || !memcmp(m->secs[s->sec_idx].data + s->sec_off, bytes.ptr, bytes.len))
            return s->name + 1;
    }

    /* A linker may split and merge a cstring section at any NUL. Keep
     * embedded NULs together, including those in a terminated literal. */
    int si = !cstring ? em->cg->secs.text_const
           : kind == IR_STR_LOG ? me_sec(m, "__TEXT", "__oslogstring", 0, S_CSTRING_LITERALS) : em->cg->secs.cstring;
    MeSec *section = me_section(m, si);
    if (!section || section->is_zerofill || si == em->cg->secs.text) {
        me_fail(m, "invalid literal section");
        return NULL;
    }
    const char *name;
    do {
        name = one_printf(e->cx->scratch, "_l_one.str.%zu", p->serial++);
    } while (me_find_sym(m, name) >= 0);
    uint32_t start;
    if (!em_define_symbol(em, e->f->loc, name, IR_PRIVATE, si, kind == POOL_WORDS ? 3 : 0, &start)) return NULL;
    int sym = me_find_sym(m, name);
    if (bytes.len) me_emit(m, si, bytes.ptr, bytes.len);
    /* Even an empty raw buffer needs an address inside its own atom. */
    if (terminated || !bytes.len) me_emit(m, si, NULL, 1);
    if (!me_ok(m) || !em_range(em, (EmRange){.kind = EM_RANGE_DATA, .section = si,
            .start = start, .end = (uint32_t)section->len, .symbol = name})) return NULL;
    EmLiteral *entry = ONE_NEW(a, EmLiteral);
    *entry = (EmLiteral){.next = *slot, .hash = hash, .length = bytes.len, .kind = kind, .sym = sym};
    *slot = entry;
    ++p->count;
    return m->syms[sym].name + 1;
}

bool em_op_string_literal(EmFn *e, const IrInst *i) {
    if (i->at.number == IR_STR_OBJC_SELECTOR)
        return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_OBJC_CALLS, i, "selector reference required");
    if (!one_use(e->cx, ONE_EMIT, ONE_CAP_STRINGS, i->loc)) return false;
    if (i->at.number > IR_STR_BYTES || (!i->at.text.ptr && i->at.text.len))
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_STRINGS, i, "invalid string literal");
    const EmHome *h = literal_home(e, i);
    if (!h) return false;
    if (h->kind == EM_HOME_NONE || !i->results[0]->uses) return em_ok(e);
    const Ty *ty = i->results[0]->ty;
    if (h->size != 8 || !ty_is(ty, TY_BUILTIN) || !sv_eq_cstr(ty->as.builtin, "RawPointer"))
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_STRINGS, i, "expected a raw pointer literal");
    const char *symbol = pool_literal(e, i->at.text, (IrStrKind)i->at.number);
    if (!symbol) return false;
    em_symbol(e, 9, symbol, true);
    em_put(e, 9, i->results[0]);
    return em_ok(e);
}
