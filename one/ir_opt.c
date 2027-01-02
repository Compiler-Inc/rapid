/*
 * ir_opt.c: ownership-preserving canonical IR optimization passes.
 *
 * Baseline (-Onone) cleanup sub-passes (IR_OPT_ALL_NONE):
 *   1. IR_OPT_FORWARD_NOOPS: forward pure identity casts, trivial copies/borrows,
 *      and exact-match moves (and drop trivial end_borrow ops).
 *   2. IR_OPT_CSE_PURE: intra-block CSE for pure side-effect-free ops (literals,
 *      metatypes, function_ref, struct/tuple/ref element addresses).
 *   3. IR_OPT_DCE_PURE: iterated worklist dead-code elimination for unused pure
 *      instructions whose results carry no ownership and are not debug-pinned.
 *
 * Optimizing (-O / -Osize) sub-passes (IR_OPT_ALL_OPT):
 *   4. IR_OPT_CONST_FOLD: scalar integer constant folding & algebraic identities
 *      on IR_BUILTIN_OP (preserving overflow/trap semantics — never folds away a
 *      trapping op or cond_fail(1)), trivial struct/tuple extract forwarding,
 *      select_enum folding on known enum constructors, and cond_fail(0) removal.
 *   5. IR_OPT_CFG_FOLD: constant cond_br folding, same-target cond_br folding,
 *      and unreachable block cleanup (preserving ARC/cleanup balance & scopes).
 *   6. IR_OPT_STACK_FWD_DSE: intra-block store-to-load forwarding & dead-store
 *      elimination on provably non-escaping trivial alloc_stack slots, stopping
 *      cleanly at calls and unknown memory ops, plus dead alloc/dealloc cleanup.
 *   7. IR_OPT_COPY_THREAD: jump threading through empty br-only forwarder blocks
 *      (zero-arg and 1-to-1 parameter pass-through) with unreachable cleanup.
 */
#include "ir_opt.h"
#include "ir_opt_inlinable.h"
#include "ir_effects.h"
#include "ir_join.h"
#include "ir_opt_arc.h"
#include "ir_opt_array.h"
#include "ir_opt_cfg.h"
#include "ir_opt_ipo.h"
#include "ir_opt_loop.h"
#include "ir_opt_loop_fp.h"
#include "ir_opt_mem.h"
#include "ir_opt_scalar.h"
#include "ir_opt_spec.h"
#include "ir_opt_utf8.h"
#include "ir_sequence.h"
#include "tl.h"

#include <stdio.h>
#include <string.h>

typedef ONE_VEC(IrInst *) InstVec;

static uint64_t mix64(uint64_t h, uint64_t v) {
    h = (h ^ v) * UINT64_C(0x9e3779b97f4a7c15);
    return h ^ (h >> 29);
}

static uint64_t hash_sv(uint64_t h, StrView s) {
    h = mix64(h, s.len);
    for (uint32_t i = 0; i < s.len; i++) h = (h ^ (uint8_t)s.ptr[i]) * UINT64_C(1099511628211);
    return h;
}

static uint32_t next_pow2(uint32_t n) {
    uint32_t p = 16;
    while (p < n) p <<= 1;
    return p;
}

static IrValue *resolve_by(IrValue *v, IrValue *const *by, uint32_t max_id) {
    for (uint32_t steps = 0; steps < max_id && v->id < max_id && by[v->id] && by[v->id] != v; steps++)
        v = by[v->id];
    return v;
}

static bool sv_same(StrView a, StrView b) {
    return a.len == b.len && (a.len == 0 || memcmp(a.ptr, b.ptr, a.len) == 0);
}

static bool keep_debug_scopes(const IrModule *m) {
    return m && m->cx && m->cx->options && m->cx->options->debug_variables;
}

static bool *build_scope_pinned_values(const IrFunc *f, Arena *arena) {
    bool *pinned = ONE_NEW_N(arena, bool, f->value_count ? f->value_count : 1);
    for (uint32_t s = 0; s < f->scopes.count; s++) {
        const IrValue *v = f->scopes.items[s]->value;
        if (v && v->id < f->value_count) pinned[v->id] = true;
    }
    return pinned;
}

static bool *build_scope_pinned_blocks(const IrFunc *f, Arena *arena) {
    bool *pinned = ONE_NEW_N(arena, bool, f->block_count ? f->block_count : 1);
    for (uint32_t s = 0; s < f->scopes.count; s++) {
        const IrValue *v = f->scopes.items[s]->value;
        if (!v) continue;
        const IrBlock *b = v->def ? v->def->block : v->block;
        if (b && b->id < f->block_count) pinned[b->id] = true;
    }
    return pinned;
}

/* Dynamic replacement collector safe when new instructions grow f->value_count. */
typedef struct ReplPair {
    IrValue *old_v;
    IrValue *new_v;
} ReplPair;

typedef struct ReplList {
    ONE_VEC(ReplPair) pairs;
} ReplList;

static void repl_add(Arena *arena, ReplList *rl, IrValue *old_v, IrValue *new_v) {
    if (!old_v || !new_v || old_v == new_v) return;
    *ONE_PUSH(arena, &rl->pairs) = (ReplPair){.old_v = old_v, .new_v = new_v};
}

static bool repl_apply(IrFunc *f, Arena *arena, const ReplList *rl) {
    if (!rl->pairs.count) return false;
    uint32_t vc = f->value_count;
    IrValue **by = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
    for (uint32_t k = 0; k < rl->pairs.count; k++) {
        IrValue *o = rl->pairs.items[k].old_v;
        IrValue *n = rl->pairs.items[k].new_v;
        if (o->id < vc && n != o) by[o->id] = n;
    }
    ir_replace_uses(f, by);
    return true;
}

/* ---- Sub-pass 1: identity casts & redundant copies ---- */

static bool is_noop_builtin(const IrInst *i) {
    if (i->op != IR_BUILTIN_OP || i->result_count != 1 || i->operand_count < 1) return false;
    const IrValue *r = i->results[0], *x = i->operands[0];
    if (r->is_addr || x->is_addr || r->own != IR_NONE || x->own != IR_NONE || r->ty != x->ty) return false;
    IrBuiltin id = ir_find_builtin(i->at.text);
    switch (id) {
    case IR_BI_BITCAST:
    case IR_BI_TRUNC: case IR_BI_SEXT: case IR_BI_ZEXT:
    case IR_BI_TRUNC_OR: case IR_BI_SEXT_OR: case IR_BI_ZEXT_OR:
    case IR_BI_ASSUME_NONNEG:
        return i->operand_count == 1;
    case IR_BI_ASSUME_ALIGN:
    case IR_BI_EXPECT:
        return i->operand_count == 2 && !i->operands[1]->is_addr && i->operands[1]->own == IR_NONE;
    default:
        return false;
    }
}

static bool is_noop_forward(const IrInst *i, bool has_load_borrow) {
    if (i->op == IR_BUILTIN_OP) return is_noop_builtin(i);
    if (i->result_count != 1 || i->operand_count != 1) return false;
    const IrValue *r = i->results[0], *x = i->operands[0];
    if (r == x || r->ty != x->ty || r->is_addr != x->is_addr || r->own != x->own) return false;
    switch (i->op) {
    case IR_COPY_VALUE_OP:
    case IR_BEGIN_BORROW_OP:
    case IR_UNCHECKED_OWNERSHIP_OP:
    case IR_UNCHECKED_BITCAST_OP:
        return !r->is_addr && r->own == IR_NONE;
    case IR_MOVE_VALUE_OP:
        return !r->is_addr && (r->own == IR_NONE || r->own == IR_OWNED);
    case IR_UPCAST_OP:
    case IR_UNCHECKED_REF_CAST_OP:
    case IR_VALUE_CAST_OP:
    case IR_CONVERT_FUNCTION_OP:
        return !r->is_addr && (r->own == IR_NONE || r->own == IR_OWNED || r->own == IR_GUARANTEED);
    case IR_UNCHECKED_ADDR_CAST_OP:
        return r->is_addr && !has_load_borrow;
    default:
        return false;
    }
}

static bool is_trivial_end_borrow(const IrInst *i) {
    return i->op == IR_END_BORROW_OP && i->result_count == 0 && i->operand_count == 1 &&
           !i->operands[0]->is_addr && i->operands[0]->own == IR_NONE;
}

static bool forward_noops(IrFunc *f, Arena *arena, IrBlock *const *order, uint32_t block_count,
                          bool has_load_borrow) {
    uint32_t vc = f->value_count;
    IrValue **by = ONE_NEW_N(arena, IrValue *, vc);
    ONE_VEC(IrInst *) dead = {0};
    bool any_by = false;

    for (uint32_t b = 0; b < block_count; b++) {
        for (IrInst *i = order[b]->first; i; i = i->next) {
            if (is_trivial_end_borrow(i)) {
                *ONE_PUSH(arena, &dead) = i;
                continue;
            }
            if (!is_noop_forward(i, has_load_borrow)) continue;
            IrValue *r = i->results[0];
            IrValue *x = resolve_by(i->operands[0], by, vc);
            if (x == r) continue;
            by[r->id] = x;
            *ONE_PUSH(arena, &dead) = i;
            any_by = true;
        }
    }
    if (any_by) ir_replace_uses(f, by);
    for (uint32_t k = 0; k < dead.count; k++) ir_remove(dead.items[k]);
    return any_by || dead.count != 0;
}

/* ---- Sub-pass 2: intra-block pure CSE ---- */

typedef struct CseEntry {
    const IrInst *inst;
    IrValue *op0;       /* resolved operand 0 for unary address ops */
    uint64_t hash;
    uint32_t gen;
} CseEntry;

static bool is_cse_candidate(const IrInst *i, bool has_load_borrow) {
    if (i->result_count != 1) return false;
    const IrValue *r = i->results[0];
    if (r->own != IR_NONE) return false;
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_STRING_LITERAL_OP:
    case IR_METATYPE_OP:
    case IR_FUNCTION_REF_OP:
        return i->operand_count == 0 && !r->is_addr;
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_TUPLE_ELEMENT_ADDR_OP:
        return i->operand_count == 1 && r->is_addr;
    case IR_REF_ELEMENT_ADDR_OP:
        return !has_load_borrow && i->operand_count == 1 && r->is_addr;
    default:
        return false;
    }
}

static uint64_t cse_hash(const IrInst *i, const IrValue *op0) {
    uint64_t h = mix64(UINT64_C(0x517cc1b727220a95), (uint64_t)i->op);
    h = mix64(h, (uint64_t)(uintptr_t)i->results[0]->ty);
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP:
        h = mix64(h, (uint64_t)(uintptr_t)i->at.ty);
        return hash_sv(h, i->at.text);
    case IR_FLOAT_LITERAL_OP:
        h = mix64(h, (uint64_t)(uintptr_t)i->at.ty);
        return mix64(h, i->at.number);
    case IR_STRING_LITERAL_OP:
        h = mix64(h, i->at.number);
        return hash_sv(h, i->at.text);
    case IR_METATYPE_OP:
        h = mix64(h, (uint64_t)(uintptr_t)i->at.ty);
        return mix64(h, i->at.number);
    case IR_FUNCTION_REF_OP:
        return mix64(h, (uint64_t)(uintptr_t)i->at.func);
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_REF_ELEMENT_ADDR_OP:
        h = mix64(h, (uint64_t)(uintptr_t)op0);
        return mix64(h, (uint64_t)(uintptr_t)i->at.decl);
    case IR_TUPLE_ELEMENT_ADDR_OP:
        h = mix64(h, (uint64_t)(uintptr_t)op0);
        return mix64(h, i->at.index);
    default:
        return h;
    }
}

static bool cse_same(const IrInst *a, const IrValue *a_op0, const IrInst *b, const IrValue *b_op0) {
    if (a->op != b->op || a->results[0]->ty != b->results[0]->ty) return false;
    switch (a->op) {
    case IR_INTEGER_LITERAL_OP:
        return a->at.ty == b->at.ty && sv_same(a->at.text, b->at.text);
    case IR_FLOAT_LITERAL_OP:
        return a->at.ty == b->at.ty && a->at.number == b->at.number;
    case IR_STRING_LITERAL_OP:
        return a->at.number == b->at.number && sv_same(a->at.text, b->at.text);
    case IR_METATYPE_OP:
        return a->at.ty == b->at.ty && a->at.number == b->at.number;
    case IR_FUNCTION_REF_OP:
        return a->at.func == b->at.func;
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_REF_ELEMENT_ADDR_OP:
        return a_op0 == b_op0 && a->at.decl == b->at.decl;
    case IR_TUPLE_ELEMENT_ADDR_OP:
        return a_op0 == b_op0 && a->at.index == b->at.index;
    default:
        return false;
    }
}

static bool cse_blocks(IrFunc *f, Arena *arena, IrBlock *const *order, uint32_t block_count,
                       bool has_load_borrow) {
    uint32_t vc = f->value_count;
    uint32_t max_insts = 0;
    for (uint32_t b = 0; b < block_count; b++) {
        uint32_t n = 0;
        for (IrInst *i = order[b]->first; i; i = i->next)
            if (is_cse_candidate(i, has_load_borrow)) n++;
        if (n > max_insts) max_insts = n;
    }
    if (max_insts < 2) return false;

    uint32_t cap = next_pow2(max_insts * 2);
    uint32_t mask = cap - 1;
    CseEntry *tab = ONE_NEW_N(arena, CseEntry, cap);
    IrValue **by = ONE_NEW_N(arena, IrValue *, vc);
    ONE_VEC(IrInst *) dead = {0};
    uint32_t gen = 0;

    for (uint32_t b = 0; b < block_count; b++) {
        gen++;
        for (IrInst *i = order[b]->first; i; i = i->next) {
            if (!is_cse_candidate(i, has_load_borrow)) continue;
            IrValue *op0 = i->operand_count ? resolve_by(i->operands[0], by, vc) : NULL;
            uint64_t h = cse_hash(i, op0);
            uint32_t slot = (uint32_t)h & mask;
            const IrInst *hit = NULL;
            for (; tab[slot].gen == gen; slot = (slot + 1) & mask) {
                if (tab[slot].hash == h && cse_same(tab[slot].inst, tab[slot].op0, i, op0)) {
                    hit = tab[slot].inst;
                    break;
                }
            }
            if (hit) {
                by[i->results[0]->id] = hit->results[0];
                *ONE_PUSH(arena, &dead) = i;
            } else {
                tab[slot] = (CseEntry){.inst = i, .op0 = op0, .hash = h, .gen = gen};
            }
        }
    }
    if (!dead.count) return false;
    ir_replace_uses(f, by);
    for (uint32_t k = 0; k < dead.count; k++) ir_remove(dead.items[k]);
    return true;
}

/* ---- Sub-pass 3: dead pure instruction elimination ---- */

static bool is_pure_builtin(const IrInst *i) {
    if (i->op != IR_BUILTIN_OP || i->result_count < 1) return false;
    for (uint32_t n = 0; n < i->operand_count; n++)
        if (i->operands[n]->is_addr || i->operands[n]->own != IR_NONE) return false;
    IrBuiltin id = ir_find_builtin(i->at.text);
    switch (id) {
    case IR_BI_ADD: case IR_BI_SUB: case IR_BI_MUL:
    case IR_BI_AND: case IR_BI_OR: case IR_BI_XOR:
    case IR_BI_SHL: case IR_BI_ASHR: case IR_BI_LSHR:
    case IR_BI_SADD_O: case IR_BI_UADD_O:
    case IR_BI_SSUB_O: case IR_BI_USUB_O:
    case IR_BI_SMUL_O: case IR_BI_UMUL_O:
    case IR_BI_CMP: case IR_BI_FCMP:
    case IR_BI_FADD: case IR_BI_FSUB: case IR_BI_FMUL: case IR_BI_FDIV: case IR_BI_FNEG:
    case IR_BI_FP_ABS:
    case IR_BI_TRUNC: case IR_BI_SEXT: case IR_BI_ZEXT:
    case IR_BI_TRUNC_OR: case IR_BI_SEXT_OR: case IR_BI_ZEXT_OR:
    case IR_BI_BITCAST: case IR_BI_PTR_TO_INT: case IR_BI_INT_TO_PTR:
    case IR_BI_FPEXT: case IR_BI_FPTRUNC:
    case IR_BI_FP_TO_SI: case IR_BI_FP_TO_UI:
    case IR_BI_SI_TO_FP: case IR_BI_UI_TO_FP:
    case IR_BI_S_TO_S: case IR_BI_S_TO_U:
    case IR_BI_WORD_AT: case IR_BI_IS_NEGATIVE: case IR_BI_BIT_WIDTH:
    case IR_BI_CTLZ: case IR_BI_CTTZ: case IR_BI_CTPOP: case IR_BI_BSWAP:
    case IR_BI_ZERO: case IR_BI_IS_CONSTANT:
    case IR_BI_ASSUME_NONNEG: case IR_BI_ASSUME_ALIGN: case IR_BI_EXPECT:
    case IR_BI_VEC_GET: case IR_BI_VEC_SET: case IR_BI_VEC_SHUFFLE:
    case IR_BI_IS_SAME: case IR_BI_IS_CONCRETE: case IR_BI_ASSERT_CONFIG:
        return true;
    default:
        return false;
    }
}

static bool is_removable_pure(const IrInst *i) {
    if (!i || !i->block || i->result_count == 0) return false;
    if ((i->op == IR_STRUCT_EXTRACT_OP || i->op == IR_TUPLE_EXTRACT_OP) &&
        i->results[0]->own == IR_GUARANTEED && i->operands[0]->own == IR_GUARANTEED)
        return true;
    for (uint32_t r = 0; r < i->result_count; r++)
        if (i->results[r]->own != IR_NONE) return false;
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_STRING_LITERAL_OP:
    case IR_FUNCTION_REF_OP:
    case IR_METATYPE_OP:
    case IR_WITNESS_METHOD_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_TUPLE_ELEMENT_ADDR_OP:
    case IR_REF_ELEMENT_ADDR_OP:
    case IR_REF_TO_RAW_POINTER_OP:
    case IR_INDEX_RAW_POINTER_OP:
    case IR_ADDRESS_TO_POINTER_OP:
    case IR_POINTER_TO_ADDRESS_OP:
    case IR_INDEX_ADDR_OP:
    case IR_STRUCT_OP:
    case IR_TUPLE_OP:
    case IR_ENUM_OP:
    case IR_SELECT_ENUM_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_UPCAST_OP:
    case IR_UNCHECKED_REF_CAST_OP:
    case IR_UNCHECKED_ADDR_CAST_OP:
    case IR_UNCHECKED_BITCAST_OP:
    case IR_VALUE_CAST_OP:
    case IR_CONVERT_FUNCTION_OP:
    case IR_COPY_VALUE_OP:
        return true;
    case IR_BUILTIN_OP:
        return is_pure_builtin(i);
    default:
        return false;
    }
}

static bool is_dead_pure(const IrInst *i, const bool *pinned, uint32_t pinned_cap) {
    if (!is_removable_pure(i)) return false;
    for (uint32_t r = 0; r < i->result_count; r++) {
        const IrValue *v = i->results[r];
        if (v->uses != 0) return false;
        if (v->id < pinned_cap && pinned[v->id]) return false;
    }
    return true;
}

static bool dce_pure(IrFunc *f, Arena *arena, IrBlock *const *order, uint32_t block_count) {
    uint32_t pinned_cap = f->value_count;
    bool *pinned = build_scope_pinned_values(f, arena);
    ONE_VEC(IrInst *) work = {0};
    ONE_VEC(IrInst *) ops = {0};
    bool changed = false;
    for (uint32_t b = 0; b < block_count; b++) {
        for (IrInst *i = order[b]->first; i; i = i->next) {
            if (is_dead_pure(i, pinned, pinned_cap)) *ONE_PUSH(arena, &work) = i;
        }
    }
    while (work.count) {
        IrInst *i = work.items[--work.count];
        if (!is_dead_pure(i, pinned, pinned_cap)) continue;
        ops.count = 0;
        for (uint32_t n = 0; n < i->operand_count; n++) {
            IrInst *def = i->operands[n]->def;
            if (def && def->block && is_removable_pure(def)) *ONE_PUSH(arena, &ops) = def;
        }
        ir_remove(i);
        changed = true;
        for (uint32_t k = 0; k < ops.count; k++) {
            if (is_dead_pure(ops.items[k], pinned, pinned_cap)) *ONE_PUSH(arena, &work) = ops.items[k];
        }
    }
    return changed;
}

/* ---- Sub-pass 4: constant folding & algebraic simplification ---- */

static uint64_t width_mask(uint32_t bits) {
    return bits >= 64 ? ~UINT64_C(0) : ((UINT64_C(1) << bits) - 1u);
}

static uint64_t sign_ext(uint64_t v, uint32_t bits) {
    v &= width_mask(bits);
    if (bits >= 64) return v;
    uint64_t sign = UINT64_C(1) << (bits - 1u);
    return (v ^ sign) - sign;
}

static bool scalar_int_bits(const Ty *ty, uint32_t *bits_out) {
    if (!ty || ty->kind != TY_BUILTIN) return false;
    StrView name = ty->as.builtin;
    if (sv_eq_cstr(name, "Word")) {
        *bits_out = 64;
        return true;
    }
    if (!sv_starts_with_cstr(name, "Int") || name.len <= 3) return false;
    uint32_t bits = 0;
    for (uint32_t k = 3; k < name.len; k++) {
        unsigned d = (unsigned)(name.ptr[k] - '0');
        if (d > 9u) return false;
        bits = bits * 10u + d;
        if (bits > 64u) return false;
    }
    if (!bits) return false;
    *bits_out = bits;
    return true;
}

static bool literal_magnitude(const IrValue *v, uint64_t *magnitude, bool *negative) {
    if (!v || v->is_addr || v->own != IR_NONE || !v->def || v->def->op != IR_INTEGER_LITERAL_OP) return false;
    StrView s = v->def->at.text;
    if (!s.ptr || !s.len) return false;
    bool neg = s.ptr[0] == '-';
    uint32_t pos = (neg || s.ptr[0] == '+') ? 1u : 0u;
    if (pos == s.len) return false;
    uint64_t val = 0;
    for (uint32_t k = pos; k < s.len; k++) {
        unsigned d = (unsigned)(s.ptr[k] - '0');
        if (d > 9u || val > (UINT64_MAX - d) / 10u) return false;
        val = val * 10u + d;
    }
    *negative = neg && val != 0;
    *magnitude = val;
    return true;
}

/* Parses an IR_INTEGER_LITERAL_OP of scalar width 1..64 bits into its masked
 * two's-complement bit pattern. */
bool ir_opt_integer_literal(const IrValue *v, uint64_t *val_out, uint32_t *bits_out) {
    uint32_t bits;
    uint64_t val;
    bool neg;
    if (!v || !scalar_int_bits(v->ty, &bits) || !literal_magnitude(v, &val, &neg)) return false;
    uint64_t mask = width_mask(bits);
    if (neg) {
        if (val) {
            if (bits == 1) {
                if (val != 1u) return false;
                val = 1u;
            } else if (bits < 64) {
                if (val > (UINT64_C(1) << (bits - 1u))) return false;
                val = (0u - val) & mask;
            } else {
                if (val > (UINT64_C(1) << 63)) return false;
                val = 0u - val;
            }
        }
    } else if (bits < 64 && (val & ~mask) != 0) {
        return false;
    }
    *val_out = val & mask;
    if (bits_out) *bits_out = bits;
    return true;
}

static IrValue *emit_int_const(IrFunc *f, IrInst *before, const Ty *ty, uint32_t bits, uint64_t val) {
    char buf[32];
    int len = snprintf(buf, sizeof buf, "%llu", (unsigned long long)(val & width_mask(bits)));
    if (len <= 0) return NULL;
    StrView text = arena_copy_sv(f->module->cx->arena, sv_make(buf, (uint32_t)len));
    IrInst *lit = ir_insert_before(before, IR_INTEGER_LITERAL_OP, NULL, 0,
                                   &(IrAttrs){.ty = ty, .text = text}, NULL, 0);
    return lit && lit->result_count == 1 ? lit->results[0] : NULL;
}

static bool eval_cmp(StrView text, uint64_t a, uint64_t b, uint32_t bits, uint64_t *out) {
    if (!sv_starts_with_cstr(text, "cmp_")) return false;
    StrView rest = sv_make(text.ptr + 4, text.len - 4);
    uint32_t ulen = 0;
    while (ulen < rest.len && rest.ptr[ulen] != '_') ulen++;
    StrView pred = sv_make(rest.ptr, ulen);
    uint64_t mask = width_mask(bits);
    uint64_t ua = a & mask, ub = b & mask;
    int64_t sa = (int64_t)sign_ext(a, bits), sb = (int64_t)sign_ext(b, bits);
    if (sv_eq_cstr(pred, "eq"))  { *out = ua == ub; return true; }
    if (sv_eq_cstr(pred, "ne"))  { *out = ua != ub; return true; }
    if (sv_eq_cstr(pred, "slt")) { *out = sa <  sb; return true; }
    if (sv_eq_cstr(pred, "sle")) { *out = sa <= sb; return true; }
    if (sv_eq_cstr(pred, "sgt")) { *out = sa >  sb; return true; }
    if (sv_eq_cstr(pred, "sge")) { *out = sa >= sb; return true; }
    if (sv_eq_cstr(pred, "ult")) { *out = ua <  ub; return true; }
    if (sv_eq_cstr(pred, "ule")) { *out = ua <= ub; return true; }
    if (sv_eq_cstr(pred, "ugt")) { *out = ua >  ub; return true; }
    if (sv_eq_cstr(pred, "uge")) { *out = ua >= ub; return true; }
    return false;
}

static bool eval_cmp_reflexive(StrView text, uint64_t *out) {
    if (!sv_starts_with_cstr(text, "cmp_")) return false;
    StrView rest = sv_make(text.ptr + 4, text.len - 4);
    uint32_t ulen = 0;
    while (ulen < rest.len && rest.ptr[ulen] != '_') ulen++;
    StrView pred = sv_make(rest.ptr, ulen);
    if (sv_eq_cstr(pred, "eq") || sv_eq_cstr(pred, "sle") || sv_eq_cstr(pred, "sge") ||
        sv_eq_cstr(pred, "ule") || sv_eq_cstr(pred, "uge")) {
        *out = 1;
        return true;
    }
    if (sv_eq_cstr(pred, "ne") || sv_eq_cstr(pred, "slt") || sv_eq_cstr(pred, "sgt") ||
        sv_eq_cstr(pred, "ult") || sv_eq_cstr(pred, "ugt")) {
        *out = 0;
        return true;
    }
    return false;
}

static bool eval_overflow_const(IrBuiltin id, uint64_t a, uint64_t b, uint32_t bits,
                                uint64_t *val_out, uint64_t *ov_out) {
    uint64_t mask = width_mask(bits);
    uint64_t ua = a & mask, ub = b & mask;
    int64_t sa = (int64_t)sign_ext(a, bits), sb = (int64_t)sign_ext(b, bits);
    __int128 sres = 0;
    unsigned __int128 ures = 0;
    bool is_signed = false;
    switch (id) {
    case IR_BI_SADD_O: sres = (__int128)sa + (__int128)sb; is_signed = true; break;
    case IR_BI_SSUB_O: sres = (__int128)sa - (__int128)sb; is_signed = true; break;
    case IR_BI_SMUL_O: sres = (__int128)sa * (__int128)sb; is_signed = true; break;
    case IR_BI_UADD_O: ures = (unsigned __int128)ua + (unsigned __int128)ub; break;
    case IR_BI_USUB_O: ures = (unsigned __int128)ua - (unsigned __int128)ub; break;
    case IR_BI_UMUL_O: ures = (unsigned __int128)ua * (unsigned __int128)ub; break;
    default: return false;
    }
    if (is_signed) {
        uint64_t v = (uint64_t)sres & mask;
        __int128 min_v = bits == 64 ? (__int128)INT64_MIN : -((__int128)1 << (bits - 1u));
        __int128 max_v = bits == 64 ? (__int128)INT64_MAX : ((__int128)1 << (bits - 1u)) - 1;
        *val_out = v;
        *ov_out = (sres < min_v || sres > max_v) ? 1u : 0u;
    } else {
        uint64_t v = (uint64_t)ures & mask;
        *val_out = v;
        *ov_out = (ures > (unsigned __int128)mask) ? 1u : 0u;
    }
    return true;
}

static bool is_overflow_tuple_ty(const Ty *res_ty, const Ty *elem_ty, const Ty **int1_out) {
    if (!res_ty || res_ty->kind != TY_TUPLE || res_ty->as.tuple.count != 2) return false;
    if (res_ty->as.tuple.elems[0].type != elem_ty) return false;
    uint32_t b1 = 0;
    const Ty *t1 = res_ty->as.tuple.elems[1].type;
    if (!scalar_int_bits(t1, &b1) || b1 != 1) return false;
    *int1_out = t1;
    return true;
}

static IrValue *emit_overflow_tuple(IrFunc *f, IrInst *before, const Ty *tup_ty,
                                    IrValue *val, const Ty *int1_ty, uint64_t ov) {
    IrValue *ov_v = emit_int_const(f, before, int1_ty, 1, ov);
    if (!ov_v) return NULL;
    IrValue *ops[2] = {val, ov_v};
    IrInst *tup = ir_insert_before(before, IR_TUPLE_OP, ops, 2, &(IrAttrs){.ty = tup_ty}, NULL, 0);
    return tup && tup->result_count == 1 ? tup->results[0] : NULL;
}

/* Comparisons with zero need only test divisibility. Keep other uses of
 * the remainder, division by zero, and signed overflow on the original path. */
static IrValue *test_with_constant(IrFunc *f, IrInst *at, const char *stem,
                                   IrValue *x, uint64_t c, uint32_t bits, const Ty *out) {
    StrView type = x->ty->as.builtin;
    const char *name = one_printf(f->module->cx->arena, "%s_%.*s", stem, (int)type.len, type.ptr);
    IrValue *ops[] = {x, emit_int_const(f, at, x->ty, bits, c)};
    return ir_insert_before(at, IR_BUILTIN_OP, ops, 2,
        &(IrAttrs){.text = sv_from_cstr(name)}, &out, 1)->results[0];
}

static bool fold_divisibility(IrFunc *f, Arena *arena, IrInst *cmp, IrValue *v, uint32_t bits,
                              ReplList *rl, InstVec *dead) {
    IrInst *rem = v->def;
    if (!rem || rem->op != IR_BUILTIN_OP || v->uses != 1 || rem->operand_count != 2 ||
        (bits != 32 && bits != 64) || !f->module->cx->options ||
        f->module->cx->options->optimize != ONE_LEVEL_SPEED || f->module->cx->options->debug_variables)
        return false;
    IrBuiltin id = ir_find_builtin(rem->at.text);
    if (id != IR_BI_SREM && id != IR_BI_UREM) return false;
    bool equal = sv_starts_with_cstr(cmp->at.text, "cmp_eq_");
    if (!equal && !sv_starts_with_cstr(cmp->at.text, "cmp_ne_")) return false;
    IrValue *x = rem->operands[0];
    uint64_t d, ignored;
    if (x->ty != v->ty || rem->operands[1]->ty != v->ty ||
        !ir_opt_integer_literal(rem->operands[1], &d, NULL) || ir_opt_integer_literal(x, &ignored, NULL))
        return false;
    const bool sign = id == IR_BI_SREM;
    const uint64_t mask = width_mask(bits);
    if (sign && (d >> (bits - 1))) d = (0 - d) & mask;
    if (d <= 1) return false;

    const Ty *out = cmp->results[0]->ty;
    IrValue *test;
    if (!(d & (d - 1))) {
        IrValue *low = test_with_constant(f, cmp, "and", x, d - 1, bits, v->ty);
        test = test_with_constant(f, cmp, equal ? "cmp_eq" : "cmp_ne", low, 0, bits, out);
    } else if (d & 1) {
        /* Multiplication by odd d permutes the words. Its inverse maps
         * the multiples exactly to the range of representable quotients.
         * For signed words the range is symmetric since d cannot divide
         * the magnitude of the minimum. Bias it to start at zero. */
        uint64_t inverse = 1;
        for (uint32_t k = 1; k < bits; k *= 2) inverse *= 2 - d * inverse;
        const uint64_t limit = (sign ? mask >> 1 : mask) / d;
        IrValue *q = test_with_constant(f, cmp, "mul", x, inverse, bits, v->ty);
        if (sign) q = test_with_constant(f, cmp, "add", q, limit, bits, v->ty);
        test = test_with_constant(f, cmp, equal ? "cmp_ule" : "cmp_ugt", q,
                                  sign ? limit * 2 : limit, bits, out);
    } else return false;
    repl_add(arena, rl, cmp->results[0], test);
    *ONE_PUSH(arena, dead) = cmp;
    *ONE_PUSH(arena, dead) = rem;
    return true;
}

static bool try_fold_builtin(IrFunc *f, Arena *arena, IrInst *i, ReplList *rl, InstVec *dead) {
    if (i->op != IR_BUILTIN_OP || i->result_count != 1) return false;
    IrValue *r = i->results[0];
    if (r->is_addr || r->own != IR_NONE) return false;
    IrBuiltin id = ir_find_builtin(i->at.text);

    /* A concrete template has the same layout and assertion settings as
     * emitted code. Expose them before computing the caller's inline cost. */
    if (!i->operand_count) {
        uint32_t bits = 0;
        if (!scalar_int_bits(r->ty, &bits)) return false;
        OneCx *cx = f->module->cx;
        uint64_t value;
        if (id == IR_BI_ASSERT_CONFIG && cx->options) {
            value = cx->options->optimize != ONE_LEVEL_NONE;
        } else {
            if (id != IR_BI_SIZEOF && id != IR_BI_STRIDEOF && id != IR_BI_ALIGNOF &&
                id != IR_BI_IS_POD && id != IR_BI_IS_BT) return false;
            const Substs *s = i->at.subs;
            if (!s || !s->sig->param_count || !s->types || !ty_known(s->types[0]) ||
                ty_is_dependent(s->types[0])) return false;
            const uint32_t mark = one_mark(cx);
            const Ty *t = tl_lower(cx, s->types[0], tl_opaque());
            const TlInfo *info = ty_known(t) ? tl_info(cx, t, f->generics) : NULL;
            if (!info || !info->is.known || !info->fixed || !one_clean_since(cx, mark)) {
                cx->refusals.count = mark;
                return false;
            }
            switch (id) {
            case IR_BI_SIZEOF: value = info->size; break;
            case IR_BI_STRIDEOF: value = info->stride; break;
            case IR_BI_ALIGNOF: value = info->align; break;
            case IR_BI_IS_POD: value = info->is.trivial; break;
            default: value = info->takable; break;
            }
        }
        IrValue *lit = emit_int_const(f, i, r->ty, bits, value);
        if (!lit) return false;
        repl_add(arena, rl, r, lit);
        *ONE_PUSH(arena, dead) = i;
        return true;
    }

    /* Generic arithmetic often obtains a constant through a checked
     * literal conversion. Keep both tuple components, including the
     * zero result on failure. Leave larger magnitudes to the emitter. */
    if (i->operand_count == 1 && (id == IR_BI_S_TO_S || id == IR_BI_S_TO_U) &&
        ty_is(i->operands[0]->ty, TY_BUILTIN) &&
        sv_eq_cstr(i->operands[0]->ty->as.builtin, "IntLiteral") &&
        ty_is(r->ty, TY_TUPLE) && r->ty->as.tuple.count == 2) {
        const Ty *ty = r->ty->as.tuple.elems[0].type, *flag;
        uint64_t mag;
        uint32_t bits;
        bool neg;
        if (!is_overflow_tuple_ty(r->ty, ty, &flag) || !scalar_int_bits(ty, &bits) ||
            !literal_magnitude(i->operands[0], &mag, &neg)) return false;
        uint64_t sign = UINT64_C(1) << (bits - 1u);
        bool overflow = id == IR_BI_S_TO_U ? neg || mag > width_mask(bits)
                                           : mag > (neg ? sign : sign - 1u);
        IrValue *val = emit_int_const(f, i, ty, bits, overflow ? 0 : neg ? 0u - mag : mag);
        IrValue *pair = val ? emit_overflow_tuple(f, i, r->ty, val, flag, overflow) : NULL;
        if (!pair) return false;
        repl_add(arena, rl, r, pair);
        *ONE_PUSH(arena, dead) = i;
        return true;
    }

    /* Unary scalar integer conversions & bit ops */
    if (i->operand_count == 1) {
        uint64_t a = 0;
        uint32_t ab = 0, rb = 0;
        if (!ir_opt_integer_literal(i->operands[0], &a, &ab) || !scalar_int_bits(r->ty, &rb)) return false;
        uint64_t out = 0;
        switch (id) {
        case IR_BI_TRUNC: case IR_BI_TRUNC_OR:
        case IR_BI_ZEXT: case IR_BI_ZEXT_OR:
            out = a & width_mask(rb);
            break;
        case IR_BI_SEXT: case IR_BI_SEXT_OR:
            out = sign_ext(a, ab) & width_mask(rb);
            break;
        case IR_BI_BITCAST:
            if (ab != rb) return false;
            out = a & width_mask(rb);
            break;
        default:
            return false;
        }
        IrValue *lit = emit_int_const(f, i, r->ty, rb, out);
        if (!lit) return false;
        repl_add(arena, rl, r, lit);
        *ONE_PUSH(arena, dead) = i;
        return true;
    }

    /* Binary scalar integer ops & comparisons */
    if (i->operand_count == 2) {
        IrValue *op0 = i->operands[0], *op1 = i->operands[1];
        if (op0->is_addr || op1->is_addr || op0->own != IR_NONE || op1->own != IR_NONE) return false;
        uint32_t bits = 0, rbits = 0;
        if (!scalar_int_bits(op0->ty, &bits) || op0->ty != op1->ty || !scalar_int_bits(r->ty, &rbits)) return false;

        /* Bit-counting builtins take (val, is_zero_undef) */
        uint64_t a = 0, b = 0;
        bool ha = ir_opt_integer_literal(op0, &a, NULL);
        bool hb = ir_opt_integer_literal(op1, &b, NULL);
        if (id == IR_BI_CTLZ || id == IR_BI_CTTZ || id == IR_BI_CTPOP) {
            if (!ha || bits != rbits) return false;
            uint64_t ua = a & width_mask(bits);
            uint64_t out = 0;
            if (id == IR_BI_CTPOP) out = (uint64_t)__builtin_popcountll(ua);
            else if (id == IR_BI_CTLZ) out = ua ? (uint64_t)(__builtin_clzll(ua) - (int)(64u - bits)) : bits;
            else out = ua ? (uint64_t)__builtin_ctzll(ua) : bits;
            IrValue *lit = emit_int_const(f, i, r->ty, rbits, out);
            if (!lit) return false;
            repl_add(arena, rl, r, lit);
            *ONE_PUSH(arena, dead) = i;
            return true;
        }

        if (id == IR_BI_CMP) {
            if (rbits != 1) return false;
            if (((ha && !a && !hb) || (hb && !b && !ha)) &&
                fold_divisibility(f, arena, i, ha ? op1 : op0, bits, rl, dead)) return true;
            uint64_t out = 0;
            if (ha && hb) {
                if (!eval_cmp(i->at.text, a, b, bits, &out)) return false;
            } else if (op0 == op1) {
                if (!eval_cmp_reflexive(i->at.text, &out)) return false;
            } else {
                return false;
            }
            IrValue *lit = emit_int_const(f, i, r->ty, 1, out);
            if (!lit) return false;
            repl_add(arena, rl, r, lit);
            *ONE_PUSH(arena, dead) = i;
            return true;
        }

        if (bits != rbits) return false;
        uint64_t mask = width_mask(bits);
        uint64_t all1 = mask;

        if (ha && hb) {
            uint64_t ua = a & mask, ub = b & mask;
            int64_t sa = (int64_t)sign_ext(a, bits), sb = (int64_t)sign_ext(b, bits);
            int64_t smin = bits == 64 ? INT64_MIN : -(INT64_C(1) << (bits - 1u));
            uint64_t out = 0;
            switch (id) {
            case IR_BI_ADD:  out = (ua + ub) & mask; break;
            case IR_BI_SUB:  out = (ua - ub) & mask; break;
            case IR_BI_MUL:  out = (ua * ub) & mask; break;
            case IR_BI_AND:  out = ua & ub; break;
            case IR_BI_OR:   out = ua | ub; break;
            case IR_BI_XOR:  out = ua ^ ub; break;
            case IR_BI_SHL:  if (ub >= bits) return false; out = (ua << ub) & mask; break;
            case IR_BI_LSHR: if (ub >= bits) return false; out = ua >> ub; break;
            case IR_BI_ASHR: if (ub >= bits) return false; out = (uint64_t)(sa >> ub) & mask; break;
            /* Never fold trapping div/rem (div by 0 or signed MIN / -1). */
            case IR_BI_SDIV: if (sb == 0 || (sa == smin && sb == -1)) return false; out = (uint64_t)(sa / sb) & mask; break;
            case IR_BI_SREM: if (sb == 0 || (sa == smin && sb == -1)) return false; out = (uint64_t)(sa % sb) & mask; break;
            case IR_BI_UDIV: if (ub == 0) return false; out = ua / ub; break;
            case IR_BI_UREM: if (ub == 0) return false; out = ua % ub; break;
            default: return false;
            }
            IrValue *lit = emit_int_const(f, i, r->ty, bits, out);
            if (!lit) return false;
            repl_add(arena, rl, r, lit);
            *ONE_PUSH(arena, dead) = i;
            return true;
        }

        /* Algebraic identities (preserving exact wrap & trap semantics). */
        IrValue *rep = NULL;
        bool make_const = false;
        uint64_t cval = 0;
        switch (id) {
        case IR_BI_ADD:
            if (hb && b == 0) rep = op0;
            else if (ha && a == 0) rep = op1;
            break;
        case IR_BI_SUB:
            if (hb && b == 0) rep = op0;
            else if (op0 == op1) { make_const = true; cval = 0; }
            break;
        case IR_BI_MUL:
            if ((hb && b == 0) || (ha && a == 0)) { make_const = true; cval = 0; }
            else if (hb && b == 1) rep = op0;
            else if (ha && a == 1) rep = op1;
            break;
        case IR_BI_AND:
            if ((hb && b == 0) || (ha && a == 0)) { make_const = true; cval = 0; }
            else if (hb && b == all1) rep = op0;
            else if (ha && a == all1) rep = op1;
            else if (op0 == op1) rep = op0;
            break;
        case IR_BI_OR:
            if (hb && b == 0) rep = op0;
            else if (ha && a == 0) rep = op1;
            else if ((hb && b == all1) || (ha && a == all1)) { make_const = true; cval = all1; }
            else if (op0 == op1) rep = op0;
            break;
        case IR_BI_XOR:
            if (hb && b == 0) rep = op0;
            else if (ha && a == 0) rep = op1;
            else if (op0 == op1) { make_const = true; cval = 0; }
            break;
        case IR_BI_SHL: case IR_BI_LSHR: case IR_BI_ASHR:
            if (hb && b == 0) rep = op0;
            break;
        case IR_BI_SDIV: case IR_BI_UDIV:
            if (hb && b == 1) rep = op0;
            break;
        case IR_BI_SREM: case IR_BI_UREM:
            if (hb && b == 1) { make_const = true; cval = 0; }
            break;
        default:
            break;
        }
        if (make_const) rep = emit_int_const(f, i, r->ty, bits, cval);
        if (!rep) return false;
        repl_add(arena, rl, r, rep);
        *ONE_PUSH(arena, dead) = i;
        return true;
    }

    /* Checked overflow arithmetic: (value, Int1) */
    if (i->operand_count == 3) {
        switch (id) {
        case IR_BI_SADD_O: case IR_BI_UADD_O:
        case IR_BI_SSUB_O: case IR_BI_USUB_O:
        case IR_BI_SMUL_O: case IR_BI_UMUL_O:
            break;
        default:
            return false;
        }
        IrValue *op0 = i->operands[0], *op1 = i->operands[1];
        uint32_t bits = 0;
        const Ty *int1_ty = NULL;
        if (op0->is_addr || op1->is_addr || op0->own != IR_NONE || op1->own != IR_NONE) return false;
        if (!scalar_int_bits(op0->ty, &bits) || op0->ty != op1->ty) return false;
        if (!is_overflow_tuple_ty(r->ty, op0->ty, &int1_ty)) return false;

        uint64_t a = 0, b = 0;
        bool ha = ir_opt_integer_literal(op0, &a, NULL);
        bool hb = ir_opt_integer_literal(op1, &b, NULL);
        if (ha && hb) {
            uint64_t val = 0, ov = 0;
            if (!eval_overflow_const(id, a, b, bits, &val, &ov)) return false;
            IrValue *val_v = emit_int_const(f, i, op0->ty, bits, val);
            IrValue *tup = val_v ? emit_overflow_tuple(f, i, r->ty, val_v, int1_ty, ov) : NULL;
            if (!tup) return false;
            repl_add(arena, rl, r, tup);
            *ONE_PUSH(arena, dead) = i;
            return true;
        }

        IrValue *val_v = NULL;
        bool make_zero = false;
        switch (id) {
        case IR_BI_SADD_O: case IR_BI_UADD_O:
            if (hb && b == 0) val_v = op0;
            else if (ha && a == 0) val_v = op1;
            break;
        case IR_BI_SSUB_O: case IR_BI_USUB_O:
            if (hb && b == 0) val_v = op0;
            else if (op0 == op1) make_zero = true;
            break;
        case IR_BI_SMUL_O: case IR_BI_UMUL_O:
            if ((hb && b == 0) || (ha && a == 0)) make_zero = true;
            else if (hb && b == 1) val_v = op0;
            else if (ha && a == 1) val_v = op1;
            break;
        default:
            break;
        }
        if (make_zero) val_v = emit_int_const(f, i, op0->ty, bits, 0);
        if (!val_v) return false;
        IrValue *tup = emit_overflow_tuple(f, i, r->ty, val_v, int1_ty, 0);
        if (!tup) return false;
        repl_add(arena, rl, r, tup);
        *ONE_PUSH(arena, dead) = i;
        return true;
    }

    return false;
}

static bool try_fold_extract(IrModule *m, IrFunc *f, Arena *arena, IrInst *i,
                             ReplList *rl, InstVec *dead) {
    if (i->result_count != 1 || i->operand_count != 1) return false;
    IrValue *r = i->results[0];
    if (r->is_addr || r->own != IR_NONE) return false;
    const IrValue *agg = i->operands[0];
    if (agg->is_addr || !agg->def) return false;
    const IrInst *def = agg->def;

    if (i->op == IR_TUPLE_EXTRACT_OP && def->op == IR_TUPLE_OP) {
        if (i->at.index >= def->operand_count) return false;
        IrValue *elem = def->operands[i->at.index];
        if (!elem->is_addr && elem->own == IR_NONE && elem->ty == r->ty) {
            repl_add(arena, rl, r, elem);
            *ONE_PUSH(arena, dead) = i;
            return true;
        }
        return false;
    }

    if (i->op == IR_STRUCT_EXTRACT_OP && def->op == IR_STRUCT_OP) {
        const Ty *st = def->at.ty;
        const Dcl *decl = st ? ty_decl(st) : NULL;
        if (!decl || decl->kind != DCL_STRUCT || !i->at.decl) return false;
        DclList fields;
        if (!dcl_fields(m->cx, decl, &fields) || fields.count != def->operand_count) return false;
        for (uint32_t k = 0; k < fields.count; k++) {
            if (fields.items[k] != i->at.decl) continue;
            IrValue *field = def->operands[k];
            if (!field->is_addr && field->own == IR_NONE && field->ty == r->ty) {
                repl_add(arena, rl, r, field);
                *ONE_PUSH(arena, dead) = i;
                return true;
            }
            return false;
        }
    }
    (void)f;
    return false;
}

static bool try_fold_select_enum(Arena *arena, IrInst *i, ReplList *rl, InstVec *dead) {
    if (i->op != IR_SELECT_ENUM_OP || i->result_count != 1 || i->operand_count < 2) return false;
    IrValue *r = i->results[0];
    if (r->is_addr || r->own != IR_NONE) return false;
    const IrValue *ev = i->operands[0];
    if (ev->is_addr || !ev->def || ev->def->op != IR_ENUM_OP || !ev->def->at.decl) return false;
    const Dcl *tag = ev->def->at.decl;
    IrValue *def_val = NULL;
    for (uint32_t k = 0; k < i->at.case_count && k + 1 < i->operand_count; k++) {
        const IrCase *c = &i->at.cases[k];
        if (c->is_default) def_val = i->operands[k + 1];
        else if (c->decl == tag) {
            IrValue *pick = i->operands[k + 1];
            if (!pick->is_addr && pick->own == IR_NONE && pick->ty == r->ty) {
                repl_add(arena, rl, r, pick);
                *ONE_PUSH(arena, dead) = i;
                return true;
            }
            return false;
        }
    }
    if (def_val && !def_val->is_addr && def_val->own == IR_NONE && def_val->ty == r->ty) {
        repl_add(arena, rl, r, def_val);
        *ONE_PUSH(arena, dead) = i;
        return true;
    }
    return false;
}

/* A static let can still have an addressor. Look through it only when its
 * whole body returns the address of that storage, with no once operation,
 * and the stored representation is exactly one integer. */
static void fold_static_integer(IrFunc *f, Arena *arena, IrInst *load, ReplList *rl, InstVec *dead) {
    IrInst *addr = load->operands[0]->def;
    if (!addr || addr->op != IR_GLOBAL_INIT_ADDR_OP || addr->results[0]->uses != 1 ||
        load->at.flags != IR_F_TRIVIAL || load->results[0]->own != IR_NONE ||
        !ir_opt_module_mode(f->module->cx) || f->module->cx->options->optimize != ONE_LEVEL_SPEED ||
        keep_debug_scopes(f->module)) return;
    const IrGlobal *g = addr->at.global;
    if (!g || !g->is_let || !g->is_static || g->is_declaration || g->is_tls ||
        (g->linkage != IR_PRIVATE && g->linkage != IR_HIDDEN) || g->init_once || g->token ||
        g->ref_count || !g->bytes || !g->byte_count || g->byte_count > 8 || g->section.len ||
        g->ty != load->results[0]->ty || !ty_decl(g->ty) || ty_decl(g->ty)->kind != DCL_STRUCT) return;
    const IrFunc *fn = g->addressor;
    if (!fn || fn->is_dynamic_replaceable || fn->is_declaration || fn->refused ||
        fn->blocks.count != 1 || fn->stage != IR_CANONICAL) return;
    const IrInst *base = fn->blocks.items[0]->first;
    if (!base || base->op != IR_GLOBAL_ADDR_OP || base->at.global != g) return;
    const IrInst *ptr = base->next;
    if (!ptr || ptr->op != IR_ADDRESS_TO_POINTER_OP || ptr->operands[0] != base->results[0] ||
        !ptr->next || ptr->next->op != IR_RETURN_OP || ptr->next->operand_count != 1 ||
        ptr->next->operands[0] != ptr->results[0]) return;
    const Ty *const *parts;
    uint32_t n, bits;
    if (!tl_parts(f->module->cx, g->ty, NULL, &parts, &n) || n != 1 ||
        !scalar_int_bits(parts[0], &bits) || g->byte_count != (bits + 7) / 8) return;
    for (uint32_t k = 0; k < f->scopes.count; ++k) {
        const IrValue *pinned = f->scopes.items[k]->value;
        if (pinned == addr->results[0] || pinned == load->results[0]) return;
    }
    uint64_t value = 0;
    for (uint32_t k = 0; k < g->byte_count; ++k) value |= (uint64_t)g->bytes[k] << (8 * k);
    IrValue *raw = emit_int_const(f, load, parts[0], bits, value);
    if (!raw) return;
    IrInst *wrapped = ir_insert_before(load, IR_STRUCT_OP, &raw, 1, &(IrAttrs){.ty = g->ty}, NULL, 0);
    repl_add(arena, rl, load->results[0], wrapped->results[0]);
    *ONE_PUSH(arena, dead) = load;
    *ONE_PUSH(arena, dead) = addr;
}

/* Replace a call to a trivial non-once global addressor (global_addr; address_to_pointer;
 * return) with a direct IR_GLOBAL_ADDR_OP when the global lives in this module. */
static bool try_lower_direct_global_addr(IrFunc *f, Arena *arena, IrInst *i,
                                         ReplList *rl, InstVec *dead) {
    if (!i || i->op != IR_GLOBAL_INIT_ADDR_OP || i->result_count != 1 ||
        !ir_opt_module_mode(f->module->cx) || f->module->cx->options->optimize != ONE_LEVEL_SPEED ||
        keep_debug_scopes(f->module))
        return false;
    IrGlobal *g = i->at.global;
    if (!g || g->is_declaration || g->is_tls || g->init_once || g->token || g->section.len)
        return false;
    const IrFunc *fn = g->addressor;
    if (!fn || fn->is_dynamic_replaceable || fn->is_declaration || fn->refused ||
        fn->blocks.count != 1 || fn->stage != IR_CANONICAL)
        return false;
    const IrInst *base = fn->blocks.items[0]->first;
    if (!base || base->op != IR_GLOBAL_ADDR_OP || base->at.global != g) return false;
    const IrInst *ptr = base->next;
    if (!ptr || ptr->op != IR_ADDRESS_TO_POINTER_OP || ptr->operands[0] != base->results[0] ||
        !ptr->next || ptr->next->op != IR_RETURN_OP || ptr->next->operand_count != 1 ||
        ptr->next->operands[0] != ptr->results[0])
        return false;
    IrInst *ga = ir_insert_before(i, IR_GLOBAL_ADDR_OP, NULL, 0, &(IrAttrs){.global = g}, NULL, 0);
    if (!ga || ga->result_count != 1) return false;
    repl_add(arena, rl, i->results[0], ga->results[0]);
    *ONE_PUSH(arena, dead) = i;
    return true;
}

static bool const_fold_pass(IrModule *m, IrFunc *f, Arena *arena) {
    bool any = false;
    for (int iter = 0; iter < 6; iter++) {
        uint32_t block_count = 0;
        IrBlock *const *order = ir_order(f, arena, &block_count);
        ReplList rl = {0};
        InstVec dead = {0};
        InstVec dead_side = {0};
        for (uint32_t b = 0; b < block_count; b++) {
            for (IrInst *i = order[b]->first; i; ) {
                IrInst *next = i->next;
                if (i->op == IR_COND_FAIL_OP && i->operand_count == 1) {
                    uint64_t flag = 0;
                    if (ir_opt_integer_literal(i->operands[0], &flag, NULL) && flag == 0) {
                        *ONE_PUSH(arena, &dead_side) = i;
                    }
                } else if (i->op == IR_BUILTIN_OP) {
                    if (!i->operand_count && !i->result_count &&
                        ir_find_builtin(i->at.text) == IR_BI_FAST_PATH)
                        *ONE_PUSH(arena, &dead_side) = i;
                    else (void)try_fold_builtin(f, arena, i, &rl, &dead);
                } else if (i->op == IR_TUPLE_EXTRACT_OP || i->op == IR_STRUCT_EXTRACT_OP) {
                    (void)try_fold_extract(m, f, arena, i, &rl, &dead);
                } else if (i->op == IR_SELECT_ENUM_OP) {
                    (void)try_fold_select_enum(arena, i, &rl, &dead);
                } else if (i->op == IR_LOAD_OP) {
                    fold_static_integer(f, arena, i, &rl, &dead);
                } else if (i->op == IR_GLOBAL_INIT_ADDR_OP) {
                    (void)try_lower_direct_global_addr(f, arena, i, &rl, &dead);
                }
                i = next;
            }
        }
        bool round_changed = false;
        if (rl.pairs.count) round_changed |= repl_apply(f, arena, &rl);
        for (uint32_t k = 0; k < dead_side.count; k++) {
            ir_remove(dead_side.items[k]);
            round_changed = true;
        }
        for (uint32_t k = 0; k < dead.count; k++) {
            IrInst *di = dead.items[k];
            if (di->block && (!di->result_count || di->results[0]->uses == 0)) {
                ir_remove(di);
                round_changed = true;
            }
        }
        if (round_changed) {
            any = true;
            uint32_t bc2 = 0;
            IrBlock *const *ord2 = ir_order(f, arena, &bc2);
            (void)dce_pure(f, arena, ord2, bc2);
        } else {
            break;
        }
    }
    return any;
}

/* ---- Sub-pass 5: constant cond_br folding & unreachable block cleanup ---- */

static bool same_edge(const IrInst *term, const IrSucc *a, const IrSucc *b) {
    if (a->block != b->block || a->count != b->count) return false;
    for (uint32_t k = 0; k < a->count; k++) {
        if (term->operands[a->first + k] != term->operands[b->first + k]) return false;
    }
    return true;
}

/* A native struct cannot dynamically change its nominal identity. Keep
 * erasing, bridging, optional and collection casts on their runtime path. */
static int fold_struct_cast(IrFunc *f, IrInst *term) {
    OneCx *cx = f->module->cx;
    const Ty *from = term->at.ty, *to = term->at.ty2;
    if (!ir_opt_module_mode(cx) || !ty_is(from, TY_NOMINAL) || !ty_is(to, TY_NOMINAL) ||
        ty_is_dependent(from) || ty_is_dependent(to) || ir_own_operands(term) != 2 ||
        term->operands[0]->ty != from || term->operands[1]->ty != to ||
        term->operands[0] == term->operands[1]) return -1;
    const Dcl *src = ty_decl(from), *dst = ty_decl(to);
    if (src->kind != DCL_STRUCT || dst->kind != DCL_STRUCT ||
        (from != to && (src == dst || src->image || (src->flags & DCL_F_OBJC)))) return -1;
    const uint32_t mark = one_mark(cx);
    TlClass cls = tl_class(cx, from, f->generics);
    bool known = cls.known && cls.trivial && !cls.address_only;
    if (known && from != to) {
        TlClass target = tl_class(cx, to, f->generics);
        const Dcl *bridge = dcl_known(cx, DCL_K_OBJC_BRIDGEABLE);
        const DclConf *conformance = NULL;
        known = target.known && target.trivial && !target.address_only && bridge &&
                !dcl_foreign(cx, src) && !dcl_is_known(cx, dst, DCL_K_ANY_HASHABLE) &&
                dcl_find_conformance(cx, src, bridge, &conformance) && !conformance;
    }
    if (!one_clean_since(cx, mark)) {
        cx->refusals.count = mark;
        return -1;
    }
    if (!known) return -1;
    if (from != to) return 1;
    uint32_t take = term->at.number == IR_CAST_COPY ? 0 : IR_F_TAKE;
    ir_insert_before(term, IR_COPY_ADDR_OP, term->operands, 2,
                     &(IrAttrs){.flags = IR_F_INIT | take}, NULL, 0);
    return 0;
}

static bool cfg_fold_pass(IrFunc *f, Arena *arena) {
    bool changed = false;
    uint32_t block_count = 0;
    IrBlock *const *order = ir_order(f, arena, &block_count);
    for (uint32_t b = 0; b < block_count; b++) {
        IrInst *term = order[b]->last;
        if (!term || term->at.succ_count != 2) continue;
        uint64_t cond = 0;
        int taken = -1;
        if (term->op == IR_CHECKED_CAST_ADDR_BR_OP) {
            taken = fold_struct_cast(f, term);
        } else if (term->op != IR_COND_BR_OP) {
            continue;
        } else if (ir_opt_integer_literal(term->operands[0], &cond, NULL)) {
            taken = (cond & 1u) ? 0 : 1;
        } else if (ir_opt_module_mode(f->module->cx) &&
                   ir_array_native_guard(f->module->cx, term->operands[0])) {
            taken = 1;
        } else if (same_edge(term, &term->at.succs[0], &term->at.succs[1])) {
            taken = 0;
        }
        if (taken < 0) continue;
        IrBlock *bb = term->block;
        SrcLoc loc = term->loc;
        const IrScope *scope = term->scope;
        const IrSucc *s = &term->at.succs[taken];
        IrBlock *dest = s->block;
        uint32_t count = s->count;
        IrValue **ops = count ? ONE_NEW_N(arena, IrValue *, count) : NULL;
        for (uint32_t k = 0; k < count; k++) ops[k] = term->operands[s->first + k];
        IrSucc br_succ = {.block = dest, .first = 0, .count = count};
        IrAttrs at = {.succs = &br_succ, .succ_count = 1};
        ir_remove(term);
        IrB br_b = {.m = f->module, .f = f, .block = bb, .loc = loc, .scope = scope};
        if (irb_inst(&br_b, IR_BR_OP, ops, count, &at, NULL, 0)) changed = true;
    }
    if (changed) ir_preds(f);
    changed |= ir_opt_cfg_remove_unreachable(f, arena);
    return changed;
}

/* ---- Sub-pass 6: intra-block store-to-load forwarding & DSE ---- */

static bool is_mem_barrier(const IrInst *i) {
    if (ir_may_call(i) || ir_may_suspend(i) || ir_may_yield(i)) return true;
    switch (i->op) {
    case IR_STORE_OP:
    case IR_LOAD_OP:
    case IR_DEALLOC_STACK_OP:
    case IR_ALLOC_STACK_OP:
    case IR_DEBUG_VALUE_OP:
    case IR_FIX_LIFETIME_OP:
    case IR_END_BORROW_OP:
    case IR_END_LIFETIME_OP:
    case IR_BIND_MEMORY_OP:
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_STRING_LITERAL_OP:
    case IR_FUNCTION_REF_OP:
    case IR_METATYPE_OP:
    case IR_WITNESS_METHOD_OP:
    case IR_STRUCT_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_ENUM_OP:
    case IR_SELECT_ENUM_OP:
    case IR_DESTRUCTURE_STRUCT_OP:
    case IR_DESTRUCTURE_TUPLE_OP:
    case IR_BUILTIN_OP:
    case IR_COND_FAIL_OP:
    case IR_COPY_VALUE_OP:
    case IR_MOVE_VALUE_OP:
    case IR_BEGIN_BORROW_OP:
    case IR_UNCHECKED_BITCAST_OP:
    case IR_UNCHECKED_OWNERSHIP_OP:
    case IR_VALUE_CAST_OP:
    case IR_BR_OP:
    case IR_COND_BR_OP:
    case IR_SWITCH_VALUE_OP:
    case IR_SWITCH_ENUM_OP:
    case IR_RETURN_OP:
    case IR_UNREACHABLE_OP:
    case IR_THROW_OP:
    case IR_UNWIND_OP:
        return false;
    default:
        /* Any other memory/address/unknown instruction acts as a clean barrier. */
        return true;
    }
}

typedef struct SlotState {
    IrValue *last_val;
    IrInst *last_store;
} SlotState;

static bool stack_fwd_dse_pass(IrModule *m, IrFunc *f, Arena *arena) {
    uint32_t vc = f->value_count;
    if (!vc) return false;
    bool *pinned = build_scope_pinned_values(f, arena);
    int32_t *slot_idx = ONE_NEW_N(arena, int32_t, vc);
    for (uint32_t id = 0; id < vc; id++) slot_idx[id] = -1;

    uint32_t block_count = 0;
    IrBlock *const *order = ir_order(f, arena, &block_count);
    ONE_VEC(IrValue *) slots = {0};
    for (uint32_t b = 0; b < block_count; b++) {
        for (IrInst *i = order[b]->first; i; i = i->next) {
            if (i->op != IR_ALLOC_STACK_OP || i->result_count != 1) continue;
            IrValue *sv = i->results[0];
            if (!sv->is_addr || sv->own != IR_NONE || pinned[sv->id]) continue;
            TlClass cls = tl_class(m->cx, sv->ty, f->generics);
            if (!cls.known || !cls.trivial) continue;
            slot_idx[sv->id] = (int32_t)slots.count;
            *ONE_PUSH(arena, &slots) = sv;
        }
    }
    if (!slots.count) return false;

    /* Disqualify any slot touched by anything other than trivial store/load/dealloc. */
    bool *ok = ONE_NEW_N(arena, bool, slots.count);
    for (uint32_t s = 0; s < slots.count; s++) ok[s] = true;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                const IrValue *op = i->operands[n];
                if (op->id >= vc) continue;
                int32_t idx = slot_idx[op->id];
                if (idx < 0 || !ok[idx]) continue;
                bool valid = false;
                if (i->op == IR_STORE_OP && n == 1 && i->operand_count == 2 &&
                    (i->at.flags & IR_F_TRIVIAL) && i->operands[0] != op &&
                    !i->operands[0]->is_addr && i->operands[0]->own == IR_NONE) {
                    valid = true;
                } else if (i->op == IR_LOAD_OP && n == 0 && i->operand_count == 1 &&
                           i->result_count == 1 && (i->at.flags & IR_F_TRIVIAL) &&
                           !i->results[0]->is_addr && i->results[0]->own == IR_NONE) {
                    valid = true;
                } else if (i->op == IR_DEALLOC_STACK_OP && n == 0 && i->operand_count == 1) {
                    valid = true;
                }
                if (!valid) ok[idx] = false;
            }
        }
    }
    uint32_t live_slots = 0;
    for (uint32_t s = 0; s < slots.count; s++) live_slots += ok[s];
    if (!live_slots) return false;

    SlotState *st = ONE_NEW_N(arena, SlotState, slots.count);
    ReplList rl = {0};
    ONE_VEC(IrInst *) dead = {0};

    for (uint32_t b = 0; b < block_count; b++) {
        memset(st, 0, sizeof(SlotState) * slots.count);
        for (IrInst *i = order[b]->first; i; i = i->next) {
            if (is_mem_barrier(i)) {
                memset(st, 0, sizeof(SlotState) * slots.count);
                continue;
            }
            if (i->op == IR_STORE_OP && i->operand_count == 2 && i->operands[1]->id < vc) {
                int32_t idx = slot_idx[i->operands[1]->id];
                if (idx >= 0 && ok[idx]) {
                    if (st[idx].last_store) *ONE_PUSH(arena, &dead) = st[idx].last_store;
                    st[idx].last_val = i->operands[0];
                    st[idx].last_store = i;
                } else {
                    /* Store to an untracked address may alias unknown memory; leave
                     * provably non-escaping alloc_stack slots intact. */
                }
            } else if (i->op == IR_LOAD_OP && i->operand_count == 1 && i->operands[0]->id < vc) {
                int32_t idx = slot_idx[i->operands[0]->id];
                if (idx >= 0 && ok[idx]) {
                    if (st[idx].last_val) {
                        repl_add(arena, &rl, i->results[0], st[idx].last_val);
                        *ONE_PUSH(arena, &dead) = i;
                    } else {
                        st[idx].last_store = NULL;
                    }
                }
            } else if (i->op == IR_DEALLOC_STACK_OP && i->operand_count == 1 && i->operands[0]->id < vc) {
                int32_t idx = slot_idx[i->operands[0]->id];
                if (idx >= 0 && ok[idx]) {
                    if (st[idx].last_store) *ONE_PUSH(arena, &dead) = st[idx].last_store;
                    st[idx].last_val = NULL;
                    st[idx].last_store = NULL;
                }
            }
        }
    }

    bool changed = false;
    if (rl.pairs.count) changed |= repl_apply(f, arena, &rl);
    for (uint32_t k = 0; k < dead.count; k++) {
        IrInst *di = dead.items[k];
        if (!di->block) continue;
        if (di->result_count && di->results[0]->uses != 0) continue;
        ir_remove(di);
        changed = true;
    }

    /* Drop any tracked alloc_stack whose only remaining uses are dealloc_stack.
     * Removing all matching push/pop occurrences of one slot preserves LIFO order. */
    if (changed) {
        for (uint32_t s = 0; s < slots.count; s++) {
            if (!ok[s]) continue;
            IrValue *sv = slots.items[s];
            if (!sv->def || !sv->def->block) continue;
            bool only_dealloc = true;
            ONE_VEC(IrInst *) deallocs = {0};
            for (uint32_t b = 0; b < f->blocks.count && only_dealloc; b++) {
                for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                    for (uint32_t n = 0; n < i->operand_count; n++) {
                        if (i->operands[n] != sv) continue;
                        if (i->op == IR_DEALLOC_STACK_OP) *ONE_PUSH(arena, &deallocs) = i;
                        else { only_dealloc = false; break; }
                    }
                    if (!only_dealloc) break;
                }
            }
            if (!only_dealloc) continue;
            for (uint32_t k = 0; k < deallocs.count; k++) {
                if (deallocs.items[k]->block) ir_remove(deallocs.items[k]);
            }
            if (sv->uses == 0 && sv->def->block) ir_remove(sv->def);
        }
    }
    return changed;
}

/* ---- Sub-pass 6b: scalar replacement of aggregates (SROA) ---- */

static bool try_sroa_slot(IrModule *m, IrFunc *f, Arena *arena, IrInst *alloc,
                          const bool *pinned, bool keep_scopes) {
    if (!alloc || alloc->op != IR_ALLOC_STACK_OP || alloc->operand_count != 0 ||
        alloc->result_count != 1)
        return false;
    IrValue *sv = alloc->results[0];
    if (!sv->is_addr || sv->own != IR_NONE) return false;
    if (keep_scopes && sv->id < f->value_count && pinned[sv->id]) return false;

    const Ty *st = sv->ty;
    const Dcl *decl = st ? ty_decl(st) : NULL;
    if (!decl || decl->kind != DCL_STRUCT || dcl_foreign(m->cx, decl)) return false;
    TlClass scls = tl_class(m->cx, st, f->generics);
    if (!scls.known || !scls.trivial || scls.address_only) return false;
    DclList fields;
    if (!dcl_fields(m->cx, decl, &fields) || fields.count < 2 || fields.count > 8) return false;
    uint32_t nf = fields.count;
    const Ty *ft[8];
    for (uint32_t k = 0; k < nf; k++) {
        ft[k] = ty_of_member(m->cx, st, fields.items[k], f->generics);
        if (!ft[k]) return false;
        TlClass fc = tl_class(m->cx, ft[k], f->generics);
        if (!fc.known || !fc.trivial) return false;
    }

    uint32_t vc = f->value_count;
    bool *derived = ONE_NEW_N(arena, bool, vc ? vc : 1);
    derived[sv->id] = true;

    /* Collect transitive static begin_access aliases of `sv`. */
    for (int iter = 0; iter < 4; iter++) {
        bool ch = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if (i->op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC) &&
                    i->operand_count == 1 && i->result_count == 1 &&
                    i->operands[0]->id < vc && derived[i->operands[0]->id]) {
                    IrValue *r = i->results[0];
                    if (r->is_addr && r->own == IR_NONE && r->ty == st &&
                        r->id < vc && !derived[r->id]) {
                        derived[r->id] = true;
                        ch = true;
                    }
                }
            }
        }
        if (!ch) break;
    }

    /* Verify every use of every derived address is strictly safe to scalarize. */
    uint32_t dealloc_count = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                const IrValue *op = i->operands[n];
                if (!op || op->id >= vc || !derived[op->id]) continue;
                bool ok = false;
                if (i->op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC) &&
                    n == 0 && i->operand_count == 1 && i->result_count == 1 &&
                    i->results[0]->id < vc && derived[i->results[0]->id]) {
                    ok = true;
                } else if (i->op == IR_END_ACCESS_OP && n == 0 && i->operand_count == 1 &&
                           op != sv) {
                    ok = true;
                } else if (i->op == IR_STRUCT_ELEMENT_ADDR_OP && n == 0 && i->operand_count == 1 &&
                           i->result_count == 1 && i->results[0]->is_addr &&
                           i->results[0]->own == IR_NONE && i->at.decl) {
                    for (uint32_t k = 0; k < nf; k++) {
                        if (fields.items[k] == i->at.decl && i->results[0]->ty == ft[k]) {
                            ok = true;
                            break;
                        }
                    }
                } else if (i->op == IR_STORE_OP && n == 1 && i->operand_count == 2 &&
                           (i->at.flags & IR_F_TRIVIAL) && i->operands[0] != op &&
                           !i->operands[0]->is_addr && i->operands[0]->own == IR_NONE &&
                           i->operands[0]->ty == st) {
                    ok = true;
                } else if (i->op == IR_LOAD_OP && n == 0 && i->operand_count == 1 &&
                           i->result_count == 1 && (i->at.flags & IR_F_TRIVIAL) &&
                           !i->results[0]->is_addr && i->results[0]->own == IR_NONE &&
                           i->results[0]->ty == st) {
                    ok = true;
                } else if (i->op == IR_DEALLOC_STACK_OP && n == 0 && i->operand_count == 1 &&
                           op == sv) {
                    dealloc_count++;
                    ok = true;
                } else if ((i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP) &&
                           !keep_scopes) {
                    ok = true;
                }
                if (!ok) return false;
            }
        }
    }
    if (!dealloc_count) return false;

    /* Create per-field alloc_stack slots right before the original alloc_stack. */
    IrValue *fslots[8];
    for (uint32_t k = 0; k < nf; k++) {
        IrInst *fa = ir_insert_before(alloc, IR_ALLOC_STACK_OP, NULL, 0,
                                      &(IrAttrs){.ty = ft[k]}, NULL, 0);
        if (!fa || fa->result_count != 1) return false;
        fslots[k] = fa->results[0];
    }

    ReplList rl = {0};
    InstVec dead = {0};
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; ) {
            IrInst *next = i->next;
            if (i == alloc) {
                *ONE_PUSH(arena, &dead) = i;
                i = next;
                continue;
            }
            bool touches = false;
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n] && i->operands[n]->id < vc && derived[i->operands[n]->id]) {
                    touches = true;
                    break;
                }
            }
            if (!touches) { i = next; continue; }

            if (i->op == IR_STRUCT_ELEMENT_ADDR_OP) {
                for (uint32_t k = 0; k < nf; k++) {
                    if (fields.items[k] == i->at.decl) {
                        repl_add(arena, &rl, i->results[0], fslots[k]);
                        break;
                    }
                }
                *ONE_PUSH(arena, &dead) = i;
            } else if (i->op == IR_STORE_OP) {
                IrValue *agg = i->operands[0];
                for (uint32_t k = 0; k < nf; k++) {
                    IrInst *ex = ir_insert_before(i, IR_STRUCT_EXTRACT_OP, &agg, 1,
                                                  &(IrAttrs){.decl = fields.items[k]}, NULL, 0);
                    IrValue *ev = ex && ex->result_count == 1 ? ex->results[0] : NULL;
                    IrValue *sops[2] = {ev, fslots[k]};
                    (void)ir_insert_before(i, IR_STORE_OP, sops, 2,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                }
                *ONE_PUSH(arena, &dead) = i;
            } else if (i->op == IR_LOAD_OP) {
                IrValue *lvals[8];
                for (uint32_t k = 0; k < nf; k++) {
                    IrInst *ld = ir_insert_before(i, IR_LOAD_OP, &fslots[k], 1,
                                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    lvals[k] = ld->results[0];
                }
                IrInst *agg = ir_insert_before(i, IR_STRUCT_OP, lvals, nf,
                                               &(IrAttrs){.ty = st}, NULL, 0);
                repl_add(arena, &rl, i->results[0], agg->results[0]);
                *ONE_PUSH(arena, &dead) = i;
            } else if (i->op == IR_DEALLOC_STACK_OP) {
                for (uint32_t k = nf; k > 0; k--) {
                    (void)ir_insert_before(i, IR_DEALLOC_STACK_OP, &fslots[k - 1], 1,
                                           NULL, NULL, 0);
                }
                *ONE_PUSH(arena, &dead) = i;
            } else if (i->op == IR_BEGIN_ACCESS_OP || i->op == IR_END_ACCESS_OP ||
                       i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP) {
                *ONE_PUSH(arena, &dead) = i;
            }
            i = next;
        }
    }

    (void)repl_apply(f, arena, &rl);
    /* Remove instructions safely in multiple passes (leaves before defs). */
    for (int pass = 0; pass < 6; pass++) {
        bool removed = false;
        for (uint32_t k = 0; k < dead.count; k++) {
            IrInst *di = dead.items[k];
            if (!di->block) continue;
            bool unused = true;
            for (uint32_t r = 0; r < di->result_count; r++) {
                if (di->results[r]->uses != 0) { unused = false; break; }
            }
            if (unused) { ir_remove(di); removed = true; }
        }
        if (!removed) break;
    }
    return true;
}

static bool sroa_pass(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || !f->blocks.count || !f->value_count) return false;
    bool keep_scopes = keep_debug_scopes(m);
    bool *pinned = build_scope_pinned_values(f, arena);
    bool any = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; ) {
            IrInst *next = i->next;
            if (i->op == IR_ALLOC_STACK_OP) {
                if (try_sroa_slot(m, f, arena, i, pinned, keep_scopes)) any = true;
            }
            i = next;
        }
    }
    return any;
}

/* ---- Sub-pass 6c: hoist multi-instruction integer constants out of loops ---- */

static bool is_single_arm64_imm(uint64_t val, uint32_t bits) {
    uint64_t mask = width_mask(bits);
    uint64_t u = val & mask;
    if (u <= 0xFFFu) return true;
    if ((u & 0xFFFu) == 0 && (u >> 12) <= 0xFFFu) return true;
    uint64_t neg = (0u - u) & mask;
    if (neg <= 0xFFFu) return true;
    if ((neg & 0xFFFu) == 0 && (neg >> 12) <= 0xFFFu) return true;
    if (u != 0 && u != ~UINT64_C(0)) {
        unsigned esize = 64;
        while (esize > 2) {
            unsigned half = esize / 2;
            uint64_t hm = (UINT64_C(1) << half) - 1u;
            if (((u ^ (u >> half)) & hm) != 0) break;
            esize = half;
        }
        uint64_t em = esize == 64 ? ~UINT64_C(0) : ((UINT64_C(1) << esize) - 1u);
        uint64_t el = u & em;
        uint64_t rot = ((el << 1) | (el >> (esize - 1))) & em;
        uint64_t starts = el & ~rot;
        if (starts && (starts & (starts - 1u)) == 0) return true;
    }
    return false;
}

static bool hoist_loop_consts_pass(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || f->blocks.count < 2 || !f->value_count) return false;
    IrBlock *entry = f->blocks.items[0];
    if (!entry || !entry->last) return false;

    uint32_t rpo_n = 0;
    IrBlock *const *rpo = ir_order(f, arena, &rpo_n);
    if (rpo_n < 2) return false;
    uint32_t *pos = ONE_NEW_N(arena, uint32_t, f->block_count ? f->block_count : 1);
    for (uint32_t i = 0; i < f->block_count; i++) pos[i] = rpo_n;
    for (uint32_t i = 0; i < rpo_n; i++) {
        if (rpo[i]->id < f->block_count) pos[rpo[i]->id] = i;
    }

    bool *in_loop = ONE_NEW_N(arena, bool, f->block_count ? f->block_count : 1);
    bool has_loop = false;
    for (uint32_t i = 0; i < rpo_n; i++) {
        const IrBlock *bb = rpo[i];
        const IrInst *term = bb->last;
        if (!term || !term->at.succ_count) continue;
        for (uint32_t s = 0; s < term->at.succ_count; s++) {
            const IrBlock *dst = term->at.succs[s].block;
            if (!dst || dst->id >= f->block_count) continue;
            uint32_t dp = pos[dst->id];
            if (dp <= i && dp > 0) {
                has_loop = true;
                for (uint32_t k = dp; k <= i; k++) in_loop[rpo[k]->id] = true;
            }
        }
    }
    if (!has_loop) return false;

    bool *pinned = build_scope_pinned_values(f, arena);
    uint32_t hoisted = 0;
    const uint32_t max_hoist = 6u;
    for (uint32_t i = 1; i < rpo_n && hoisted < max_hoist; i++) {
        IrBlock *bb = rpo[i];
        if (!in_loop[bb->id]) continue;
        for (IrInst *ins = bb->first; ins && hoisted < max_hoist; ) {
            IrInst *next = ins->next;
            if (ins->op == IR_INTEGER_LITERAL_OP && ins->result_count == 1) {
                IrValue *v = ins->results[0];
                uint64_t val = 0;
                uint32_t bits = 0;
                if (v->uses > 0 && !(v->id < f->value_count && pinned[v->id]) &&
                    ir_opt_integer_literal(v, &val, &bits) && bits >= 32 &&
                    !is_single_arm64_imm(val, bits)) {
                    /* Detach from `bb` and insert before `entry->last`. */
                    if (ins->prev) ins->prev->next = ins->next;
                    else bb->first = ins->next;
                    if (ins->next) ins->next->prev = ins->prev;
                    else bb->last = ins->prev;
                    IrInst *term = entry->last;
                    ins->block = entry;
                    ins->prev = term->prev;
                    ins->next = term;
                    if (term->prev) term->prev->next = ins;
                    else entry->first = ins;
                    term->prev = ins;
                    hoisted++;
                }
            }
            ins = next;
        }
    }
    return hoisted > 0;
}

/* ---- Sub-pass 7: empty-block jump threading ---- */

typedef struct ForwardTarget {
    IrBlock *dest;
    uint32_t *perm;    /* dest param k reads forwarder param perm[k]; NULL if count == 0 */
    uint32_t count;
} ForwardTarget;

/* Recognizes a non-entry block containing only `br dest(...)` where either:
 *   - it has 0 params and dest gets 0 edge args, OR
 *   - it has P params and dest gets exactly P edge args that are a 1-to-1
 *     bijection over the block's own params (preserving exact ownership). */
static bool is_forwarder_block(const IrFunc *f, const IrBlock *b, const bool *pinned_block,
                               Arena *arena, ForwardTarget *out) {
    if (!b || b == f->blocks.items[0] || pinned_block[b->id]) return false;
    if (!b->first || b->first != b->last || b->first->op != IR_BR_OP) return false;
    const IrInst *br = b->first;
    if (br->at.succ_count != 1) return false;
    IrBlock *dest = br->at.succs[0].block;
    if (!dest || dest == b || dest == f->blocks.items[0]) return false;
    uint32_t np = b->params.count;
    uint32_t na = br->at.succs[0].count;
    if (np != na || br->operand_count != na) return false;
    if (np == 0) {
        *out = (ForwardTarget){.dest = dest, .perm = NULL, .count = 0};
        return true;
    }
    uint32_t *perm = ONE_NEW_N(arena, uint32_t, np);
    bool *used = ONE_NEW_N(arena, bool, np);
    for (uint32_t k = 0; k < na; k++) {
        const IrValue *op = br->operands[k];
        if (op->def || op->block != b || op->index >= np || used[op->index]) return false;
        used[op->index] = true;
        perm[k] = op->index;
    }
    *out = (ForwardTarget){.dest = dest, .perm = perm, .count = np};
    return true;
}

static bool copy_thread_pass(IrFunc *f, Arena *arena) {
    if (f->blocks.count < 2) return false;
    bool *pinned_block = build_scope_pinned_blocks(f, arena);
    ForwardTarget *fw = ONE_NEW_N(arena, ForwardTarget, f->block_count ? f->block_count : 1);
    bool any_fw = false;
    for (uint32_t b = 1; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (is_forwarder_block(f, bb, pinned_block, arena, &fw[bb->id])) any_fw = true;
    }
    if (!any_fw) return false;

    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        IrInst *term = bb->last;
        if (!term || !term->at.succ_count) continue;
        for (uint32_t s = 0; s < term->at.succ_count; s++) {
            IrSucc *edge = &term->at.succs[s];
            IrBlock *cur = edge->block;
            if (!cur || !fw[cur->id].dest) continue;

            /* Fast path: zero-arg forwarder chain works for any terminator. */
            if (edge->count == 0 && fw[cur->id].count == 0) {
                IrBlock *dest = cur;
                for (uint32_t steps = 0; steps < f->block_count && dest && fw[dest->id].dest && fw[dest->id].count == 0; steps++) {
                    if (fw[dest->id].dest == cur || fw[dest->id].dest == dest) break;
                    dest = fw[dest->id].dest;
                }
                if (dest && dest != cur) {
                    edge->block = dest;
                    changed = true;
                }
                continue;
            }

            /* 1-to-1 param forwarder: apply in place when terminator has no implicit params. */
            if (term->op != IR_BR_OP && term->op != IR_COND_BR_OP &&
                term->op != IR_SWITCH_VALUE_OP && term->op != IR_SWITCH_ENUM_ADDR_OP)
                continue;
            ForwardTarget ft = fw[cur->id];
            if (edge->count != ft.count || !ft.perm) continue;
            if (ft.dest == cur) continue;
            IrValue **orig = ONE_NEW_N(arena, IrValue *, ft.count);
            for (uint32_t k = 0; k < ft.count; k++) orig[k] = term->operands[edge->first + k];
            for (uint32_t k = 0; k < ft.count; k++) term->operands[edge->first + k] = orig[ft.perm[k]];
            edge->block = ft.dest;
            changed = true;
        }
    }
    if (changed) {
        ir_preds(f);
        ir_opt_cfg_remove_unreachable(f, arena);
    }
    return changed;
}

static bool parse_decimal_bits(StrView s, uint32_t bits, bool is_signed, bool is_bit, uint64_t *out) {
    if (!s.ptr || !s.len || !bits || bits > 64) return false;
    bool neg = s.ptr[0] == '-';
    uint32_t pos = (neg || s.ptr[0] == '+') ? 1u : 0u;
    if (pos == s.len) return false;
    uint64_t val = 0;
    for (uint32_t k = pos; k < s.len; k++) {
        unsigned d = (unsigned)(s.ptr[k] - '0');
        if (d > 9u || val > (UINT64_MAX - d) / 10u) return false;
        val = val * 10u + d;
    }
    uint64_t mask = width_mask(bits);
    if (is_bit) {
        if (val > 1u) return false;
        *out = val;
        return true;
    }
    if (neg) {
        if (val) {
            if (!is_signed) return false;
            if (bits == 64 ? val > (UINT64_C(1) << 63) : val > (UINT64_C(1) << (bits - 1u))) return false;
            val = (0u - val) & mask;
        }
    } else {
        if (is_signed) {
            uint64_t max_pos = bits == 64 ? UINT64_C(0x7FFFFFFFFFFFFFFF) : ((UINT64_C(1) << (bits - 1u)) - 1u);
            if (val > max_pos) return false;
        } else if (bits < 64 && (val & ~mask) != 0) {
            return false;
        }
    }
    *out = val & mask;
    return true;
}

/* ---- Sub-pass 8: concrete stdlib Int/UInt/Bool intrinsic lowering ---- */

typedef struct StdLitSpec {
    const char *symbol;
    const char *builtin_ty;
    uint32_t bits;
    bool is_signed;
    bool is_bit;
} StdLitSpec;

static const StdLitSpec k_std_lits[] = {
    {"$sSi22_builtinIntegerLiteralSiBI_tcfC",       "Int64", 64, true,  false},
    {"$sSu22_builtinIntegerLiteralSuBI_tcfC",       "Int64", 64, false, false},
    {"$ss4Int8V22_builtinIntegerLiteralABBI_tcfC",  "Int8",   8, true,  false},
    {"$ss5Int16V22_builtinIntegerLiteralABBI_tcfC", "Int16", 16, true,  false},
    {"$ss5Int32V22_builtinIntegerLiteralABBI_tcfC", "Int32", 32, true,  false},
    {"$ss5Int64V22_builtinIntegerLiteralABBI_tcfC", "Int64", 64, true,  false},
    {"$ss5UInt8V22_builtinIntegerLiteralABBI_tcfC", "Int8",   8, false, false},
    {"$ss6UInt16V22_builtinIntegerLiteralABBI_tcfC","Int16", 16, false, false},
    {"$ss6UInt32V22_builtinIntegerLiteralABBI_tcfC","Int32", 32, false, false},
    {"$ss6UInt64V22_builtinIntegerLiteralABBI_tcfC","Int64", 64, false, false},
    {"$sSb22_builtinBooleanLiteralSbBi1__tcfC",     "Int1",   1, false, true},
};

static bool single_builtin_field(IrModule *m, IrFunc *f, const Ty *struct_ty, const Ty *want_bi,
                                 const Dcl **field_out) {
    if (!struct_ty || !want_bi) return false;
    const Dcl *decl = ty_decl(struct_ty);
    if (!decl || decl->kind != DCL_STRUCT) return false;
    DclList fields;
    if (!dcl_fields(m->cx, decl, &fields) || fields.count != 1) return false;
    const Ty *ft = ty_of_member(m->cx, struct_ty, fields.items[0], f->generics);
    if (ft != want_bi) return false;
    *field_out = fields.items[0];
    return true;
}

static bool is_concrete_std_int(const Ty *ty, uint32_t *bits_out, bool *signed_out, const char **bi_name_out) {
    if (!ty) return false;
    const Dcl *d = ty_decl(ty);
    if (!d || d->kind != DCL_STRUCT || !d->parent || !sv_eq_cstr(d->parent->name, "Swift")) return false;
    if (sv_eq_cstr(d->name, "Int") || sv_eq_cstr(d->name, "Int64")) {
        *bits_out = 64; *signed_out = true; *bi_name_out = "Int64"; return true;
    }
    if (sv_eq_cstr(d->name, "UInt") || sv_eq_cstr(d->name, "UInt64")) {
        *bits_out = 64; *signed_out = false; *bi_name_out = "Int64"; return true;
    }
    if (sv_eq_cstr(d->name, "Int32"))  { *bits_out = 32; *signed_out = true;  *bi_name_out = "Int32"; return true; }
    if (sv_eq_cstr(d->name, "UInt32")) { *bits_out = 32; *signed_out = false; *bi_name_out = "Int32"; return true; }
    if (sv_eq_cstr(d->name, "Int16"))  { *bits_out = 16; *signed_out = true;  *bi_name_out = "Int16"; return true; }
    if (sv_eq_cstr(d->name, "UInt16")) { *bits_out = 16; *signed_out = false; *bi_name_out = "Int16"; return true; }
    if (sv_eq_cstr(d->name, "Int8"))   { *bits_out = 8;  *signed_out = true;  *bi_name_out = "Int8";  return true; }
    if (sv_eq_cstr(d->name, "UInt8"))  { *bits_out = 8;  *signed_out = false; *bi_name_out = "Int8";  return true; }
    return false;
}

static bool std_int_const_from_addr_or_val(const IrValue *v, const Dcl *field, uint64_t *val_out, uint32_t *bits_out) {
    if (!v || v->is_addr || !v->def) return false;
    if (v->def->op == IR_STRUCT_OP && v->def->operand_count == 1) {
        (void)field;
        return ir_opt_integer_literal(v->def->operands[0], val_out, bits_out);
    }
    return false;
}

static bool is_local_unescaped_slot(const IrFunc *f, const IrValue *slot, const IrInst *ignore_inst) {
    if (!slot || !slot->is_addr || !slot->def || slot->def->op != IR_ALLOC_STACK_OP) return false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i == ignore_inst) continue;
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n] != slot) continue;
                bool ok = (i->op == IR_STORE_OP && n == 1 && i->operand_count == 2 && i->operands[0] != slot) ||
                          (i->op == IR_LOAD_OP && n == 0 && i->operand_count == 1) ||
                          (i->op == IR_DEALLOC_STACK_OP && n == 0 && i->operand_count == 1) ||
                          (i->op == IR_DEBUG_VALUE_OP && n == 0);
                if (!ok) return false;
            }
        }
    }
    return true;
}

static bool std_int_const_in_block_addr(const IrFunc *f, const IrInst *before, const IrValue *addr,
                                        const Dcl *field, uint64_t *val_out, uint32_t *bits_out) {
    if (!addr || !addr->is_addr) return false;
    const bool addr_local = is_local_unescaped_slot(f, addr, before);
    for (const IrInst *p = before->prev; p; p = p->prev) {
        if (p->op == IR_STORE_OP) {
            if (p->operand_count != 2) return false;
            if (p->operands[1] == addr)
                return std_int_const_from_addr_or_val(p->operands[0], field, val_out, bits_out);
            /* Stop at any store that may alias `addr`; only skip provably disjoint local slots. */
            if (!addr_local && !is_local_unescaped_slot(f, p->operands[1], NULL))
                return false;
            continue;
        }
        if (p->op == IR_DEALLOC_STACK_OP && p->operand_count >= 1 && p->operands[0] == addr)
            return false;
        if (is_mem_barrier(p)) return false;
    }
    return false;
}

static IrValue *emit_bi1(IrFunc *f, IrInst *before, IrOp op, const char *bi_name,
                         IrValue *const *ops, uint32_t nops, const Ty *res_ty) {
    (void)f;
    IrInst *ins = ir_insert_before(before, op, ops, nops,
                                   &(IrAttrs){.text = sv_from_cstr(bi_name)}, &res_ty, 1);
    return ins && ins->result_count == 1 ? ins->results[0] : NULL;
}

static IrValue *emit_extract1(IrFunc *f, IrInst *before, IrValue *agg, const Dcl *field) {
    (void)f;
    IrInst *ins = ir_insert_before(before, IR_STRUCT_EXTRACT_OP, &agg, 1,
                                   &(IrAttrs){.decl = field}, NULL, 0);
    return ins && ins->result_count == 1 ? ins->results[0] : NULL;
}

static IrValue *emit_wrap1(IrFunc *f, IrInst *before, const Ty *struct_ty, IrValue *val) {
    (void)f;
    IrInst *ins = ir_insert_before(before, IR_STRUCT_OP, &val, 1,
                                   &(IrAttrs){.ty = struct_ty}, NULL, 0);
    return ins && ins->result_count == 1 ? ins->results[0] : NULL;
}

typedef enum StdOpKind {
    STD_OP_NONE = 0,
    STD_OP_ADD_WRAP, STD_OP_SUB_WRAP, STD_OP_MUL_WRAP,
    STD_OP_ADD_TRAP, STD_OP_SUB_TRAP, STD_OP_MUL_TRAP,
    STD_OP_AND, STD_OP_OR, STD_OP_XOR,
    STD_OP_SHL_WRAP, STD_OP_SHR_WRAP,
    STD_OP_SDIV_TRAP, STD_OP_SREM_TRAP, STD_OP_UDIV_TRAP, STD_OP_UREM_TRAP,
    STD_OP_FADD, STD_OP_FSUB, STD_OP_FMUL, STD_OP_FDIV,
    STD_OP_EQ, STD_OP_NE, STD_OP_LT, STD_OP_LE, STD_OP_GT, STD_OP_GE,
    STD_OP_NOT, STD_OP_FNEG,
} StdOpKind;

typedef struct StdDirectOp {
    const char *symbol;
    const char *bi_ty;
    uint32_t bits;
    bool is_signed;
    bool returns_bool;
    StdOpKind kind;
} StdDirectOp;

static const StdDirectOp k_std_direct_ops[] = {
    {"$sSi1poiyS2i_SitFZ",         "Int64",    64, true,  false, STD_OP_ADD_TRAP},
    {"$sSi1soiyS2i_SitFZ",         "Int64",    64, true,  false, STD_OP_SUB_TRAP},
    {"$sSi1moiyS2i_SitFZ",         "Int64",    64, true,  false, STD_OP_MUL_TRAP},
    {"$sSi1doiyS2i_SitFZ",         "Int64",    64, true,  false, STD_OP_SDIV_TRAP},
    {"$sSi1roiyS2i_SitFZ",         "Int64",    64, true,  false, STD_OP_SREM_TRAP},
    {"$sSi1aoiyS2i_SitFZ",         "Int64",    64, true,  false, STD_OP_AND},
    {"$sSi1ooiyS2i_SitFZ",         "Int64",    64, true,  false, STD_OP_OR},
    {"$sSi1xoiyS2i_SitFZ",         "Int64",    64, true,  false, STD_OP_XOR},
    {"$sSi3aggoiyS2i_SitFZ",       "Int64",    64, true,  false, STD_OP_SHR_WRAP},
    {"$sSi3alloiyS2i_SitFZ",       "Int64",    64, true,  false, STD_OP_SHL_WRAP},
    {"$sSi2eeoiySbSi_SitFZ",       "Int64",    64, true,  true,  STD_OP_EQ},
    {"$sSi2neoiySbSi_SitFZ",       "Int64",    64, true,  true,  STD_OP_NE},
    {"$sSi1loiySbSi_SitFZ",        "Int64",    64, true,  true,  STD_OP_LT},
    {"$sSi2leoiySbSi_SitFZ",       "Int64",    64, true,  true,  STD_OP_LE},
    {"$sSi1goiySbSi_SitFZ",        "Int64",    64, true,  true,  STD_OP_GT},
    {"$sSi2geoiySbSi_SitFZ",       "Int64",    64, true,  true,  STD_OP_GE},
    {"$sSu1poiyS2u_SutFZ",         "Int64",    64, false, false, STD_OP_ADD_TRAP},
    {"$sSu1soiyS2u_SutFZ",         "Int64",    64, false, false, STD_OP_SUB_TRAP},
    {"$sSu1moiyS2u_SutFZ",         "Int64",    64, false, false, STD_OP_MUL_TRAP},
    {"$sSu1doiyS2u_SutFZ",         "Int64",    64, false, false, STD_OP_UDIV_TRAP},
    {"$sSu1roiyS2u_SutFZ",         "Int64",    64, false, false, STD_OP_UREM_TRAP},
    {"$sSu1aoiyS2u_SutFZ",         "Int64",    64, false, false, STD_OP_AND},
    {"$sSu1ooiyS2u_SutFZ",         "Int64",    64, false, false, STD_OP_OR},
    {"$sSu1xoiyS2u_SutFZ",         "Int64",    64, false, false, STD_OP_XOR},
    {"$sSu3aggoiyS2u_SutFZ",       "Int64",    64, false, false, STD_OP_SHR_WRAP},
    {"$sSu3alloiyS2u_SutFZ",       "Int64",    64, false, false, STD_OP_SHL_WRAP},
    {"$sSu2eeoiySbSu_SutFZ",       "Int64",    64, false, true,  STD_OP_EQ},
    {"$sSu2neoiySbSu_SutFZ",       "Int64",    64, false, true,  STD_OP_NE},
    {"$sSu1loiySbSu_SutFZ",        "Int64",    64, false, true,  STD_OP_LT},
    {"$sSu2leoiySbSu_SutFZ",       "Int64",    64, false, true,  STD_OP_LE},
    {"$sSu1goiySbSu_SutFZ",        "Int64",    64, false, true,  STD_OP_GT},
    {"$sSu2geoiySbSu_SutFZ",       "Int64",    64, false, true,  STD_OP_GE},
    {"$ss5Int64V1poiyA2B_ABtFZ",   "Int64",    64, true,  false, STD_OP_ADD_TRAP},
    {"$ss5Int64V1soiyA2B_ABtFZ",   "Int64",    64, true,  false, STD_OP_SUB_TRAP},
    {"$ss5Int64V1moiyA2B_ABtFZ",   "Int64",    64, true,  false, STD_OP_MUL_TRAP},
    {"$ss5Int64V1doiyA2B_ABtFZ",   "Int64",    64, true,  false, STD_OP_SDIV_TRAP},
    {"$ss5Int64V1roiyA2B_ABtFZ",   "Int64",    64, true,  false, STD_OP_SREM_TRAP},
    {"$ss5Int64V1aoiyA2B_ABtFZ",   "Int64",    64, true,  false, STD_OP_AND},
    {"$ss5Int64V1ooiyA2B_ABtFZ",   "Int64",    64, true,  false, STD_OP_OR},
    {"$ss5Int64V1xoiyA2B_ABtFZ",   "Int64",    64, true,  false, STD_OP_XOR},
    {"$ss5Int64V3aggoiyA2B_ABtFZ", "Int64",    64, true,  false, STD_OP_SHR_WRAP},
    {"$ss5Int64V3alloiyA2B_ABtFZ", "Int64",    64, true,  false, STD_OP_SHL_WRAP},
    {"$ss5Int64V2eeoiySbAB_ABtFZ", "Int64",    64, true,  true,  STD_OP_EQ},
    {"$ss5Int64V2neoiySbAB_ABtFZ", "Int64",    64, true,  true,  STD_OP_NE},
    {"$ss5Int64V1loiySbAB_ABtFZ",  "Int64",    64, true,  true,  STD_OP_LT},
    {"$ss5Int64V2leoiySbAB_ABtFZ", "Int64",    64, true,  true,  STD_OP_LE},
    {"$ss5Int64V1goiySbAB_ABtFZ",  "Int64",    64, true,  true,  STD_OP_GT},
    {"$ss5Int64V2geoiySbAB_ABtFZ", "Int64",    64, true,  true,  STD_OP_GE},
    {"$ss6UInt64V1poiyA2B_ABtFZ",  "Int64",    64, false, false, STD_OP_ADD_TRAP},
    {"$ss6UInt64V1soiyA2B_ABtFZ",  "Int64",    64, false, false, STD_OP_SUB_TRAP},
    {"$ss6UInt64V1moiyA2B_ABtFZ",  "Int64",    64, false, false, STD_OP_MUL_TRAP},
    {"$ss6UInt64V1doiyA2B_ABtFZ",  "Int64",    64, false, false, STD_OP_UDIV_TRAP},
    {"$ss6UInt64V1roiyA2B_ABtFZ",  "Int64",    64, false, false, STD_OP_UREM_TRAP},
    {"$ss6UInt64V1aoiyA2B_ABtFZ",  "Int64",    64, false, false, STD_OP_AND},
    {"$ss6UInt64V1ooiyA2B_ABtFZ",  "Int64",    64, false, false, STD_OP_OR},
    {"$ss6UInt64V1xoiyA2B_ABtFZ",  "Int64",    64, false, false, STD_OP_XOR},
    {"$ss6UInt64V3aggoiyA2B_ABtFZ","Int64",    64, false, false, STD_OP_SHR_WRAP},
    {"$ss6UInt64V3alloiyA2B_ABtFZ","Int64",    64, false, false, STD_OP_SHL_WRAP},
    {"$ss6UInt64V2eeoiySbAB_ABtFZ","Int64",    64, false, true,  STD_OP_EQ},
    {"$ss6UInt64V2neoiySbAB_ABtFZ","Int64",    64, false, true,  STD_OP_NE},
    {"$ss6UInt64V1loiySbAB_ABtFZ", "Int64",    64, false, true,  STD_OP_LT},
    {"$ss6UInt64V2leoiySbAB_ABtFZ","Int64",    64, false, true,  STD_OP_LE},
    {"$ss6UInt64V1goiySbAB_ABtFZ", "Int64",    64, false, true,  STD_OP_GT},
    {"$ss6UInt64V2geoiySbAB_ABtFZ","Int64",    64, false, true,  STD_OP_GE},
    {"$ss6UInt32V1poiyA2B_ABtFZ",  "Int32",    32, false, false, STD_OP_ADD_TRAP},
    {"$ss6UInt32V1soiyA2B_ABtFZ",  "Int32",    32, false, false, STD_OP_SUB_TRAP},
    {"$ss6UInt32V1moiyA2B_ABtFZ",  "Int32",    32, false, false, STD_OP_MUL_TRAP},
    {"$ss6UInt32V1doiyA2B_ABtFZ",  "Int32",    32, false, false, STD_OP_UDIV_TRAP},
    {"$ss6UInt32V1roiyA2B_ABtFZ",  "Int32",    32, false, false, STD_OP_UREM_TRAP},
    {"$ss6UInt32V1aoiyA2B_ABtFZ",  "Int32",    32, false, false, STD_OP_AND},
    {"$ss6UInt32V1ooiyA2B_ABtFZ",  "Int32",    32, false, false, STD_OP_OR},
    {"$ss6UInt32V1xoiyA2B_ABtFZ",  "Int32",    32, false, false, STD_OP_XOR},
    {"$ss6UInt32V3aggoiyA2B_ABtFZ","Int32",    32, false, false, STD_OP_SHR_WRAP},
    {"$ss6UInt32V3alloiyA2B_ABtFZ","Int32",    32, false, false, STD_OP_SHL_WRAP},
    {"$ss6UInt32V2eeoiySbAB_ABtFZ","Int32",    32, false, true,  STD_OP_EQ},
    {"$ss6UInt32V2neoiySbAB_ABtFZ","Int32",    32, false, true,  STD_OP_NE},
    {"$ss6UInt32V1loiySbAB_ABtFZ", "Int32",    32, false, true,  STD_OP_LT},
    {"$ss6UInt32V2leoiySbAB_ABtFZ","Int32",    32, false, true,  STD_OP_LE},
    {"$ss6UInt32V1goiySbAB_ABtFZ", "Int32",    32, false, true,  STD_OP_GT},
    {"$ss6UInt32V2geoiySbAB_ABtFZ","Int32",    32, false, true,  STD_OP_GE},
    {"$ss5Int32V1poiyA2B_ABtFZ",   "Int32",    32, true,  false, STD_OP_ADD_TRAP},
    {"$ss5Int32V1soiyA2B_ABtFZ",   "Int32",    32, true,  false, STD_OP_SUB_TRAP},
    {"$ss5Int32V1moiyA2B_ABtFZ",   "Int32",    32, true,  false, STD_OP_MUL_TRAP},
    {"$ss5Int32V1doiyA2B_ABtFZ",   "Int32",    32, true,  false, STD_OP_SDIV_TRAP},
    {"$ss5Int32V1roiyA2B_ABtFZ",   "Int32",    32, true,  false, STD_OP_SREM_TRAP},
    {"$ss5Int32V1aoiyA2B_ABtFZ",   "Int32",    32, true,  false, STD_OP_AND},
    {"$ss5Int32V1ooiyA2B_ABtFZ",   "Int32",    32, true,  false, STD_OP_OR},
    {"$ss5Int32V1xoiyA2B_ABtFZ",   "Int32",    32, true,  false, STD_OP_XOR},
    {"$ss5Int32V3aggoiyA2B_ABtFZ", "Int32",    32, true,  false, STD_OP_SHR_WRAP},
    {"$ss5Int32V3alloiyA2B_ABtFZ", "Int32",    32, true,  false, STD_OP_SHL_WRAP},
    {"$ss5Int32V2eeoiySbAB_ABtFZ", "Int32",    32, true,  true,  STD_OP_EQ},
    {"$ss5Int32V2neoiySbAB_ABtFZ", "Int32",    32, true,  true,  STD_OP_NE},
    {"$ss5Int32V1loiySbAB_ABtFZ",  "Int32",    32, true,  true,  STD_OP_LT},
    {"$ss5Int32V2leoiySbAB_ABtFZ", "Int32",    32, true,  true,  STD_OP_LE},
    {"$ss5Int32V1goiySbAB_ABtFZ",  "Int32",    32, true,  true,  STD_OP_GT},
    {"$ss5Int32V2geoiySbAB_ABtFZ", "Int32",    32, true,  true,  STD_OP_GE},
    {"$ss5Int16V1poiyA2B_ABtFZ",   "Int16",    16, true,  false, STD_OP_ADD_TRAP},
    {"$ss5Int16V1soiyA2B_ABtFZ",   "Int16",    16, true,  false, STD_OP_SUB_TRAP},
    {"$ss5Int16V1moiyA2B_ABtFZ",   "Int16",    16, true,  false, STD_OP_MUL_TRAP},
    {"$ss5Int16V1doiyA2B_ABtFZ",   "Int16",    16, true,  false, STD_OP_SDIV_TRAP},
    {"$ss5Int16V1roiyA2B_ABtFZ",   "Int16",    16, true,  false, STD_OP_SREM_TRAP},
    {"$ss5Int16V1aoiyA2B_ABtFZ",   "Int16",    16, true,  false, STD_OP_AND},
    {"$ss5Int16V1ooiyA2B_ABtFZ",   "Int16",    16, true,  false, STD_OP_OR},
    {"$ss5Int16V1xoiyA2B_ABtFZ",   "Int16",    16, true,  false, STD_OP_XOR},
    {"$ss5Int16V3aggoiyA2B_ABtFZ", "Int16",    16, true,  false, STD_OP_SHR_WRAP},
    {"$ss5Int16V3alloiyA2B_ABtFZ", "Int16",    16, true,  false, STD_OP_SHL_WRAP},
    {"$ss5Int16V2eeoiySbAB_ABtFZ", "Int16",    16, true,  true,  STD_OP_EQ},
    {"$ss5Int16V2neoiySbAB_ABtFZ", "Int16",    16, true,  true,  STD_OP_NE},
    {"$ss5Int16V1loiySbAB_ABtFZ",  "Int16",    16, true,  true,  STD_OP_LT},
    {"$ss5Int16V2leoiySbAB_ABtFZ", "Int16",    16, true,  true,  STD_OP_LE},
    {"$ss5Int16V1goiySbAB_ABtFZ",  "Int16",    16, true,  true,  STD_OP_GT},
    {"$ss5Int16V2geoiySbAB_ABtFZ", "Int16",    16, true,  true,  STD_OP_GE},
    {"$ss6UInt16V1poiyA2B_ABtFZ",  "Int16",    16, false, false, STD_OP_ADD_TRAP},
    {"$ss6UInt16V1soiyA2B_ABtFZ",  "Int16",    16, false, false, STD_OP_SUB_TRAP},
    {"$ss6UInt16V1moiyA2B_ABtFZ",  "Int16",    16, false, false, STD_OP_MUL_TRAP},
    {"$ss6UInt16V1doiyA2B_ABtFZ",  "Int16",    16, false, false, STD_OP_UDIV_TRAP},
    {"$ss6UInt16V1roiyA2B_ABtFZ",  "Int16",    16, false, false, STD_OP_UREM_TRAP},
    {"$ss6UInt16V1aoiyA2B_ABtFZ",  "Int16",    16, false, false, STD_OP_AND},
    {"$ss6UInt16V1ooiyA2B_ABtFZ",  "Int16",    16, false, false, STD_OP_OR},
    {"$ss6UInt16V1xoiyA2B_ABtFZ",  "Int16",    16, false, false, STD_OP_XOR},
    {"$ss6UInt16V3aggoiyA2B_ABtFZ","Int16",    16, false, false, STD_OP_SHR_WRAP},
    {"$ss6UInt16V3alloiyA2B_ABtFZ","Int16",    16, false, false, STD_OP_SHL_WRAP},
    {"$ss6UInt16V2eeoiySbAB_ABtFZ","Int16",    16, false, true,  STD_OP_EQ},
    {"$ss6UInt16V2neoiySbAB_ABtFZ","Int16",    16, false, true,  STD_OP_NE},
    {"$ss6UInt16V1loiySbAB_ABtFZ", "Int16",    16, false, true,  STD_OP_LT},
    {"$ss6UInt16V2leoiySbAB_ABtFZ","Int16",    16, false, true,  STD_OP_LE},
    {"$ss6UInt16V1goiySbAB_ABtFZ", "Int16",    16, false, true,  STD_OP_GT},
    {"$ss6UInt16V2geoiySbAB_ABtFZ","Int16",    16, false, true,  STD_OP_GE},
    {"$ss4Int8V1poiyA2B_ABtFZ",    "Int8",      8, true,  false, STD_OP_ADD_TRAP},
    {"$ss4Int8V1soiyA2B_ABtFZ",    "Int8",      8, true,  false, STD_OP_SUB_TRAP},
    {"$ss4Int8V1moiyA2B_ABtFZ",    "Int8",      8, true,  false, STD_OP_MUL_TRAP},
    {"$ss4Int8V1doiyA2B_ABtFZ",    "Int8",      8, true,  false, STD_OP_SDIV_TRAP},
    {"$ss4Int8V1roiyA2B_ABtFZ",    "Int8",      8, true,  false, STD_OP_SREM_TRAP},
    {"$ss4Int8V1aoiyA2B_ABtFZ",    "Int8",      8, true,  false, STD_OP_AND},
    {"$ss4Int8V1ooiyA2B_ABtFZ",    "Int8",      8, true,  false, STD_OP_OR},
    {"$ss4Int8V1xoiyA2B_ABtFZ",    "Int8",      8, true,  false, STD_OP_XOR},
    {"$ss4Int8V3aggoiyA2B_ABtFZ",  "Int8",      8, true,  false, STD_OP_SHR_WRAP},
    {"$ss4Int8V3alloiyA2B_ABtFZ",  "Int8",      8, true,  false, STD_OP_SHL_WRAP},
    {"$ss4Int8V2eeoiySbAB_ABtFZ",  "Int8",      8, true,  true,  STD_OP_EQ},
    {"$ss4Int8V2neoiySbAB_ABtFZ",  "Int8",      8, true,  true,  STD_OP_NE},
    {"$ss4Int8V1loiySbAB_ABtFZ",   "Int8",      8, true,  true,  STD_OP_LT},
    {"$ss4Int8V2leoiySbAB_ABtFZ",  "Int8",      8, true,  true,  STD_OP_LE},
    {"$ss4Int8V1goiySbAB_ABtFZ",   "Int8",      8, true,  true,  STD_OP_GT},
    {"$ss4Int8V2geoiySbAB_ABtFZ",  "Int8",      8, true,  true,  STD_OP_GE},
    {"$ss5UInt8V1poiyA2B_ABtFZ",   "Int8",      8, false, false, STD_OP_ADD_TRAP},
    {"$ss5UInt8V1soiyA2B_ABtFZ",   "Int8",      8, false, false, STD_OP_SUB_TRAP},
    {"$ss5UInt8V1moiyA2B_ABtFZ",   "Int8",      8, false, false, STD_OP_MUL_TRAP},
    {"$ss5UInt8V1doiyA2B_ABtFZ",   "Int8",      8, false, false, STD_OP_UDIV_TRAP},
    {"$ss5UInt8V1roiyA2B_ABtFZ",   "Int8",      8, false, false, STD_OP_UREM_TRAP},
    {"$ss5UInt8V1aoiyA2B_ABtFZ",   "Int8",      8, false, false, STD_OP_AND},
    {"$ss5UInt8V1ooiyA2B_ABtFZ",   "Int8",      8, false, false, STD_OP_OR},
    {"$ss5UInt8V1xoiyA2B_ABtFZ",   "Int8",      8, false, false, STD_OP_XOR},
    {"$ss5UInt8V3aggoiyA2B_ABtFZ", "Int8",      8, false, false, STD_OP_SHR_WRAP},
    {"$ss5UInt8V3alloiyA2B_ABtFZ", "Int8",      8, false, false, STD_OP_SHL_WRAP},
    {"$ss5UInt8V2eeoiySbAB_ABtFZ", "Int8",      8, false, true,  STD_OP_EQ},
    {"$ss5UInt8V2neoiySbAB_ABtFZ", "Int8",      8, false, true,  STD_OP_NE},
    {"$ss5UInt8V1loiySbAB_ABtFZ",  "Int8",      8, false, true,  STD_OP_LT},
    {"$ss5UInt8V2leoiySbAB_ABtFZ", "Int8",      8, false, true,  STD_OP_LE},
    {"$ss5UInt8V1goiySbAB_ABtFZ",  "Int8",      8, false, true,  STD_OP_GT},
    {"$ss5UInt8V2geoiySbAB_ABtFZ", "Int8",      8, false, true,  STD_OP_GE},
    {"$sSd1sopyS2dFZ",             "FPIEEE64", 64, false, false, STD_OP_FNEG},
    {"$sSd1poiyS2d_SdtFZ",         "FPIEEE64", 64, false, false, STD_OP_FADD},
    {"$sSd1soiyS2d_SdtFZ",         "FPIEEE64", 64, false, false, STD_OP_FSUB},
    {"$sSd1moiyS2d_SdtFZ",         "FPIEEE64", 64, false, false, STD_OP_FMUL},
    {"$sSd1doiyS2d_SdtFZ",         "FPIEEE64", 64, false, false, STD_OP_FDIV},
    {"$sSf1sopyS2fFZ",             "FPIEEE32", 32, false, false, STD_OP_FNEG},
    {"$sSf1poiyS2f_SftFZ",         "FPIEEE32", 32, false, false, STD_OP_FADD},
    {"$sSf1soiyS2f_SftFZ",         "FPIEEE32", 32, false, false, STD_OP_FSUB},
    {"$sSf1moiyS2f_SftFZ",         "FPIEEE32", 32, false, false, STD_OP_FMUL},
    {"$sSf1doiyS2f_SftFZ",         "FPIEEE32", 32, false, false, STD_OP_FDIV},
    {"$sSb1nopyS2bFZ",             "Int1",      1, false, true,  STD_OP_NOT},
    {"$sSb2eeoiySbSb_SbtFZ",       "Int1",      1, false, true,  STD_OP_EQ},
    {"$sSb2neoiySbSb_SbtFZ",       "Int1",      1, false, true,  STD_OP_NE},
};

typedef struct StdCompoundOp {
    const char *symbol;
    const char *bi_ty;
    uint32_t bits;
    bool is_signed;
    StdOpKind kind;
} StdCompoundOp;

static const StdCompoundOp k_std_compound_ops[] = {
    {"$sSi2peoiyySiz_SitFZ",         "Int64",    64, true,  STD_OP_ADD_TRAP},
    {"$sSi2seoiyySiz_SitFZ",         "Int64",    64, true,  STD_OP_SUB_TRAP},
    {"$sSi2meoiyySiz_SitFZ",         "Int64",    64, true,  STD_OP_MUL_TRAP},
    {"$sSi2deoiyySiz_SitFZ",         "Int64",    64, true,  STD_OP_SDIV_TRAP},
    {"$sSi2reoiyySiz_SitFZ",         "Int64",    64, true,  STD_OP_SREM_TRAP},
    {"$sSi2aeoiyySiz_SitFZ",         "Int64",    64, true,  STD_OP_AND},
    {"$sSi2oeoiyySiz_SitFZ",         "Int64",    64, true,  STD_OP_OR},
    {"$sSi2xeoiyySiz_SitFZ",         "Int64",    64, true,  STD_OP_XOR},
    {"$sSu2peoiyySuz_SutFZ",         "Int64",    64, false, STD_OP_ADD_TRAP},
    {"$sSu2seoiyySuz_SutFZ",         "Int64",    64, false, STD_OP_SUB_TRAP},
    {"$sSu2meoiyySuz_SutFZ",         "Int64",    64, false, STD_OP_MUL_TRAP},
    {"$sSu2deoiyySuz_SutFZ",         "Int64",    64, false, STD_OP_UDIV_TRAP},
    {"$sSu2reoiyySuz_SutFZ",         "Int64",    64, false, STD_OP_UREM_TRAP},
    {"$sSu2aeoiyySuz_SutFZ",         "Int64",    64, false, STD_OP_AND},
    {"$sSu2oeoiyySuz_SutFZ",         "Int64",    64, false, STD_OP_OR},
    {"$sSu2xeoiyySuz_SutFZ",         "Int64",    64, false, STD_OP_XOR},
    {"$ss5Int64V2peoiyyABz_ABtFZ",   "Int64",    64, true,  STD_OP_ADD_TRAP},
    {"$ss5Int64V2seoiyyABz_ABtFZ",   "Int64",    64, true,  STD_OP_SUB_TRAP},
    {"$ss5Int64V2meoiyyABz_ABtFZ",   "Int64",    64, true,  STD_OP_MUL_TRAP},
    {"$ss5Int64V2deoiyyABz_ABtFZ",   "Int64",    64, true,  STD_OP_SDIV_TRAP},
    {"$ss5Int64V2reoiyyABz_ABtFZ",   "Int64",    64, true,  STD_OP_SREM_TRAP},
    {"$ss5Int64V2aeoiyyABz_ABtFZ",   "Int64",    64, true,  STD_OP_AND},
    {"$ss5Int64V2oeoiyyABz_ABtFZ",   "Int64",    64, true,  STD_OP_OR},
    {"$ss5Int64V2xeoiyyABz_ABtFZ",   "Int64",    64, true,  STD_OP_XOR},
    {"$ss6UInt64V2peoiyyABz_ABtFZ",  "Int64",    64, false, STD_OP_ADD_TRAP},
    {"$ss6UInt64V2seoiyyABz_ABtFZ",  "Int64",    64, false, STD_OP_SUB_TRAP},
    {"$ss6UInt64V2meoiyyABz_ABtFZ",  "Int64",    64, false, STD_OP_MUL_TRAP},
    {"$ss6UInt64V2deoiyyABz_ABtFZ",  "Int64",    64, false, STD_OP_UDIV_TRAP},
    {"$ss6UInt64V2reoiyyABz_ABtFZ",  "Int64",    64, false, STD_OP_UREM_TRAP},
    {"$ss6UInt64V2aeoiyyABz_ABtFZ",  "Int64",    64, false, STD_OP_AND},
    {"$ss6UInt64V2oeoiyyABz_ABtFZ",  "Int64",    64, false, STD_OP_OR},
    {"$ss6UInt64V2xeoiyyABz_ABtFZ",  "Int64",    64, false, STD_OP_XOR},
    {"$ss5Int32V2peoiyyABz_ABtFZ",   "Int32",    32, true,  STD_OP_ADD_TRAP},
    {"$ss5Int32V2seoiyyABz_ABtFZ",   "Int32",    32, true,  STD_OP_SUB_TRAP},
    {"$ss5Int32V2meoiyyABz_ABtFZ",   "Int32",    32, true,  STD_OP_MUL_TRAP},
    {"$ss5Int32V2deoiyyABz_ABtFZ",   "Int32",    32, true,  STD_OP_SDIV_TRAP},
    {"$ss5Int32V2reoiyyABz_ABtFZ",   "Int32",    32, true,  STD_OP_SREM_TRAP},
    {"$ss5Int32V2aeoiyyABz_ABtFZ",   "Int32",    32, true,  STD_OP_AND},
    {"$ss5Int32V2oeoiyyABz_ABtFZ",   "Int32",    32, true,  STD_OP_OR},
    {"$ss5Int32V2xeoiyyABz_ABtFZ",   "Int32",    32, true,  STD_OP_XOR},
    {"$ss6UInt32V2peoiyyABz_ABtFZ",  "Int32",    32, false, STD_OP_ADD_TRAP},
    {"$ss6UInt32V2seoiyyABz_ABtFZ",  "Int32",    32, false, STD_OP_SUB_TRAP},
    {"$ss6UInt32V2meoiyyABz_ABtFZ",  "Int32",    32, false, STD_OP_MUL_TRAP},
    {"$ss6UInt32V2deoiyyABz_ABtFZ",  "Int32",    32, false, STD_OP_UDIV_TRAP},
    {"$ss6UInt32V2reoiyyABz_ABtFZ",  "Int32",    32, false, STD_OP_UREM_TRAP},
    {"$ss6UInt32V2aeoiyyABz_ABtFZ",  "Int32",    32, false, STD_OP_AND},
    {"$ss6UInt32V2oeoiyyABz_ABtFZ",  "Int32",    32, false, STD_OP_OR},
    {"$ss6UInt32V2xeoiyyABz_ABtFZ",  "Int32",    32, false, STD_OP_XOR},
    {"$ss5Int16V2peoiyyABz_ABtFZ",   "Int16",    16, true,  STD_OP_ADD_TRAP},
    {"$ss5Int16V2seoiyyABz_ABtFZ",   "Int16",    16, true,  STD_OP_SUB_TRAP},
    {"$ss5Int16V2meoiyyABz_ABtFZ",   "Int16",    16, true,  STD_OP_MUL_TRAP},
    {"$ss5Int16V2deoiyyABz_ABtFZ",   "Int16",    16, true,  STD_OP_SDIV_TRAP},
    {"$ss5Int16V2reoiyyABz_ABtFZ",   "Int16",    16, true,  STD_OP_SREM_TRAP},
    {"$ss5Int16V2aeoiyyABz_ABtFZ",   "Int16",    16, true,  STD_OP_AND},
    {"$ss5Int16V2oeoiyyABz_ABtFZ",   "Int16",    16, true,  STD_OP_OR},
    {"$ss5Int16V2xeoiyyABz_ABtFZ",   "Int16",    16, true,  STD_OP_XOR},
    {"$ss6UInt16V2peoiyyABz_ABtFZ",  "Int16",    16, false, STD_OP_ADD_TRAP},
    {"$ss6UInt16V2seoiyyABz_ABtFZ",  "Int16",    16, false, STD_OP_SUB_TRAP},
    {"$ss6UInt16V2meoiyyABz_ABtFZ",  "Int16",    16, false, STD_OP_MUL_TRAP},
    {"$ss6UInt16V2deoiyyABz_ABtFZ",  "Int16",    16, false, STD_OP_UDIV_TRAP},
    {"$ss6UInt16V2reoiyyABz_ABtFZ",  "Int16",    16, false, STD_OP_UREM_TRAP},
    {"$ss6UInt16V2aeoiyyABz_ABtFZ",  "Int16",    16, false, STD_OP_AND},
    {"$ss6UInt16V2oeoiyyABz_ABtFZ",  "Int16",    16, false, STD_OP_OR},
    {"$ss6UInt16V2xeoiyyABz_ABtFZ",  "Int16",    16, false, STD_OP_XOR},
    {"$ss4Int8V2peoiyyABz_ABtFZ",    "Int8",      8, true,  STD_OP_ADD_TRAP},
    {"$ss4Int8V2seoiyyABz_ABtFZ",    "Int8",      8, true,  STD_OP_SUB_TRAP},
    {"$ss4Int8V2meoiyyABz_ABtFZ",    "Int8",      8, true,  STD_OP_MUL_TRAP},
    {"$ss4Int8V2deoiyyABz_ABtFZ",    "Int8",      8, true,  STD_OP_SDIV_TRAP},
    {"$ss4Int8V2reoiyyABz_ABtFZ",    "Int8",      8, true,  STD_OP_SREM_TRAP},
    {"$ss4Int8V2aeoiyyABz_ABtFZ",    "Int8",      8, true,  STD_OP_AND},
    {"$ss4Int8V2oeoiyyABz_ABtFZ",    "Int8",      8, true,  STD_OP_OR},
    {"$ss4Int8V2xeoiyyABz_ABtFZ",    "Int8",      8, true,  STD_OP_XOR},
    {"$ss5UInt8V2peoiyyABz_ABtFZ",   "Int8",      8, false, STD_OP_ADD_TRAP},
    {"$ss5UInt8V2seoiyyABz_ABtFZ",   "Int8",      8, false, STD_OP_SUB_TRAP},
    {"$ss5UInt8V2meoiyyABz_ABtFZ",   "Int8",      8, false, STD_OP_MUL_TRAP},
    {"$ss5UInt8V2deoiyyABz_ABtFZ",   "Int8",      8, false, STD_OP_UDIV_TRAP},
    {"$ss5UInt8V2reoiyyABz_ABtFZ",   "Int8",      8, false, STD_OP_UREM_TRAP},
    {"$ss5UInt8V2aeoiyyABz_ABtFZ",   "Int8",      8, false, STD_OP_AND},
    {"$ss5UInt8V2oeoiyyABz_ABtFZ",   "Int8",      8, false, STD_OP_OR},
    {"$ss5UInt8V2xeoiyyABz_ABtFZ",   "Int8",      8, false, STD_OP_XOR},
    {"$sSd2peoiyySdz_SdtFZ",         "FPIEEE64", 64, false, STD_OP_FADD},
    {"$sSd2seoiyySdz_SdtFZ",         "FPIEEE64", 64, false, STD_OP_FSUB},
    {"$sSd2meoiyySdz_SdtFZ",         "FPIEEE64", 64, false, STD_OP_FMUL},
    {"$sSd2deoiyySdz_SdtFZ",         "FPIEEE64", 64, false, STD_OP_FDIV},
    {"$sSf2peoiyySfz_SftFZ",         "FPIEEE32", 32, false, STD_OP_FADD},
    {"$sSf2seoiyySfz_SftFZ",         "FPIEEE32", 32, false, STD_OP_FSUB},
    {"$sSf2meoiyySfz_SftFZ",         "FPIEEE32", 32, false, STD_OP_FMUL},
    {"$sSf2deoiyySfz_SftFZ",         "FPIEEE32", 32, false, STD_OP_FDIV},
};

static bool is_concrete_std_fp(const Ty *ty, const char **bi_name_out) {
    if (!ty) return false;
    const Dcl *d = ty_decl(ty);
    if (!d || d->kind != DCL_STRUCT || !d->parent || !sv_eq_cstr(d->parent->name, "Swift")) return false;
    if (sv_eq_cstr(d->name, "Double")) { *bi_name_out = "FPIEEE64"; return true; }
    if (sv_eq_cstr(d->name, "Float"))  { *bi_name_out = "FPIEEE32"; return true; }
    return false;
}

static IrValue *emit_std_trap_div(IrFunc *f, IrInst *before, const Ty *bi_ty, const Ty *i1_ty,
                                  const char *bi_name, uint32_t bits, bool is_signed,
                                  const char *op_name, IrValue *av, IrValue *bv) {
    char cname[48];
    snprintf(cname, sizeof cname, "cmp_eq_%s", bi_name);
    IrValue *zero = emit_int_const(f, before, bi_ty, bits, 0);
    if (!zero) return NULL;
    IrValue *zops[2] = {bv, zero};
    IrValue *is_zero = emit_bi1(f, before, IR_BUILTIN_OP, cname, zops, 2, i1_ty);
    if (!is_zero) return NULL;
    (void)ir_insert_before(before, IR_COND_FAIL_OP, &is_zero, 1,
                           &(IrAttrs){.text = sv_from_cstr("division by zero")}, NULL, 0);
    if (is_signed) {
        uint64_t smin_bits = UINT64_C(1) << (bits - 1u);
        uint64_t neg1_bits = width_mask(bits);
        IrValue *smin_c = emit_int_const(f, before, bi_ty, bits, smin_bits);
        IrValue *neg1_c = emit_int_const(f, before, bi_ty, bits, neg1_bits);
        if (!smin_c || !neg1_c) return NULL;
        IrValue *m1ops[2] = {bv, neg1_c};
        IrValue *is_m1 = emit_bi1(f, before, IR_BUILTIN_OP, cname, m1ops, 2, i1_ty);
        IrValue *minops[2] = {av, smin_c};
        IrValue *is_min = is_m1 ? emit_bi1(f, before, IR_BUILTIN_OP, cname, minops, 2, i1_ty) : NULL;
        IrValue *aops[2] = {is_min, is_m1};
        IrValue *is_ov = is_min ? emit_bi1(f, before, IR_BUILTIN_OP, "and_Int1", aops, 2, i1_ty) : NULL;
        if (!is_ov) return NULL;
        (void)ir_insert_before(before, IR_COND_FAIL_OP, &is_ov, 1,
                               &(IrAttrs){.text = sv_from_cstr("arithmetic overflow")}, NULL, 0);
    }
    IrValue *ops[2] = {av, bv};
    return emit_bi1(f, before, IR_BUILTIN_OP, op_name, ops, 2, bi_ty);
}

static const char *std_op_builtin_name(StdOpKind kind, bool is_signed, const char *bi_ty, char *buf, size_t cap) {
    const char *stem = NULL;
    switch (kind) {
    case STD_OP_ADD_WRAP: stem = "add"; break;
    case STD_OP_SUB_WRAP: stem = "sub"; break;
    case STD_OP_MUL_WRAP: stem = "mul"; break;
    case STD_OP_ADD_TRAP: stem = is_signed ? "sadd_with_overflow" : "uadd_with_overflow"; break;
    case STD_OP_SUB_TRAP: stem = is_signed ? "ssub_with_overflow" : "usub_with_overflow"; break;
    case STD_OP_MUL_TRAP: stem = is_signed ? "smul_with_overflow" : "umul_with_overflow"; break;
    case STD_OP_AND: stem = "and"; break;
    case STD_OP_OR:  stem = "or";  break;
    case STD_OP_XOR: stem = "xor"; break;
    case STD_OP_SHL_WRAP: stem = "shl"; break;
    case STD_OP_SHR_WRAP: stem = is_signed ? "ashr" : "lshr"; break;
    case STD_OP_SDIV_TRAP: stem = "sdiv"; break;
    case STD_OP_SREM_TRAP: stem = "srem"; break;
    case STD_OP_UDIV_TRAP: stem = "udiv"; break;
    case STD_OP_UREM_TRAP: stem = "urem"; break;
    case STD_OP_FADD: stem = "fadd"; break;
    case STD_OP_FSUB: stem = "fsub"; break;
    case STD_OP_FMUL: stem = "fmul"; break;
    case STD_OP_FDIV: stem = "fdiv"; break;
    case STD_OP_FNEG: stem = "fneg"; break;
    case STD_OP_EQ:  stem = "cmp_eq"; break;
    case STD_OP_NE:  stem = "cmp_ne"; break;
    case STD_OP_LT:  stem = is_signed ? "cmp_slt" : "cmp_ult"; break;
    case STD_OP_LE:  stem = is_signed ? "cmp_sle" : "cmp_ule"; break;
    case STD_OP_GT:  stem = is_signed ? "cmp_sgt" : "cmp_ugt"; break;
    case STD_OP_GE:  stem = is_signed ? "cmp_sge" : "cmp_uge"; break;
    default: return NULL;
    }
    snprintf(buf, cap, "%s_%s", stem, bi_ty);
    return buf;
}

static bool try_lower_stdlib_apply(IrModule *m, IrFunc *f, Arena *arena, IrInst *i,
                                   ReplList *rl, InstVec *dead) {
    if (i->op != IR_APPLY_OP || i->operand_count < 2) return false;
    uint32_t own = ir_own_operands(i);
    if (own != i->operand_count) return false;
    IrValue *callee = i->operands[0];
    if (!callee || !callee->def) return false;
    const IrInst *cdef = callee->def;

    /* Case A: concrete literal init apply -> integer_literal + struct */
    if (cdef->op == IR_FUNCTION_REF_OP && cdef->at.func && cdef->at.func->symbol &&
        i->result_count == 1 && own == 3) {
        const char *sym = cdef->at.func->symbol;
        for (size_t k = 0; k < sizeof(k_std_lits) / sizeof(k_std_lits[0]); k++) {
            const StdLitSpec *sp = &k_std_lits[k];
            if (strcmp(sym, sp->symbol) != 0) continue;
            const IrValue *lv = i->operands[1];
            if (!lv || lv->is_addr || !lv->def || lv->def->op != IR_INTEGER_LITERAL_OP) return false;
            const Ty *bi_ty = ty_builtin(m->cx, sp->builtin_ty);
            const Dcl *fld = NULL;
            if (!single_builtin_field(m, f, i->results[0]->ty, bi_ty, &fld)) return false;
            uint64_t val = 0;
            if (!parse_decimal_bits(lv->def->at.text, sp->bits, sp->is_signed, sp->is_bit, &val)) return false;
            IrValue *lit = emit_int_const(f, i, bi_ty, sp->bits, val);
            IrValue *wrapped = lit ? emit_wrap1(f, i, i->results[0]->ty, lit) : NULL;
            if (!wrapped) return false;
            repl_add(arena, rl, i->results[0], wrapped);
            *ONE_PUSH(arena, dead) = i;
            return true;
        }
    }

    /* Case A2: concrete Float/Double conversions (FP literal init lowering is
     * deferred to ir_opt_loop_fp.c so dot/matvec/affine loop fusion matches first). */
    if (cdef->op == IR_FUNCTION_REF_OP && cdef->at.func && cdef->at.func->symbol &&
        i->result_count == 1 && !i->results[0]->is_addr && i->results[0]->own == IR_NONE && own == 3) {
        const char *sym = cdef->at.func->symbol;
        bool is_d_from_f = strcmp(sym, "$sSdySdSfcfC") == 0;
        bool is_f_from_d = strcmp(sym, "$sSfySfSdcfC") == 0;
        if (is_d_from_f || is_f_from_d) {
            IrValue *xv = i->operands[1];
            if (!xv || xv->is_addr || xv->own != IR_NONE) return false;
            const char *src_bi_name = is_d_from_f ? "FPIEEE32" : "FPIEEE64";
            const char *dst_bi_name = is_d_from_f ? "FPIEEE64" : "FPIEEE32";
            const Ty *src_bi_ty = ty_builtin(m->cx, src_bi_name);
            const Ty *dst_bi_ty = ty_builtin(m->cx, dst_bi_name);
            const Dcl *src_fld = NULL, *dst_fld = NULL;
            if (!single_builtin_field(m, f, xv->ty, src_bi_ty, &src_fld)) return false;
            if (!single_builtin_field(m, f, i->results[0]->ty, dst_bi_ty, &dst_fld)) return false;
            IrValue *raw = emit_extract1(f, i, xv, src_fld);
            const char *bname = is_d_from_f ? "fpext_FPIEEE32_FPIEEE64" : "fptrunc_FPIEEE64_FPIEEE32";
            IrValue *conv = raw ? emit_bi1(f, i, IR_BUILTIN_OP, bname, &raw, 1, dst_bi_ty) : NULL;
            IrValue *wrapped = conv ? emit_wrap1(f, i, i->results[0]->ty, conv) : NULL;
            if (!wrapped) return false;
            repl_add(arena, rl, i->results[0], wrapped);
            *ONE_PUSH(arena, dead) = i;
            return true;
        }
    }

    /* Case B: concrete direct Swift.Int / Swift.UInt64 / Swift.Bool operators */
    if (cdef->op == IR_FUNCTION_REF_OP && cdef->at.func && cdef->at.func->symbol &&
        i->result_count == 1 && !i->results[0]->is_addr && i->results[0]->own == IR_NONE) {
        const char *sym = cdef->at.func->symbol;
        for (size_t k = 0; k < sizeof(k_std_direct_ops) / sizeof(k_std_direct_ops[0]); k++) {
            const StdDirectOp *op = &k_std_direct_ops[k];
            if (strcmp(sym, op->symbol) != 0) continue;
            const Ty *bi_ty = ty_builtin(m->cx, op->bi_ty);
            const Ty *i1_ty = ty_builtin(m->cx, "Int1");
            const Dcl *arg_fld = NULL, *res_fld = NULL;
            if (op->kind == STD_OP_NOT) {
                if (own != 3 || i->operands[1]->is_addr || i->operands[1]->own != IR_NONE) return false;
                if (!single_builtin_field(m, f, i->operands[1]->ty, bi_ty, &arg_fld)) return false;
                if (i->results[0]->ty != i->operands[1]->ty) return false;
                IrValue *xv = emit_extract1(f, i, i->operands[1], arg_fld);
                IrValue *one = xv ? emit_int_const(f, i, i1_ty, 1, 1) : NULL;
                IrValue *ops[2] = {xv, one};
                IrValue *rv = one ? emit_bi1(f, i, IR_BUILTIN_OP, "xor_Int1", ops, 2, i1_ty) : NULL;
                IrValue *wrapped = rv ? emit_wrap1(f, i, i->results[0]->ty, rv) : NULL;
                if (!wrapped) return false;
                repl_add(arena, rl, i->results[0], wrapped);
                *ONE_PUSH(arena, dead) = i;
                return true;
            }
            if (op->kind == STD_OP_FNEG) {
                if (own != 3 || i->operands[1]->is_addr || i->operands[1]->own != IR_NONE) return false;
                if (!single_builtin_field(m, f, i->operands[1]->ty, bi_ty, &arg_fld)) return false;
                if (i->results[0]->ty != i->operands[1]->ty) return false;
                char bname[48];
                const char *nm = std_op_builtin_name(op->kind, false, op->bi_ty, bname, sizeof bname);
                if (!nm) return false;
                IrValue *xv = emit_extract1(f, i, i->operands[1], arg_fld);
                IrValue *rv = xv ? emit_bi1(f, i, IR_BUILTIN_OP, nm, &xv, 1, bi_ty) : NULL;
                IrValue *wrapped = rv ? emit_wrap1(f, i, i->results[0]->ty, rv) : NULL;
                if (!wrapped) return false;
                repl_add(arena, rl, i->results[0], wrapped);
                *ONE_PUSH(arena, dead) = i;
                return true;
            }
            if (own != 4) return false;
            IrValue *a = i->operands[1], *b = i->operands[2];
            if (a->is_addr || b->is_addr || a->own != IR_NONE || b->own != IR_NONE || a->ty != b->ty) return false;
            if (!single_builtin_field(m, f, a->ty, bi_ty, &arg_fld)) return false;
            const Ty *res_bi = op->returns_bool ? i1_ty : bi_ty;
            if (!single_builtin_field(m, f, i->results[0]->ty, res_bi, &res_fld)) return false;
            IrValue *av = emit_extract1(f, i, a, arg_fld);
            IrValue *bv = av ? emit_extract1(f, i, b, arg_fld) : NULL;
            if (!bv) return false;
            char bname[48];
            const char *nm = std_op_builtin_name(op->kind, op->is_signed, op->bi_ty, bname, sizeof bname);
            if (!nm) return false;
            IrValue *rv = NULL;
            if (op->kind == STD_OP_ADD_TRAP || op->kind == STD_OP_SUB_TRAP || op->kind == STD_OP_MUL_TRAP) {
                TyElem elems[2] = {{.type = bi_ty}, {.type = i1_ty}};
                const Ty *tup_ty = ty_tuple(m->cx, elems, 2);
                IrValue *zero = emit_int_const(f, i, i1_ty, 1, 0);
                if (!zero || !tup_ty) return false;
                IrValue *ops[3] = {av, bv, zero};
                IrValue *tup = emit_bi1(f, i, IR_BUILTIN_OP, nm, ops, 3, tup_ty);
                if (!tup) return false;
                IrInst *v_ex = ir_insert_before(i, IR_TUPLE_EXTRACT_OP, &tup, 1, &(IrAttrs){.index = 0}, NULL, 0);
                IrInst *o_ex = v_ex ? ir_insert_before(i, IR_TUPLE_EXTRACT_OP, &tup, 1, &(IrAttrs){.index = 1}, NULL, 0) : NULL;
                if (!o_ex || !v_ex->result_count || !o_ex->result_count) return false;
                (void)ir_insert_before(i, IR_COND_FAIL_OP, &o_ex->results[0], 1,
                                       &(IrAttrs){.text = sv_from_cstr("arithmetic overflow")}, NULL, 0);
                rv = v_ex->results[0];
            } else if (op->kind == STD_OP_SDIV_TRAP || op->kind == STD_OP_SREM_TRAP ||
                       op->kind == STD_OP_UDIV_TRAP || op->kind == STD_OP_UREM_TRAP) {
                uint64_t cb = 0;
                bool hb = std_int_const_from_addr_or_val(b, arg_fld, &cb, NULL);
                if (m->cx->options && m->cx->options->optimize == ONE_LEVEL_SIZE) {
                    uint64_t neg1 = width_mask(op->bits);
                    if (!hb || cb == 0 || (op->is_signed && cb == neg1)) return false;
                }
                rv = emit_std_trap_div(f, i, bi_ty, i1_ty, op->bi_ty, op->bits, op->is_signed, nm, av, bv);
            } else if (op->kind == STD_OP_SHL_WRAP || op->kind == STD_OP_SHR_WRAP) {
                /* Swift wrapping shifts mask the shift count modulo bitWidth (exact ARM64 semantics). */
                char mname[48];
                snprintf(mname, sizeof mname, "and_%s", op->bi_ty);
                IrValue *mask_c = emit_int_const(f, i, bi_ty, op->bits, (uint64_t)(op->bits - 1u));
                IrValue *mops[2] = {bv, mask_c};
                IrValue *masked = mask_c ? emit_bi1(f, i, IR_BUILTIN_OP, mname, mops, 2, bi_ty) : NULL;
                if (!masked) return false;
                IrValue *ops[2] = {av, masked};
                rv = emit_bi1(f, i, IR_BUILTIN_OP, nm, ops, 2, res_bi);
            } else {
                IrValue *ops[2] = {av, bv};
                rv = emit_bi1(f, i, IR_BUILTIN_OP, nm, ops, 2, res_bi);
            }
            IrValue *wrapped = rv ? emit_wrap1(f, i, i->results[0]->ty, rv) : NULL;
            if (!wrapped) return false;
            repl_add(arena, rl, i->results[0], wrapped);
            *ONE_PUSH(arena, dead) = i;
            return true;
        }
    }

    /* Case C: generic FixedWidthInteger.&+ / &- / &* specialized to concrete Int/UInt */
    if (i->result_count == 0 && own == 5) {
        IrValue *out_a = i->operands[1], *lhs_a = i->operands[2], *rhs_a = i->operands[3];
        if (!out_a->is_addr || !lhs_a->is_addr || !rhs_a->is_addr) return false;
        const Ty *self_ty = out_a->ty;
        if (lhs_a->ty != self_ty || rhs_a->ty != self_ty) return false;
        uint32_t bits = 0;
        bool is_signed = false;
        const char *bi_name = NULL;
        if (!is_concrete_std_int(self_ty, &bits, &is_signed, &bi_name)) return false;
        const Ty *bi_ty = ty_builtin(m->cx, bi_name);
        const Dcl *fld = NULL;
        if (!single_builtin_field(m, f, self_ty, bi_ty, &fld)) return false;

        StdOpKind kind = STD_OP_NONE;
        if (cdef->op == IR_FUNCTION_REF_OP && cdef->at.func && cdef->at.func->symbol) {
            const char *sym = cdef->at.func->symbol;
            if (strcmp(sym, "$ss17FixedWidthIntegerPsE2apoiyxx_xtFZ") == 0) kind = STD_OP_ADD_WRAP;
            else if (strcmp(sym, "$ss17FixedWidthIntegerPsE2asoiyxx_xtFZ") == 0) kind = STD_OP_SUB_WRAP;
        } else if (cdef->op == IR_WITNESS_METHOD_OP && cdef->at.decl && cdef->at.ty == self_ty) {
            if (sv_eq_cstr(cdef->at.decl->name, "&*")) kind = STD_OP_MUL_WRAP;
        }
        if (kind == STD_OP_NONE) return false;
        char bname[48];
        const char *nm = std_op_builtin_name(kind, is_signed, bi_name, bname, sizeof bname);
        if (!nm) return false;
        IrInst *lv = ir_insert_before(i, IR_LOAD_OP, &lhs_a, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        IrInst *rv = lv ? ir_insert_before(i, IR_LOAD_OP, &rhs_a, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0) : NULL;
        if (!rv || !lv->result_count || !rv->result_count) return false;
        IrValue *av = emit_extract1(f, i, lv->results[0], fld);
        IrValue *bv = av ? emit_extract1(f, i, rv->results[0], fld) : NULL;
        IrValue *ops[2] = {av, bv};
        IrValue *res_b = bv ? emit_bi1(f, i, IR_BUILTIN_OP, nm, ops, 2, bi_ty) : NULL;
        IrValue *wrapped = res_b ? emit_wrap1(f, i, self_ty, res_b) : NULL;
        if (!wrapped) return false;
        IrValue *sops[2] = {wrapped, out_a};
        (void)ir_insert_before(i, IR_STORE_OP, sops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        *ONE_PUSH(arena, dead) = i;
        return true;
    }

    /* Case D: generic BinaryInteger.>> / << / >>= / <<= specialized to concrete Int/UInt.
     * Uses a single shift instruction for proven in-range constants and exact
     * branchless Swift smart-shift semantics for dynamic counts. */
    if (i->result_count == 0 && (own == 5 || own == 4) && cdef->op == IR_WITNESS_METHOD_OP &&
        cdef->at.decl &&
        (sv_eq_cstr(cdef->at.decl->name, own == 4 ? "<<=" : "<<") ||
         sv_eq_cstr(cdef->at.decl->name, own == 4 ? ">>=" : ">>"))) {
        bool is_eq = (own == 4);
        bool is_shl = sv_eq_cstr(cdef->at.decl->name, is_eq ? "<<=" : "<<");
        IrValue *out_a = i->operands[1];
        IrValue *lhs_a = is_eq ? i->operands[1] : i->operands[2];
        IrValue *rhs_a = is_eq ? i->operands[2] : i->operands[3];
        if (!out_a->is_addr || !lhs_a->is_addr || !rhs_a->is_addr) return false;
        const Ty *self_ty = out_a->ty;
        if (lhs_a->ty != self_ty || cdef->at.ty != self_ty) return false;
        uint32_t bits = 0, rhs_bits = 0;
        bool is_signed = false, rhs_signed = false;
        const char *bi_name = NULL, *rhs_bi_name = NULL;
        if (!is_concrete_std_int(self_ty, &bits, &is_signed, &bi_name)) return false;
        if (!is_concrete_std_int(rhs_a->ty, &rhs_bits, &rhs_signed, &rhs_bi_name)) return false;
        const Ty *bi_ty = ty_builtin(m->cx, bi_name);
        const Ty *rhs_bi_ty = ty_builtin(m->cx, rhs_bi_name);
        const Ty *i64_ty = ty_builtin(m->cx, "Int64");
        const Ty *i1_ty = ty_builtin(m->cx, "Int1");
        const Dcl *fld = NULL, *rhs_fld = NULL;
        if (!bi_ty || !rhs_bi_ty || !i64_ty || !i1_ty) return false;
        if (!single_builtin_field(m, f, self_ty, bi_ty, &fld)) return false;
        if (!single_builtin_field(m, f, rhs_a->ty, rhs_bi_ty, &rhs_fld)) return false;

        /* Load operands before writing out_a (handles lhs_a == rhs_a / out_a == lhs_a). */
        IrInst *lv = ir_insert_before(i, IR_LOAD_OP, &lhs_a, 1,
                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        if (!lv || !lv->result_count) return false;
        IrValue *av = emit_extract1(f, i, lv->results[0], fld);
        if (!av) return false;

        uint64_t sh = 0;
        uint32_t sh_bits = 0;
        IrValue *res_b = NULL;
        if (std_int_const_in_block_addr(f, i, rhs_a, rhs_fld, &sh, &sh_bits) &&
            !(rhs_signed && (int64_t)sign_ext(sh, rhs_bits) < 0) && sh < bits) {
            char bname[48];
            snprintf(bname, sizeof bname, "%s_%s",
                     is_shl ? "shl" : (is_signed ? "ashr" : "lshr"), bi_name);
            IrValue *shv = emit_int_const(f, i, bi_ty, bits, sh);
            IrValue *ops[2] = {av, shv};
            res_b = shv ? emit_bi1(f, i, IR_BUILTIN_OP, bname, ops, 2, bi_ty) : NULL;
        } else {
            IrInst *rv = ir_insert_before(i, IR_LOAD_OP, &rhs_a, 1,
                                          &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            if (!rv || !rv->result_count) return false;
            IrValue *bv = emit_extract1(f, i, rv->results[0], rhs_fld);
            if (!bv) return false;
            IrValue *r64 = bv;
            if (rhs_bits < 64) {
                char ename[48];
                snprintf(ename, sizeof ename, "%s_%s_Int64",
                         rhs_signed ? "sext" : "zext", rhs_bi_name);
                r64 = emit_bi1(f, i, IR_BUILTIN_OP, ename, &bv, 1, i64_ty);
                if (!r64) return false;
            }
            char bname[48];
            IrValue *w64 = emit_int_const(f, i, i64_ty, 64, bits);
            IrValue *m64 = emit_int_const(f, i, i64_ty, 64, bits - 1u);
            IrValue *z_bi = emit_int_const(f, i, bi_ty, bits, 0);
            if (!w64 || !m64 || !z_bi) return false;
            IrValue *in_pos_ops[2] = {r64, w64};
            IrValue *in_pos = emit_bi1(f, i, IR_BUILTIN_OP, "cmp_ult_Int64", in_pos_ops, 2, i1_ty);
            IrValue *sh_pos64_ops[2] = {r64, m64};
            IrValue *sh_pos64 = emit_bi1(f, i, IR_BUILTIN_OP, "and_Int64", sh_pos64_ops, 2, i64_ty);
            IrValue *sh_pos = sh_pos64;
            if (bits < 64 && sh_pos64) {
                snprintf(bname, sizeof bname, "trunc_Int64_%s", bi_name);
                sh_pos = emit_bi1(f, i, IR_BUILTIN_OP, bname, &sh_pos64, 1, bi_ty);
            }
            snprintf(bname, sizeof bname, "%s_%s",
                     is_shl ? "shl" : (is_signed ? "ashr" : "lshr"), bi_name);
            IrValue *pos_ops[2] = {av, sh_pos};
            IrValue *pos_raw = sh_pos ? emit_bi1(f, i, IR_BUILTIN_OP, bname, pos_ops, 2, bi_ty) : NULL;
            snprintf(bname, sizeof bname, "zext_Int1_%s", bi_name);
            IrValue *z_pos = in_pos ? emit_bi1(f, i, IR_BUILTIN_OP, bname, &in_pos, 1, bi_ty) : NULL;
            snprintf(bname, sizeof bname, "sub_%s", bi_name);
            IrValue *mp_ops[2] = {z_bi, z_pos};
            IrValue *mask_pos = z_pos ? emit_bi1(f, i, IR_BUILTIN_OP, bname, mp_ops, 2, bi_ty) : NULL;
            snprintf(bname, sizeof bname, "and_%s", bi_name);
            IrValue *ap_ops[2] = {pos_raw, mask_pos};
            IrValue *acc = (pos_raw && mask_pos)
                               ? emit_bi1(f, i, IR_BUILTIN_OP, bname, ap_ops, 2, bi_ty)
                               : NULL;
            if (!acc) return false;

            IrValue *sign_fill = NULL;
            if (is_signed) {
                IrValue *wm1 = emit_int_const(f, i, bi_ty, bits, bits - 1u);
                snprintf(bname, sizeof bname, "ashr_%s", bi_name);
                IrValue *sf_ops[2] = {av, wm1};
                sign_fill = wm1 ? emit_bi1(f, i, IR_BUILTIN_OP, bname, sf_ops, 2, bi_ty) : NULL;
                if (!sign_fill) return false;
            }
            if (is_signed && !is_shl) {
                IrValue *tp_ops[2] = {r64, w64};
                IrValue *too_pos = emit_bi1(f, i, IR_BUILTIN_OP,
                                            rhs_signed ? "cmp_sge_Int64" : "cmp_uge_Int64",
                                            tp_ops, 2, i1_ty);
                snprintf(bname, sizeof bname, "zext_Int1_%s", bi_name);
                IrValue *zf = too_pos ? emit_bi1(f, i, IR_BUILTIN_OP, bname, &too_pos, 1, bi_ty) : NULL;
                snprintf(bname, sizeof bname, "sub_%s", bi_name);
                IrValue *mf_ops[2] = {z_bi, zf};
                IrValue *mf = zf ? emit_bi1(f, i, IR_BUILTIN_OP, bname, mf_ops, 2, bi_ty) : NULL;
                snprintf(bname, sizeof bname, "and_%s", bi_name);
                IrValue *ff_ops[2] = {sign_fill, mf};
                IrValue *fv = mf ? emit_bi1(f, i, IR_BUILTIN_OP, bname, ff_ops, 2, bi_ty) : NULL;
                snprintf(bname, sizeof bname, "or_%s", bi_name);
                IrValue *oo_ops[2] = {acc, fv};
                acc = fv ? emit_bi1(f, i, IR_BUILTIN_OP, bname, oo_ops, 2, bi_ty) : NULL;
                if (!acc) return false;
            }
            if (rhs_signed) {
                IrValue *z64 = emit_int_const(f, i, i64_ty, 64, 0);
                IrValue *one64 = emit_int_const(f, i, i64_ty, 64, 1);
                IrValue *wm1_64 = emit_int_const(f, i, i64_ty, 64, bits - 1u);
                if (!z64 || !one64 || !wm1_64) return false;
                IrValue *neg_ops[2] = {z64, r64};
                IrValue *neg64 = emit_bi1(f, i, IR_BUILTIN_OP, "sub_Int64", neg_ops, 2, i64_ty);
                IrValue *nm1_ops[2] = {neg64, one64};
                IrValue *neg_m1 = neg64 ? emit_bi1(f, i, IR_BUILTIN_OP, "sub_Int64", nm1_ops, 2, i64_ty) : NULL;
                IrValue *in_neg_ops[2] = {neg_m1, wm1_64};
                IrValue *in_neg = neg_m1 ? emit_bi1(f, i, IR_BUILTIN_OP, "cmp_ult_Int64", in_neg_ops, 2, i1_ty) : NULL;
                IrValue *sh_neg64_ops[2] = {neg64, m64};
                IrValue *sh_neg64 = neg64 ? emit_bi1(f, i, IR_BUILTIN_OP, "and_Int64", sh_neg64_ops, 2, i64_ty) : NULL;
                IrValue *sh_neg = sh_neg64;
                if (bits < 64 && sh_neg64) {
                    snprintf(bname, sizeof bname, "trunc_Int64_%s", bi_name);
                    sh_neg = emit_bi1(f, i, IR_BUILTIN_OP, bname, &sh_neg64, 1, bi_ty);
                }
                snprintf(bname, sizeof bname, "%s_%s",
                         is_shl ? (is_signed ? "ashr" : "lshr") : "shl", bi_name);
                IrValue *nops[2] = {av, sh_neg};
                IrValue *neg_raw = sh_neg ? emit_bi1(f, i, IR_BUILTIN_OP, bname, nops, 2, bi_ty) : NULL;
                snprintf(bname, sizeof bname, "zext_Int1_%s", bi_name);
                IrValue *z_neg = in_neg ? emit_bi1(f, i, IR_BUILTIN_OP, bname, &in_neg, 1, bi_ty) : NULL;
                snprintf(bname, sizeof bname, "sub_%s", bi_name);
                IrValue *mn_ops[2] = {z_bi, z_neg};
                IrValue *mask_neg = z_neg ? emit_bi1(f, i, IR_BUILTIN_OP, bname, mn_ops, 2, bi_ty) : NULL;
                snprintf(bname, sizeof bname, "and_%s", bi_name);
                IrValue *an_ops[2] = {neg_raw, mask_neg};
                IrValue *part_neg = (neg_raw && mask_neg)
                                        ? emit_bi1(f, i, IR_BUILTIN_OP, bname, an_ops, 2, bi_ty)
                                        : NULL;
                snprintf(bname, sizeof bname, "or_%s", bi_name);
                IrValue *oa_ops[2] = {acc, part_neg};
                acc = part_neg ? emit_bi1(f, i, IR_BUILTIN_OP, bname, oa_ops, 2, bi_ty) : NULL;
                if (!acc) return false;

                if (is_signed && is_shl) {
                    IrValue *neg_lim_ops[2] = {z64, w64};
                    IrValue *neg_lim = emit_bi1(f, i, IR_BUILTIN_OP, "sub_Int64", neg_lim_ops, 2, i64_ty);
                    IrValue *tn_ops[2] = {r64, neg_lim};
                    IrValue *too_neg = neg_lim ? emit_bi1(f, i, IR_BUILTIN_OP, "cmp_sle_Int64", tn_ops, 2, i1_ty) : NULL;
                    snprintf(bname, sizeof bname, "zext_Int1_%s", bi_name);
                    IrValue *znf = too_neg ? emit_bi1(f, i, IR_BUILTIN_OP, bname, &too_neg, 1, bi_ty) : NULL;
                    snprintf(bname, sizeof bname, "sub_%s", bi_name);
                    IrValue *mnf_ops[2] = {z_bi, znf};
                    IrValue *mnf = znf ? emit_bi1(f, i, IR_BUILTIN_OP, bname, mnf_ops, 2, bi_ty) : NULL;
                    snprintf(bname, sizeof bname, "and_%s", bi_name);
                    IrValue *fnf_ops[2] = {sign_fill, mnf};
                    IrValue *fnf = mnf ? emit_bi1(f, i, IR_BUILTIN_OP, bname, fnf_ops, 2, bi_ty) : NULL;
                    snprintf(bname, sizeof bname, "or_%s", bi_name);
                    IrValue *on_ops[2] = {acc, fnf};
                    acc = fnf ? emit_bi1(f, i, IR_BUILTIN_OP, bname, on_ops, 2, bi_ty) : NULL;
                    if (!acc) return false;
                }
            }
            res_b = acc;
        }
        IrValue *wrapped = res_b ? emit_wrap1(f, i, self_ty, res_b) : NULL;
        if (!wrapped) return false;
        IrValue *sops[2] = {wrapped, out_a};
        (void)ir_insert_before(i, IR_STORE_OP, sops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        *ONE_PUSH(arena, dead) = i;
        return true;
    }

    /* Case E: generic FixedWidthInteger.&+= / &-= / &*= specialized to concrete Int/UInt */
    if (i->result_count == 0 && own == 4 && cdef->op == IR_FUNCTION_REF_OP &&
        cdef->at.func && cdef->at.func->symbol) {
        const char *sym = cdef->at.func->symbol;
        StdOpKind kind = STD_OP_NONE;
        if (strcmp(sym, "$ss17FixedWidthIntegerPsE3apeoiyyxz_xtFZ") == 0) kind = STD_OP_ADD_WRAP;
        else if (strcmp(sym, "$ss17FixedWidthIntegerPsE3aseoiyyxz_xtFZ") == 0) kind = STD_OP_SUB_WRAP;
        else if (strcmp(sym, "$ss17FixedWidthIntegerPsE3ameoiyyxz_xtFZ") == 0) kind = STD_OP_MUL_WRAP;
        if (kind != STD_OP_NONE) {
            IrValue *lhs_a = i->operands[1], *rhs_a = i->operands[2];
            if (!lhs_a->is_addr || !rhs_a->is_addr || lhs_a->ty != rhs_a->ty) return false;
            const Ty *self_ty = lhs_a->ty;
            uint32_t bits = 0;
            bool is_signed = false;
            const char *bi_name = NULL;
            if (!is_concrete_std_int(self_ty, &bits, &is_signed, &bi_name)) return false;
            const Ty *bi_ty = ty_builtin(m->cx, bi_name);
            const Dcl *fld = NULL;
            if (!single_builtin_field(m, f, self_ty, bi_ty, &fld)) return false;
            char bname[48];
            const char *nm = std_op_builtin_name(kind, is_signed, bi_name, bname, sizeof bname);
            if (!nm) return false;
            /* Load both operands before storing back so lhs_a == rhs_a stays exact. */
            IrInst *lv = ir_insert_before(i, IR_LOAD_OP, &lhs_a, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            IrInst *rv = lv ? ir_insert_before(i, IR_LOAD_OP, &rhs_a, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0) : NULL;
            if (!rv || !lv->result_count || !rv->result_count) return false;
            IrValue *av = emit_extract1(f, i, lv->results[0], fld);
            IrValue *bv = av ? emit_extract1(f, i, rv->results[0], fld) : NULL;
            IrValue *ops[2] = {av, bv};
            IrValue *res_b = bv ? emit_bi1(f, i, IR_BUILTIN_OP, nm, ops, 2, bi_ty) : NULL;
            IrValue *wrapped = res_b ? emit_wrap1(f, i, self_ty, res_b) : NULL;
            if (!wrapped) return false;
            IrValue *sops[2] = {wrapped, lhs_a};
            (void)ir_insert_before(i, IR_STORE_OP, sops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            *ONE_PUSH(arena, dead) = i;
            return true;
        }
    }

    /* Case F: concrete Int / UInt64 / Double / Float direct-value compound ops */
    if (i->result_count == 0 && own == 4 && cdef->op == IR_FUNCTION_REF_OP &&
        cdef->at.func && cdef->at.func->symbol) {
        const char *sym = cdef->at.func->symbol;
        for (size_t k = 0; k < sizeof(k_std_compound_ops) / sizeof(k_std_compound_ops[0]); k++) {
            const StdCompoundOp *op = &k_std_compound_ops[k];
            if (strcmp(sym, op->symbol) != 0) continue;
            IrValue *lhs_a = i->operands[1], *rhs = i->operands[2];
            if (!lhs_a->is_addr || rhs->is_addr || rhs->own != IR_NONE || lhs_a->ty != rhs->ty) return false;
            const Ty *self_ty = lhs_a->ty;
            const Ty *bi_ty = ty_builtin(m->cx, op->bi_ty);
            const Ty *i1_ty = ty_builtin(m->cx, "Int1");
            const Dcl *fld = NULL;
            if (!single_builtin_field(m, f, self_ty, bi_ty, &fld)) return false;
            if (op->kind == STD_OP_SDIV_TRAP || op->kind == STD_OP_SREM_TRAP ||
                op->kind == STD_OP_UDIV_TRAP || op->kind == STD_OP_UREM_TRAP) {
                if (m->cx->options && m->cx->options->optimize == ONE_LEVEL_SIZE) return false;
            }
            char bname[48];
            const char *nm = std_op_builtin_name(op->kind, op->is_signed, op->bi_ty, bname, sizeof bname);
            if (!nm) return false;
            IrInst *lv = ir_insert_before(i, IR_LOAD_OP, &lhs_a, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            if (!lv || !lv->result_count) return false;
            IrValue *av = emit_extract1(f, i, lv->results[0], fld);
            IrValue *bv = av ? emit_extract1(f, i, rhs, fld) : NULL;
            if (!bv) return false;
            IrValue *res_b = NULL;
            if (op->kind == STD_OP_ADD_TRAP || op->kind == STD_OP_SUB_TRAP || op->kind == STD_OP_MUL_TRAP) {
                TyElem elems[2] = {{.type = bi_ty}, {.type = i1_ty}};
                const Ty *tup_ty = ty_tuple(m->cx, elems, 2);
                IrValue *zero = emit_int_const(f, i, i1_ty, 1, 0);
                if (!zero || !tup_ty) return false;
                IrValue *ops[3] = {av, bv, zero};
                IrValue *tup = emit_bi1(f, i, IR_BUILTIN_OP, nm, ops, 3, tup_ty);
                if (!tup) return false;
                IrInst *v_ex = ir_insert_before(i, IR_TUPLE_EXTRACT_OP, &tup, 1, &(IrAttrs){.index = 0}, NULL, 0);
                IrInst *o_ex = v_ex ? ir_insert_before(i, IR_TUPLE_EXTRACT_OP, &tup, 1, &(IrAttrs){.index = 1}, NULL, 0) : NULL;
                if (!o_ex || !v_ex->result_count || !o_ex->result_count) return false;
                (void)ir_insert_before(i, IR_COND_FAIL_OP, &o_ex->results[0], 1,
                                       &(IrAttrs){.text = sv_from_cstr("arithmetic overflow")}, NULL, 0);
                res_b = v_ex->results[0];
            } else if (op->kind == STD_OP_SDIV_TRAP || op->kind == STD_OP_SREM_TRAP ||
                       op->kind == STD_OP_UDIV_TRAP || op->kind == STD_OP_UREM_TRAP) {
                res_b = emit_std_trap_div(f, i, bi_ty, i1_ty, op->bi_ty, op->bits, op->is_signed, nm, av, bv);
            } else {
                IrValue *ops[2] = {av, bv};
                res_b = emit_bi1(f, i, IR_BUILTIN_OP, nm, ops, 2, bi_ty);
            }
            IrValue *wrapped = res_b ? emit_wrap1(f, i, self_ty, res_b) : NULL;
            if (!wrapped) return false;
            IrValue *sops[2] = {wrapped, lhs_a};
            (void)ir_insert_before(i, IR_STORE_OP, sops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            *ONE_PUSH(arena, dead) = i;
            return true;
        }
    }

    /* Case G: concrete FixedWidthInteger.init<T: BinaryInteger>(_ source: T)
     * lowered to direct zext/sext/trunc with exact trapping range checks. */
    if (i->result_count == 0 && own == 4 && cdef->op == IR_FUNCTION_REF_OP &&
        cdef->at.func && cdef->at.func->symbol) {
        const char *sym = cdef->at.func->symbol;
        bool is_u_init = strcmp(sym, "$sSUss17FixedWidthIntegerRzrlEyxqd__cSzRd__lufC") == 0;
        bool is_s_init = strcmp(sym, "$sSZss17FixedWidthIntegerRzrlEyxqd__cSzRd__lufC") == 0;
        if (is_u_init || is_s_init) {
            IrValue *out_a = i->operands[1], *src_a = i->operands[2];
            if (!out_a->is_addr || !src_a->is_addr) return false;
            uint32_t dst_bits = 0, src_bits = 0;
            bool dst_signed = false, src_signed = false;
            const char *dst_bi = NULL, *src_bi = NULL;
            if (!is_concrete_std_int(out_a->ty, &dst_bits, &dst_signed, &dst_bi)) return false;
            if (!is_concrete_std_int(src_a->ty, &src_bits, &src_signed, &src_bi)) return false;
            if (is_u_init && dst_signed) return false;
            if (is_s_init && !dst_signed) return false;
            const Ty *dst_bi_ty = ty_builtin(m->cx, dst_bi);
            const Ty *src_bi_ty = ty_builtin(m->cx, src_bi);
            const Ty *i1_ty = ty_builtin(m->cx, "Int1");
            const Dcl *dst_fld = NULL, *src_fld = NULL;
            if (!single_builtin_field(m, f, out_a->ty, dst_bi_ty, &dst_fld)) return false;
            if (!single_builtin_field(m, f, src_a->ty, src_bi_ty, &src_fld)) return false;

            /* Load source before any trap or store. */
            IrInst *lv = ir_insert_before(i, IR_LOAD_OP, &src_a, 1,
                                          &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            if (!lv || !lv->result_count) return false;
            IrValue *sv = emit_extract1(f, i, lv->results[0], src_fld);
            if (!sv) return false;

            char cname[48];
            if (dst_bits < src_bits) {
                /* Narrowing: exact range check before truncating. */
                if (!dst_signed) {
                    /* dst in [0, 2^dst_bits - 1]: unsigned compare catches negative src too! */
                    uint64_t hi = (UINT64_C(1) << dst_bits) - 1u;
                    IrValue *hi_v = emit_int_const(f, i, src_bi_ty, src_bits, hi);
                    snprintf(cname, sizeof cname, "cmp_ugt_%s", src_bi);
                    IrValue *cops[2] = {sv, hi_v};
                    IrValue *bad = hi_v ? emit_bi1(f, i, IR_BUILTIN_OP, cname, cops, 2, i1_ty) : NULL;
                    if (!bad) return false;
                    (void)ir_insert_before(i, IR_COND_FAIL_OP, &bad, 1,
                                           &(IrAttrs){.text = sv_from_cstr("not enough bits to represent the passed value")},
                                           NULL, 0);
                } else if (!src_signed) {
                    /* UInt -> narrower Int: dst in [0, 2^(dst_bits-1) - 1]. */
                    uint64_t hi = (UINT64_C(1) << (dst_bits - 1u)) - 1u;
                    IrValue *hi_v = emit_int_const(f, i, src_bi_ty, src_bits, hi);
                    snprintf(cname, sizeof cname, "cmp_ugt_%s", src_bi);
                    IrValue *cops[2] = {sv, hi_v};
                    IrValue *bad = hi_v ? emit_bi1(f, i, IR_BUILTIN_OP, cname, cops, 2, i1_ty) : NULL;
                    if (!bad) return false;
                    (void)ir_insert_before(i, IR_COND_FAIL_OP, &bad, 1,
                                           &(IrAttrs){.text = sv_from_cstr("not enough bits to represent the passed value")},
                                           NULL, 0);
                } else {
                    /* Int -> narrower Int: dst in [-2^(dst_bits-1), 2^(dst_bits-1)-1]. */
                    uint64_t lo = (0u - (UINT64_C(1) << (dst_bits - 1u))) & width_mask(src_bits);
                    uint64_t hi = (UINT64_C(1) << (dst_bits - 1u)) - 1u;
                    IrValue *lo_v = emit_int_const(f, i, src_bi_ty, src_bits, lo);
                    IrValue *hi_v = emit_int_const(f, i, src_bi_ty, src_bits, hi);
                    snprintf(cname, sizeof cname, "cmp_slt_%s", src_bi);
                    IrValue *lops[2] = {sv, lo_v};
                    IrValue *bad_lo = lo_v ? emit_bi1(f, i, IR_BUILTIN_OP, cname, lops, 2, i1_ty) : NULL;
                    snprintf(cname, sizeof cname, "cmp_sgt_%s", src_bi);
                    IrValue *hops[2] = {sv, hi_v};
                    IrValue *bad_hi = hi_v ? emit_bi1(f, i, IR_BUILTIN_OP, cname, hops, 2, i1_ty) : NULL;
                    IrValue *oops[2] = {bad_lo, bad_hi};
                    IrValue *bad = (bad_lo && bad_hi) ? emit_bi1(f, i, IR_BUILTIN_OP, "or_Int1", oops, 2, i1_ty) : NULL;
                    if (!bad) return false;
                    (void)ir_insert_before(i, IR_COND_FAIL_OP, &bad, 1,
                                           &(IrAttrs){.text = sv_from_cstr("not enough bits to represent the passed value")},
                                           NULL, 0);
                }
            } else if (dst_signed != src_signed && (src_signed || dst_bits == src_bits)) {
                /* Int -> wider/same UInt (src < 0 traps) OR UInt -> same Int (high bit set traps). */
                IrValue *zero = emit_int_const(f, i, src_bi_ty, src_bits, 0);
                snprintf(cname, sizeof cname, "cmp_slt_%s", src_bi);
                IrValue *cops[2] = {sv, zero};
                IrValue *bad = zero ? emit_bi1(f, i, IR_BUILTIN_OP, cname, cops, 2, i1_ty) : NULL;
                if (!bad) return false;
                (void)ir_insert_before(i, IR_COND_FAIL_OP, &bad, 1,
                                       &(IrAttrs){.text = sv_from_cstr(src_signed
                                           ? "negative value is not representable"
                                           : "not enough bits to represent the passed value")},
                                       NULL, 0);
            }

            IrValue *res_b = sv;
            if (dst_bits < src_bits) {
                snprintf(cname, sizeof cname, "trunc_%s_%s", src_bi, dst_bi);
                res_b = emit_bi1(f, i, IR_BUILTIN_OP, cname, &sv, 1, dst_bi_ty);
            } else if (dst_bits > src_bits) {
                snprintf(cname, sizeof cname, "%s_%s_%s", src_signed ? "sext" : "zext", src_bi, dst_bi);
                res_b = emit_bi1(f, i, IR_BUILTIN_OP, cname, &sv, 1, dst_bi_ty);
            }
            IrValue *wrapped = res_b ? emit_wrap1(f, i, out_a->ty, res_b) : NULL;
            if (!wrapped) return false;
            IrValue *sops[2] = {wrapped, out_a};
            (void)ir_insert_before(i, IR_STORE_OP, sops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            *ONE_PUSH(arena, dead) = i;
            return true;
        }
    }

    /* Case G2: FixedWidthInteger.init(truncatingIfNeeded:) -> zero-cost trunc/sext/zext */
    if (i->result_count == 0 && own == 4 && cdef->op == IR_FUNCTION_REF_OP &&
        cdef->at.func && cdef->at.func->symbol &&
        strcmp(cdef->at.func->symbol, "$ss17FixedWidthIntegerPsE18truncatingIfNeededxqd___tcSzRd__lufC") == 0) {
        IrValue *out_a = i->operands[1], *src_a = i->operands[2];
        if (!out_a->is_addr || !src_a->is_addr) return false;
        uint32_t dst_bits = 0, src_bits = 0;
        bool dst_signed = false, src_signed = false;
        const char *dst_bi = NULL, *src_bi = NULL;
        if (!is_concrete_std_int(out_a->ty, &dst_bits, &dst_signed, &dst_bi)) return false;
        if (!is_concrete_std_int(src_a->ty, &src_bits, &src_signed, &src_bi)) return false;
        const Ty *dst_bi_ty = ty_builtin(m->cx, dst_bi);
        const Ty *src_bi_ty = ty_builtin(m->cx, src_bi);
        const Dcl *dst_fld = NULL, *src_fld = NULL;
        if (!single_builtin_field(m, f, out_a->ty, dst_bi_ty, &dst_fld)) return false;
        if (!single_builtin_field(m, f, src_a->ty, src_bi_ty, &src_fld)) return false;
        IrInst *lv = ir_insert_before(i, IR_LOAD_OP, &src_a, 1,
                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        if (!lv || !lv->result_count) return false;
        IrValue *sv = emit_extract1(f, i, lv->results[0], src_fld);
        if (!sv) return false;
        char cname[48];
        IrValue *res_b = sv;
        if (dst_bits < src_bits) {
            snprintf(cname, sizeof cname, "trunc_%s_%s", src_bi, dst_bi);
            res_b = emit_bi1(f, i, IR_BUILTIN_OP, cname, &sv, 1, dst_bi_ty);
        } else if (dst_bits > src_bits) {
            snprintf(cname, sizeof cname, "%s_%s_%s", src_signed ? "sext" : "zext", src_bi, dst_bi);
            res_b = emit_bi1(f, i, IR_BUILTIN_OP, cname, &sv, 1, dst_bi_ty);
        }
        IrValue *wrapped = res_b ? emit_wrap1(f, i, out_a->ty, res_b) : NULL;
        if (!wrapped) return false;
        IrValue *sops[2] = {wrapped, out_a};
        (void)ir_insert_before(i, IR_STORE_OP, sops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        *ONE_PUSH(arena, dead) = i;
        return true;
    }

    /* Case G3: Double.init<T: BinaryInteger>(_:) / Float.init<T: BinaryInteger>(_:)
     * on concrete Swift integer types -> direct sitofp / uitofp. */
    if (cdef->op == IR_FUNCTION_REF_OP && cdef->at.func && cdef->at.func->decl &&
        cdef->at.func->decl->kind == DCL_INIT && cdef->at.func->decl->parent &&
        cdef->at.func->decl->parent->parent &&
        sv_eq_cstr(cdef->at.func->decl->parent->parent->name, "Swift") &&
        (sv_eq_cstr(cdef->at.func->decl->parent->name, "Double") ||
         sv_eq_cstr(cdef->at.func->decl->parent->name, "Float")) &&
        cdef->at.func->generics && cdef->at.func->generics->param_count == 1) {
        bool is_indirect = (i->result_count == 0 && own == 3);
        bool is_direct = (i->result_count == 1 && !i->results[0]->is_addr &&
                          i->results[0]->own == IR_NONE && own == 3);
        if (is_indirect || is_direct) {
            IrValue *src_a = is_indirect ? i->operands[2] : i->operands[1];
            const Ty *dst_ty = is_indirect ? i->operands[1]->ty : i->results[0]->ty;
            const char *dst_bi = NULL;
            uint32_t src_bits = 0;
            bool src_signed = false;
            const char *src_bi = NULL;
            if ((!is_indirect || i->operands[1]->is_addr) && src_a &&
                is_concrete_std_fp(dst_ty, &dst_bi) &&
                is_concrete_std_int(src_a->ty, &src_bits, &src_signed, &src_bi)) {
                const Ty *dst_bi_ty = ty_builtin(m->cx, dst_bi);
                const Ty *src_bi_ty = ty_builtin(m->cx, src_bi);
                const Dcl *dst_fld = NULL, *src_fld = NULL;
                if (single_builtin_field(m, f, dst_ty, dst_bi_ty, &dst_fld) &&
                    single_builtin_field(m, f, src_a->ty, src_bi_ty, &src_fld)) {
                    IrValue *sv = src_a;
                    if (sv->is_addr) {
                        IrInst *lv = ir_insert_before(i, IR_LOAD_OP, &src_a, 1,
                                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                        sv = (lv && lv->result_count) ? lv->results[0] : NULL;
                    }
                    IrValue *raw = sv ? emit_extract1(f, i, sv, src_fld) : NULL;
                    char cname[64];
                    snprintf(cname, sizeof cname, "%s_%s_%s",
                             src_signed ? "sitofp" : "uitofp", src_bi, dst_bi);
                    IrValue *conv = raw ? emit_bi1(f, i, IR_BUILTIN_OP, cname, &raw, 1, dst_bi_ty) : NULL;
                    IrValue *wrapped = conv ? emit_wrap1(f, i, dst_ty, conv) : NULL;
                    if (wrapped) {
                        if (is_indirect) {
                            IrValue *sops[2] = {wrapped, i->operands[1]};
                            (void)ir_insert_before(i, IR_STORE_OP, sops, 2,
                                                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                        } else {
                            repl_add(arena, rl, i->results[0], wrapped);
                        }
                        *ONE_PUSH(arena, dead) = i;
                        return true;
                    }
                }
            }
        }
    }

    /* Case I: Swift.abs(_:) for concrete Float/Double (IEEE fabs) and signed ints (trapping INT_MIN) */
    if (i->result_count == 0 && own == 3 && cdef->op == IR_FUNCTION_REF_OP &&
        cdef->at.func && cdef->at.func->symbol &&
        strcmp(cdef->at.func->symbol, "$ss3absyxxSLRzs13SignedNumericRzlF") == 0) {
        IrValue *out_a = i->operands[1], *in_a = i->operands[2];
        if (!out_a->is_addr || !in_a->is_addr || out_a->ty != in_a->ty) return false;
        const Ty *self_ty = out_a->ty;
        const char *bi_name = NULL;
        if (is_concrete_std_fp(self_ty, &bi_name)) {
            const Ty *bi_ty = ty_builtin(m->cx, bi_name);
            const Dcl *fld = NULL;
            if (!single_builtin_field(m, f, self_ty, bi_ty, &fld)) return false;
            IrInst *lv = ir_insert_before(i, IR_LOAD_OP, &in_a, 1,
                                          &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            if (!lv || !lv->result_count) return false;
            IrValue *xv = emit_extract1(f, i, lv->results[0], fld);
            char bname[48];
            snprintf(bname, sizeof bname, "int_fabs_%s", bi_name);
            IrValue *rv = xv ? emit_bi1(f, i, IR_BUILTIN_OP, bname, &xv, 1, bi_ty) : NULL;
            IrValue *wrapped = rv ? emit_wrap1(f, i, self_ty, rv) : NULL;
            if (!wrapped) return false;
            IrValue *sops[2] = {wrapped, out_a};
            (void)ir_insert_before(i, IR_STORE_OP, sops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            *ONE_PUSH(arena, dead) = i;
            return true;
        }
        uint32_t bits = 0;
        bool is_signed = false;
        if (is_concrete_std_int(self_ty, &bits, &is_signed, &bi_name) && is_signed) {
            if (m->cx->options && m->cx->options->optimize == ONE_LEVEL_SIZE) return false;
            const Ty *bi_ty = ty_builtin(m->cx, bi_name);
            const Ty *i1_ty = ty_builtin(m->cx, "Int1");
            const Dcl *fld = NULL;
            if (!single_builtin_field(m, f, self_ty, bi_ty, &fld)) return false;
            IrInst *lv = ir_insert_before(i, IR_LOAD_OP, &in_a, 1,
                                          &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            if (!lv || !lv->result_count) return false;
            IrValue *xv = emit_extract1(f, i, lv->results[0], fld);
            uint64_t smin_bits = UINT64_C(1) << (bits - 1u);
            IrValue *smin_c = xv ? emit_int_const(f, i, bi_ty, bits, smin_bits) : NULL;
            char cname[48];
            snprintf(cname, sizeof cname, "cmp_eq_%s", bi_name);
            IrValue *mops[2] = {xv, smin_c};
            IrValue *is_min = smin_c ? emit_bi1(f, i, IR_BUILTIN_OP, cname, mops, 2, i1_ty) : NULL;
            if (!is_min) return false;
            (void)ir_insert_before(i, IR_COND_FAIL_OP, &is_min, 1,
                                   &(IrAttrs){.text = sv_from_cstr("arithmetic overflow")}, NULL, 0);
            IrValue *sh_c = emit_int_const(f, i, bi_ty, bits, (uint64_t)(bits - 1u));
            snprintf(cname, sizeof cname, "ashr_%s", bi_name);
            IrValue *sops1[2] = {xv, sh_c};
            IrValue *mask = sh_c ? emit_bi1(f, i, IR_BUILTIN_OP, cname, sops1, 2, bi_ty) : NULL;
            snprintf(cname, sizeof cname, "xor_%s", bi_name);
            IrValue *xops[2] = {xv, mask};
            IrValue *xored = mask ? emit_bi1(f, i, IR_BUILTIN_OP, cname, xops, 2, bi_ty) : NULL;
            snprintf(cname, sizeof cname, "sub_%s", bi_name);
            IrValue *dops[2] = {xored, mask};
            IrValue *abs_b = xored ? emit_bi1(f, i, IR_BUILTIN_OP, cname, dops, 2, bi_ty) : NULL;
            IrValue *wrapped = abs_b ? emit_wrap1(f, i, self_ty, abs_b) : NULL;
            if (!wrapped) return false;
            IrValue *sops[2] = {wrapped, out_a};
            (void)ir_insert_before(i, IR_STORE_OP, sops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            *ONE_PUSH(arena, dead) = i;
            return true;
        }
    }

    /* Case H: witness-dispatched SignedNumeric.prefix(-) on concrete signed ints / IEEE FP. */
    if (i->result_count == 0 && own == 4 && cdef->op == IR_WITNESS_METHOD_OP &&
        cdef->at.decl && sv_eq_cstr(cdef->at.decl->name, "-") &&
        cdef->at.decl->parent && sv_eq_cstr(cdef->at.decl->parent->name, "SignedNumeric") &&
        (!cdef->at.decl->parent->parent || sv_eq_cstr(cdef->at.decl->parent->parent->name, "Swift"))) {
        IrValue *out_a = i->operands[1], *in_a = i->operands[2];
        if (!out_a->is_addr || !in_a->is_addr || out_a->ty != in_a->ty || cdef->at.ty != out_a->ty)
            return false;
        const Ty *self_ty = out_a->ty;
        uint32_t bits = 0;
        bool is_signed = false;
        const char *bi_name = NULL;
        if (is_concrete_std_int(self_ty, &bits, &is_signed, &bi_name) && is_signed) {
            if (m->cx->options && m->cx->options->optimize == ONE_LEVEL_SIZE) return false;
            const Ty *bi_ty = ty_builtin(m->cx, bi_name);
            const Ty *i1_ty = ty_builtin(m->cx, "Int1");
            const Dcl *fld = NULL;
            if (!single_builtin_field(m, f, self_ty, bi_ty, &fld)) return false;
            IrInst *lv = ir_insert_before(i, IR_LOAD_OP, &in_a, 1,
                                          &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            if (!lv || !lv->result_count) return false;
            IrValue *xv = emit_extract1(f, i, lv->results[0], fld);
            IrValue *zero = xv ? emit_int_const(f, i, bi_ty, bits, 0) : NULL;
            IrValue *f0 = zero ? emit_int_const(f, i, i1_ty, 1, 0) : NULL;
            TyElem elems[2] = {{.type = bi_ty}, {.type = i1_ty}};
            const Ty *tup_ty = f0 ? ty_tuple(m->cx, elems, 2) : NULL;
            if (!tup_ty) return false;
            char bname[48];
            snprintf(bname, sizeof bname, "ssub_with_overflow_%s", bi_name);
            IrValue *ops[3] = {zero, xv, f0};
            IrValue *tup = emit_bi1(f, i, IR_BUILTIN_OP, bname, ops, 3, tup_ty);
            if (!tup) return false;
            IrInst *v_ex = ir_insert_before(i, IR_TUPLE_EXTRACT_OP, &tup, 1, &(IrAttrs){.index = 0}, NULL, 0);
            IrInst *o_ex = v_ex ? ir_insert_before(i, IR_TUPLE_EXTRACT_OP, &tup, 1, &(IrAttrs){.index = 1}, NULL, 0) : NULL;
            if (!o_ex || !v_ex->result_count || !o_ex->result_count) return false;
            (void)ir_insert_before(i, IR_COND_FAIL_OP, &o_ex->results[0], 1,
                                   &(IrAttrs){.text = sv_from_cstr("arithmetic overflow")}, NULL, 0);
            IrValue *wrapped = emit_wrap1(f, i, self_ty, v_ex->results[0]);
            if (!wrapped) return false;
            IrValue *sops[2] = {wrapped, out_a};
            (void)ir_insert_before(i, IR_STORE_OP, sops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            *ONE_PUSH(arena, dead) = i;
            return true;
        }
        if (is_concrete_std_fp(self_ty, &bi_name)) {
            const Ty *bi_ty = ty_builtin(m->cx, bi_name);
            const Dcl *fld = NULL;
            if (!single_builtin_field(m, f, self_ty, bi_ty, &fld)) return false;
            IrInst *lv = ir_insert_before(i, IR_LOAD_OP, &in_a, 1,
                                          &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            if (!lv || !lv->result_count) return false;
            IrValue *xv = emit_extract1(f, i, lv->results[0], fld);
            char bname[48];
            snprintf(bname, sizeof bname, "fneg_%s", bi_name);
            IrValue *rv = xv ? emit_bi1(f, i, IR_BUILTIN_OP, bname, &xv, 1, bi_ty) : NULL;
            IrValue *wrapped = rv ? emit_wrap1(f, i, self_ty, rv) : NULL;
            if (!wrapped) return false;
            IrValue *sops[2] = {wrapped, out_a};
            (void)ir_insert_before(i, IR_STORE_OP, sops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            *ONE_PUSH(arena, dead) = i;
            return true;
        }
    }

    /* Case I: Swift.=== / Swift.!== on Optional<AnyObject> -> pointer-word compare.
     * Optional<AnyObject> is a single nullable 8-byte word on arm64 Darwin (nil == 0). */
    if (cdef->op == IR_FUNCTION_REF_OP && cdef->at.func && cdef->at.func->symbol &&
        cdef->at.func->sig && cdef->at.func->sig->param_count == 2 &&
        i->result_count == 1 && own == 3) {
        const char *sym = cdef->at.func->symbol;
        bool is_eq = (strcmp(sym, "$ss3eeeoiySbyXlSg_ABtF") == 0);
        bool is_ne = (!is_eq && strcmp(sym, "$ss3neeoiySbyXlSg_ABtF") == 0);
        if (is_eq || is_ne) {
            IrValue *lhs = i->operands[1], *rhs = i->operands[2];
            const IrSig *csig = cdef->at.func->sig;
            IrConv lc = csig->params[0].conv, rc = csig->params[1].conv;
            const Ty *res_ty = i->results[0]->ty;
            const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
            const Ty *i64_ty = ty_builtin(m->cx, "Int64");
            const Ty *i1_ty = ty_builtin(m->cx, "Int1");
            const Dcl *bfld = NULL;
            const TlInfo *li = (lhs && lhs->ty) ? tl_info(m->cx, lhs->ty, f->generics) : NULL;
            if (raw_ty && i64_ty && i1_ty && lhs && rhs && !lhs->is_addr && !rhs->is_addr &&
                lhs->ty == rhs->ty && li && li->fixed && li->size == 8 &&
                (lc == IR_IN_OWNED || lc == IR_IN_GUARANTEED) &&
                (rc == IR_IN_OWNED || rc == IR_IN_GUARANTEED) &&
                single_builtin_field(m, f, res_ty, i1_ty, &bfld)) {
                IrInst *lp = ir_insert_before(i, IR_REF_TO_RAW_POINTER_OP, &lhs, 1,
                                              NULL, NULL, 0);
                IrInst *rp = lp ? ir_insert_before(i, IR_REF_TO_RAW_POINTER_OP, &rhs, 1,
                                                   NULL, NULL, 0) : NULL;
                IrValue *li64 = rp ? emit_bi1(f, i, IR_BUILTIN_OP, "ptrtoint_Int64",
                                              &lp->results[0], 1, i64_ty) : NULL;
                IrValue *ri64 = li64 ? emit_bi1(f, i, IR_BUILTIN_OP, "ptrtoint_Int64",
                                                &rp->results[0], 1, i64_ty) : NULL;
                IrValue *ops[2] = {li64, ri64};
                IrValue *cmp = ri64 ? emit_bi1(f, i, IR_BUILTIN_OP,
                                               is_eq ? "cmp_eq_Int64" : "cmp_ne_Int64",
                                               ops, 2, i1_ty) : NULL;
                IrValue *wrapped = cmp ? emit_wrap1(f, i, res_ty, cmp) : NULL;
                if (!wrapped) return false;
                if (lc == IR_IN_OWNED && lhs->own == IR_OWNED)
                    (void)ir_insert_before(i, IR_DESTROY_VALUE_OP, &lhs, 1, NULL, NULL, 0);
                if (rc == IR_IN_OWNED && rhs->own == IR_OWNED)
                    (void)ir_insert_before(i, IR_DESTROY_VALUE_OP, &rhs, 1, NULL, NULL, 0);
                repl_add(arena, rl, i->results[0], wrapped);
                *ONE_PUSH(arena, dead) = i;
                return true;
            }
        }
    }

    return false;
}

static bool stdlib_intrin_pass(IrModule *m, IrFunc *f, Arena *arena) {
    uint32_t block_count = 0;
    IrBlock *const *order = ir_order(f, arena, &block_count);
    ReplList rl = {0};
    InstVec dead = {0};
    for (uint32_t b = 0; b < block_count; b++) {
        for (IrInst *i = order[b]->first; i; ) {
            IrInst *next = i->next;
            if (i->op == IR_APPLY_OP) (void)try_lower_stdlib_apply(m, f, arena, i, &rl, &dead);
            i = next;
        }
    }
    bool changed = false;
    if (rl.pairs.count) changed |= repl_apply(f, arena, &rl);
    for (uint32_t k = 0; k < dead.count; k++) {
        IrInst *di = dead.items[k];
        if (!di->block) continue;
        if (di->result_count && di->results[0]->uses != 0) continue;
        ir_remove(di);
        changed = true;
    }
    return changed;
}

/* ---- Sub-pass 9: small acyclic canonical leaf function inliner ---- */

static bool is_inline_allowed_op(const IrInst *ci) {
    switch (ci->op) {
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_STRING_LITERAL_OP:
    case IR_FUNCTION_REF_OP:
    case IR_METATYPE_OP:
    case IR_STRUCT_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_TUPLE_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_TUPLE_ELEMENT_ADDR_OP:
    case IR_ENUM_OP:
    case IR_SELECT_ENUM_OP:
    case IR_COND_FAIL_OP:
    case IR_COPY_VALUE_OP:
    case IR_MOVE_VALUE_OP:
    case IR_BEGIN_BORROW_OP:
    case IR_END_BORROW_OP:
    case IR_UNCHECKED_BITCAST_OP:
    case IR_UNCHECKED_OWNERSHIP_OP:
    case IR_VALUE_CAST_OP:
    case IR_BR_OP:
    case IR_COND_BR_OP:
    case IR_RETURN_OP:
    case IR_UNREACHABLE_OP:
        return true;
    case IR_LOAD_OP:
    case IR_STORE_OP:
        return (ci->at.flags & IR_F_TRIVIAL) != 0;
    case IR_BEGIN_ACCESS_OP:
    case IR_END_ACCESS_OP:
        return !(ci->at.flags & IR_F_DYNAMIC);
    case IR_ALLOC_STACK_OP:
        return ci->operand_count == 0 && ci->result_count == 1 &&
               ci->results[0]->is_addr && ci->results[0]->own == IR_NONE;
    case IR_DEALLOC_STACK_OP:
        return ci->operand_count == 1 && ci->result_count == 0 &&
               ci->operands[0]->is_addr && ci->operands[0]->own == IR_NONE;
    case IR_DESTRUCTURE_STRUCT_OP:
    case IR_DESTRUCTURE_TUPLE_OP:
        return ci->operand_count == 1;
    case IR_BUILTIN_OP: {
        IrBuiltin id = ir_find_builtin(ci->at.text);
        if (id == IR_BI_NONE) return false;
        if (is_pure_builtin(ci)) return true;
        return id == IR_BI_SDIV || id == IR_BI_UDIV || id == IR_BI_SREM || id == IR_BI_UREM;
    }
    default:
        return false;
    }
}

static bool can_inline_call(const IrModule *m, const IrFunc *caller, const IrInst *call,
                            Arena *arena, const IrFunc **callee_out, bool is_size) {
    if (!call || call->op != IR_APPLY_OP || call->result_count > 1) return false;
    bool keep_scopes = keep_debug_scopes(m);
    if (!caller || (keep_scopes && caller->scopes.count != 0)) return false;
    uint32_t own = ir_own_operands(call);
    if (own != call->operand_count || own < 1) return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func) return false;
    const IrFunc *cf = cv->def->at.func;
    if (cf == caller || cf->is_declaration || cf->refused || cf->file_bound || cf->stage != IR_CANONICAL ||
        (cf->opt_cycle && cf->opt_cycle == caller->opt_cycle)) return false;
    if (dcl_inline_hint(cf->decl) == DCL_INLINE_NEVER) return false;
    if (cf->generics || cf->is_dynamic_replaceable || cf->context || cf->defers.count ||
        (keep_scopes && cf->scopes.count))
        return false;
    if (!cf->sig || cf->sig->error || cf->sig->async || cf->sig->coro != IR_CORO_NONE ||
        cf->sig->generics || cf->sig->caller_iso || cf->sig->erased_iso ||
        cf->sig->rep == IR_REP_C || cf->sig->rep == IR_REP_OBJC_METHOD ||
        cf->sig->rep == IR_REP_BLOCK || cf->sig->rep == IR_REP_WITNESS)
        return false;
    if (call->result_count == 1 && (call->results[0]->is_addr || call->results[0]->own != IR_NONE))
        return false;

    uint32_t max_blocks = is_size ? 2u : 12u;
    uint32_t max_insts = is_size ? 24u : 128u;
    uint32_t max_allocs = is_size ? 4u : 12u;
    if (!cf->blocks.count || cf->blocks.count > max_blocks || !cf->value_count) return false;

    const IrBlock *entry = cf->blocks.items[0];
    if (own - 1u != entry->params.count) return false;
    for (uint32_t k = 0; k < entry->params.count; k++) {
        const IrValue *p = entry->params.items[k];
        const IrValue *a = call->operands[1 + k];
        if (!p || !a || p->own != IR_NONE || a->own != IR_NONE) return false;
        if (p->is_addr != a->is_addr || p->ty != a->ty) return false;
    }

    /* Compute reverse-postorder of cf so any acyclic diamond/if-else CFG
     * passes regardless of physical block ordering (e.g. [entry, join, then]). */
    uint32_t topo_n = 0;
    IrBlock *const *topo = ir_order((IrFunc *)cf, arena, &topo_n);
    if (!topo || !topo_n || topo_n > max_blocks) return false;
    uint32_t *blk_pos = ONE_NEW_N(arena, uint32_t, cf->block_count ? cf->block_count : 1);
    for (uint32_t d = 0; d < cf->block_count; d++) blk_pos[d] = topo_n;
    for (uint32_t d = 0; d < topo_n; d++) {
        if (topo[d]->id < cf->block_count) blk_pos[topo[d]->id] = d;
    }

    /* Require acyclic CFG (every successor strictly later in RPO `topo`),
     * strictly whitelisted trivial instructions with zero owned values, and
     * strictly LIFO-balanced trivial alloc_stack/dealloc_stack pairs along
     * every path (empty stack on every return, matching stack at every join). */
    const IrValue *blk_in[12][12];
    uint32_t blk_depth[12];
    bool blk_seen[12];
    memset(blk_depth, 0, sizeof blk_depth);
    memset(blk_seen, 0, sizeof blk_seen);
    blk_seen[0] = true;

    uint32_t inst_count = 0;
    uint32_t alloc_count = 0;
    for (uint32_t b = 0; b < topo_n; b++) {
        const IrBlock *bb = topo[b];
        if (!bb || !bb->last) return false;
        for (uint32_t k = 0; k < bb->params.count; k++) {
            if (bb->params.items[k]->own != IR_NONE) return false;
        }
        /* Unreachable blocks inside cf are disallowed so stack state is exact. */
        if (!blk_seen[b]) return false;
        const IrValue *stk[12];
        uint32_t depth = blk_depth[b];
        for (uint32_t k = 0; k < depth; k++) stk[k] = blk_in[b][k];

        for (const IrInst *ci = bb->first; ci; ci = ci->next) {
            if (++inst_count > max_insts) return false;
            if (!is_inline_allowed_op(ci)) return false;
            if (!ci->at.succ_count && ir_own_operands(ci) != ci->operand_count) return false;
            for (uint32_t r = 0; r < ci->result_count; r++) {
                if (ci->results[r]->own != IR_NONE) return false;
            }
            if (ci->op == IR_ALLOC_STACK_OP) {
                if (++alloc_count > max_allocs || depth >= max_allocs) return false;
                TlClass cls = tl_class(m->cx, ci->results[0]->ty, cf->generics);
                if (!cls.known || !cls.trivial) return false;
                stk[depth++] = ci->results[0];
            } else if (ci->op == IR_DEALLOC_STACK_OP) {
                if (!depth || stk[depth - 1] != ci->operands[0]) return false;
                depth--;
            }
            if (ci->op == IR_RETURN_OP) {
                if (depth != 0) return false;
                if (ci->operand_count != call->result_count) return false;
                if (call->result_count == 1) {
                    const IrValue *rv = ci->operands[0];
                    if (rv->is_addr || rv->own != IR_NONE || rv->ty != call->results[0]->ty)
                        return false;
                }
            }
            for (uint32_t s = 0; s < ci->at.succ_count; s++) {
                const IrBlock *dst = ci->at.succs[s].block;
                if (!dst || dst->id >= cf->block_count) return false;
                uint32_t dst_idx = blk_pos[dst->id];
                if (dst_idx <= b || dst_idx >= topo_n) return false;
                if (!blk_seen[dst_idx]) {
                    blk_seen[dst_idx] = true;
                    blk_depth[dst_idx] = depth;
                    for (uint32_t k = 0; k < depth; k++) blk_in[dst_idx][k] = stk[k];
                } else {
                    if (blk_depth[dst_idx] != depth) return false;
                    for (uint32_t k = 0; k < depth; k++) {
                        if (blk_in[dst_idx][k] != stk[k]) return false;
                    }
                }
            }
        }
    }
    *callee_out = cf;
    return true;
}

static bool clone_one_inst(IrB *cb, IrInst *before, const IrInst *ci,
                           IrValue *const *vmap, uint32_t vcap,
                           IrBlock *const *bmap, IrBlock *const *topo, uint32_t topo_n,
                           Arena *arena, IrValue **vmap_out) {
    IrValue **ops = ci->operand_count ? ONE_NEW_N(arena, IrValue *, ci->operand_count) : NULL;
    for (uint32_t k = 0; k < ci->operand_count; k++) {
        uint32_t id = ci->operands[k]->id;
        if (id >= vcap || !vmap[id]) return false;
        ops[k] = vmap[id];
    }
    IrAttrs at = ci->at;
    if (ci->op == IR_ALLOC_STACK_OP) at.decl = NULL;
    if (at.succ_count) {
        IrSucc *ns = ONE_NEW_N(arena, IrSucc, at.succ_count);
        for (uint32_t s = 0; s < at.succ_count; s++) {
            ns[s] = at.succs[s];
            uint32_t idx = topo_n;
            for (uint32_t d = 0; d < topo_n; d++) {
                if (topo[d] == at.succs[s].block) { idx = d; break; }
            }
            if (idx >= topo_n || !bmap[idx]) return false;
            ns[s].block = bmap[idx];
        }
        at.succs = ns;
    }
    const Ty **rtypes = NULL;
    uint32_t rcount = 0;
    if (ci->op == IR_BUILTIN_OP && ci->result_count) {
        rtypes = ONE_NEW_N(arena, const Ty *, ci->result_count);
        for (uint32_t r = 0; r < ci->result_count; r++) rtypes[r] = ci->results[r]->ty;
        rcount = ci->result_count;
    }
    IrInst *ni = before
        ? ir_insert_before(before, ci->op, ops, ci->operand_count, &at, rtypes, rcount)
        : irb_inst(cb, ci->op, ops, ci->operand_count, &at, rtypes, rcount);
    if (!ni || ni->result_count != ci->result_count) return false;
    for (uint32_t r = 0; r < ci->result_count; r++) vmap_out[ci->results[r]->id] = ni->results[r];
    return true;
}

/* Copy an ordinary specialized body in dominance order. Replace only
 * proven loads whose sole uses are invocation and the matching cleanup. */
bool ir_clone_callback_body(IrFunc *to, IrFunc *from, const bool *bound, IrFunc *fn, Arena *arena) {
    uint32_t n;
    IrBlock *const *rpo = ir_order(from, arena, &n);
    if (n != from->blocks.count) return false;
    IrBlock **blocks = ONE_NEW_N(arena, IrBlock *, n);
    IrValue **values = ONE_NEW_N(arena, IrValue *, from->value_count);
    IrB b = {.m = to->module, .f = to, .loc = to->loc};
    for (uint32_t k = 0; k < n; ++k) {
        blocks[k] = irb_block(&b);
        for (uint32_t p = 0; p < rpo[k]->params.count; ++p) {
            const IrValue *v = rpo[k]->params.items[p];
            values[v->id] = irb_param(&b, blocks[k], v->ty, v->is_addr, v->own);
        }
    }
    for (uint32_t k = 0; k < n; ++k) {
        irb_at(&b, blocks[k]);
        for (const IrInst *i = rpo[k]->first; i; i = i->next) {
            switch (i->op) {
            case IR_LOAD_OP: case IR_STORE_OP: case IR_COPY_ADDR_OP:
            case IR_DESTROY_ADDR_OP: case IR_DESTROY_VALUE_OP:
            case IR_APPLY_OP: case IR_PARTIAL_APPLY_OP:
            case IR_CONVERT_ESCAPE_OP: case IR_CONVERT_FUNCTION_OP:
            case IR_SWITCH_ENUM_OP: case IR_ENUM_DATA_ADDR_OP: case IR_UNCHECKED_ENUM_DATA_OP:
                break;
            default: if (!is_inline_allowed_op(i)) return false;
            }
            b.loc = i->loc;
            if (i->op == IR_LOAD_OP && bound[i->results[0]->id]) {
                values[i->results[0]->id] = irb_func_ref(&b, fn);
                continue;
            }
            if (i->op == IR_DESTROY_VALUE_OP && bound[i->operands[0]->id]) continue;
            if (!clone_one_inst(&b, NULL, i, values, from->value_count, blocks, rpo, n, arena, values))
                return false;
        }
    }
    return true;
}

static bool inline_small_pass(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || f->is_declaration || f->refused) return false;
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    bool is_size = m->cx && m->cx->options && m->cx->options->optimize == ONE_LEVEL_SIZE;
    const uint32_t max_inlines = is_size ? 6u : 32u;
    bool any = false;

    for (uint32_t pass = 0; pass < max_inlines; pass++) {
        IrInst *target = NULL;
        const IrFunc *cf = NULL;
        for (uint32_t b = 0; b < f->blocks.count && !target; b++) {
            for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if (can_inline_call(m, f, i, arena, &cf, is_size)) {
                    target = i;
                    break;
                }
            }
        }
        if (!target || !cf) break;

        uint32_t vcap = cf->value_count;
        IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap ? vcap : 1);
        const IrBlock *centry = cf->blocks.items[0];
        for (uint32_t k = 0; k < centry->params.count; k++) {
            vmap[centry->params.items[k]->id] = target->operands[1 + k];
        }

        IrBlock *call_bb = target->block;
        SrcLoc loc = target->loc;
        const IrScope *scope = target->scope;
        IrB cb = {.m = m, .f = f, .block = call_bb, .loc = loc, .scope = scope};

        if (cf->blocks.count == 1) {
            /* Fast path: splice single-block callee straight before `target`. */
            bool ok = true;
            IrValue *ret_val = NULL;
            for (const IrInst *ci = centry->first; ci; ci = ci->next) {
                if (ci->op == IR_RETURN_OP) {
                    if (ci->operand_count == 1) ret_val = vmap[ci->operands[0]->id];
                    break;
                }
                if (ci->op == IR_UNREACHABLE_OP) {
                    ok = false;
                    break;
                }
                if (!clone_one_inst(&cb, target, ci, vmap, vcap, NULL, NULL, 0, arena, vmap)) {
                    ok = false;
                    break;
                }
            }
            if (!ok) break;
            if (target->result_count == 1) {
                if (!ret_val) break;
                uint32_t vc = f->value_count;
                IrValue **by = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
                by[target->results[0]->id] = ret_val;
                for (uint32_t s = 0; s < f->scopes.count; s++) {
                    if (f->scopes.items[s]->value == target->results[0])
                        f->scopes.items[s]->value = ret_val;
                }
                ir_replace_uses(f, by);
            }
            ir_remove(target);
            any = true;
            continue;
        }

        /* Multi-block acyclic callee: split call_bb at `target` into call_bb + cont_bb. */
        IrBlock *cont_bb = irb_block(&cb);
        IrInst *after = target->next;
        IrInst *orig_last = call_bb->last;
        cont_bb->first = after;
        cont_bb->last = after ? orig_last : NULL;
        if (after) after->prev = NULL;
        for (IrInst *it = after; it; it = it->next) it->block = cont_bb;
        call_bb->last = target->prev;
        if (target->prev) target->prev->next = NULL;
        else call_bb->first = NULL;

        IrValue *ret_param = NULL;
        if (target->result_count == 1) {
            ret_param = irb_param(&cb, cont_bb, target->results[0]->ty, false, IR_NONE);
            uint32_t vc = f->value_count;
            IrValue **by = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
            by[target->results[0]->id] = ret_param;
            for (uint32_t s = 0; s < f->scopes.count; s++) {
                if (f->scopes.items[s]->value == target->results[0])
                    f->scopes.items[s]->value = ret_param;
            }
            ir_replace_uses(f, by);
        }
        /* Detach `target` cleanly now that its result uses are replaced. */
        for (uint32_t n = 0; n < target->operand_count; n++) target->operands[n]->uses--;
        target->block = NULL;
        target->prev = target->next = NULL;

        uint32_t topo_n = 0;
        IrBlock *const *topo = ir_order((IrFunc *)cf, arena, &topo_n);
        IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, topo_n);
        for (uint32_t b = 0; b < topo_n; b++) {
            bmap[b] = irb_block(&cb);
            if (b > 0) {
                const IrBlock *cbb = topo[b];
                for (uint32_t p = 0; p < cbb->params.count; p++) {
                    const IrValue *cp = cbb->params.items[p];
                    vmap[cp->id] = irb_param(&cb, bmap[b], cp->ty, cp->is_addr, cp->own);
                }
            }
        }

        /* Jump from call_bb to cloned callee entry. */
        irb_at(&cb, call_bb);
        IrSucc es = {.block = bmap[0], .first = 0, .count = 0};
        (void)irb_inst(&cb, IR_BR_OP, NULL, 0, &(IrAttrs){.succs = &es, .succ_count = 1}, NULL, 0);

        bool ok = true;
        for (uint32_t b = 0; b < topo_n && ok; b++) {
            const IrBlock *cbb = topo[b];
            irb_at(&cb, bmap[b]);
            for (const IrInst *ci = cbb->first; ci; ci = ci->next) {
                if (ci->op == IR_RETURN_OP) {
                    IrValue *rops[1] = {NULL};
                    uint32_t nrops = 0;
                    if (ci->operand_count == 1) {
                        rops[0] = vmap[ci->operands[0]->id];
                        if (!rops[0]) { ok = false; break; }
                        nrops = 1;
                    }
                    IrSucc rs = {.block = cont_bb, .first = 0, .count = nrops};
                    (void)irb_inst(&cb, IR_BR_OP, nrops ? rops : NULL, nrops,
                                   &(IrAttrs){.succs = &rs, .succ_count = 1}, NULL, 0);
                    break;
                }
                if (!clone_one_inst(&cb, NULL, ci, vmap, vcap, bmap, topo, topo_n, arena, vmap)) {
                    ok = false;
                    break;
                }
            }
        }
        if (!ok) {
            f->refused = true;
            return false;
        }
        ir_preds(f);
        any = true;
    }
    return any;
}

/* ---- Public API ---- */

uint32_t ir_opt_default_mask(const IrModule *m) {
    if (!m || !m->cx || !m->cx->options || m->cx->options->optimize == ONE_LEVEL_NONE)
        return IR_OPT_ALL_NONE;
    return IR_OPT_ALL_OPT;
}

const char *ir_opt_pass_name(IrOptPass pass) {
    switch (pass) {
    case IR_OPT_FORWARD_NOOPS: return "forward-noops";
    case IR_OPT_CSE_PURE:      return "cse-pure";
    case IR_OPT_DCE_PURE:      return "dce-pure";
    case IR_OPT_CONST_FOLD:    return "const-fold";
    case IR_OPT_CFG_FOLD:      return "cfg-fold";
    case IR_OPT_STACK_FWD_DSE: return "stack-fwd-dse";
    case IR_OPT_COPY_THREAD:   return "copy-thread";
    case IR_OPT_STDLIB_INTRIN: return "stdlib-intrin";
    case IR_OPT_INLINE:        return "inline";
    default:                   return "unknown";
    }
}

static bool func_has_loop(IrFunc *f, Arena *arena, IrBlock *const *rpo, uint32_t rpo_n) {
    if (rpo_n < 2) return false;
    uint32_t *pos = ONE_NEW_N(arena, uint32_t, f->block_count ? f->block_count : 1);
    for (uint32_t i = 0; i < f->block_count; i++) pos[i] = rpo_n;
    for (uint32_t i = 0; i < rpo_n; i++) {
        if (rpo[i]->id < f->block_count) pos[rpo[i]->id] = i;
    }
    for (uint32_t i = 0; i < rpo_n; i++) {
        const IrInst *term = rpo[i]->last;
        if (!term || !term->at.succ_count) continue;
        for (uint32_t s = 0; s < term->at.succ_count; s++) {
            const IrBlock *dst = term->at.succs[s].block;
            if (!dst || dst->id >= f->block_count) continue;
            if (pos[dst->id] <= i) return true;
        }
    }
    return false;
}

static uint64_t func_spec_sig(const IrFunc *f) {
    uint64_t h = UINT64_C(0x517cc1b727220a95);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_APPLY_OP || i->op == IR_PARTIAL_APPLY_OP ||
                i->op == IR_WITNESS_METHOD_OP || i->op == IR_INIT_EXISTENTIAL_ADDR_OP) {
                h = mix64(h, (uint64_t)i->op);
                h = mix64(h, (uint64_t)(uintptr_t)i->at.subs);
                h = mix64(h, (uint64_t)(uintptr_t)i->at.func);
                if (i->operand_count && i->operands[0] && i->operands[0]->def &&
                    i->operands[0]->def->op == IR_FUNCTION_REF_OP) {
                    h = mix64(h, (uint64_t)(uintptr_t)i->operands[0]->def->at.func);
                }
            }
        }
    }
    return h;
}

static bool func_has_apply(const IrFunc *f) {
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_APPLY_OP) return true;
        }
    }
    return false;
}

static bool func_has_spec_cand(const IrFunc *f) {
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_APPLY_OP || i->op == IR_PARTIAL_APPLY_OP || i->op == IR_TRY_APPLY_OP)
                return true;
        }
    }
    return false;
}

extern bool ir_opt_spec_lower_repeating_arrays(IrModule *m, IrFunc *f, Arena *arena);

static bool verify_after_pass(IrModule *m, IrFunc *f, const char *pass_name) {
    if (!m || !m->cx || !m->cx->options || !m->cx->options->verify_each) return true;
    if (!f || f->is_declaration || f->refused || !f->blocks.count) return true;
    uint32_t before = m->cx->refusals.count;
    if (ir_verify_func(m, f)) return true;
    if (m->cx->refusals.count > before && m->cx->refusals.items[before].text) {
        m->cx->refusals.items[before].text = one_printf(
            m->cx->arena, "[after %s] %s", pass_name, m->cx->refusals.items[before].text);
    }
    fprintf(stderr, "verify_each failed after pass '%s' in '%s': %s\n",
            pass_name, f->symbol ? f->symbol : "?",
            (m->cx->refusals.count > before && m->cx->refusals.items[before].text)
                ? m->cx->refusals.items[before].text
                : "invalid IR");
    return false;
}

#define VERIFY_PASS(name)                                                       \
    do {                                                                        \
        if (!verify_after_pass(m, f, (name))) {                                 \
            arena_free(&arena);                                                 \
            return false;                                                       \
        }                                                                       \
    } while (0)

static bool func_has_load_borrow(IrBlock *const *order, uint32_t block_count) {
    for (uint32_t b = 0; b < block_count; b++) {
        for (const IrInst *i = order[b]->first; i; i = i->next) {
            if (i->op == IR_LOAD_BORROW_OP) return true;
        }
    }
    return false;
}

/* Iterative Tarjan traversal. Function references also cover calls through
 * partial applications, local functions passed as arguments and thunks. */
typedef struct OptEdge {
    uint32_t to;
    struct OptEdge *next;
} OptEdge;

typedef struct OptNode {
    uint32_t index, low;
    bool active;
    OptEdge *edge;
} OptNode;

IrFunc **ir_opt_order(Arena *arena, IrFunc *const *batch, uint32_t count) {
    if (!count) return NULL;
    Arena graph;
    arena_init(&graph, 16384u);
    uint32_t limit = 0;
    for (uint32_t i = 0; i < count; i++)
        if (batch[i]->id >= limit) limit = batch[i]->id + 1u;
    uint32_t *ids = ONE_NEW_N(&graph, uint32_t, limit);
    OptNode *nodes = ONE_NEW_N(&graph, OptNode, count);
    for (uint32_t i = 0; i < count; i++) {
        ids[batch[i]->id] = i + 1u;
        batch[i]->opt_cycle = NULL;
    }
    for (uint32_t i = 0; i < count; i++) {
        const IrFunc *f = batch[i];
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *in = f->blocks.items[b]->first; in; in = in->next) {
                const IrFunc *targets[] = {in->at.func, in->at.func2};
                for (uint32_t k = 0; k < 2; ++k) {
                    const IrFunc *to = targets[k];
                    if (!to || to->id >= limit || !ids[to->id]) continue;
                    OptEdge *edge = ONE_NEW(&graph, OptEdge);
                    *edge = (OptEdge){.to = ids[to->id] - 1u, .next = nodes[i].edge};
                    nodes[i].edge = edge;
                }
            }
        }
    }
    uint32_t *path = ONE_NEW_N(&graph, uint32_t, count);
    uint32_t *open = ONE_NEW_N(&graph, uint32_t, count);
    IrFunc **order = ONE_NEW_N(arena, IrFunc *, count);
    uint32_t depth = 0, active = 0, serial = 0, written = 0;
    for (uint32_t root = 0; root < count; root++) {
        if (nodes[root].index) continue;
        path[depth++] = root;
        while (depth) {
            uint32_t i = path[depth - 1u];
            OptNode *n = &nodes[i];
            if (!n->index) {
                n->low = n->index = ++serial;
                n->active = true;
                open[active++] = i;
            }
            if (n->edge) {
                uint32_t j = n->edge->to;
                n->edge = n->edge->next;
                if (!nodes[j].index) path[depth++] = j;
                else if (nodes[j].active && nodes[j].index < n->low) n->low = nodes[j].index;
                continue;
            }
            --depth;
            if (depth) {
                OptNode *parent = &nodes[path[depth - 1u]];
                if (n->low < parent->low) parent->low = n->low;
            }
            if (n->low != n->index) continue;
            const IrFunc *cycle = open[active - 1u] == i ? NULL : batch[i];
            uint32_t j;
            do {
                j = open[--active];
                nodes[j].active = false;
                batch[j]->opt_cycle = cycle;
                order[written++] = batch[j];
            } while (j != i);
        }
    }
    arena_free(&graph);
    return order;
}

/* Preserve direct intrinsic and collection operations until their semantic
 * lowering has seen them. A private clone would hide the original call's
 * substitutions, and inlining could split a loop idiom over many blocks. */
bool ir_opt_discover(IrModule *m, IrFunc *f) {
    if (!f || f->is_declaration || f->refused || f->stage != IR_CANONICAL ||
        !m->cx->options || m->cx->options->optimize == ONE_LEVEL_NONE) return true;
    Arena arena;
    arena_init(&arena, 16384u);
    if (!f->generics && !f->spec_origin && !f->inlinable_ext && !f->template_helper) {
        if (stdlib_intrin_pass(m, f, &arena)) VERIFY_PASS("early-intrinsics");
        if (m->cx->options->optimize == ONE_LEVEL_SPEED && ir_opt_spec_literal_maps(m, f, &arena))
            VERIFY_PASS("early-literal-maps");
        if (f->sig && !f->sig->async && f->sig->coro == IR_CORO_NONE &&
            !m->cx->options->debug_variables && ir_opt_utf8_split(m, f, &arena))
            VERIFY_PASS("early-split");
        if (ir_opt_fp_intrinsics(m, f, &arena, true)) VERIFY_PASS("early-fp");
    }
    bool ok = ir_opt_ipo_discover(m, f, &arena);
    VERIFY_PASS("discovery");
    arena_free(&arena);
    return ok;
}

/* Phase 1 (high-level, un-bloated): run specialization, devirtualization, and
 * inlining while callees are still compact before array/UTF-8/ARC lowering. */
bool ir_opt_func_phase1(IrModule *m, IrFunc *f) {
    if (!f || f->is_declaration || f->refused || !f->blocks.count || !f->value_count) return true;
    if (f->stage != IR_CANONICAL) return true;

    Arena arena;
    arena_init(&arena, 64u * 1024u);

    if (ir_array_specialize_count(m, f)) VERIFY_PASS("array-count");
    if (ir_array_endpoints(m, f)) VERIFY_PASS("array-endpoints");
    if (ir_sequence_reuse(m, f, &arena)) VERIFY_PASS("sequence-reuse");
    if (ir_sequence_distances(m, f, &arena)) VERIFY_PASS("sequence-distances");
    if (ir_sequence_forward_copy(m, f)) VERIFY_PASS("sequence-forward-copy");
    if (ir_sequence_expand(m, f)) VERIFY_PASS("sequence-expand");
    if (ir_sequence_windows(m, f, &arena)) VERIFY_PASS("sequence-windows");
    if (ir_array_expand_appends(m, f)) VERIFY_PASS("array-append");
    if (ir_sequence_filters(m, f, &arena)) VERIFY_PASS("filter-sequences");
    if (ir_array_collect(m, f, &arena)) VERIFY_PASS("array-collect");

    uint32_t block_count = 0;
    IrBlock *const *order = ir_order(f, &arena, &block_count);
    bool has_lb = func_has_load_borrow(order, block_count);

    (void)forward_noops(f, &arena, order, block_count, has_lb);
    VERIFY_PASS("forward-noops-p1");
    (void)cse_blocks(f, &arena, order, block_count, has_lb);
    VERIFY_PASS("cse-pure-p1");

    bool opt_changed = false;
    if (stdlib_intrin_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("stdlib-intrin-p1");
        order = ir_order(f, &arena, &block_count);
    }
    if (func_has_spec_cand(f) && ir_opt_spec_func(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("spec-p1");
        order = ir_order(f, &arena, &block_count);
    }
    if (inline_small_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("inline-small-p1");
        order = ir_order(f, &arena, &block_count);
    }
    /* Keep short compositions intact until their callers have seen them.
     * The next phase still expands any remaining out-of-line copies. */
    if (!ir_sequence_adapter(m, f) && ir_opt_ipo_func(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("ipo-p1");
        order = ir_order(f, &arena, &block_count);
    }
    if (f->refused) {
        arena_free(&arena);
        return false;
    }
    if (const_fold_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("const-fold-p1");
    }
    if (opt_changed && cfg_fold_pass(f, &arena)) VERIFY_PASS("cfg-fold-p1");
    /* Project fresh concrete bodies before inlining them. In the caller
     * preserve aggregate reads until loop and borrow analysis has seen
     * the whole access, then project in the regular memory pass. */
    if (f->spec_origin && ir_opt_mem_project(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("project-p1");
    }
    if (opt_changed) {
        order = ir_order(f, &arena, &block_count);
        has_lb = func_has_load_borrow(order, block_count);
        (void)forward_noops(f, &arena, order, block_count, has_lb);
        VERIFY_PASS("forward-noops-p1-end");
        (void)cse_blocks(f, &arena, order, block_count, has_lb);
        VERIFY_PASS("cse-pure-p1-end");
    }
    (void)dce_pure(f, &arena, order, block_count);
    VERIFY_PASS("dce-pure-p1");
    if (ir_sequence_scalarize_callback(m, f, &arena)) VERIFY_PASS("sequence-callback");
    if (ir_bind_callbacks(m, f, &arena)) VERIFY_PASS("bind-callback");

    arena_free(&arena);
    return !f->refused;
}

/* Phase 2 (lowering & low-level): stdlib/array/UTF-8 lowering, ARC, loop-FP,
 * memory, scalar, loop, post-loop cleanup, and late repeating-array lowering. */
bool ir_opt_func_phase2(IrModule *m, IrFunc *f) {
    if (!f || f->is_declaration || f->refused || !f->blocks.count || !f->value_count) return true;
    if (f->stage != IR_CANONICAL) return true;

    Arena arena;
    arena_init(&arena, 64u * 1024u);
    ir_sequence_record_access(m, f);

    uint32_t block_count = 0;
    IrBlock *const *order = ir_order(f, &arena, &block_count);
    bool has_lb = func_has_load_borrow(order, block_count);
    bool opt_changed = false;

    if (stdlib_intrin_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("stdlib-intrin");
        if (stack_fwd_dse_pass(m, f, &arena)) VERIFY_PASS("stack-fwd-dse");
        if (const_fold_pass(m, f, &arena)) VERIFY_PASS("const-fold");
        if (stdlib_intrin_pass(m, f, &arena)) {
            VERIFY_PASS("stdlib-intrin-2");
            if (stack_fwd_dse_pass(m, f, &arena)) VERIFY_PASS("stack-fwd-dse");
        }
    }
    if (ir_opt_array_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("array");
    }
    if (ir_opt_utf8_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("utf8");
    }
    if (inline_small_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("inline-small");
        order = ir_order(f, &arena, &block_count);
        if (stdlib_intrin_pass(m, f, &arena)) {
            VERIFY_PASS("stdlib-intrin");
            if (stack_fwd_dse_pass(m, f, &arena)) VERIFY_PASS("stack-fwd-dse");
            if (const_fold_pass(m, f, &arena)) VERIFY_PASS("const-fold");
        }
        if (ir_opt_array_pass(m, f, &arena)) VERIFY_PASS("array");
        if (ir_opt_utf8_pass(m, f, &arena)) VERIFY_PASS("utf8");
    }
    if (const_fold_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("const-fold");
    }
    if (sroa_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("sroa");
        if (const_fold_pass(m, f, &arena)) VERIFY_PASS("const-fold");
    }
    if (stack_fwd_dse_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("stack-fwd-dse");
    }
    if (ir_opt_cfg_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("cfg");
    }
    if (const_fold_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("const-fold");
    }
    order = ir_order(f, &arena, &block_count);
    if (func_has_loop(f, &arena, order, block_count) && hoist_loop_consts_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("hoist-loop-consts");
    }
    if (ir_opt_arc_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("arc");
        if (stdlib_intrin_pass(m, f, &arena)) {
            VERIFY_PASS("stdlib-intrin");
            if (stack_fwd_dse_pass(m, f, &arena)) VERIFY_PASS("stack-fwd-dse");
            if (const_fold_pass(m, f, &arena)) VERIFY_PASS("const-fold");
            if (stdlib_intrin_pass(m, f, &arena)) {
                VERIFY_PASS("stdlib-intrin-2");
                if (stack_fwd_dse_pass(m, f, &arena)) VERIFY_PASS("stack-fwd-dse");
                if (const_fold_pass(m, f, &arena)) VERIFY_PASS("const-fold");
            }
        }
        order = ir_order(f, &arena, &block_count);
    }
    if (cfg_fold_pass(f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("cfg-fold");
    }
    if (copy_thread_pass(f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("copy-thread");
    }
    order = ir_order(f, &arena, &block_count);
    if ((func_has_loop(f, &arena, order, block_count) || func_has_apply(f)) &&
        ir_opt_loop_fp_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("loop-fp");
    }
    if (ir_opt_mem_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("mem");
        if (const_fold_pass(m, f, &arena)) VERIFY_PASS("const-fold");
        if (ir_opt_cfg_pass(m, f, &arena)) VERIFY_PASS("cfg");
        if (cfg_fold_pass(f, &arena)) VERIFY_PASS("cfg-fold");
        if (copy_thread_pass(f, &arena)) VERIFY_PASS("copy-thread");
        order = ir_order(f, &arena, &block_count);
        if (func_has_loop(f, &arena, order, block_count) && ir_opt_loop_fp_pass(m, f, &arena))
            VERIFY_PASS("loop-fp");
    }
    bool scalar_changed = false;
    bool loop_changed = false;
    if (ir_opt_scalar_pass(m, f, &arena)) {
        scalar_changed = true;
        VERIFY_PASS("scalar");
    }
    if (ir_opt_loop_pass(m, f, &arena)) {
        loop_changed = true;
        VERIFY_PASS("loop");
    }
    if (scalar_changed || loop_changed) opt_changed = true;
    if (loop_changed) {
        if (ir_opt_scalar_pass_with(m, f, &arena,
                                    IR_SCALAR_SCCP | IR_SCALAR_INSTCOMBINE |
                                    IR_SCALAR_GVN | IR_SCALAR_CVP))
            VERIFY_PASS("post-loop-scalar");
        if (ir_opt_cfg_pass(m, f, &arena)) VERIFY_PASS("post-loop-cfg");
        if (ir_opt_arc_pass(m, f, &arena)) VERIFY_PASS("post-loop-arc");
        if (cfg_fold_pass(f, &arena)) VERIFY_PASS("post-loop-cfg-fold");
        if (copy_thread_pass(f, &arena)) VERIFY_PASS("post-loop-copy-thread");
    } else if (scalar_changed) {
        bool cfg_c = cfg_fold_pass(f, &arena);
        cfg_c |= copy_thread_pass(f, &arena);
        if (cfg_c) {
            VERIFY_PASS("post-scalar-cfg-fold");
            if (ir_opt_cfg_pass(m, f, &arena)) VERIFY_PASS("post-scalar-cfg");
            if (ir_opt_arc_pass(m, f, &arena)) VERIFY_PASS("post-scalar-arc");
            if (cfg_fold_pass(f, &arena)) VERIFY_PASS("post-scalar-cfg-fold-2");
            if (copy_thread_pass(f, &arena)) VERIFY_PASS("post-scalar-copy-thread-2");
        }
    }

    /* Re-run specialization and IPO once after scalar/memory/CFG passes shrink
     * the function and expose concrete callees or inlineable bodies. */
    uint64_t spec_sig_before = func_spec_sig(f);
    /* A specialized forwarding wrapper can already have a concrete
     * predicate on entry, without any local simplification. */
    if (!opt_changed && f->spec_origin && ir_uncurry_predicates(m, f)) {
        (void)ir_opt_cfg_pass(m, f, &arena);
        VERIFY_PASS("forwarded-predicates");
        opt_changed = true;
    }
    if (opt_changed) {
        bool ipo_re = false;
        if (func_has_spec_cand(f) && ir_opt_spec_func(m, f, &arena)) {
            ipo_re = true;
            VERIFY_PASS("re-spec");
            spec_sig_before = func_spec_sig(f);
        }
        bool ipo_mod = ir_opt_ipo_func(m, f, &arena);
        if (ir_uncurry_predicates(m, f)) {
            (void)ir_opt_cfg_pass(m, f, &arena);
            VERIFY_PASS("uncurry-predicates");
            (void)ir_opt_ipo_func(m, f, &arena);
            ipo_mod = true;
        }
        if (ipo_mod) {
            ipo_re = true;
            VERIFY_PASS("re-ipo");
            if (func_has_spec_cand(f) && func_spec_sig(f) != spec_sig_before) {
                (void)ir_opt_spec_func(m, f, &arena);
                VERIFY_PASS("re-spec-2");
            }
        }
        if (ipo_re) {
            if (stdlib_intrin_pass(m, f, &arena)) VERIFY_PASS("re-stdlib-intrin");
            if (ipo_mod && func_has_apply(f)) {
                if (ir_opt_array_pass(m, f, &arena)) VERIFY_PASS("re-array");
                if (ir_opt_utf8_pass(m, f, &arena)) VERIFY_PASS("re-utf8");
            }
            if (const_fold_pass(m, f, &arena)) VERIFY_PASS("re-const-fold");
            if (sroa_pass(m, f, &arena)) VERIFY_PASS("re-sroa");
            if (stack_fwd_dse_pass(m, f, &arena)) VERIFY_PASS("re-stack-fwd-dse");
            if (ir_opt_cfg_pass(m, f, &arena)) VERIFY_PASS("re-cfg");
            if (ipo_mod && ir_opt_module_mode(m->cx) && ir_opt_mem_pass(m, f, &arena))
                VERIFY_PASS("re-mem");
            if (ir_opt_arc_pass(m, f, &arena)) VERIFY_PASS("re-arc");
            if (cfg_fold_pass(f, &arena)) VERIFY_PASS("re-cfg-fold");
            if (copy_thread_pass(f, &arena)) VERIFY_PASS("re-copy-thread");
            if (ipo_mod) {
                order = ir_order(f, &arena, &block_count);
                if ((func_has_loop(f, &arena, order, block_count) || func_has_apply(f)) &&
                    ir_opt_loop_fp_pass(m, f, &arena))
                    VERIFY_PASS("re-loop-fp");
            }
            if (ir_opt_scalar_pass(m, f, &arena)) VERIFY_PASS("re-scalar");
            if (ir_opt_loop_pass(m, f, &arena)) {
                VERIFY_PASS("re-loop");
                if (ir_opt_scalar_pass_with(m, f, &arena,
                                            IR_SCALAR_SCCP | IR_SCALAR_INSTCOMBINE |
                                            IR_SCALAR_GVN | IR_SCALAR_CVP))
                    VERIFY_PASS("re-post-loop-scalar");
                if (cfg_fold_pass(f, &arena)) VERIFY_PASS("re-post-loop-cfg-fold");
                if (copy_thread_pass(f, &arena)) VERIFY_PASS("re-post-loop-copy-thread");
            }
        }
    }

    if (ir_opt_spec_lower_repeating_arrays(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("repeating-arrays");
    }

    order = ir_order(f, &arena, &block_count);
    has_lb = func_has_load_borrow(order, block_count);
    if (opt_changed) {
        (void)forward_noops(f, &arena, order, block_count, has_lb);
        VERIFY_PASS("forward-noops-end");
        (void)cse_blocks(f, &arena, order, block_count, has_lb);
        VERIFY_PASS("cse-pure-end");
    }
    (void)dce_pure(f, &arena, order, block_count);
    VERIFY_PASS("dce-pure");
    if (ir_opt_module_mode(m->cx) && ir_opt_arc_projections(f)) VERIFY_PASS("late-projections");
    if (ir_specialize_callback_fields(m, f, &arena)) {
        (void)dce_pure(f, &arena, order, block_count);
        VERIFY_PASS("callback-fields");
    }

    arena_free(&arena);
    return !f->refused;
}

bool ir_opt_func_with(IrModule *m, IrFunc *f, uint32_t pass_mask) {
    if (!f || f->is_declaration || f->refused || !f->blocks.count || !f->value_count) return true;
    if (f->stage != IR_CANONICAL || !pass_mask) return true;

    Arena arena;
    arena_init(&arena, 64u * 1024u);

    uint32_t block_count = 0;
    IrBlock *const *order = ir_order(f, &arena, &block_count);
    bool has_load_borrow = func_has_load_borrow(order, block_count);

    if (pass_mask & IR_OPT_FORWARD_NOOPS) {
        (void)forward_noops(f, &arena, order, block_count, has_load_borrow);
        VERIFY_PASS("forward-noops");
    }
    if (pass_mask & IR_OPT_CSE_PURE) {
        (void)cse_blocks(f, &arena, order, block_count, has_load_borrow);
        VERIFY_PASS("cse-pure");
    }

    bool opt_changed = false;
    uint64_t spec_sig_before = 0;
    bool spec_ran = false;
    if ((pass_mask & IR_OPT_INLINE) && func_has_spec_cand(f)) {
        spec_ran = true;
        if (ir_opt_spec_func(m, f, &arena)) {
            opt_changed = true;
            VERIFY_PASS("spec");
            order = ir_order(f, &arena, &block_count);
        }
        spec_sig_before = func_spec_sig(f);
    }
    if (pass_mask & IR_OPT_STDLIB_INTRIN) {
        if (stdlib_intrin_pass(m, f, &arena)) {
            opt_changed = true;
            VERIFY_PASS("stdlib-intrin");
            if (pass_mask & IR_OPT_STACK_FWD_DSE) {
                (void)stack_fwd_dse_pass(m, f, &arena);
                VERIFY_PASS("stack-fwd-dse");
            }
            /* Second pass catches shift amounts that became constant after fwd/fold. */
            if (pass_mask & IR_OPT_CONST_FOLD) {
                (void)const_fold_pass(m, f, &arena);
                VERIFY_PASS("const-fold");
            }
            if (stdlib_intrin_pass(m, f, &arena)) {
                VERIFY_PASS("stdlib-intrin-2");
                if (pass_mask & IR_OPT_STACK_FWD_DSE) {
                    (void)stack_fwd_dse_pass(m, f, &arena);
                    VERIFY_PASS("stack-fwd-dse");
                }
            }
        }
    }
    if ((pass_mask & IR_OPT_STDLIB_INTRIN) && ir_opt_array_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("array");
    }
    if ((pass_mask & IR_OPT_STDLIB_INTRIN) && ir_opt_utf8_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("utf8");
    }
    if (pass_mask & IR_OPT_INLINE) {
        if (inline_small_pass(m, f, &arena)) {
            opt_changed = true;
            VERIFY_PASS("inline-small");
            order = ir_order(f, &arena, &block_count);
            if (pass_mask & IR_OPT_STDLIB_INTRIN) {
                if (stdlib_intrin_pass(m, f, &arena)) {
                    VERIFY_PASS("stdlib-intrin");
                    if (pass_mask & IR_OPT_STACK_FWD_DSE) {
                        (void)stack_fwd_dse_pass(m, f, &arena);
                        VERIFY_PASS("stack-fwd-dse");
                    }
                    if (pass_mask & IR_OPT_CONST_FOLD) {
                        (void)const_fold_pass(m, f, &arena);
                        VERIFY_PASS("const-fold");
                    }
                }
                (void)ir_opt_array_pass(m, f, &arena);
                VERIFY_PASS("array");
                (void)ir_opt_utf8_pass(m, f, &arena);
                VERIFY_PASS("utf8");
            }
        }
    }
    if ((pass_mask & IR_OPT_INLINE) && ir_opt_ipo_func(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("ipo");
        if (pass_mask & IR_OPT_STDLIB_INTRIN) {
            (void)stdlib_intrin_pass(m, f, &arena);
            VERIFY_PASS("stdlib-intrin");
            if (func_has_apply(f)) {
                (void)ir_opt_array_pass(m, f, &arena);
                VERIFY_PASS("array");
                (void)ir_opt_utf8_pass(m, f, &arena);
                VERIFY_PASS("utf8");
            }
        }
        order = ir_order(f, &arena, &block_count);
    }
    if (pass_mask & IR_OPT_CONST_FOLD) {
        opt_changed |= const_fold_pass(m, f, &arena);
        VERIFY_PASS("const-fold");
    }
    if (pass_mask & IR_OPT_STACK_FWD_DSE) {
        if (sroa_pass(m, f, &arena)) {
            opt_changed = true;
            VERIFY_PASS("sroa");
            if (pass_mask & IR_OPT_CONST_FOLD) {
                (void)const_fold_pass(m, f, &arena);
                VERIFY_PASS("const-fold");
            }
        }
        opt_changed |= stack_fwd_dse_pass(m, f, &arena);
        VERIFY_PASS("stack-fwd-dse");
    }
    if ((pass_mask & IR_OPT_ALL_OPT) == IR_OPT_ALL_OPT) {
        opt_changed |= ir_opt_cfg_pass(m, f, &arena);
        VERIFY_PASS("cfg");
    }
    if (pass_mask & IR_OPT_CONST_FOLD) {
        opt_changed |= const_fold_pass(m, f, &arena);
        VERIFY_PASS("const-fold");
        order = ir_order(f, &arena, &block_count);
        if (func_has_loop(f, &arena, order, block_count)) {
            opt_changed |= hoist_loop_consts_pass(m, f, &arena);
            VERIFY_PASS("hoist-loop-consts");
        }
    }
    if ((pass_mask & IR_OPT_INLINE) && ir_opt_arc_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("arc");
        if (pass_mask & IR_OPT_STDLIB_INTRIN) {
            if (stdlib_intrin_pass(m, f, &arena)) {
                VERIFY_PASS("stdlib-intrin");
                if (pass_mask & IR_OPT_STACK_FWD_DSE) {
                    (void)stack_fwd_dse_pass(m, f, &arena);
                    VERIFY_PASS("stack-fwd-dse");
                }
                if (pass_mask & IR_OPT_CONST_FOLD) {
                    (void)const_fold_pass(m, f, &arena);
                    VERIFY_PASS("const-fold");
                }
                if (stdlib_intrin_pass(m, f, &arena)) {
                    VERIFY_PASS("stdlib-intrin-2");
                    if (pass_mask & IR_OPT_STACK_FWD_DSE) {
                        (void)stack_fwd_dse_pass(m, f, &arena);
                        VERIFY_PASS("stack-fwd-dse");
                    }
                    if (pass_mask & IR_OPT_CONST_FOLD) {
                        (void)const_fold_pass(m, f, &arena);
                        VERIFY_PASS("const-fold");
                    }
                }
            }
        }
        order = ir_order(f, &arena, &block_count);
    }
    if (pass_mask & IR_OPT_CFG_FOLD) {
        opt_changed |= cfg_fold_pass(f, &arena);
        VERIFY_PASS("cfg-fold");
    }
    if (pass_mask & IR_OPT_COPY_THREAD) {
        opt_changed |= copy_thread_pass(f, &arena);
        VERIFY_PASS("copy-thread");
    }
    order = ir_order(f, &arena, &block_count);
    if ((pass_mask & IR_OPT_STDLIB_INTRIN) &&
        (func_has_loop(f, &arena, order, block_count) || func_has_apply(f)) &&
        ir_opt_loop_fp_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("loop-fp");
    }
    if ((pass_mask & IR_OPT_STACK_FWD_DSE) && ir_opt_mem_pass(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("mem");
        if (pass_mask & IR_OPT_CONST_FOLD) {
            (void)const_fold_pass(m, f, &arena);
            VERIFY_PASS("const-fold");
        }
        if ((pass_mask & IR_OPT_ALL_OPT) == IR_OPT_ALL_OPT) {
            (void)ir_opt_cfg_pass(m, f, &arena);
            VERIFY_PASS("cfg");
        }
        if (pass_mask & IR_OPT_CFG_FOLD) {
            (void)cfg_fold_pass(f, &arena);
            VERIFY_PASS("cfg-fold");
        }
        if (pass_mask & IR_OPT_COPY_THREAD) {
            (void)copy_thread_pass(f, &arena);
            VERIFY_PASS("copy-thread");
        }
        if (pass_mask & IR_OPT_STDLIB_INTRIN) {
            order = ir_order(f, &arena, &block_count);
            if (func_has_loop(f, &arena, order, block_count)) {
                (void)ir_opt_loop_fp_pass(m, f, &arena);
                VERIFY_PASS("loop-fp");
            }
        }
    }
    bool scalar_changed = false;
    bool loop_changed = false;
    if ((pass_mask & IR_OPT_ALL_OPT) == IR_OPT_ALL_OPT && ir_opt_scalar_pass(m, f, &arena)) {
        scalar_changed = true;
        VERIFY_PASS("scalar");
    }
    if ((pass_mask & IR_OPT_ALL_OPT) == IR_OPT_ALL_OPT && ir_opt_loop_pass(m, f, &arena)) {
        loop_changed = true;
        VERIFY_PASS("loop");
    }
    if (scalar_changed || loop_changed) opt_changed = true;
    if (loop_changed) {
        (void)ir_opt_scalar_pass_with(m, f, &arena,
                                      IR_SCALAR_SCCP | IR_SCALAR_INSTCOMBINE |
                                      IR_SCALAR_GVN | IR_SCALAR_CVP);
        VERIFY_PASS("post-loop-scalar");
        (void)ir_opt_cfg_pass(m, f, &arena);
        VERIFY_PASS("post-loop-cfg");
        (void)ir_opt_arc_pass(m, f, &arena);
        VERIFY_PASS("post-loop-arc");
        (void)cfg_fold_pass(f, &arena);
        VERIFY_PASS("post-loop-cfg-fold");
        (void)copy_thread_pass(f, &arena);
        VERIFY_PASS("post-loop-copy-thread");
    } else if (scalar_changed) {
        bool cfg_c = cfg_fold_pass(f, &arena);
        cfg_c |= copy_thread_pass(f, &arena);
        if (cfg_c) {
            VERIFY_PASS("post-scalar-cfg-fold");
            (void)ir_opt_cfg_pass(m, f, &arena);
            VERIFY_PASS("post-scalar-cfg");
            (void)ir_opt_arc_pass(m, f, &arena);
            VERIFY_PASS("post-scalar-arc");
            (void)cfg_fold_pass(f, &arena);
            VERIFY_PASS("post-scalar-cfg-fold-2");
            (void)copy_thread_pass(f, &arena);
            VERIFY_PASS("post-scalar-copy-thread-2");
        }
    }

    /* Re-run specialization and IPO once after scalar/memory/CFG passes shrink
     * the function and expose concrete callees, closures, or small inlineable bodies. */
    if (opt_changed && (pass_mask & IR_OPT_ALL_OPT) == IR_OPT_ALL_OPT) {
        bool ipo_re = false;
        if (func_has_spec_cand(f) &&
            (!spec_ran || func_spec_sig(f) != spec_sig_before) &&
            ir_opt_spec_func(m, f, &arena)) {
            ipo_re = true;
            spec_ran = true;
            VERIFY_PASS("re-spec");
            spec_sig_before = func_spec_sig(f);
        }
        bool ipo_mod = ir_opt_ipo_func(m, f, &arena);
        if (ipo_mod) {
            ipo_re = true;
            VERIFY_PASS("re-ipo");
            if (func_has_spec_cand(f) &&
                (!spec_ran || func_spec_sig(f) != spec_sig_before)) {
                spec_ran = true;
                (void)ir_opt_spec_func(m, f, &arena);
                VERIFY_PASS("re-spec-2");
                spec_sig_before = func_spec_sig(f);
            }
        }
        if (ipo_re) {
            if (pass_mask & IR_OPT_STDLIB_INTRIN) {
                (void)stdlib_intrin_pass(m, f, &arena);
                VERIFY_PASS("re-stdlib-intrin");
                if (ipo_mod && func_has_apply(f)) {
                    (void)ir_opt_array_pass(m, f, &arena);
                    VERIFY_PASS("re-array");
                    (void)ir_opt_utf8_pass(m, f, &arena);
                    VERIFY_PASS("re-utf8");
                }
            }
            if (pass_mask & IR_OPT_CONST_FOLD) {
                (void)const_fold_pass(m, f, &arena);
                VERIFY_PASS("re-const-fold");
            }
            if (pass_mask & IR_OPT_STACK_FWD_DSE) {
                (void)sroa_pass(m, f, &arena);
                VERIFY_PASS("re-sroa");
                (void)stack_fwd_dse_pass(m, f, &arena);
                VERIFY_PASS("re-stack-fwd-dse");
            }
            (void)ir_opt_cfg_pass(m, f, &arena);
            VERIFY_PASS("re-cfg");
            (void)ir_opt_arc_pass(m, f, &arena);
            VERIFY_PASS("re-arc");
            (void)cfg_fold_pass(f, &arena);
            VERIFY_PASS("re-cfg-fold");
            (void)copy_thread_pass(f, &arena);
            VERIFY_PASS("re-copy-thread");
            if (ipo_mod && (pass_mask & IR_OPT_STDLIB_INTRIN)) {
                order = ir_order(f, &arena, &block_count);
                if (func_has_loop(f, &arena, order, block_count) || func_has_apply(f)) {
                    (void)ir_opt_loop_fp_pass(m, f, &arena);
                    VERIFY_PASS("re-loop-fp");
                }
            }
            (void)ir_opt_scalar_pass(m, f, &arena);
            VERIFY_PASS("re-scalar");
            if (ir_opt_loop_pass(m, f, &arena)) {
                VERIFY_PASS("re-loop");
                (void)ir_opt_scalar_pass_with(m, f, &arena,
                                              IR_SCALAR_SCCP | IR_SCALAR_INSTCOMBINE |
                                              IR_SCALAR_GVN | IR_SCALAR_CVP);
                VERIFY_PASS("re-post-loop-scalar");
                (void)cfg_fold_pass(f, &arena);
                VERIFY_PASS("re-post-loop-cfg-fold");
                (void)copy_thread_pass(f, &arena);
                VERIFY_PASS("re-post-loop-copy-thread");
            }
        }
    }

    if ((pass_mask & IR_OPT_ALL_OPT) == IR_OPT_ALL_OPT &&
        ir_opt_spec_lower_repeating_arrays(m, f, &arena)) {
        opt_changed = true;
        VERIFY_PASS("repeating-arrays");
    }

    if (opt_changed) {
        order = ir_order(f, &arena, &block_count);
        if (pass_mask & IR_OPT_FORWARD_NOOPS) {
            (void)forward_noops(f, &arena, order, block_count, has_load_borrow);
            VERIFY_PASS("forward-noops-end");
        }
        if (pass_mask & IR_OPT_CSE_PURE) {
            (void)cse_blocks(f, &arena, order, block_count, has_load_borrow);
            VERIFY_PASS("cse-pure-end");
        }
    }

    if (pass_mask & IR_OPT_DCE_PURE) {
        (void)dce_pure(f, &arena, order, block_count);
        VERIFY_PASS("dce-pure");
        if ((pass_mask & IR_OPT_INLINE) && ir_opt_module_mode(m->cx) &&
            ir_opt_arc_projections(f)) VERIFY_PASS("late-projections");
    }

    arena_free(&arena);
    return true;
}

#undef VERIFY_PASS

/* Number address paths without moving the loans that produced them.
 * The field of a borrowed value and a borrow of that field describe the
 * same read. Only a dominating, ownership-free value can replace a load.
 * A write, call or unknown effect starts a fresh memory version. A join
 * keeps a version only if all paths agree, including loop back edges. */
typedef struct Projection {
    const Ty *ty;
    const Dcl *field;
    IrOp op;
    uint32_t base, version;
    uint64_t index;
    StrView name;
    IrValue *value;
    const IrBlock *guard;
} Projection;

typedef struct ProjectionTable {
    Projection *slots;
    uint32_t mask, first;
} ProjectionTable;

/* Unnumbered values keep their own SSA identity below table.first.
 * Each instruction contributes at most two entries. */
static uint32_t projection_number(const ProjectionTable *table, Projection p) {
    uint64_t h = mix64(p.op, (uintptr_t)p.ty);
    h = mix64(h, (uintptr_t)p.field);
    if (p.name.len) h = hash_sv(h, p.name);
    h = mix64(h, p.base);
    h = mix64(h, p.index);
    uint32_t slot = (uint32_t)mix64(h, p.version) & table->mask;
    for (;; slot = (slot + 1) & table->mask) {
        Projection *q = &table->slots[slot];
        if (!q->ty) {
            *q = p;
            break;
        }
        if (q->op == p.op && q->ty == p.ty && q->field == p.field && q->base == p.base &&
            q->index == p.index && q->version == p.version && sv_same(q->name, p.name)) break;
    }
    return table->first + slot;
}

/* Record the value selected by a pure two-way diamond. Repeated inlined
 * subscripts often choose the same index on the same condition. */
static bool projection_join(ProjectionTable *table, IrBlock *join,
                            const IrDom *dom, uint32_t *ids) {
    if (join->params.count != 1 || join->preds.count != 2) return false;
    IrValue *result = join->params.items[0];
    if (result->is_addr || result->own != IR_NONE) return false;
    IrBlock *l = join->preds.items[0], *r = join->preds.items[1];
    if (l == r || l->preds.count != 1 || r->preds.count != 1 ||
        l->preds.items[0] != r->preds.items[0]) return false;
    IrBlock *head = l->preds.items[0];
    IrInst *br = head->last;
    if (head == join || br->op != IR_COND_BR_OP || br->operand_count != 1 ||
        !ir_dominates(dom, head, join)) return false;
    uint32_t arm[2];
    for (unsigned side = 0; side < 2; ++side) {
        IrBlock *bb = br->at.succs[side].block;
        if (bb->last->op != IR_BR_OP || bb->last->operand_count != 1) return false;
        for (IrInst *i = bb->first; i != bb->last; i = i->next) {
            if (i->result_count != 1 || i->results[0]->own != IR_NONE || i->results[0]->is_addr)
                return false;
            if (i->op == IR_INTEGER_LITERAL_OP || i->op == IR_STRUCT_OP || i->op == IR_TUPLE_OP ||
                i->op == IR_TUPLE_EXTRACT_OP || i->op == IR_STRUCT_EXTRACT_OP) continue;
            if (!is_pure_builtin(i)) return false;
            switch (ir_find_builtin(i->at.text)) {
            case IR_BI_ADD: case IR_BI_SUB: case IR_BI_MUL:
            case IR_BI_AND: case IR_BI_OR: case IR_BI_XOR: case IR_BI_CMP: break;
            default: return false;
            }
        }
        arm[side] = ids[bb->last->operands[0]->id];
    }
    Projection key = {.op = IR_COND_BR_OP, .ty = result->ty,
                      .version = ids[br->operands[0]->id], .base = arm[0], .index = arm[1]};
    uint32_t id = ids[result->id] = projection_number(table, key);
    Projection *q = &table->slots[id - table->first];
    if (!q->value || !ir_dominates(dom, q->value->block, head)) {
        q->value = result;
        return false;
    }
    IrB b = {.m = head->func->module, .f = head->func, .block = head,
             .loc = br->loc, .scope = br->scope};
    ir_remove(br);
    irb_br(&b, join, &q->value, 1);
    return true;
}

static bool keeps_read_version(const IrInst *i) {
    switch (i->op) {
    case IR_LOAD_OP:
        return (i->at.flags & IR_F_TRIVIAL) != 0;
    case IR_ALLOC_STACK_OP:
    case IR_BEGIN_BORROW_OP: case IR_END_BORROW_OP:
    case IR_LOAD_BORROW_OP: case IR_FIX_LIFETIME_OP:
    case IR_COND_FAIL_OP: case IR_IS_UNIQUE_OP:
    case IR_COND_BR_OP: case IR_BR_OP: case IR_SWITCH_VALUE_OP: case IR_SWITCH_ENUM_OP:
        return true;
    case IR_BUILTIN_OP:
        return (ir_effects_inst(NULL, i) & ~(IR_EFF_NON_SPECULATABLE | IR_EFF_TRAP)) == 0;
    case IR_APPLY_OP: {
        const IrInst *ref = i->operands[0]->def;
        const IrFunc *callee = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
        if (!callee || callee->is_dynamic_replaceable ||
            !callee->sig || callee->sig->async || callee->sig->error ||
            callee->sig->coro != IR_CORO_NONE || callee->sig->caller_iso ||
            callee->sig->erased_iso || i->at.subs || (i->at.flags & IR_F_AWAIT)) return false;
        for (uint32_t k = 1; k < i->operand_count; ++k)
            if (i->operands[k]->own != IR_NONE || i->operands[k]->is_addr) return false;
        for (uint32_t k = 0; k < i->result_count; ++k)
            if (i->results[k]->own != IR_NONE || i->results[k]->is_addr) return false;
        return dcl_is_readonly_import(callee->decl);
    }
    case IR_GLOBAL_ADDR_OP: case IR_BIND_MEMORY_OP:
    case IR_INIT_ENUM_DATA_ADDR_OP: case IR_TAKE_ENUM_DATA_ADDR_OP:
        return false;
    default:
        return ir_effects_inst(NULL, i) == IR_EFF_NONE;
    }
}

static bool projection_local_slot(const IrValue *addr, const bool *escapes) {
    return addr->def && addr->def->op == IR_ALLOC_STACK_OP && !escapes[addr->id];
}

static bool projection_local_write(const IrInst *i, const bool *escapes) {
    if (i->op == IR_STORE_OP) return projection_local_slot(i->operands[1], escapes);
    if (i->op == IR_DEALLOC_STACK_OP) return projection_local_slot(i->operands[0], escapes);
    return false;
}

/* A back edge has no version on the first visit in reverse postorder.
 * Keep the incoming version only when the header dominates every path
 * back to it and the whole loop preserves shared memory. */
static bool projection_read_loop(const IrBlock *header, const IrBlock *back,
                                 const IrDom *dom, const bool *kills, uint32_t *seen) {
    if (!ir_dominates(dom, header, back) || kills[header->id]) return false;
    if (header == back) return true;
    const IrBlock *work[128];
    uint32_t head = 0, count = 1, mark = header->id + 1;
    work[0] = back;
    seen[back->id] = mark;
    while (head < count) {
        const IrBlock *bb = work[head++];
        if (kills[bb->id]) return false;
        for (uint32_t n = 0; n < bb->preds.count; ++n) {
            const IrBlock *pred = bb->preds.items[n];
            if (pred == header || seen[pred->id] == mark) continue;
            if (count >= 128 || !ir_dominates(dom, header, pred)) return false;
            work[count++] = pred;
            seen[pred->id] = mark;
        }
    }
    return true;
}

static uint32_t projection_version(const IrBlock *bb, const uint32_t *out, uint32_t *serial,
                                    const IrDom *dom, const bool *kills, uint32_t *seen) {
    uint32_t version = 0;
    for (uint32_t k = 0; k < bb->preds.count; ++k) {
        const IrBlock *pred = bb->preds.items[k];
        uint32_t v = out[pred->id];
        if (!v) {
            if (!kills || !projection_read_loop(bb, pred, dom, kills, seen)) return ++*serial;
        } else if (version && version != v) return ++*serial;
        else version = v;
    }
    return version ? version : ++*serial;
}

static bool forward_projected_reads(IrFunc *f, Arena *a, IrBlock *const *order, uint32_t count) {
    if (f->value_count > 65536u || f->block_count > 4096u ||
        f->sig->async || f->sig->coro != IR_CORO_NONE) return false;
    uint32_t cap = next_pow2(f->value_count * 4u);
    ProjectionTable table = {ONE_NEW_N(a, Projection, cap), cap - 1, f->value_count};
    uint32_t *ids = ONE_NEW_N(a, uint32_t, f->value_count);
    for (uint32_t n = 0; n < f->value_count; ++n) ids[n] = n;
    uint32_t *out = ONE_NEW_N(a, uint32_t, f->block_count);
    IrValue **by = ONE_NEW_N(a, IrValue *, f->value_count);
    ONE_VEC(IrInst *) dead = {0};
    ir_preds(f);
    IrDom *dom = ir_dom(f, a);
    /* Only a direct stack slot with no aliases can be written without
     * invalidating reads through a projected address. */
    uint32_t *local_out = ONE_NEW_N(a, uint32_t, f->block_count);
    bool *escapes = ONE_NEW_N(a, bool, f->value_count);
    for (uint32_t n = 0; n < count; ++n) {
        for (IrInst *i = order[n]->first; i; i = i->next) {
            for (uint32_t j = 0; j < i->operand_count; ++j) {
                IrValue *val = i->operands[j];
                if (!val->def || val->def->op != IR_ALLOC_STACK_OP ||
                    i->op == IR_DEALLOC_STACK_OP || i->op == IR_FIX_LIFETIME_OP ||
                    (i->op == IR_LOAD_OP && i->at.flags == IR_F_TRIVIAL) ||
                    (i->op == IR_STORE_OP && j == 1 && i->at.flags == IR_F_TRIVIAL)) continue;
                escapes[val->id] = true;
            }
        }
    }
    bool *kills = ONE_NEW_N(a, bool, f->block_count);
    uint32_t *seen = ONE_NEW_N(a, uint32_t, f->block_count);
    for (uint32_t n = 0; n < count; ++n) {
        for (IrInst *i = order[n]->first; i; i = i->next) {
            if (!projection_local_write(i, escapes) && !keeps_read_version(i)) {
                kills[order[n]->id] = true;
                break;
            }
        }
    }
    bool rewired = false;
    uint32_t serial = 0;
    for (uint32_t n = 0; n < count; ++n) {
        IrBlock *bb = order[n];
        rewired |= projection_join(&table, bb, dom, ids);
        uint32_t version = projection_version(bb, out, &serial, dom, kills, seen);
        uint32_t local = projection_version(bb, local_out, &serial, NULL, NULL, NULL);
        for (IrInst *i = bb->first; i; i = i->next) {
            if (projection_local_write(i, escapes)) {
                local = ++serial;
                continue;
            }
            if (!keeps_read_version(i)) { local = version = ++serial; continue; }
            if (i->op == IR_COND_FAIL_OP && i->operand_count == 1) {
                uint32_t bit = ids[i->operands[0]->id];
                if (bit < table.first) continue;
                Projection *q = &table.slots[bit - table.first];
                if (q->guard && ir_dominates(dom, q->guard, bb)) *ONE_PUSH(a, &dead) = i;
                else q->guard = bb;
                continue;
            }
            if (i->result_count != 1) continue;
            IrValue *r = i->results[0];
            Projection p = {.ty = r->ty, .op = i->op};
            if (i->operand_count) p.base = ids[i->operands[0]->id];
            switch (i->op) {
            case IR_INTEGER_LITERAL_OP:
                if (!ir_opt_integer_literal(r, &p.index, NULL)) continue;
                break;
            case IR_BUILTIN_OP:
                if (i->at.subs || !is_pure_builtin(i)) continue;
                if (i->operand_count == 1 && ir_find_builtin(i->at.text) == IR_BI_TRUNC_OR) {
                    p.name = i->at.text;
                    break;
                }
                if (i->operand_count != 2) continue;
                switch (ir_find_builtin(i->at.text)) {
                case IR_BI_ADD: case IR_BI_SUB: case IR_BI_MUL:
                case IR_BI_AND: case IR_BI_OR: case IR_BI_XOR:
                case IR_BI_CMP: case IR_BI_SHL: case IR_BI_ASHR: case IR_BI_LSHR:
                    break;
                default: continue;
                }
                p.name = i->at.text;
                p.index = ids[i->operands[1]->id];
                break;
            case IR_STRUCT_OP: case IR_TUPLE_OP:
                if (r->own != IR_NONE || i->operand_count != 1) continue;
                break;
            case IR_BEGIN_BORROW_OP:
                ids[r->id] = p.base;
                continue;
            case IR_STRUCT_ELEMENT_ADDR_OP: case IR_REF_ELEMENT_ADDR_OP:
                p.field = i->at.decl;
                break;
            case IR_TUPLE_ELEMENT_ADDR_OP:
                p.index = i->at.index;
                break;
            case IR_REF_TO_RAW_POINTER_OP: case IR_REF_TAIL_ADDR_OP:
            case IR_ADDRESS_TO_POINTER_OP: case IR_POINTER_TO_ADDRESS_OP:
                break;
            case IR_INDEX_ADDR_OP: case IR_INDEX_RAW_POINTER_OP:
                p.index = ids[i->operands[1]->id];
                break;
            case IR_LOAD_BORROW_OP: case IR_LOAD_OP:
                p.op = IR_LOAD_OP;
                p.version = projection_local_slot(i->operands[0], escapes) ? local : version;
                break;
            case IR_STRUCT_EXTRACT_OP: case IR_TUPLE_EXTRACT_OP: {
                Projection *base = p.base < table.first ? NULL : &table.slots[p.base - table.first];
                if (!base || base->op != IR_LOAD_OP) {
                    if (i->op == IR_STRUCT_EXTRACT_OP) p.field = i->at.decl;
                    else p.index = i->at.index;
                    break;
                }
                p.base = base->base;
                if (i->op == IR_STRUCT_EXTRACT_OP) {
                    p.op = IR_STRUCT_ELEMENT_ADDR_OP;
                    p.field = i->at.decl;
                } else {
                    p.op = IR_TUPLE_ELEMENT_ADDR_OP;
                    p.index = i->at.index;
                }
                p = (Projection){.ty = r->ty, .op = IR_LOAD_OP, .version = base->version,
                                 .base = projection_number(&table, p)};
                break;
            }
            default:
                continue;
            }
            uint32_t id = ids[r->id] = projection_number(&table, p);
            if (r->is_addr || r->own != IR_NONE || i->op == IR_LOAD_BORROW_OP ||
                (p.op != IR_LOAD_OP && p.op != IR_BUILTIN_OP && p.op != IR_STRUCT_EXTRACT_OP &&
                 p.op != IR_TUPLE_EXTRACT_OP && p.op != IR_STRUCT_OP && p.op != IR_TUPLE_OP)) continue;
            Projection *q = &table.slots[id - table.first];
            if (q->value && ir_dominates(dom, q->value->def->block, bb)) {
                by[r->id] = q->value;
                *ONE_PUSH(a, &dead) = i;
            } else {
                q->value = r;
            }
        }
        out[bb->id] = version;
        local_out[bb->id] = local;
    }
    if (!dead.count && !rewired) return false;
    ir_replace_uses(f, by);
    for (uint32_t k = 0; k < dead.count; ++k) ir_remove(dead.items[k]);
    if (rewired) (void)ir_opt_cfg_remove_unreachable(f, a);
    return true;
}

/* Distribute a small constant byte offset across the fixed fields of a
 * shared address. Each field can then use its own displacement from the
 * original pointer without keeping an intermediate address live. */
static bool collapse_displacements(IrFunc *f, Arena *a) {
    ReplList repl = {0};
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_STRUCT_ELEMENT_ADDR_OP && i->op != IR_TUPLE_ELEMENT_ADDR_OP) continue;
            IrInst *addr = i->operands[0]->def;
            if (!addr || addr->op != IR_POINTER_TO_ADDRESS_OP ||
                addr->results[0]->uses < 2 || ty_is_dependent(i->operands[0]->ty)) continue;
            IrInst *raw = addr->operands[0]->def;
            uint64_t n;
            uint32_t off, bits;
            if (!raw || raw->op != IR_INDEX_RAW_POINTER_OP ||
                !ir_opt_integer_literal(raw->operands[1], &n, &bits) || n > 4095 ||
                !tl_field_offset(f->module->cx, i->operands[0]->ty, i->at.decl, i->at.index, f->generics, &off) ||
                off > 4095 - n || bits != 64) continue;
            IrValue *delta = raw->operands[1];
            if (off) delta = emit_int_const(f, i, delta->ty, bits, n + off);
            IrValue *args[] = {raw->operands[0], delta};
            IrInst *p = ir_insert_before(i, IR_INDEX_RAW_POINTER_OP, args, 2, NULL, NULL, 0);
            IrInst *v = ir_insert_before(i, IR_POINTER_TO_ADDRESS_OP, p->results, 1,
                                         &(IrAttrs){.ty = i->results[0]->ty}, NULL, 0);
            repl_add(a, &repl, i->results[0], v->results[0]);
        }
    }
    return repl_apply(f, a, &repl);
}

/* The last projection of a borrowed aggregate can disappear after memory
 * forwarding. Visit users first so nested, empty scopes collapse together.
 * Only discard a load when its address is a projection of local storage. */
static bool addr_is_init_root(const IrFunc *f, const IrValue *addr) {
    const IrValue *root = addr;
    while (root->def && (root->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                         root->def->op == IR_TUPLE_ELEMENT_ADDR_OP))
        root = root->def->operands[0];
    if (root->def && root->def->op == IR_ALLOC_STACK_OP) return true;
    return !root->def && root->is_addr && f->blocks.count && root->block == f->blocks.items[0];
}

/* True if the sole-destroy-used copy `def` never aliases a write, release,
 * uniqueness check, or arbitrary call before every matching destroy_value. */
static bool dead_copy_region_safe(IrFunc *f, IrInst *def, const IrValue *v) {
    IrBlock *work[32] = {def->block};
    uint32_t count = 1, budget = 256;
    bool saw_destroy = false;
    const IrValue *src = def->operand_count ? def->operands[0] : NULL;
    const IrValue *src_root = src ? ir_effects_root(src) : NULL;
    for (uint32_t w = 0; w < count; ++w) {
        IrBlock *bb = work[w];
        IrInst *start = w ? bb->first : def->next;
        for (IrInst *i = start; i; i = i->next) {
            if (!budget--) return false;
            if (i->op == IR_DESTROY_VALUE_OP && i->operand_count == 1 &&
                i->operands[0] == v) {
                saw_destroy = true;
                break;
            }
            if (i->op == IR_IS_UNIQUE_OP) return false;
            if (i->op == IR_DESTROY_ADDR_OP || i->op == IR_DESTROY_VALUE_OP) return false;
            if (i->op == IR_STORE_OP && i->operand_count == 2) {
                if (!(i->at.flags & IR_F_TRIVIAL)) return false;
                const IrValue *droot = ir_effects_root(i->operands[1]);
                if (!droot || !droot->def || droot->def->op != IR_ALLOC_STACK_OP ||
                    droot == src_root) return false;
            } else if (i->op == IR_APPLY_OP) {
                const IrInst *ref = i->operands[0]->def;
                const IrFunc *callee = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
                if (!callee || callee->is_dynamic_replaceable || !callee->sig ||
                    callee->sig->async || callee->sig->coro != IR_CORO_NONE ||
                    callee->sig->error) return false;
                if (!ir_opt_arc_is_readonly_stdlib(callee) &&
                    !dcl_is_readonly_import(callee->decl)) return false;
                for (uint32_t k = 1; k < i->operand_count; ++k)
                    if (src_root && ir_effects_root(i->operands[k]) == src_root) return false;
            } else if (i->op == IR_COPY_ADDR_OP || ir_may_call(i) || ir_may_suspend(i) ||
                       ir_may_yield(i) || i->op == IR_RETURN_OP || i->op == IR_THROW_OP) {
                return false;
            }
            if (i->op == IR_BR_OP || i->op == IR_COND_BR_OP || i->op == IR_SWITCH_ENUM_OP) {
                for (uint32_t s = 0; s < i->at.succ_count; ++s) {
                    IrBlock *succ = i->at.succs[s].block;
                    uint32_t j = 0;
                    while (j < count && work[j] != succ) ++j;
                    if (!j) return false;
                    if (j == count) {
                        if (count == 32) return false;
                        work[count++] = succ;
                    }
                }
            }
        }
    }
    return saw_destroy && !ty_is_dependent(v->ty) &&
           (!f->sig || (!f->sig->async && f->sig->coro == IR_CORO_NONE));
}

static void remove_empty_borrows(IrFunc *f, Arena *a, IrBlock *const *rpo, uint32_t n) {
    const bool *pinned = build_scope_pinned_values(f, a);
    uint32_t *end_uses = ONE_NEW_N(a, uint32_t, f->value_count);
    uint32_t *destroy_uses = ONE_NEW_N(a, uint32_t, f->value_count);
    bool *drop = ONE_NEW_N(a, bool, f->value_count);
    for (uint32_t b = 0; b < n; ++b) {
        for (IrInst *i = rpo[b]->first; i; i = i->next) {
            if (i->op == IR_END_BORROW_OP && i->operand_count == 1)
                end_uses[i->operands[0]->id]++;
            else if (i->op == IR_DESTROY_VALUE_OP && i->operand_count == 1)
                destroy_uses[i->operands[0]->id]++;
        }
    }
    /* First peel nested dead borrows (and dead pure ops) in reverse RPO, then
     * drop cross-block dead borrows whose only remaining uses are end_borrow. */
    IrInst **ends = ONE_NEW_N(a, IrInst *, f->value_count);
    for (uint32_t b = n; b; --b) {
        for (IrInst *i = rpo[b - 1]->last, *prev; i; i = prev) {
            prev = i->prev;
            if (i->op == IR_END_BORROW_OP) {
                ends[i->operands[0]->id] = i;
            } else if (i->op == IR_LOAD_BORROW_OP || i->op == IR_BEGIN_BORROW_OP) {
                const IrValue *v = i->results[0];
                IrInst *end = ends[v->id];
                if (!end || end->block != i->block || v->uses != 1 || pinned[v->id]) continue;
                if (i->op == IR_LOAD_BORROW_OP) {
                    const IrValue *root = i->operands[0];
                    while (root->def && (root->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                                         root->def->op == IR_TUPLE_ELEMENT_ADDR_OP))
                        root = root->def->operands[0];
                    if (!root->def || root->def->op != IR_ALLOC_STACK_OP) continue;
                }
                end_uses[v->id]--;
                ir_remove(end);
                ir_remove(i);
            } else if (is_dead_pure(i, pinned, f->value_count)) ir_remove(i);
        }
    }
    bool any_drop = false;
    for (uint32_t b = 0; b < n; ++b) {
        for (IrInst *i = rpo[b]->first; i; i = i->next) {
            if (i->op != IR_LOAD_BORROW_OP && i->op != IR_BEGIN_BORROW_OP) continue;
            const IrValue *v = i->results[0];
            if (!v->uses || v->uses != end_uses[v->id] || pinned[v->id]) continue;
            if (i->op == IR_LOAD_BORROW_OP) {
                const IrValue *root = i->operands[0];
                while (root->def && (root->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                                     root->def->op == IR_TUPLE_ELEMENT_ADDR_OP))
                    root = root->def->operands[0];
                if (!root->def || root->def->op != IR_ALLOC_STACK_OP) continue;
            }
            drop[v->id] = true;
            any_drop = true;
        }
    }
    if (any_drop) {
        for (uint32_t b = n; b; --b) {
            for (IrInst *i = rpo[b - 1]->last, *prev; i; i = prev) {
                prev = i->prev;
                if (i->op == IR_END_BORROW_OP && i->operand_count == 1 &&
                    drop[i->operands[0]->id]) {
                    ir_remove(i);
                } else if ((i->op == IR_LOAD_BORROW_OP || i->op == IR_BEGIN_BORROW_OP) &&
                           drop[i->results[0]->id]) {
                    ir_remove(i);
                }
            }
        }
    }
    /* Removing empty borrows can expose load [copy] / copy_value whose only
     * remaining uses are destroy_value. Drop balanced dead copy pairs safely. */
    bool any_dead_copy = false;
    bool *drop_copy = ONE_NEW_N(a, bool, f->value_count);
    for (uint32_t b = 0; b < n; ++b) {
        for (IrInst *i = rpo[b]->first; i; i = i->next) {
            bool is_ld = i->op == IR_LOAD_OP && (i->at.flags & IR_F_COPY) &&
                         i->operand_count == 1 && i->result_count == 1 &&
                         addr_is_init_root(f, i->operands[0]);
            bool is_cp = i->op == IR_COPY_VALUE_OP && i->operand_count == 1 &&
                         i->result_count == 1;
            if (!is_ld && !is_cp) continue;
            const IrValue *v = i->results[0];
            if (!v->uses || v->uses != destroy_uses[v->id] || pinned[v->id]) continue;
            if (!dead_copy_region_safe(f, i, v)) continue;
            drop_copy[v->id] = true;
            any_dead_copy = true;
        }
    }
    if (any_dead_copy) {
        for (uint32_t b = n; b; --b) {
            for (IrInst *i = rpo[b - 1]->last, *prev; i; i = prev) {
                prev = i->prev;
                if (i->op == IR_DESTROY_VALUE_OP && i->operand_count == 1 &&
                    drop_copy[i->operands[0]->id]) {
                    ir_remove(i);
                } else if (((i->op == IR_LOAD_OP && (i->at.flags & IR_F_COPY)) ||
                            i->op == IR_COPY_VALUE_OP) &&
                           i->result_count == 1 && drop_copy[i->results[0]->id]) {
                    ir_remove(i);
                } else if (is_dead_pure(i, pinned, f->value_count)) {
                    ir_remove(i);
                }
            }
        }
    }
}

static void prune_values(IrFunc *f, Arena *a) {
    uint32_t n;
    IrBlock *const *order = ir_order(f, a, &n);
    (void)dce_pure(f, a, order, n);
}

/* The first promotion exposes the fields of the local state. A second
 * can then split an enum into its discriminator and payload. Threading
 * their joins makes the first iteration and the regular path distinct. */
static void simplify_callback_state(IrModule *m, IrFunc *f, Arena *a) {
    ir_preds(f);
    if (ir_join_payloads(f, a, build_scope_pinned_values(f, a))) {
        (void)ir_forward_enum_stores(f, a, build_scope_pinned_values(f, a));
        (void)ir_opt_cfg_simplify(m, f, a);
    }
    (void)ir_opt_mem_pass(m, f, a);
    (void)ir_opt_cfg_pass(m, f, a);
    prune_values(f, a);
    (void)ir_split_payload_edges(f, a);
    (void)ir_opt_mem_pass(m, f, a);
    (void)ir_opt_scalar_pass(m, f, a);
    (void)ir_opt_cfg_pass(m, f, a);
    for (unsigned round = 0; round < 8; ++round) {
        ir_preds(f);
        ir_join_cleanup(f, a, build_scope_pinned_values(f, a));
        prune_values(f, a);
        if (!ir_join_thread(f, a, build_scope_pinned_values(f, a))) break;
        (void)ir_opt_cfg_simplify(m, f, a);
    }
    for (unsigned round = 0; round < 3; ++round) {
        bool changed = ir_join_coalesce(f, a, build_scope_pinned_values(f, a));
        changed |= ir_opt_scalar_pass(m, f, a);
        changed |= ir_opt_cfg_pass(m, f, a);
        changed |= cfg_fold_pass(f, a);
        prune_values(f, a);
        if (!changed) break;
    }
    if (ir_join_fold_intervals(f)) {
        (void)ir_opt_cfg_pass(m, f, a);
        (void)ir_opt_scalar_pass(m, f, a);
        prune_values(f, a);
    }
    (void)ir_split_payload_edges(f, a);
}

/* Once interprocedural analysis is finished a static access denotes the
 * original address. Reuse that address across the inlined projections,
 * retaining the complete scopes of dynamically checked accesses. */
bool ir_opt_finish_projections(IrModule *m, IrFunc *f) {
    if (!m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED ||
        m->cx->options->debug_variables || !f || f->stage != IR_CANONICAL ||
        !f->blocks.count || !f->value_count) return true;
    Arena a;
    arena_init(&a, 16384);
    IrValue **by = ONE_NEW_N(&a, IrValue *, f->value_count);
    ONE_VEC(IrInst *) dead = {0};
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_POINTER_TO_ADDRESS_OP) {
                IrInst *from = i->operands[0]->def;
                if (!from || from->op != IR_ADDRESS_TO_POINTER_OP ||
                    from->operands[0]->ty != i->results[0]->ty) continue;
                /* Only round-trip an address originating at a raw pointer.
                 * Other addresses can carry a borrow or access scope. */
                const IrInst *base = from->operands[0]->def;
                if (base && base->op == IR_INDEX_ADDR_OP) base = base->operands[0]->def;
                if (!base || base->op != IR_POINTER_TO_ADDRESS_OP) continue;
                by[i->results[0]->id] = from->operands[0];
            } else if (i->op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC)) {
                by[i->results[0]->id] = i->operands[0];
            } else if (i->op == IR_END_ACCESS_OP) {
                const IrInst *open = i->operands[0]->def;
                if (!open || open->op != IR_BEGIN_ACCESS_OP || (open->at.flags & IR_F_DYNAMIC)) continue;
            } else continue;
            *ONE_PUSH(&a, &dead) = i;
        }
    }
    if (dead.count) {
        ir_replace_uses(f, by);
        for (uint32_t n = 0; n < dead.count; ++n) ir_remove(dead.items[n]);
        uint32_t count;
        IrBlock *const *order = ir_order(f, &a, &count);
        (void)cse_blocks(f, &a, order, count, func_has_load_borrow(order, count));
        (void)dce_pure(f, &a, order, count);
    }
    if (ir_opt_thread_bool_joins(m, f)) {
        (void)ir_opt_cfg_remove_unreachable(f, &a);
        (void)ir_opt_cfg_simplify(m, f, &a);
        uint32_t count;
        IrBlock *const *order = ir_order(f, &a, &count);
        (void)dce_pure(f, &a, order, count);
    }
    if (ir_opt_mem_split_values(m, f, &a)) {
        (void)ir_opt_cfg_simplify(m, f, &a);
        uint32_t count;
        IrBlock *const *order = ir_order(f, &a, &count);
        (void)dce_pure(f, &a, order, count);
    }
    if (ir_opt_reuse_unique(m, f, &a)) {
        (void)ir_opt_mem2reg_pass(m, f, &a);
        (void)ir_opt_cfg_pass(m, f, &a);
        (void)ir_opt_thread_bool_joins(m, f);
        (void)ir_opt_cfg_remove_unreachable(f, &a);
        (void)ir_opt_cfg_simplify(m, f, &a);
    }
    uint32_t n;
    IrBlock *const *rpo = ir_order(f, &a, &n);
    bool has_switch;
    bool joins = ir_join_candidate(f, &has_switch);
    if (forward_projected_reads(f, &a, rpo, n) || has_switch) {
        rpo = ir_order(f, &a, &n);
        (void)dce_pure(f, &a, rpo, n);
        (void)ir_opt_scalar_pass_with(m, f, &a, IR_SCALAR_INSTCOMBINE | IR_SCALAR_CVP);
        (void)ir_opt_cfg_pass(m, f, &a);
        (void)cfg_fold_pass(f, &a);
        rpo = ir_order(f, &a, &n);
        (void)dce_pure(f, &a, rpo, n);
    }
    if (joins) {
        /* One dispatch can expose a known edge of the next one. Keep
         * cleanup bounded even in large functions with many switches. */
        for (unsigned round = 0; round < 8; ++round) {
            if (!ir_join_thread(f, &a, build_scope_pinned_values(f, &a))) break;
            rpo = ir_order(f, &a, &n);
            (void)dce_pure(f, &a, rpo, n);
            ir_join_cleanup(f, &a, build_scope_pinned_values(f, &a));
            (void)ir_opt_mem_split_values(m, f, &a);
            (void)ir_opt_cfg_pass(m, f, &a);
            (void)cfg_fold_pass(f, &a);
            (void)ir_opt_cfg_simplify(m, f, &a);
            rpo = ir_order(f, &a, &n);
            (void)dce_pure(f, &a, rpo, n);
        }
    }
    if (ir_join_fold_sum(f, &a)) {
        (void)ir_opt_cfg_pass(m, f, &a);
        (void)cfg_fold_pass(f, &a);
        (void)ir_opt_cfg_simplify(m, f, &a);
        rpo = ir_order(f, &a, &n);
        (void)dce_pure(f, &a, rpo, n);
    }
    remove_empty_borrows(f, &a, rpo, n);
    (void)ir_opt_arc_transfer(f);
    if (ir_local_callback_state(f, &a)) {
        simplify_callback_state(m, f, &a);
        rpo = ir_order(f, &a, &n);
    }
    if (ir_join_cursor_guards(f, &a)) {
        (void)ir_opt_cfg_pass(m, f, &a);
        (void)ir_opt_scalar_pass(m, f, &a);
        (void)cfg_fold_pass(f, &a);
        if (ir_join_fold_intervals(f)) (void)ir_opt_cfg_pass(m, f, &a);
        rpo = ir_order(f, &a, &n);
        (void)dce_pure(f, &a, rpo, n);
    }
    const bool *pinned = build_scope_pinned_values(f, &a);
    (void)ir_borrow_callbacks(f, &a, pinned);
    (void)ir_borrow_boxed_payloads(f, pinned);
    if (ir_array_borrow_views(f, pinned))
        (void)dce_pure(f, &a, rpo, n);
    if (collapse_displacements(f, &a)) (void)dce_pure(f, &a, rpo, n);
    (void)ir_opt_utf8_slice_indices(m, f, &a);
    arena_free(&a);
    return !f->refused;
}

bool ir_opt_func(IrModule *m, IrFunc *f) {
    return ir_opt_func_with(m, f, ir_opt_default_mask(m));
}
