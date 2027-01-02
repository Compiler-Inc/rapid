/*
 * em_builtin_fp.c: floating point numbers of 16, 32 and 64 bits, their conversions, and the lanes of vectors.
 *
 * Operands are read into v0, v1 and v2; the result is left in v0. Unpacked operations run per lane.
 */
#include "em_builtin.h"
#include "em_peephole.h"
#include "em_regcache.h"
#include "em_regalloc.h"

/* The two bits that tell the scalar instructions the size of their registers. */
static uint32_t fp_type(uint32_t bits) { return (bits == 64 ? 1u : bits == 32 ? 0u : 3u) << 22; }
static void f_rrr(const Bi *b, uint32_t op, BiType t, int d, int n, int m) { a_rrr(b, op | fp_type(t.bits), d, n, m); }
static void f_rr(const Bi *b, uint32_t op, BiType t, int d, int n) { a_put(b, op | fp_type(t.bits) | a_rd(d, n)); }

/* v[d] = v[n] in another size */
static void f_resize(const Bi *b, uint32_t from, uint32_t to, int d, int n) {
    if (from == to) return;
    uint32_t opc = to == 64 ? 1 : to == 32 ? 0 : 3;
    a_put(b, 0x1E224000u | fp_type(from) | opc << 15 | a_rd(d, n));
}

/* ---- One to three operands of one type, a result of the same type ---- */

typedef void Op(const Bi *b, BiType t);

static bool same_type(EmFn *e, const IrInst *i, Op *op) {
    Bi b = bi_open(e, i);
    BiType t, r;
    if (!bi_operands_same(&b, i->operand_count, &t) || !bi_result(&b, 0, &r)) return false;
    if (!t.fp || !bi_same(t, r)) return bi_wrong(&b);
    for (uint32_t lane = 0; lane < t.lanes; lane++) {
        for (uint32_t k = 0; k < i->operand_count; k++) bi_get_fp(&b, (int)k, i->operands[k], t, lane);
        op(&b, t);
        bi_set_fp(&b, 0, t, lane);
    }
    return bi_done(&b);
}

static bool same_type_fast_fp(EmFn *e, const IrInst *i, uint32_t op, bool unary) {
    Bi b = bi_open(e, i);
    BiType t, r;
    if (!bi_operands_same(&b, i->operand_count, &t) || !bi_result(&b, 0, &r)) return false;
    if (!t.fp || !bi_same(t, r)) return bi_wrong(&b);
    if (t.lanes == 1 && (t.bits == 32 || t.bits == 64) &&
        ((i->result_count == 1 && em_fp_reg_of(e, i->results[0])) ||
         em_fp_reg_of(e, i->operands[0]) ||
         (!unary && i->operand_count >= 2 && em_fp_reg_of(e, i->operands[1])))) {
        int r0 = em_fp_reg_of(e, i->operands[0]);
        if (!r0) { bi_get_fp(&b, 0, i->operands[0], t, 0); r0 = 0; }
        int r1 = 1;
        if (!unary) {
            r1 = em_fp_reg_of(e, i->operands[1]);
            if (!r1) { bi_get_fp(&b, 1, i->operands[1], t, 0); r1 = 1; }
        }
        int rd = em_fp_reg_of(e, i->results[0]);
        int out_r = rd ? rd : 0;
        if (unary) f_rr(&b, op, t, out_r, r0);
        else f_rrr(&b, op, t, out_r, r0, r1);
        if (!rd) bi_set_fp(&b, 0, t, 0);
        return bi_done(&b);
    }
    for (uint32_t lane = 0; lane < t.lanes; lane++) {
        for (uint32_t k = 0; k < i->operand_count; k++) bi_get_fp(&b, (int)k, i->operands[k], t, lane);
        if (unary) f_rr(&b, op, t, 0, 0);
        else f_rrr(&b, op, t, 0, 0, 1);
        bi_set_fp(&b, 0, t, lane);
    }
    return bi_done(&b);
}

#define SAME_TYPE(ID, code) \
    static void op_##ID(const Bi *b, BiType t) { code; } \
    bool em_builtin_##ID(EmFn *e, const IrInst *i) { return same_type(e, i, op_##ID); }

static bool is_fp_lit_two(const IrValue *v, uint32_t bits) {
    if (!v || v->is_addr || (bits != 32u && bits != 64u)) return false;
    uint64_t want = (bits == 64u) ? UINT64_C(0x4000000000000000) : UINT64_C(0x40000000);
    for (int depth = 0; depth < 4 && v && v->def; ++depth) {
        const IrInst *d = v->def;
        if (d->op == IR_FLOAT_LITERAL_OP) {
            uint64_t val = (bits == 64u) ? d->at.number : (uint64_t)(uint32_t)d->at.number;
            return val == want;
        }
        if ((d->op == IR_STRUCT_EXTRACT_OP || d->op == IR_TUPLE_EXTRACT_OP ||
             d->op == IR_COPY_VALUE_OP || d->op == IR_MOVE_VALUE_OP ||
             d->op == IR_BEGIN_BORROW_OP || d->op == IR_UNCHECKED_OWNERSHIP_OP) &&
            d->operand_count == 1u) {
            v = d->operands[0];
            continue;
        }
        if (d->op == IR_APPLY_OP && ir_own_operands(d) == 3u && d->operands[0] &&
            d->operands[0]->def && d->operands[0]->def->op == IR_FUNCTION_REF_OP &&
            d->operands[0]->def->at.func && d->operands[0]->def->at.func->symbol &&
            d->operands[1] && d->operands[1]->def && d->operands[1]->def->op == IR_FLOAT_LITERAL_OP) {
            const char *sym = d->operands[0]->def->at.func->symbol;
            if ((bits == 64u && strcmp(sym, "$sSd20_builtinFloatLiteralSdBf64__tcfC") == 0) ||
                (bits == 32u && strcmp(sym, "$sSf20_builtinFloatLiteralSfBf32__tcfC") == 0)) {
                uint64_t val = (bits == 64u) ? d->operands[1]->def->at.number
                                             : (uint64_t)(uint32_t)d->operands[1]->def->at.number;
                return val == want;
            }
        }
        break;
    }
    return false;
}

bool em_builtin_FMUL(EmFn *e, const IrInst *i) {
    if (i->operand_count == 2 && i->result_count == 1 && i->operands[0] != i->operands[1]) {
        Bi b = bi_open(e, i);
        BiType t, r;
        if (!bi_operands_same(&b, 2, &t) || !bi_result(&b, 0, &r)) return false;
        if (!t.fp || !bi_same(t, r)) return bi_wrong(&b);
        if (t.lanes == 1 && (t.bits == 32 || t.bits == 64)) {
            const IrValue *x = NULL;
            if (is_fp_lit_two(i->operands[0], t.bits)) x = i->operands[1];
            else if (is_fp_lit_two(i->operands[1], t.bits)) x = i->operands[0];
            if (x) {
                int rx = em_fp_reg_of(e, x);
                if (!rx) { bi_get_fp(&b, 0, x, t, 0); rx = 0; }
                int rd = em_fp_reg_of(e, i->results[0]);
                f_rrr(&b, 0x1E202800u, t, rd ? rd : 0, rx, rx); /* fadd x, x (exact IEEE-754 2.0 * x) */
                if (!rd) bi_set_fp(&b, 0, t, 0);
                return bi_done(&b);
            }
        }
    }
    return same_type_fast_fp(e, i, 0x1E200800u, false);
}
bool em_builtin_FDIV(EmFn *e, const IrInst *i) { return same_type_fast_fp(e, i, 0x1E201800u, false); }
/* Store adjacent sums and differences in pairs. Both lanes' sources
 * must already be in registers. Using temporaries leaves the addends
 * intact for subtraction, even when the allocated results reuse them. */
static bool paired_sum_stores(EmFn *e, const IrInst *first) {
    if (!e->state || !e->plan || e->em->debug || e->em->dbg || e->frame != EM_SYNC ||
        first->result_count != 1 || first->results[0]->uses != 1) return false;
    Bi b = bi_open(e, first);
    BiType t;
    if (!bi_operands_same(&b, 2, &t) || !t.fp || t.lanes != 1 || (t.bits != 32 && t.bits != 64))
        return false;
    unsigned size = t.bits / 8;
    const Ty *ty = first->results[0]->ty;
    const IrInst *p = first, *add[2], *extract = NULL, *last = NULL;
    int reg[2][2], ptr[2];
    for (unsigned k = 0; k < 2; ++k) {
        const IrValue *out[2];
        for (unsigned lane = 0; lane < 2; ++lane) {
            /* A projected addend may be defined between the two sums.
             * Its two uses must both belong to this group. */
            if (!k && lane && p && p->op == IR_STRUCT_EXTRACT_OP) {
                uint32_t width;
                if (p->results[0]->uses != 2 || p->results[0]->ty != ty ||
                    !em_is_scalar_fp_type(e, p->operands[0]->ty, &width) || width != size) return false;
                extract = p;
                p = p->next;
            }
            if (!p || p->op != IR_BUILTIN_OP || p->operand_count != 2 || p->result_count != 1 ||
                p->results[0]->uses != 1 || p->results[0]->ty != ty ||
                ir_find_builtin(p->at.text) != (k ? IR_BI_FSUB : IR_BI_FADD)) return false;
            if (!k) add[lane] = p;
            for (unsigned src = 0; src < 2; ++src) {
                const IrValue *v = p->operands[src];
                if (v != add[lane]->operands[src] || v->ty != ty) return false;
                if (extract && v->def == extract) v = extract->operands[0];
                reg[lane][src] = em_fp_reg_of(e, v);
                if (reg[lane][src] < 3) return false;
            }
            out[lane] = p->results[0];
            p = p->next;
            if (p && p->op == IR_STRUCT_OP) {
                uint32_t width;
                if (p->operand_count != 1 || p->operands[0] != out[lane] ||
                    p->results[0]->uses != 1 || !em_is_scalar_fp_type(e, p->results[0]->ty, &width) ||
                    width != size) return false;
                out[lane] = p->results[0];
                p = p->next;
            }
        }
        if (extract && extract->results[0] != add[1]->operands[0] &&
            extract->results[0] != add[1]->operands[1]) return false;
        const IrValue *record = NULL;
        for (unsigned lane = 0; lane < 2; ++lane) {
            if (p && p->op == IR_STRUCT_ELEMENT_ADDR_OP) {
                if (p->results[0]->uses != 1 || !p->next || p->next->op != IR_STORE_OP ||
                    p->next->operands[1] != p->results[0]) return false;
                p = p->next;
            }
            if (!p || p->op != IR_STORE_OP || !(p->at.flags & IR_F_TRIVIAL) ||
                p->operands[0] != out[lane]) return false;
            const IrInst *addr = p->operands[1]->def;
            if (!addr || addr->op != IR_STRUCT_ELEMENT_ADDR_OP || !addr->at.decl) return false;
            if (!lane) record = addr->operands[0];
            uint32_t off;
            if (addr->operands[0] != record ||
                !tl_field_offset(e->cx, record->ty, addr->at.decl, lane, e->f->generics, &off) ||
                off != lane * size) return false;
            last = p;
            p = p->next;
        }
        /* A later direct use keeps the base register live across both
         * stores even when the field addresses themselves were folded. */
        if (!record->def || record->def->op != IR_POINTER_TO_ADDRESS_OP) return false;
        const IrValue *raw = record->def->operands[0];
        if (raw->def || raw->block != first->block || !(ptr[k] = em_reg_of(e, raw))) return false;
        bool live = false;
        unsigned budget = 24;
        for (const IrInst *q = p; q && !live && budget--; q = q->next)
            for (uint32_t j = 0; j < q->operand_count; ++j)
                if (q->operands[j] == raw) live = true;
        if (!live) return false;
    }
    uint32_t store = t.bits == 64 ? 0x6d000000u : 0x2d000000u;
    for (unsigned k = 0; k < 2; ++k) {
        uint32_t op = k ? 0x1e203800u : 0x1e202800u;
        for (int j = 0; j < 2; ++j) f_rrr(&b, op, t, j, reg[j][0], reg[j][1]);
        a_put(&b, store | (1u << 10) | a_rd(0, ptr[k]));
    }
    e->state->fused_through = last;
    return true;
}

bool em_builtin_FADD(EmFn *e, const IrInst *i) {
    if (paired_sum_stores(e, i)) return true;
    return same_type_fast_fp(e, i, 0x1E202800u, false);
}
bool em_builtin_FSUB(EmFn *e, const IrInst *i) { return same_type_fast_fp(e, i, 0x1E203800u, false); }
bool em_builtin_FP_ABS(EmFn *e, const IrInst *i) { return same_type_fast_fp(e, i, 0x1E20C000u, true); }
static bool fp_is_safe_bridge_op(IrOp op) {
    return op == IR_DEBUG_VALUE_OP || op == IR_FIX_LIFETIME_OP ||
           op == IR_END_LIFETIME_OP || op == IR_END_BORROW_OP ||
           op == IR_BEGIN_BORROW_OP || op == IR_COPY_VALUE_OP ||
           op == IR_MOVE_VALUE_OP || op == IR_UNCHECKED_OWNERSHIP_OP ||
           op == IR_INTEGER_LITERAL_OP || op == IR_FLOAT_LITERAL_OP ||
           op == IR_STRUCT_OP || op == IR_STRUCT_EXTRACT_OP ||
           op == IR_TUPLE_OP || op == IR_TUPLE_EXTRACT_OP;
}

static bool fneg_can_fold_into_fma(const EmFn *e, const IrInst *fneg_i, BiType t, const IrInst *fma_i) {
    if (!e || !fneg_i || !fma_i || e->frame != EM_SYNC || e->em->debug || e->em->dbg) return false;
    if (fneg_i->op != IR_BUILTIN_OP || fma_i->op != IR_BUILTIN_OP) return false;
    if (fneg_i->block != fma_i->block) return false;
    if (t.lanes != 1 || (t.bits != 32 && t.bits != 64)) return false;
    if (ir_find_builtin(fneg_i->at.text) != IR_BI_FNEG) return false;
    if (ir_find_builtin(fma_i->at.text) != IR_BI_FP_FMA) return false;
    if (fneg_i->operand_count != 1u || fneg_i->result_count != 1u) return false;
    if (fma_i->operand_count != 3u || fma_i->result_count != 1u) return false;
    const IrValue *src = fneg_i->operands[0];
    int sr = em_fp_reg_of(e, src);
    if (!sr) return false;
    const IrValue *neg_v = fneg_i->results[0];
    if (!src->ty || !neg_v->ty || !fma_i->results[0]->ty) return false;
    BiType st, nt, rt;
    if (!ty_is(src->ty, TY_BUILTIN) || !bi_shape(src->ty->as.builtin, &st) ||
        !ty_is(neg_v->ty, TY_BUILTIN) || !bi_shape(neg_v->ty->as.builtin, &nt) ||
        !ty_is(fma_i->results[0]->ty, TY_BUILTIN) || !bi_shape(fma_i->results[0]->ty->as.builtin, &rt) ||
        !bi_same(st, t) || !bi_same(nt, t) || !bi_same(rt, t))
        return false;
    uint32_t steps = 0;
    for (const IrInst *p = fneg_i->next; p && p->block == fneg_i->block && steps < 8u; p = p->next, steps++) {
        if (p == fma_i) return true;
        if (!fp_is_safe_bridge_op(p->op)) {
            if (p->op == IR_BUILTIN_OP) {
                IrBuiltin bid = ir_find_builtin(p->at.text);
                if (bid == IR_BI_NONE || (ir_builtins[bid].flags & IR_BIF_CALL)) return false;
            } else {
                return false;
            }
        }
        for (uint32_t k = 0; k < p->result_count; k++) {
            if (p->results[k] && em_fp_reg_of(e, p->results[k]) == sr) return false;
        }
    }
    return false;
}

static bool fneg_all_uses_folded_fma(const EmFn *e, const IrInst *fneg_i) {
    if (!e || !fneg_i || e->frame != EM_SYNC || e->em->debug || e->em->dbg) return false;
    if (fneg_i->operand_count != 1u || fneg_i->result_count != 1u) return false;
    const IrValue *neg_v = fneg_i->results[0];
    if (!neg_v || !neg_v->uses) return false;
    if (!neg_v->ty || !ty_is(neg_v->ty, TY_BUILTIN)) return false;
    BiType t;
    if (!bi_shape(neg_v->ty->as.builtin, &t) || !t.fp || t.lanes != 1 || (t.bits != 32 && t.bits != 64))
        return false;
    uint32_t seen = 0, steps = 0;
    for (const IrInst *p = fneg_i->next; p && p->block == fneg_i->block && steps < 8u; p = p->next, steps++) {
        uint32_t hits = 0;
        for (uint32_t k = 0; k < p->operand_count; k++)
            if (p->operands[k] == neg_v) hits++;
        if (hits) {
            if (!fneg_can_fold_into_fma(e, fneg_i, t, p)) return false;
            seen += hits;
            if (seen == neg_v->uses) return true;
        }
    }
    return false;
}

bool em_builtin_FNEG(EmFn *e, const IrInst *i) {
    if (fneg_all_uses_folded_fma(e, i)) return em_ok(e);
    return same_type_fast_fp(e, i, 0x1E214000u, true);
}
bool em_builtin_FP_CEIL(EmFn *e, const IrInst *i) { return same_type_fast_fp(e, i, 0x1E24C000u, true); }
bool em_builtin_FP_FLOOR(EmFn *e, const IrInst *i) { return same_type_fast_fp(e, i, 0x1E254000u, true); }
bool em_builtin_FP_TRUNC(EmFn *e, const IrInst *i) { return same_type_fast_fp(e, i, 0x1E25C000u, true); }
bool em_builtin_FP_ROUND(EmFn *e, const IrInst *i) { return same_type_fast_fp(e, i, 0x1E264000u, true); }
bool em_builtin_FP_RINT(EmFn *e, const IrInst *i) { return same_type_fast_fp(e, i, 0x1E274000u, true); }
bool em_builtin_FP_NEARBYINT(EmFn *e, const IrInst *i) { return same_type_fast_fp(e, i, 0x1E27C000u, true); }
bool em_builtin_FP_SQRT(EmFn *e, const IrInst *i) { return same_type_fast_fp(e, i, 0x1E21C000u, true); }
bool em_builtin_FP_MAXNUM(EmFn *e, const IrInst *i) { return same_type_fast_fp(e, i, 0x1E206800u, false); }
bool em_builtin_FP_MINNUM(EmFn *e, const IrInst *i) { return same_type_fast_fp(e, i, 0x1E207800u, false); }
/* The estimates of the processor and one step towards the exact value. Those of 16 bits have other codes. */
static bool not_half(EmFn *e, const IrInst *i, Op *op) {
    Bi b = bi_open(e, i);
    BiType t;
    return bi_operands_same(&b, i->operand_count, &t) && (t.bits == 16 ? bi_wrong(&b) : same_type(e, i, op));
}
#define NOT_HALF(ID, code) \
    static void op_##ID(const Bi *b, BiType t) { const uint32_t wide = t.bits == 64 ? 1u << 22 : 0; code; } \
    bool em_builtin_##ID(EmFn *e, const IrInst *i) { return not_half(e, i, op_##ID); }
NOT_HALF(FP_RECPE, a_put(b, 0x5EA1D800u | wide | a_rd(0, 0)))
NOT_HALF(FP_RECPS, a_rrr(b, 0x5E20FC00u | wide, 0, 0, 1))
NOT_HALF(FP_RSQRTE, a_put(b, 0x7EA1D800u | wide | a_rd(0, 0)))
NOT_HALF(FP_RSQRTS, a_rrr(b, 0x5EA0FC00u | wide, 0, 0, 1))
/* Explicit IEEE-754 fused multiply-add builtin only; FADD/FSUB/FMUL never contract implicitly.
 * Pairs explicit FNEG operands with fmsub/fnmadd/fnmsub while preserving single-rounding semantics. */
bool em_builtin_FP_FMA(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType t, r;
    if (!bi_operands_same(&b, 3, &t) || !bi_result(&b, 0, &r)) return false;
    if (!t.fp || !bi_same(t, r)) return bi_wrong(&b);
    if (t.lanes == 1 && (t.bits == 32 || t.bits == 64)) {
        const IrValue *src[3] = { i->operands[0], i->operands[1], i->operands[2] };
        bool neg[3] = { false, false, false };
        bool any_neg = false;
        for (uint32_t k = 0; k < 3u; k++) {
            const IrInst *def = src[k]->def;
            if (def && fneg_can_fold_into_fma(e, def, t, i)) {
                src[k] = def->operands[0];
                neg[k] = true;
                any_neg = true;
            }
        }
        bool any_reg = any_neg ||
                       (i->result_count == 1 && em_fp_reg_of(e, i->results[0])) ||
                       em_fp_reg_of(e, src[0]) || em_fp_reg_of(e, src[1]) ||
                       em_fp_reg_of(e, src[2]);
        if (any_reg) {
            int rs[3];
            for (uint32_t k = 0; k < 3u; k++) {
                rs[k] = em_fp_reg_of(e, src[k]);
                if (!rs[k]) { bi_get_fp(&b, (int)k, src[k], t, 0); rs[k] = (int)k; }
            }
            int rd = em_fp_reg_of(e, i->results[0]);
            int out_r = rd ? rd : 0;
            bool neg_prod = neg[0] ^ neg[1];
            uint32_t insn;
            if (neg_prod && neg[2])      insn = em_a64_fnmadd(t.bits, out_r, rs[0], rs[1], rs[2], true);
            else if (neg_prod)           insn = em_a64_fmsub(t.bits, out_r, rs[0], rs[1], rs[2], true);
            else if (neg[2])             insn = em_a64_fnmsub(t.bits, out_r, rs[0], rs[1], rs[2], true);
            else                         insn = em_a64_fmadd(t.bits, out_r, rs[0], rs[1], rs[2], true);
            a_put(&b, insn);
            if (!rd) bi_set_fp(&b, 0, t, 0);
            return bi_done(&b);
        }
    }
    for (uint32_t lane = 0; lane < t.lanes; lane++) {
        for (uint32_t k = 0; k < 3; k++) bi_get_fp(&b, (int)k, i->operands[k], t, lane);
        a_put(&b, em_a64_fmadd(t.bits, 0, 0, 1, 2, true));
        bi_set_fp(&b, 0, t, lane);
    }
    return bi_done(&b);
}

static void a_fmul_d(const Bi *b, int d, int n, int m) {
    a_put(b, 0x1E600800u | ((uint32_t)m << 16) | ((uint32_t)n << 5) | (uint32_t)d);
}

static void a_fadd_d(const Bi *b, int d, int n, int m) {
    a_put(b, 0x1E602800u | ((uint32_t)m << 16) | ((uint32_t)n << 5) | (uint32_t)d);
}

/* Read a power-of-two number of complete groups. Advance each cursor once. */
static void dot_groups(const Bi *b, int base, int reg, unsigned groups) {
    if (groups == 1) {
        a_put(b, em_a64_ldr_wb(4, true, reg, base, 16, false));
        return;
    }
    for (unsigned j = 2; j < groups; j += 2)
        a_put(b, em_a64_ldp_fp(128, reg + j, reg + j + 1, base, 16 * j, EM_ADDR_OFFSET));
    a_put(b, em_a64_ldp_fp(128, reg, reg + 1, base, 16 * groups, EM_ADDR_POST));
}

/* Keep the preserved registers out of the accumulator set. */
static unsigned dot_acc(unsigned group) {
    return group < 8 ? group : group + 8;
}

static void dot_products(const Bi *b, bool same, bool scaled, uint32_t fmt, unsigned groups) {
    if (groups == 16) {
        /* Sixteen live accumulators leave space for four pairs of inputs.
         * Consume each pair before reusing the input registers. */
        for (unsigned k = 0; k < groups; k += 4) {
            dot_groups(b, 9, 24, 4);
            if (!same) dot_groups(b, 10, 28, 4);
            for (unsigned j = 0; j < 4; ++j)
                a_rrr(b, 0x4e209400u | fmt, dot_acc(k + j), 24 + j, (same ? 24 : 28) + j);
        }
        return;
    }
    dot_groups(b, 9, 16, groups);
    if (!same && !scaled) dot_groups(b, 10, 24, groups);
    for (unsigned j = 0; j < groups; ++j) {
        if (scaled) a_rrr(b, 0x4e208400u | fmt, j, j, 16 + j);
        else a_rrr(b, 0x4e209400u | fmt, j, 16 + j, (same ? 16 : 24) + j);  /* mla */
    }
}

static BiType lane_of(BiType vector) {
    vector.lanes = 1;
    vector.size = vector.lane_size;
    return vector;
}

static bool match_horizontal_sum(EmFn *e, const IrInst *p, const IrValue *vec, BiType t,
                                 const IrInst **last);

/* The first vector register holds the accumulated lanes. */
static void finish_horizontal_sum(const Bi *b, BiType t, const IrInst *last) {
    uint32_t fmt = (uint32_t)__builtin_ctz(t.lane_size) << 22;
    if (t.bits == 64) a_put(b, 0x5ef1b800u);                    /* addp d0 */
    else if (t.bits == 32 && t.size == 8) a_put(b, 0x0ea0bc00u); /* addp 2s */
    else a_put(b, (t.size == 8 ? 0x0e31b800u : 0x4e31b800u) | fmt);
    em_word(b->e, t.bits == 64 ? 0x9e660009u : 0x1e260009u);     /* fmov */
    Bi out = bi_open(b->e, last);
    bi_set(&out, 9, lane_of(t), 0, 0);
    b->e->state->fused_through = last;
}

/* The integer overload of dot accumulates modulo the lane width. A vector
 * result keeps its lanes separate. Only a scalar result combines all lanes.
 * Independent accumulators are legal here because addition wraps. */
static bool int_dot(const Bi *b, BiType rhs, BiType t) {
    const IrInst *i = b->i;
    EmFn *e = b->e;
    bool scalar = t.lanes == 1, same = i->operands[0] == i->operands[1], scaled = !rhs.pointer;
    unsigned groups = scalar ? 1 : t.size / 16;
    if (!ty_is(i->results[0]->ty, TY_BUILTIN) || i->operands[3]->ty != i->results[0]->ty ||
        t.fp || t.literal || t.pointer ||
        (t.bits != 8 && t.bits != 16 && t.bits != 32 && !(scaled && t.bits == 64)) ||
        (scaled && (!scalar || !bi_same(rhs, t))) ||
        (!scalar && (t.lanes > 64 || t.size < 16 || t.size > 256 || (t.size & (t.size - 1)))) ||
        !sv_eq(bi_rest(b, "rapid_fp_dot_"), i->results[0]->ty->as.builtin)) return bi_wrong(b);
    uint32_t shift = (uint32_t)__builtin_ctz(t.lane_size), fmt = shift << 22;
    unsigned step = scalar ? 16 / t.lane_size : 1;
    em_get(e, 9, i->operands[0]);
    if (scaled) bi_get(b, 10, i->operands[1], rhs, 0, false);
    else if (!same) em_get(e, 10, i->operands[1]);
    em_get(e, 11, i->operands[2]);
    if (scalar) bi_get(b, 12, i->operands[3], t, 0, false);
    const IrInst *seed = i->operands[3]->def;
    bool zero = seed && seed->op == IR_BUILTIN_OP && ir_find_builtin(seed->at.text) == IR_BI_ZERO;
    bool compact = e->cx->options && e->cx->options->optimize == ONE_LEVEL_SIZE;
    unsigned unroll = compact || groups >= 8 ? groups : 8;
    for (unsigned j = 0; j < groups; ++j) {
        if (scalar || zero) {
            a_put(b, 0x4f00e400u | dot_acc(j));  /* movi zero */
        } else {
            EmMem src = bi_at(b, i->operands[3], 16 * j);
            em_regcache_materialize_range(e, src, 16);
            em_load_fp(e, dot_acc(j), src, 16);
        }
    }
    /* Subtract before reading each batch and branch on unsigned borrow.
     * With r units left, the terminal counter is r - batch. Adding back
     * batch - step both prepares and tests the single-vector tail. */
    unsigned batch = step * unroll / groups;
    uint32_t subs = 0xf1000000u | a_rd(11, 11);
    int loop = em_label(e), rest = em_label(e);
    a_put(b, subs | (batch << 10));
    em_jump_cond(e, A_LO, rest);
    for (unsigned j = groups; j < unroll; ++j) a_put(b, 0x4f00e400u | j);
    /* Squares share their input stream. Use a second bank of partial
     * sums for long runs, then merge corresponding lanes before the
     * ordinary reduction. Short runs never initialize the second bank. */
    bool pair = same && !compact && groups < 8;
    int half = 0, fold = 0;
    if (pair) {
        half = em_label(e);
        fold = em_label(e);
        a_put(b, subs | (batch << 10));
        em_jump_cond(e, A_LO, half);
        for (unsigned j = 8; j < 16; ++j) a_put(b, 0x4f00e400u | dot_acc(j));
    }
    em_place(e, loop);
    dot_products(b, same, scaled, fmt, pair ? 16 : unroll);
    a_put(b, subs | ((pair ? 2 * batch : batch) << 10));
    em_jump_cond(e, A_HS, loop);
    if (pair) {
        for (unsigned j = 0; j < 8; ++j)
            a_rrr(b, 0x4e208400u | fmt, j, j, dot_acc(j + 8));
        /* Both entry paths leave the count biased by two batches.
         * Restore one before testing and consuming a final half. */
        em_place(e, half);
        a_put(b, 0xb1000000u | (batch << 10) | a_rd(11, 11));
        em_jump_cond(e, A_LO, fold);
        dot_products(b, same, scaled, fmt, 8);
        a_put(b, subs | (batch << 10));
        em_place(e, fold);
    }
    for (unsigned stride = unroll / 2; stride >= groups; stride >>= 1)
        for (unsigned j = 0; j < stride; ++j)
            a_rrr(b, 0x4e208400u | fmt, j, j, j + stride);
    em_place(e, rest);
    if (batch > step) {
        int one = em_label(e), done = em_label(e);
        a_put(b, 0xb1000000u | ((batch - step) << 10) | a_rd(11, 11));
        em_jump_cond(e, A_LO, done);
        em_place(e, one);
        dot_products(b, same, scaled, fmt, groups);
        a_put(b, subs | (step << 10));
        em_jump_cond(e, A_HS, one);
        em_place(e, done);
    }
    if (!scalar) {
        const IrInst *last;
        if (i->results[0]->uses == t.lanes && match_horizontal_sum(e, i->next, i->results[0], t, &last)) {
            /* Reduce after the final partial group. The count still refers
             * to complete vectors, so no count conversion can overflow. */
            for (unsigned stride = groups / 2; stride; stride >>= 1)
                for (unsigned j = 0; j < stride; ++j)
                    a_rrr(b, 0x4e208400u | fmt, j, j, dot_acc(j + stride));
            finish_horizontal_sum(b, t, last);
            return bi_done(b);
        }
        for (unsigned j = 0; j < groups; ++j)
            em_store_fp(e, dot_acc(j), bi_at(b, i->results[0], 16 * j), 16);
        return bi_done(b);
    }

    a_add_imm(b, 11, 11, step);
    if (shift == 3) {
        a_put(b, 0x5ef1b800u); /* addp d0, v0.2d */
        a_put(b, 0x9e66000du); /* fmov x13, d0 */
    } else {
        a_put(b, 0x4e31b800u | (shift << 22)); /* addv */
        a_put(b, 0x1e26000du); /* fmov w13, s0 */
    }
    if (scaled) a_madd(b, false, 12, 13, 10, 12);
    else a_rrr(b, A_ADD, 12, 12, 13);
    size_t done = me_emit_cbz_x_ph(b->me, b->text, 11);
    uint32_t tail = em_pc(b->e);
    uint32_t load = 0x38400400u | (shift << 30) | (t.lane_size << 12);
    a_put(b, load | a_rd(13, 9));
    if (!same && !scaled) a_put(b, load | a_rd(14, 10));
    a_madd(b, false, 12, 13, same ? 13 : scaled ? 10 : 14, 12);
    a_sub_imm(b, 11, 11, 1);
    me_patch_cb(b->me, b->text, me_emit_cbnz_x_ph(b->me, b->text, 11), tail);
    me_patch_cb(b->me, b->text, done, em_pc(b->e));
    bi_set(b, 12, t, 0, 0);
    return bi_done(b);
}

/* Accumulate a contiguous stream times an indexed stream. Return the
 * number of unprocessed elements and the exact partial sum. An invalid
 * index stops before the corresponding product. Retry a partial group
 * one element at a time so even the first failing position is exact. */
static bool indexed_dot(const Bi *b) {
    const IrInst *i = b->i;
    EmFn *e = b->e;
    if (i->operand_count != 4 || i->result_count != 1) return bi_wrong(b);
    for (unsigned k = 0; k < 3; ++k) {
        BiType p;
        if (!bi_operand(b, k, &p) || !p.pointer || p.lanes != 1) return bi_wrong(b);
    }
    const Ty *args = i->operands[3]->ty, *result = i->results[0]->ty;
    if (!ty_is(args, TY_TUPLE) || args->as.tuple.count != 3 ||
        !ty_is(result, TY_TUPLE) || result->as.tuple.count != 2) return bi_wrong(b);
    const Ty *word = args->as.tuple.elems[0].type, *lane = args->as.tuple.elems[2].type;
    BiType t;
    StrView spec = bi_rest(b, "rapid_fp_dot_indexed_");
    if (!ty_is(word, TY_BUILTIN) || !sv_eq_cstr(word->as.builtin, "Int64") ||
        args->as.tuple.elems[1].type != word || result->as.tuple.elems[0].type != word ||
        result->as.tuple.elems[1].type != lane || !ty_is(lane, TY_BUILTIN) ||
        !bi_shape(lane->as.builtin, &t) || !t.fp || t.lanes != 1 || (t.bits != 32 && t.bits != 64) ||
        spec.len < 2 || (spec.ptr[0] != 'l' && spec.ptr[0] != 'r') || spec.ptr[1] != '_' ||
        !sv_eq(sv_make(spec.ptr + 2, spec.len - 2), lane->as.builtin)) return bi_wrong(b);
    bool first = spec.ptr[0] == 'l';
    unsigned shift = t.bits == 64 ? 3 : 2, width = t.bits / 8;
    em_regcache_materialize_range(e, bi_at(b, i->operands[3], 0), 16 + width);
    em_load_fp(e, 0, bi_at(b, i->operands[3], 16), width);
    em_load(e, 12, bi_at(b, i->operands[3], 0), 8);
    em_load(e, 13, bi_at(b, i->operands[3], 8), 8);
    for (unsigned k = 0; k < 3; ++k) em_get(e, 9 + k, i->operands[k]);

    int tail = em_label(e), done = em_label(e);
    for (unsigned pass = 0; pass < 2; ++pass) {
        unsigned n = pass ? 1 : 4;
        if (n == 1) em_place(e, tail);
        a_cmp_imm(b, 12, n);
        em_jump_cond(e, A_LT, n == 4 ? tail : done);
        int loop = em_label(e);
        em_place(e, loop);
        if (n == 4) {
            a_put(b, em_a64_ldp_gpr(true, 14, 15, 10, 0, EM_ADDR_OFFSET));
            a_put(b, em_a64_ldp_gpr(true, 16, 17, 10, 16, EM_ADDR_OFFSET));
        } else {
            a_put(b, em_a64_ldr_wb(3, false, 14, 10, 8, false));
        }
        for (unsigned k = 0; k < n; ++k) {
            a_cmp(b, 14 + k, 13);
            em_jump_cond(e, A_HS, n == 4 ? tail : done);
            a_put(b, em_a64_ldr_scaled(shift, true, 1 + k, 11, 14 + k, true));
        }
        if (n == 4) {
            a_add_imm(b, 10, 10, 32);
            a_put(b, em_a64_ldp_fp(t.bits, 18, 19, 9, 2 * width, EM_ADDR_OFFSET));
            a_put(b, em_a64_ldp_fp(t.bits, 16, 17, 9, 4 * width, EM_ADDR_POST));
        } else {
            a_put(b, em_a64_ldr_wb(shift, true, 16, 9, width, false));
        }
        for (unsigned k = 0; k < n; ++k)
            f_rrr(b, 0x1e200800u, t, 1 + k, (first ? 1 : 16) + k, (first ? 16 : 1) + k);
        for (unsigned k = 0; k < n; ++k) f_rrr(b, 0x1e202800u, t, 0, 0, 1 + k);
        a_sub_imm(b, 12, 12, n);
        a_cmp_imm(b, 12, n);
        em_jump_cond(e, A_GE, loop);
    }
    em_place(e, done);
    em_store(e, 12, bi_at(b, i->results[0], 0), 8);
    em_store_fp(e, 0, bi_at(b, i->results[0], 8), width);
    return bi_done(b);
}

/* Form independent products, then add them individually in source order.
 * x9 and x10 advance by exactly n elements. Reuse the same schedule for
 * one dot product and for each row of a matrix. */
static void ordered_products(const Bi *b, BiType t, unsigned n) {
    unsigned width = t.bits / 8;
    static const int regs[2][8] = {{1, 2, 3, 4, 5, 6, 7, 16}, {17, 18, 19, 20, 21, 22, 23, 24}};
    for (unsigned k = 0; k < 2; ++k) {
        const int *r = regs[k];
        if (n == 1) {
            a_put(b, em_a64_ldr_wb(width == 8 ? 3 : 2, true, r[0], 9 + k, width, false));
        } else {
            for (unsigned j = 2; j < n; j += 2)
                a_put(b, em_a64_ldp_fp(t.bits, r[j], r[j + 1], 9 + k, j * width, EM_ADDR_OFFSET));
            a_put(b, em_a64_ldp_fp(t.bits, r[0], r[1], 9 + k, n * width, EM_ADDR_POST));
        }
    }
    for (unsigned k = 0; k < n; ++k) f_rrr(b, 0x1e200800u, t, regs[0][k], regs[0][k], regs[1][k]);
    for (unsigned k = 0; k < n; ++k) f_rrr(b, 0x1e202800u, t, 0, 0, regs[0][k]);
}

static void ordered_dot(const Bi *b, BiType t) {
    EmFn *e = b->e;
    unsigned bits = e->cx->options && e->cx->options->optimize == ONE_LEVEL_SIZE ? 0 : 3;
    int loop = em_label(e), done = em_label(e), tail = bits ? em_label(e) : done;
    uint32_t sub = 0xf1000000u | (1u << (10 + bits)) | a_rd(11, 11);
    if (bits) em_jump_bit(e, 11, 63, false, done);
    a_put(b, sub);
    em_jump_cond(e, A_LT, tail);
    em_place(e, loop);
    ordered_products(b, t, 1u << bits);
    a_put(b, sub);
    em_jump_cond(e, A_GE, loop);
    em_place(e, tail);
    /* Subtracting a full group preserves the low bits of the count. */
    while (bits) {
        --bits;
        int next = bits ? em_label(e) : done;
        em_jump_bit(e, 11, bits, true, next);
        ordered_products(b, t, 1u << bits);
        em_place(e, next);
    }
}

/* (a_ptr, b_ptr, count, init_sum) -> left-to-right sum of products. */
bool em_builtin_FP_DOT(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    if (sv_starts_with_cstr(i->at.text, "rapid_fp_dot_indexed_")) return indexed_dot(&b);
    BiType p0, p1, cnt, init_t, r;
    if (!bi_operand(&b, 0, &p0) || !bi_operand(&b, 1, &p1) ||
        !bi_operand(&b, 2, &cnt) || !bi_operand(&b, 3, &init_t) ||
        !bi_result(&b, 0, &r)) {
        return false;
    }
    if (!p0.pointer || p0.lanes != 1 || p1.lanes != 1 || cnt.fp || cnt.literal || cnt.pointer ||
        cnt.bits != 64 || cnt.lanes != 1 || init_t.pointer || !bi_same(init_t, r))
        return bi_wrong(&b);
    if (!init_t.fp) return int_dot(&b, p1, r);
    if (!p1.pointer || init_t.lanes != 1 || (init_t.bits != 64 && init_t.bits != 32)) {
        return bi_wrong(&b);
    }

    /* Load init_sum into v0 first, then pointers/count into caller-saved x9..x11. */
    bi_get_fp(&b, 0, i->operands[3], init_t, 0);
    em_get(e, 9, i->operands[0]);
    em_get(e, 10, i->operands[1]);
    em_get(e, 11, i->operands[2]);

    ordered_dot(&b, init_t);
    bi_set_fp(&b, 0, init_t, 0);
    return bi_done(&b);
}

/* Consecutive rows use consecutive windows into the same index stream.
 * Keep the overlapping samples in registers. One new table load advances
 * all the windows by one element, and every lane sums in source order.
 * The caller proves index bounds and disjointness before entering. */
static bool window_products(const Bi *b) {
    const IrInst *i = b->i;
    EmFn *e = b->e;
    if (i->operand_count != 5 || i->result_count) return bi_wrong(b);
    for (unsigned k = 0; k < 4; ++k) {
        BiType p;
        if (!bi_operand(b, k, &p) || !p.pointer || p.lanes != 1) return bi_wrong(b);
    }
    const Ty *state = i->operands[4]->ty;
    if (!ty_is(state, TY_TUPLE) || state->as.tuple.count != 4) return bi_wrong(b);
    const Ty *word = state->as.tuple.elems[0].type, *lane = state->as.tuple.elems[3].type;
    StrView spec = bi_rest(b, "rapid_fp_matvec_windows_");
    BiType t;
    if (!ty_is(word, TY_BUILTIN) || !sv_eq_cstr(word->as.builtin, "Int64") ||
        state->as.tuple.elems[1].type != word || state->as.tuple.elems[2].type != word ||
        !ty_is(lane, TY_BUILTIN) || !bi_shape(lane->as.builtin, &t) || !t.fp || t.lanes != 1 ||
        (t.bits != 32 && t.bits != 64) || spec.len < 2 || spec.ptr[1] != '_' ||
        (spec.ptr[0] != 'l' && spec.ptr[0] != 'r') ||
        !sv_eq(sv_make(spec.ptr + 2, spec.len - 2), lane->as.builtin)) return bi_wrong(b);
    bool first = spec.ptr[0] == 'l';
    unsigned width = t.bits / 8, shift = width == 8 ? 3 : 2, lanes = 16 / width;
    /* Pointers to coefficients, indices, table and output. The state holds
     * the row count, window length, byte stride and common initial sum. */
    em_regcache_materialize_range(e, bi_at(b, i->operands[4], 0), 24 + width);
    em_load_fp(e, 0, bi_at(b, i->operands[4], 24), width);
    for (unsigned k = 0; k < 3; ++k) em_load(e, 13 + k, bi_at(b, i->operands[4], k * 8), 8);
    for (unsigned k = 0; k < 4; ++k) em_get(e, 9 + k, i->operands[k]);

    int tail = em_label(e), done = em_label(e);
    a_cmp_imm(b, 14, 1);
    em_jump_cond(e, A_LT, done);
    a_put(b, 0x4e000400u | (width << 16) | a_rd(0, 0)); /* dup */
    for (unsigned pass = 0; pass < 2; ++pass) {
        bool packed = !pass;
        unsigned groups = packed ? 4 : 1, rows = packed ? groups * lanes : 1;
        if (!packed) em_place(e, tail);
        a_cmp_imm(b, 13, rows);
        em_jump_cond(e, A_LT, packed ? tail : done);
        int outer = em_label(e), inner = em_label(e);
        em_place(e, outer);
        for (unsigned j = 0; j < groups; ++j)
            a_rrr(b, 0x4ea01c00u, 1 + j, 0, 0); /* seed */
        /* Fill all but the first lane. It shifts out before the first product. */
        for (unsigned j = 1; j < rows; ++j) {
            a_put(b, em_a64_ldr_wb(3, false, 17, 10, 8, false));
            a_put(b, em_a64_ldr_scaled(shift, false, 17, 11, 17, true));
            unsigned imm = width * (2 * (j % lanes) + 1);
            a_put(b, 0x4e001c00u | imm << 16 | a_rd(16 + j / lanes, 17));
        }
        a_mov(b, 16, 14);
        em_place(e, inner);
        a_put(b, em_a64_ldr_wb(3, false, 17, 10, 8, false));
        if (packed) a_put(b, (width == 8 ? 0x4ddfcc00u : 0x4ddfc800u) | a_rd(6, 9)); /* ld1r */
        else a_put(b, em_a64_ldr_wb(shift, true, 6, 9, width, false));
        a_put(b, em_a64_ldr_scaled(shift, true, packed ? 16 + groups : 16, 11, 17, true));
        if (packed)
            for (unsigned j = 0; j < groups; ++j)
                a_rrr(b, 0x6e000000u | (width << 11), 16 + j, 16 + j, 17 + j); /* ext */
        uint32_t mul = fp_type(t.bits) | (packed ? 0x6e20dc00u : 0x1e200800u);
        uint32_t add = fp_type(t.bits) | (packed ? 0x4e20d400u : 0x1e202800u);
        for (unsigned j = 0; j < groups; ++j)
            a_rrr(b, mul, 24 + j, first ? 16 + j : 6, first ? 6 : 16 + j);
        for (unsigned j = 0; j < groups; ++j)
            a_rrr(b, add, 1 + j, 1 + j, 24 + j);
        a_put(b, 0xf1000400u | a_rd(16, 16));
        em_jump_cond(e, A_NE, inner);
        /* Leave the index cursor at the first entry of the next group. */
        a_rrr(b, A_SUB | shift << 10, 9, 9, 14);
        a_rrr(b, A_SUB | 3u << 10, 10, 10, 14);
        a_add_imm(b, 10, 10, 8);
        for (unsigned j = 0; j < rows; ++j) {
            unsigned off = (j % lanes) * width;
            uint32_t sel = (off >= 8 ? 1u << 30 : 0) | (width == 8 ? 1u << 10 : (off & 4) << 10);
            a_put(b, 0x0d8f8000u | sel | a_rd(1 + j / lanes, 12)); /* st1 lane, post-index */
        }
        a_sub_imm(b, 13, 13, rows);
        a_cmp_imm(b, 13, rows);
        em_jump_cond(e, A_GE, outer);
    }
    em_place(e, done);
    return bi_done(b);
}

/* Bit-exact IEEE-754 row-major matrix-vector multiply:
 *   (mat_ptr, vec_ptr, out_ptr, rows > 0, cols > 0) -> void
 * For each i in 0..<rows, stores strict left-to-right sum_{j=0..<cols}(mat[i*cols+j]*vec[j])
 * into out[i], with zero FMA contraction and zero reassociation. */
bool em_builtin_FP_MATVEC(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    if (sv_starts_with_cstr(i->at.text, "rapid_fp_matvec_windows_")) return window_products(&b);
    BiType p0, p1, p2, m_t, n_t;
    if (!bi_operand(&b, 0, &p0) || !bi_operand(&b, 1, &p1) || !bi_operand(&b, 2, &p2) ||
        !bi_operand(&b, 3, &m_t) || !bi_operand(&b, 4, &n_t)) {
        return false;
    }
    if (i->result_count != 0 || !p0.pointer || !p1.pointer || !p2.pointer ||
        m_t.fp || m_t.literal || m_t.bits != 64 || n_t.fp || n_t.literal || n_t.bits != 64) {
        return bi_wrong(&b);
    }
    bool is_f64 = sv_eq_cstr(i->at.text, "rapid_fp_matvec_FPIEEE64");
    bool is_f32 = sv_eq_cstr(i->at.text, "rapid_fp_matvec_FPIEEE32");
    if (!is_f64 && !is_f32) return bi_wrong(&b);

    BiType t = {.bits = is_f64 ? 64u : 32u};
    em_get(e, 9, i->operands[0]);
    em_get(e, 15, i->operands[1]);
    em_get(e, 12, i->operands[2]);
    em_get(e, 13, i->operands[3]);
    em_get(e, 14, i->operands[4]);
    int loop = em_label(e), done = em_label(e);
    a_cmp_imm(&b, 13, 1);
    em_jump_cond(e, A_LT, done);
    em_place(e, loop);
    a_put(&b, is_f64 ? 0x9e6703e0u : 0x1e2703e0u);
    a_mov(&b, 10, 15);
    a_mov(&b, 11, 14);
    ordered_dot(&b, t);
    a_put(&b, em_a64_str_wb(is_f64 ? 3 : 2, true, 0, 12, t.bits / 8, false));
    a_sub_imm(&b, 13, 13, 1);
    em_jump_zero(e, 13, true, false, loop);
    em_place(e, done);
    return bi_done(&b);
}

/* Zero groups denotes one scalar. The first scalar store can modify
 * either input of the second update, so reload both after the store. */
static void scaled_pair_step(const Bi *b, unsigned bits, const bool left[2],
                             const bool sub[2], unsigned groups) {
    unsigned span = groups ? groups : 1;
    unsigned shift = groups ? 4 : bits == 64 ? 3 : 2;
    uint32_t load = groups ? 0x3dc00000u : bits == 64 ? 0xfd400000u : 0xbd400000u;
    uint32_t mul = fp_type(bits) | (groups ? 0x6e20dc00u : 0x1e200800u);
    uint32_t add = fp_type(bits) | (groups ? 0x4e20d400u : 0x1e202800u);
    if (groups == 2) {
        a_put(b, em_a64_ldp_fp(128, 4, 5, 10, 0, EM_ADDR_OFFSET));
        a_put(b, em_a64_ldp_fp(128, 2, 3, 9, 0, EM_ADDR_OFFSET));
        a_put(b, em_a64_ldp_fp(128, 6, 7, 11, 32, EM_ADDR_POST));
    } else {
        a_put(b, load | a_rd(3, 10));
        a_put(b, load | a_rd(2, 9));
        if (groups) a_put(b, em_a64_ldr_wb(4, true, 4, 11, 16, false));
    }
    for (unsigned k = 0; k < 2; ++k) {
        unsigned x = 2 + k * span;
        if (k && !groups) {
            a_put(b, em_a64_ldr_wb(shift, true, 4, 11, bits / 8, false));
            a_put(b, load | a_rd(3, 10));
        }
        for (unsigned j = 0; j < span; ++j) {
            unsigned y = x + span + j;
            /* Only the right operand can select a single lane. */
            if (groups && !left[k]) a_rrr(b, 0x4f809000u | fp_type(bits), 16+j, y, k);
            else a_rrr(b, mul, 16+j, left[k] ? k : y, left[k] ? y : k);
        }
        uint32_t op = sub[k] ? add | (groups ? 0x00800000u : 0x00001000u) : add;
        for (unsigned j = 0; j < span; ++j) a_rrr(b, op, x+j, x+j, 16+j);
        if (groups == 2) a_put(b, em_a64_stp_fp(128, x, x+1, 9+k, 32, EM_ADDR_POST));
        else a_put(b, em_a64_str_wb(shift, true, x, 9+k, 1u << shift, false));
    }
}

/* Adjacent scaled updates, in program order:
 *   x[i] += y[i] * a
 *   y[i] += z[i] * b
 * Each operation can subtract instead and the coefficient can be on
 * either side of the product. Keep that order for NaNs and never contract.
 * Within a packed group all three windows must be disjoint. Between groups
 * stores precede the next loads, including on partially overlapping inputs. */
static bool paired_affine_map(const Bi *b) {
    const IrInst *i = b->i;
    EmFn *e = b->e;
    if (i->operand_count != 5 || i->result_count) return bi_wrong(b);
    for (unsigned k = 0; k < 3; ++k) {
        BiType p;
        if (!bi_operand(b, k, &p) || !p.pointer) return bi_wrong(b);
    }
    const Ty *pair = i->operands[4]->ty;
    BiType count, t;
    if (!bi_operand(b, 3, &count) || count.fp || count.pointer || count.literal ||
        count.bits != 64 || count.lanes != 1 || !ty_is(pair, TY_TUPLE) || pair->as.tuple.count != 2)
        return bi_wrong(b);
    const Ty *lane = pair->as.tuple.elems[0].type;
    StrView spec = bi_rest(b, "rapid_fp_affine_map_pair_");
    if (!ty_is(lane, TY_BUILTIN) || lane != pair->as.tuple.elems[1].type ||
        !bi_shape(lane->as.builtin, &t) || !t.fp || t.lanes != 1 || (t.bits != 32 && t.bits != 64) ||
        spec.len < 5 || spec.ptr[4] != '_' || !sv_eq(sv_make(spec.ptr + 5, spec.len - 5), lane->as.builtin))
        return bi_wrong(b);
    bool left[2], sub[2];
    for (unsigned k = 0; k < 2; ++k) {
        char op = spec.ptr[2*k], side = spec.ptr[2*k+1];
        if ((op != 'a' && op != 's') || (side != 'l' && side != 'r')) return bi_wrong(b);
        sub[k] = op == 's';
        left[k] = side == 'l';
    }
    unsigned width = t.bits / 8, lanes = 16 / width;
    em_regcache_materialize_range(e, bi_at(b, i->operands[4], 0), 2 * width);
    for (unsigned k = 0; k < 2; ++k)
        em_load_fp(e, k, bi_at(b, i->operands[4], k * width), width);
    for (unsigned k = 0; k < 4; ++k) em_get(e, 9 + k, i->operands[k]);
    int scalar = em_label(e), done = em_label(e);
    unsigned groups = e->cx->options && e->cx->options->optimize == ONE_LEVEL_SIZE ? 1 : 2;
    unsigned bytes = groups * 16, batch = groups * lanes;
    for (int x = 9; x < 11; ++x) {
        for (int y = x + 1; y < 12; ++y) {
            a_rrr(b, A_SUB, 13, x, y);
            a_add_imm(b, 13, 13, bytes - 1);
            a_cmp_imm(b, 13, bytes * 2 - 1);
            em_jump_cond(e, A_LO, scalar);
        }
    }
    for (int k = 0; k < 2; ++k)
        if (left[k]) a_put(b, 0x4e000400u | (width << 16) | a_rd(k, k));

    /* Subtract before each full read. On either short edge restore
     * the remaining count, then consume at most one more vector. */
    int bulk = em_label(e), rest = em_label(e);
    uint32_t take = 0xf1000000u | (batch << 10) | a_rd(12, 12);
    a_put(b, take);
    em_jump_cond(e, A_LT, rest);
    em_place(e, bulk);
    scaled_pair_step(b, t.bits, left, sub, groups);
    a_put(b, take);
    em_jump_cond(e, A_GE, bulk);
    em_place(e, rest);
    a_add_imm(b, 12, 12, batch);
    if (groups == 2) {
        a_cmp_imm(b, 12, lanes);
        em_jump_cond(e, A_LT, scalar);
        scaled_pair_step(b, t.bits, left, sub, 1);
        a_sub_imm(b, 12, 12, lanes);
    }
    em_place(e, scalar);
    a_cmp_imm(b, 12, 0);
    em_jump_cond(e, A_LE, done);
    int tail = em_label(e);
    em_place(e, tail);
    scaled_pair_step(b, t.bits, left, sub, 0);
    a_put(b, 0xf1000400u | a_rd(12, 12));
    em_jump_cond(e, A_GT, tail);
    em_place(e, done);
    return bi_done(b);
}

/* Bit-exact IEEE-754 affine map: (src_ptr, dst_ptr, count > 0, alpha, beta) -> void.
 * Computes dst[i] = (src[i] * alpha) + beta for 0 <= i < count, safe even when src == dst. */
bool em_builtin_FP_AFFINE_MAP(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    if (sv_starts_with_cstr(i->at.text, "rapid_fp_affine_map_pair_")) return paired_affine_map(&b);
    BiType p0, p1, cnt, alpha_t, beta_t;
    if (!bi_operand(&b, 0, &p0) || !bi_operand(&b, 1, &p1) || !bi_operand(&b, 2, &cnt) ||
        !bi_operand(&b, 3, &alpha_t) || !bi_operand(&b, 4, &beta_t)) {
        return false;
    }
    if (i->result_count != 0 || !p0.pointer || !p1.pointer ||
        cnt.fp || cnt.literal || cnt.bits != 64 ||
        !alpha_t.fp || alpha_t.lanes != 1 || !bi_same(alpha_t, beta_t) ||
        (alpha_t.bits != 64 && alpha_t.bits != 32)) {
        return bi_wrong(&b);
    }

    bi_get_fp(&b, 1, i->operands[3], alpha_t, 0);
    bi_get_fp(&b, 2, i->operands[4], beta_t, 0);
    em_get(e, 9, i->operands[0]);
    em_get(e, 10, i->operands[1]);
    em_get(e, 11, i->operands[2]);

    #define BCOND(cond, off) a_put(&b, 0x54000000u | (((uint32_t)(off) & 0x7ffffu) << 5) | (uint32_t)(cond))

    if (alpha_t.bits == 64) {
        a_put(&b, 0xFC408520u);     /* ldr d0, [x9], #8 */
        a_fmul_d(&b, 0, 0, 1);      /* fmul d0, d0, d1 */
        a_fadd_d(&b, 0, 0, 2);      /* fadd d0, d0, d2 */
        a_put(&b, 0xFC008540u);     /* str d0, [x10], #8 */
        a_put(&b, 0xF100056Bu);     /* subs x11, x11, #1 */
        BCOND(A_GT, -5);            /* b.gt loop */
    } else {
        a_put(&b, 0xBC404520u);     /* ldr s0, [x9], #4 */
        a_put(&b, 0x1E210800u);     /* fmul s0, s0, s1 */
        a_put(&b, 0x1E222800u);     /* fadd s0, s0, s2 */
        a_put(&b, 0xBC004540u);     /* str s0, [x10], #4 */
        a_put(&b, 0xF100056Bu);     /* subs x11, x11, #1 */
        BCOND(A_GT, -5);            /* b.gt loop */
    }

    #undef BCOND
    return bi_done(&b);
}

/* The sign bit of the second behind the other bits of the first. Uses scratch v2 (never allocated). */
static void op_copysign_regs(const Bi *b, BiType t, int rd, int r0, int r1) {
    a_put(b, 0x2F00E400u | a_rd(2, 0));                                  /* movi d2, #0 */
    f_rr(b, 0x1E214000u, t, 2, 2);                                       /* fneg: only the sign bit is left */
    a_rrr(b, 0x2E601C00u, 2, r1, r0);                                    /* bsl v2.8b, v[r1].8b, v[r0].8b */
    if (rd != 2) a_rrr(b, 0x0EA01C00u, rd, 2, 2);                        /* mov v[rd].8b, v2.8b */
}
static void op_copysign(const Bi *b, BiType t) {
    op_copysign_regs(b, t, 0, 0, 1);
}
bool em_builtin_FP_COPYSIGN(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType t, r;
    if (!bi_operands_same(&b, 2, &t) || !bi_result(&b, 0, &r)) return false;
    if (!t.fp || !bi_same(t, r)) return bi_wrong(&b);
    if (t.lanes == 1 && (t.bits == 32 || t.bits == 64) &&
        ((i->result_count == 1 && em_fp_reg_of(e, i->results[0])) ||
         em_fp_reg_of(e, i->operands[0]) || em_fp_reg_of(e, i->operands[1]))) {
        int r0 = em_fp_reg_of(e, i->operands[0]);
        if (!r0) { bi_get_fp(&b, 0, i->operands[0], t, 0); r0 = 0; }
        int r1 = em_fp_reg_of(e, i->operands[1]);
        if (!r1) { bi_get_fp(&b, 1, i->operands[1], t, 0); r1 = 1; }
        int rd = em_fp_reg_of(e, i->results[0]);
        op_copysign_regs(&b, t, rd ? rd : 0, r0, r1);
        if (!rd) bi_set_fp(&b, 0, t, 0);
        return bi_done(&b);
    }
    for (uint32_t lane = 0; lane < t.lanes; lane++) {
        bi_get_fp(&b, 0, i->operands[0], t, lane);
        bi_get_fp(&b, 1, i->operands[1], t, lane);
        op_copysign(&b, t);
        bi_set_fp(&b, 0, t, lane);
    }
    return bi_done(&b);
}

/* ---- Functions of the C library ---- */

static bool by_library(EmFn *e, const IrInst *i, const char *f64, const char *f32) {
    Bi b = bi_open(e, i);
    BiType t, r;
    if (!bi_operands_same(&b, i->operand_count, &t) || !bi_result(&b, 0, &r)) return false;
    if (!t.fp || !bi_same(t, r)) return bi_wrong(&b);
    uint32_t used = t.bits == 64 ? 64 : 32;                              /* there is none for 16 bits */
    for (uint32_t lane = 0; lane < t.lanes; lane++) {
        for (uint32_t k = 0; k < i->operand_count; k++) {
            bi_get_fp(&b, (int)k, i->operands[k], t, lane);
            f_resize(&b, t.bits, used, (int)k, (int)k);
        }
        em_runtime(e, used == 64 ? f64 : f32);
        f_resize(&b, used, t.bits, 0, 0);
        bi_set_fp(&b, 0, t, lane);
    }
    return bi_done(&b);
}

bool em_builtin_FREM(EmFn *e, const IrInst *i) { return by_library(e, i, "fmod", "fmodf"); }
bool em_builtin_FP_SIN(EmFn *e, const IrInst *i) { return by_library(e, i, "sin", "sinf"); }
bool em_builtin_FP_COS(EmFn *e, const IrInst *i) { return by_library(e, i, "cos", "cosf"); }
bool em_builtin_FP_EXP(EmFn *e, const IrInst *i) { return by_library(e, i, "exp", "expf"); }
bool em_builtin_FP_EXP2(EmFn *e, const IrInst *i) { return by_library(e, i, "exp2", "exp2f"); }
bool em_builtin_FP_LOG(EmFn *e, const IrInst *i) { return by_library(e, i, "log", "logf"); }
bool em_builtin_FP_LOG2(EmFn *e, const IrInst *i) { return by_library(e, i, "log2", "log2f"); }
bool em_builtin_FP_LOG10(EmFn *e, const IrInst *i) { return by_library(e, i, "log10", "log10f"); }

/* ---- Comparison. o...: false if one is not a number; u...: true then ---- */

typedef struct Predicate { const char *name; uint32_t cond, other; } Predicate;
enum { NO_OTHER = 16 };
static const Predicate predicates[] = {
    {"oeq", A_EQ, NO_OTHER}, {"ogt", A_GT, NO_OTHER}, {"oge", A_GE, NO_OTHER}, {"olt", A_MI, NO_OTHER},
    {"ole", A_LS, NO_OTHER}, {"one", A_MI, A_GT},     {"ord", A_VC, NO_OTHER}, {"ueq", A_EQ, A_VS},
    {"ugt", A_HI, NO_OTHER}, {"uge", A_PL, NO_OTHER}, {"ult", A_LT, NO_OTHER}, {"ule", A_LE, NO_OTHER},
    {"une", A_NE, NO_OTHER}, {"uno", A_VS, NO_OTHER},
};

bool em_builtin_FCMP(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType t, r;
    if (!bi_operands_same(&b, 2, &t) || !bi_result(&b, 0, &r)) return false;
    StrView rest = bi_rest(&b, "fcmp_"), name = bi_word(&rest);
    const Predicate *p = NULL;
    for (size_t k = 0; k < sizeof predicates / sizeof *predicates; k++)
        if (sv_eq_cstr(name, predicates[k].name)) p = &predicates[k];
    if (!p || !t.fp || r.bits != 1 || r.lanes != t.lanes) return bi_wrong(&b);
    if (t.lanes > 64) return bi_unsupported(&b);
    if (t.lanes == 1 && (t.bits == 32 || t.bits == 64) && p->other == NO_OTHER &&
        e->frame == EM_SYNC && i->result_count == 1 && i->results[0]->uses == 1 &&
        i->next && i->next->op == IR_COND_BR_OP && i->next->operand_count >= 1 &&
        i->next->operands[0] == i->results[0]) {
        int r0 = em_fp_reg_of(e, i->operands[0]);
        if (!r0) { bi_get_fp(&b, 0, i->operands[0], t, 0); r0 = 0; }
        int r1 = em_fp_reg_of(e, i->operands[1]);
        if (!r1) { bi_get_fp(&b, 1, i->operands[1], t, 0); r1 = 1; }
        uint32_t cmp_pc = em_pc(e);
        a_put(&b, 0x1E202000u | fp_type(t.bits) | ((uint32_t)r1 << 16) | ((uint32_t)r0 << 5)); /* fcmp */
        MeSec *sec = me_section(b.me, b.text);
        if (sec && sec->len == (size_t)cmp_pc + 4u) {
            e->state->has_last_cmp = true;
            e->state->last_cmp_val = i->results[0];
            e->state->last_cmp_pc = cmp_pc;
            e->state->last_cmp_cset_pc = cmp_pc; /* sentinel: cset was not emitted */
            e->state->last_cmp_nrels = (uint32_t)sec->nrels;
            e->state->last_cmp_cond = (uint8_t)p->cond;
            e->state->last_cmp_cbz_reg = 31u;
        }
        return bi_done(&b);
    }
    if (t.lanes == 1 && (t.bits == 32 || t.bits == 64) &&
        (em_fp_reg_of(e, i->operands[0]) || em_fp_reg_of(e, i->operands[1]) ||
         (i->result_count == 1 && em_reg_of(e, i->results[0])))) {
        int r0 = em_fp_reg_of(e, i->operands[0]);
        if (!r0) { bi_get_fp(&b, 0, i->operands[0], t, 0); r0 = 0; }
        int r1 = em_fp_reg_of(e, i->operands[1]);
        if (!r1) { bi_get_fp(&b, 1, i->operands[1], t, 0); r1 = 1; }
        int rd = em_reg_of(e, i->results[0]);
        int out_r = rd ? rd : 9;
        a_put(&b, 0x1E202000u | fp_type(t.bits) | ((uint32_t)r1 << 16) | ((uint32_t)r0 << 5)); /* fcmp */
        a_cset(&b, out_r, p->cond);
        if (p->other != NO_OTHER) {
            a_cset(&b, 10, p->other);
            a_rrr(&b, A_ORR, out_r, out_r, 10);
        }
        if (!rd) em_store(e, out_r, bi_at(&b, i->results[0], 0), r.size);
        return bi_done(&b);
    }
    em_const(e, 13, 0);
    for (uint32_t lane = 0; lane < t.lanes; lane++) {
        bi_get_fp(&b, 0, i->operands[0], t, lane);
        bi_get_fp(&b, 1, i->operands[1], t, lane);
        a_put(&b, 0x1E202000u | fp_type(t.bits) | 1u << 16);             /* fcmp v0, v1 */
        a_cset(&b, 9, p->cond);
        if (p->other != NO_OTHER) {
            a_cset(&b, 10, p->other);
            a_rrr(&b, A_ORR, 9, 9, 10);
        }
        a_orr_lsl(&b, 13, 9, lane);
    }
    em_store(e, 13, bi_at(&b, i->results[0], 0), r.size);
    return bi_done(&b);
}

/* ---- Conversion ---- */

static bool resize(EmFn *e, const IrInst *i, bool wider) {
    Bi b = bi_open(e, i);
    BiType from, to;
    if (!bi_operand(&b, 0, &from) || !bi_result(&b, 0, &to)) return false;
    if (!from.fp || !to.fp || from.lanes != to.lanes || wider != (to.bits > from.bits)) return bi_wrong(&b);
    if (from.lanes == 1 && (from.bits == 16 || from.bits == 32 || from.bits == 64) &&
        (to.bits == 16 || to.bits == 32 || to.bits == 64) &&
        (em_fp_reg_of(e, i->operands[0]) || em_fp_reg_of(e, i->results[0]))) {
        int r0 = em_fp_reg_of(e, i->operands[0]);
        if (!r0) { bi_get_fp(&b, 0, i->operands[0], from, 0); r0 = 0; }
        int rd = em_fp_reg_of(e, i->results[0]);
        f_resize(&b, from.bits, to.bits, rd ? rd : 0, r0);
        if (!rd) bi_set_fp(&b, 0, to, 0);
        return bi_done(&b);
    }
    for (uint32_t lane = 0; lane < from.lanes; lane++) {
        bi_get_fp(&b, 0, i->operands[0], from, lane);
        f_resize(&b, from.bits, to.bits, 0, 0);
        bi_set_fp(&b, 0, to, lane);
    }
    return bi_done(&b);
}
bool em_builtin_FPEXT(EmFn *e, const IrInst *i) { return resize(e, i, true); }
bool em_builtin_FPTRUNC(EmFn *e, const IrInst *i) { return resize(e, i, false); }

/* A number that does not fit has no defined result, so 64 bits do for every smaller integer. */
static bool to_integer(EmFn *e, const IrInst *i, bool is_signed) {
    Bi b = bi_open(e, i);
    BiType from, to;
    if (!bi_operand(&b, 0, &from) || !bi_result(&b, 0, &to)) return false;
    if (!from.fp || to.fp || to.literal || from.lanes != to.lanes) return bi_wrong(&b);
    if (!to.lane_size || to.bits > 64) return bi_unsupported(&b);
    if (from.lanes == 1 && (from.bits == 32 || from.bits == 64) &&
        (em_fp_reg_of(e, i->operands[0]) || em_reg_of(e, i->results[0]))) {
        int r0 = em_fp_reg_of(e, i->operands[0]);
        if (!r0) { bi_get_fp(&b, 0, i->operands[0], from, 0); r0 = 0; }
        int rd = em_reg_of(e, i->results[0]);
        f_rr(&b, is_signed ? 0x9E380000u : 0x9E390000u, from, rd ? rd : 9, r0);
        if (!rd) bi_set(&b, 9, to, 0, 0);
        return bi_done(&b);
    }
    for (uint32_t lane = 0; lane < from.lanes; lane++) {
        bi_get_fp(&b, 0, i->operands[0], from, lane);
        f_rr(&b, is_signed ? 0x9E380000u : 0x9E390000u, from, 9, 0);     /* fcvtzs, fcvtzu x9, v0 */
        bi_set(&b, 9, to, lane, 0);
    }
    return bi_done(&b);
}
bool em_builtin_FP_TO_SI(EmFn *e, const IrInst *i) { return to_integer(e, i, true); }
bool em_builtin_FP_TO_UI(EmFn *e, const IrInst *i) { return to_integer(e, i, false); }

static bool from_integer(EmFn *e, const IrInst *i, bool is_signed) {
    Bi b = bi_open(e, i);
    BiType from, to;
    if (!bi_operand(&b, 0, &from) || !bi_result(&b, 0, &to)) return false;
    if (from.fp || from.literal || !to.fp || from.lanes != to.lanes) return bi_wrong(&b);
    if (from.bits > 64) return bi_unsupported(&b);
    if (from.lanes == 1 && (to.bits == 32 || to.bits == 64) &&
        (em_reg_of(e, i->operands[0]) || em_fp_reg_of(e, i->results[0]))) {
        int r0 = em_reg_of(e, i->operands[0]);
        if (!r0 || from.bits < 64) { bi_get(&b, 9, i->operands[0], from, 0, is_signed); r0 = 9; }
        int rd = em_fp_reg_of(e, i->results[0]);
        f_rr(&b, is_signed ? 0x9E220000u : 0x9E230000u, to, rd ? rd : 0, r0);
        if (!rd) bi_set_fp(&b, 0, to, 0);
        return bi_done(&b);
    }
    for (uint32_t lane = 0; lane < from.lanes; lane++) {
        bi_get(&b, 9, i->operands[0], from, lane, is_signed);
        f_rr(&b, is_signed ? 0x9E220000u : 0x9E230000u, to, 0, 9);       /* scvtf, ucvtf v0, x9 */
        bi_set_fp(&b, 0, to, lane);
    }
    return bi_done(&b);
}
bool em_builtin_SI_TO_FP(EmFn *e, const IrInst *i) { return from_integer(e, i, true); }
bool em_builtin_UI_TO_FP(EmFn *e, const IrInst *i) { return from_integer(e, i, false); }

static bool parse_lit_i64(const EmFn *e, const IrInst *use, const IrValue *v, int64_t *out) {
    if (!e || !use || !v || v->is_addr) return false;
    for (uint32_t depth = 0; depth < 4u && v && v->def; depth++) {
        const IrInst *d = v->def;
        if (d->op == IR_INTEGER_LITERAL_OP) {
            bool same = d->block == use->block;
            bool entry = e->f && e->f->blocks.count > 0 && d->block == e->f->blocks.items[0];
            if (!same && !entry) return false;
            StrView s = d->at.text;
            if (!s.ptr || !s.len) return false;
            bool neg = s.ptr[0] == '-';
            uint32_t pos = (neg || s.ptr[0] == '+') ? 1u : 0u;
            if (pos == s.len) return false;
            uint64_t limit = neg ? ((uint64_t)INT64_MAX + 1u) : (uint64_t)INT64_MAX;
            uint64_t val = 0;
            for (uint32_t k = pos; k < s.len; k++) {
                unsigned dig = (unsigned)(s.ptr[k] - '0');
                if (dig > 9u || val > (limit - dig) / 10u) return false;
                val = val * 10u + dig;
            }
            *out = neg ? (int64_t)(0u - val) : (int64_t)val;
            return true;
        }
        if ((d->op == IR_COPY_VALUE_OP || d->op == IR_MOVE_VALUE_OP ||
             d->op == IR_BEGIN_BORROW_OP || d->op == IR_UNCHECKED_OWNERSHIP_OP) &&
            d->operand_count == 1u) {
            v = d->operands[0];
            continue;
        }
        break;
    }
    return false;
}

/* Inline scvtf when the IntLiteral fits signed 64-bit; otherwise fall back to the runtime helper.
 * For 16-bit targets, convert via 32-bit float first to match existing double-rounding behavior. */
bool em_builtin_LIT_TO_FP(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType from, to;
    if (!bi_operand(&b, 0, &from) || !bi_result(&b, 0, &to)) return false;
    if (!from.literal || !to.fp || to.lanes != 1) return bi_wrong(&b);
    int64_t imm = 0;
    if (parse_lit_i64(e, i, i->operands[0], &imm)) {
        int rd = (to.bits == 32 || to.bits == 64) ? em_fp_reg_of(e, i->results[0]) : 0;
        int out_r = rd ? rd : 0;
        BiType cvt_t = (to.bits == 16) ? (BiType){.fp = true, .bits = 32, .lanes = 1} : to;
        if (imm == 0) {
            a_put(&b, (cvt_t.bits == 64 ? 0x9E6703E0u : 0x1E2703E0u) | (uint32_t)out_r);
        } else {
            em_const(e, 9, (uint64_t)imm);
            f_rr(&b, 0x9E220000u, cvt_t, out_r, 9);
        }
        if (to.bits == 16) f_resize(&b, 32, 16, 0, 0);
        if (!rd) bi_set_fp(&b, 0, to, 0);
        return bi_done(&b);
    }
    /* Runtime fast-path for non-literal IntLiteral values fitting in signed 64-bit (bits <= 64). */
    bi_get_pair(&b, 0, 1, 0);
    if (i->operands[0]->def && i->operands[0]->def->op == IR_INTEGER_LITERAL_OP) {
        /* Known compile-time literal outside int64_t range: call runtime directly. */
        em_runtime(e, to.bits == 64 ? "swift_intToFloat64" : "swift_intToFloat32");
    } else {
        int slow = em_label(e);
        int done = em_label(e);
        BiType cvt_t = (to.bits == 16) ? (BiType){.fp = true, .bits = 32, .lanes = 1} : to;
        a_lsr(&b, 9, 1, 8u);                               /* significant two's-complement bit width */
        a_cmp_imm(&b, 9, 64u);
        em_jump_cond(e, A_HI, slow);                       /* bits > 64: needs multi-word rounding */
        em_load(e, 9, (EmMem){.base = 0, .offset = 0}, 8); /* low 64-bit word (exact signed int64_t) */
        f_rr(&b, 0x9E220000u, cvt_t, 0, 9);
        em_jump(e, done);
        em_place(e, slow);
        em_runtime(e, to.bits == 64 ? "swift_intToFloat64" : "swift_intToFloat32");
        em_place(e, done);
    }
    if (to.bits == 16) f_resize(&b, 32, 16, 0, 0);
    bi_set_fp(&b, 0, to, 0);
    return bi_done(&b);
}

/* ---- Lanes of vectors, moved as bits ---- */

static bool is_index(BiType t) { return !t.fp && !t.literal && t.lanes == 1 && t.bits <= 64; }

/* x[d] = the address of lane x[index] of the vector at `at`. The index is cut to the lanes there are: beyond them the
 * result is undefined, but no other memory may be touched. */
static void lane_address(const Bi *b, int d, EmMem at, BiType t, int index) {
    uint32_t by = t.lane_size == 1 ? 0 : t.lane_size == 2 ? 1 : t.lane_size == 4 ? 2 : 3;
    uint32_t width = 0;
    while (1u << width < t.lanes) width++;
    if (width) a_ubfx(b, index, index, 0, width);
    else a_mov(b, index, 31);
    em_lea(b->e, d, at);
    a_put(b, A_ADD | (uint32_t)index << 16 | by << 10 | a_rd(d, d));
}

static bool lanes_usable(const Bi *b, BiType t) {
    if (!t.lane_size || t.bits > 64 || t.literal || (t.lanes & (t.lanes - 1))) return bi_unsupported(b);
    return true;
}

/* Match a whole wrapping sum of distinct constant lanes, in any order.
 * Only skip literals owned by their extract and single-use partial sums. */
static bool match_horizontal_sum(EmFn *e, const IrInst *p, const IrValue *vec, BiType t,
                                 const IrInst **last) {
    if (!e->state || e->frame != EM_SYNC || e->em->debug || e->em->dbg ||
        t.fp || t.bits != 8 * t.lane_size || t.lanes < 2 || t.lanes > 64 || t.size < 8)
        return false;
    const IrValue *sum = NULL;
    const Ty *elt = NULL;
    uint64_t seen = 0;
    for (uint32_t k = 0; k < t.lanes; ++k) {
        const IrInst *lit = NULL;
        if (p && p->op == IR_INTEGER_LITERAL_OP) {
            lit = p;
            if (lit->results[0]->uses != 1) return false;
            p = p->next;
        }
        if (!p || p->op != IR_BUILTIN_OP || p->operand_count != 2 || p->result_count != 1 ||
            ir_find_builtin(p->at.text) != IR_BI_VEC_GET || p->operands[0] != vec ||
            p->results[0]->uses != 1) return false;
        if (!k) {
            BiType r;
            elt = p->results[0]->ty;
            if (!ty_is(elt, TY_BUILTIN) || !bi_shape(elt->as.builtin, &r) ||
                r.pointer || !bi_same(lane_of(t), r)) return false;
        } else if (p->results[0]->ty != elt) return false;
        const IrValue *idx = p->operands[1], *lane = p->results[0];
        int64_t n;
        if (!idx->def || idx->def->op != IR_INTEGER_LITERAL_OP || (lit && idx->def != lit) ||
            !ty_is(idx->ty, TY_BUILTIN) || !sv_eq_cstr(idx->ty->as.builtin, "Int32") ||
            !parse_lit_i64(e, idx->def, idx, &n) || n < 0 || n >= t.lanes ||
            (seen & (UINT64_C(1) << n))) return false;
        seen |= UINT64_C(1) << n;
        p = p->next;
        if (!sum) { sum = lane; continue; }
        if (!p || p->op != IR_BUILTIN_OP || p->operand_count != 2 || p->result_count != 1 ||
            ir_find_builtin(p->at.text) != IR_BI_ADD || p->results[0]->ty != lane->ty ||
            !((p->operands[0] == sum && p->operands[1] == lane) ||
              (p->operands[0] == lane && p->operands[1] == sum))) return false;
        sum = p->results[0];
        if (k + 1 < t.lanes && sum->uses != 1) return false;
        *last = p;
        p = p->next;
    }
    return true;
}

static bool horizontal_sum(const Bi *b, BiType t) {
    EmFn *e = b->e;
    const IrInst *last;
    const IrValue *vec = b->i->operands[0];
    if (!match_horizontal_sum(e, b->i, vec, t, &last)) return false;
    uint32_t fmt = (uint32_t)__builtin_ctz(t.lane_size) << 22;
    em_regcache_materialize_range(e, bi_at(b, vec, 0), t.size);
    em_load_fp(e, 0, bi_at(b, vec, 0), t.size < 16 ? 8 : 16);
    for (uint32_t j = 16; j < t.size; j += 16) {
        em_load_fp(e, 1, bi_at(b, vec, j), 16);
        a_rrr(b, 0x4e208400u | fmt, 0, 0, 1);
    }
    finish_horizontal_sum(b, t, last);
    return true;
}

bool em_builtin_VEC_GET(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType t, index, r;
    if (!bi_operand(&b, 0, &t) || !bi_operand(&b, 1, &index) || !bi_result(&b, 0, &r)) return false;
    if (!is_index(index) || !bi_same(lane_of(t), r)) return bi_wrong(&b);
    if (!lanes_usable(&b, t)) return false;
    if (horizontal_sum(&b, t)) return bi_done(&b);
    int64_t lane;
    if (parse_lit_i64(e, i, i->operands[1], &lane) && lane >= 0 && lane < t.lanes &&
        (uint64_t)lane < (UINT64_C(1) << (index.bits < 32 ? index.bits : 32))) {
        bi_get(&b, 9, i->operands[0], t, (uint32_t)lane, false);
        bi_set(&b, 9, r, 0, 0);
        return bi_done(&b);
    }
    bi_get(&b, 11, i->operands[1], index, 0, false);
    lane_address(&b, 10, bi_at(&b, i->operands[0], 0), t, 11);
    em_load(e, 9, (EmMem){.base = 10, .offset = 0}, t.lane_size);
    em_store(e, 9, bi_at(&b, i->results[0], 0), t.lane_size);
    return bi_done(&b);
}

bool em_builtin_VEC_SET(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType t, lane, index, r;
    if (!bi_operand(&b, 0, &t) || !bi_operand(&b, 1, &lane) || !bi_operand(&b, 2, &index) || !bi_result(&b, 0, &r))
        return false;
    if (!is_index(index) || !bi_same(lane_of(t), lane) || !bi_same(t, r)) return bi_wrong(&b);
    if (!lanes_usable(&b, t)) return false;
    int64_t at;
    if (t.size >= 8 && parse_lit_i64(e, i, i->operands[2], &at) && at >= 0 && at < t.lanes &&
        (uint64_t)at < (UINT64_C(1) << (index.bits < 32 ? index.bits : 32))) {
        uint32_t step = t.size == 8 ? 8 : 16, offset = (uint32_t)at * t.lane_size;
        for (uint32_t j = 0; j < t.size; j += step) {
            EmMem src = bi_at(&b, i->operands[0], j);
            em_regcache_materialize_range(e, src, step);
            em_load_fp(e, 0, src, step);
            if (offset >= j && offset < j + step) {
                uint32_t imm5 = 2 * (offset - j) + t.lane_size;
                bi_get(&b, 9, i->operands[1], lane, 0, false);
                a_put(&b, 0x4e001d20u | imm5 << 16);   /* insert the low bits of x9 */
            }
            em_store_fp(e, 0, bi_at(&b, i->results[0], j), step);
        }
        return bi_done(&b);
    }
    em_copy_bytes(e, bi_at(&b, i->results[0], 0), bi_at(&b, i->operands[0], 0), t.size);
    bi_get(&b, 11, i->operands[2], index, 0, false);
    lane_address(&b, 10, bi_at(&b, i->results[0], 0), t, 11);
    em_load(e, 9, bi_at(&b, i->operands[1], 0), t.lane_size);
    em_store(e, 9, (EmMem){.base = 10, .offset = 0}, t.lane_size);
    return bi_done(&b);
}

static void load_shuffle_group(const Bi *b, unsigned operand, int reg, unsigned start, unsigned size) {
    EmMem src = bi_at(b, b->i->operands[operand], start);
    em_regcache_materialize_range(b->e, src, size);
    em_load_fp(b->e, reg, src, size);
}

/* Only the low byte of each index can contribute to a two-register
 * lookup. Discard high halves in pairs until the indices fit in v2.
 * The largest input group contains four registers of indices. */
static void shuffle_indices(const Bi *b, unsigned start, unsigned size, unsigned width) {
    unsigned format = (unsigned)__builtin_ctz(width);
    if (size <= 16) {
        load_shuffle_group(b, 2, 2, start, size);
    } else {
        --format;
        for (unsigned j = 0; j < size; j += 32) {
            load_shuffle_group(b, 2, 0, start + j, 16);
            load_shuffle_group(b, 2, 1, start + j + 16, 16);
            a_put(b, 0x4e011800u | format << 22 | (j ? 0 : 2));  /* uzp1 */
        }
        if (size == 64) {
            --format;
            a_put(b, 0x4e001842u | format << 22);                 /* uzp1 */
        }
    }
    while (format) {
        --format;
        a_put(b, 0x0e212842u | format << 22);                     /* xtn */
    }
}

/* Treat the pair of operands as one byte table. Scale each lane index
 * modulo the number of table entries, replicate it across the lane and
 * add the byte number within that lane. No reads extend past an operand. */
static bool packed_shuffle(const Bi *b, BiType t, BiType mask, BiType r) {
    if ((t.size != 8 && t.size != 16) || t.lanes < 2 || r.size < 8 || r.lanes < 2 ||
        mask.bits != mask.lane_size * 8 || t.bits != t.lane_size * 8) return false;
    unsigned step = r.size == 8 || mask.lane_size > t.lane_size * 4 ? 8 : 16;
    unsigned indices = step / t.lane_size * mask.lane_size;
    unsigned bits = t.size == 8 ? 4 : 5;
    unsigned shift = 8 - bits + (unsigned)__builtin_ctz(t.lane_size);
    for (unsigned j = 0; j < r.size; j += step) {
        shuffle_indices(b, j / step * indices, indices, mask.lane_size);
        a_put(b, 0x4f085442u | shift << 16);                      /* shl */
        a_put(b, 0x6f080442u | bits << 16);                       /* ushr */
        for (unsigned width = 1; width < t.lane_size; width *= 2)
            a_put(b, 0x4e023842u);                                /* zip1 */
        if (t.lane_size > 1) {
            if (t.lane_size == 2) a_put(b, 0x4f00a420u);           /* movi */
            else {
                em_const(b->e, 9, t.lane_size == 4 ? 0x03020100u : UINT64_C(0x0706050403020100));
                a_put(b, 0x4e000d20u | t.lane_size << 16);        /* dup */
            }
            a_put(b, 0x4ea01c42u);                                /* orr */
        }
        load_shuffle_group(b, 0, 0, 0, t.size);
        load_shuffle_group(b, 1, 1, 0, t.size);
        if (t.size == 8) a_put(b, 0x4ec13800u);                   /* zip1 */
        a_put(b, 0x0e020000u | (t.size == 16 ? 1u << 13 : 0) |
                 (step == 16 ? 1u << 30 : 0));                    /* tbl */
        em_store_fp(b->e, 0, bi_at(b, b->i->results[0], j), step);
    }
    return true;
}

/* Lane k of the result is lane mask[k] of the two vectors behind each other. */
bool em_builtin_VEC_SHUFFLE(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType t, mask, r;
    if (!bi_operands_same(&b, 2, &t) || !bi_operand(&b, 2, &mask) || !bi_result(&b, 0, &r)) return false;
    if (mask.fp || mask.literal || mask.lanes != r.lanes || !bi_same(lane_of(t), lane_of(r))) return bi_wrong(&b);
    if (!lanes_usable(&b, t) || !lanes_usable(&b, mask)) return false;
    /* An all-zero index vector replicates the first lane. Load its bits
     * once, including when the input is a single scalar in a register. */
    const IrInst *indices = i->operands[2]->def;
    if (indices && indices->op == IR_BUILTIN_OP && ir_find_builtin(indices->at.text) == IR_BI_ZERO &&
        t.bits == t.lane_size * 8 && r.lanes >= 2 && (r.size == 8 || r.size % 16 == 0)) {
        const IrValue *x = i->operands[0];
        unsigned step = r.size == 8 ? 8 : 16;
        if (t.fp) {
            int src = t.lanes == 1 ? em_fp_reg_of(e, x) : 0;
            if (!src) {
                em_regcache_materialize_range(e, bi_at(&b, x, 0), t.lane_size);
                bi_get_fp(&b, 0, x, t, 0);
            }
            a_put(&b, 0x4e000400u | t.lane_size << 16 | (uint32_t)src << 5);
        } else {
            bi_get(&b, 9, x, t, 0, false);
            a_put(&b, 0x4e000d20u | t.lane_size << 16);
        }
        for (uint32_t j = 0; j < r.size; j += step)
            em_store_fp(e, 0, bi_at(&b, i->results[0], j), step);
        return bi_done(&b);
    }
    if (packed_shuffle(&b, t, mask, r)) return bi_done(&b);
    for (uint32_t lane = 0; lane < r.lanes; lane++) {
        bi_get(&b, 11, i->operands[2], mask, lane, false);
        a_mov(&b, 12, 11);
        lane_address(&b, 9, bi_at(&b, i->operands[0], 0), t, 11);
        lane_address(&b, 10, bi_at(&b, i->operands[1], 0), t, 12);
        bi_get(&b, 11, i->operands[2], mask, lane, false);
        a_ubfx(&b, 11, 11, 0, 32 - (uint32_t)__builtin_clz(t.lanes));    /* one bit more than an index of one vector */
        a_cmp_imm(&b, 11, t.lanes);
        a_csel(&b, 10, 9, 10, A_LO);
        em_load(e, 9, (EmMem){.base = 10, .offset = 0}, t.lane_size);
        em_store(e, 9, bi_at(&b, i->results[0], lane * t.lane_size), t.lane_size);
    }
    return bi_done(&b);
}
