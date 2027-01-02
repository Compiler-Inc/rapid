/*
 * ir_opt_scalar.c: global scalar SSA optimization suite for canonical IR.
 *
 * Sub-passes (all individually selectable via IrScalarOptPass):
 *   1. SCCP        - Sparse Conditional Constant Propagation (Wegman-Zadeck)
 *   2. InstCombine - Worklist peephole canonicalizer & algebraic combiner
 *   3. Reassociate - Wrapping integer associative/commutative tree flattening
 *   4. GVN         - Dominator-tree scoped value numbering & safe pure-load CSE
 *   5. CVP         - Dominator-tree correlated value / range constraint elimination
 *   6. BDCE        - Demanded-bits dead-code & redundant-mask elimination
 *   7. ADCE        - Aggressive dead-code & dead-pure-branch elimination
 *
 * Strict invariants:
 *   - Pure C23, zero hardcoded symbols, zero external attribution.
 *   - Never alters trapping ops (sdiv/udiv/srem/urem by 0, signed MIN / -1,
 *     shift >= width, or cond_fail(nonzero)).
 *   - Never reassociates or contracts floating-point operations (bit-exact IEEE-754).
 *   - Only replaces trivial values (!is_addr && own == IR_NONE) unless explicitly
 *     proven ownership-neutral (e.g. GVN on non-borrowed element addresses).
 *   - Preserves debug-variable scopes when debug_variables is enabled.
 *   - Keeps IrValue.uses, predecessors, and block links valid after every rewrite.
 */
#include "ir_opt_scalar.h"
#include "ir_effects.h"
#include "ir_pass.h"
#include "tl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef ONE_VEC(IrInst *) InstVec;
typedef ONE_VEC(IrValue *) ValVec;

enum {
    SC_MAX_OUTER_ROUNDS    = 3,
    SC_INSTCOMBINE_LIMIT   = 8192,
    SC_REASSOC_MAX_LEAVES  = 16,
    SC_CVP_MAX_RELS        = 64,
    SC_CVP_MAX_RANGE_MAP   = 1024,
    SC_CVP_MAX_DEPTH       = 8,
    SC_CVP_MAX_MULTI_PREDS = 4,
    SC_CVP_MAX_SNAP_RANGES = 32,
    SC_CVP_MAX_SNAP_FACTS  = 32,
    SC_SCCP_MAX_VISITS     = 65536,
};

/* ---- Common Utilities ---- */

static uint64_t sc_mix64(uint64_t h, uint64_t v) {
    h = (h ^ v) * UINT64_C(0x9e3779b97f4a7c15);
    return h ^ (h >> 29);
}

static uint64_t sc_hash_sv(uint64_t h, StrView s) {
    h = sc_mix64(h, s.len);
    for (uint32_t i = 0; i < s.len; i++) {
        h = (h ^ (uint8_t)s.ptr[i]) * UINT64_C(1099511628211);
    }
    return h;
}

static bool sc_sv_same(StrView a, StrView b) {
    return a.len == b.len && (a.len == 0 || memcmp(a.ptr, b.ptr, a.len) == 0);
}

static bool sc_keep_dbg(const IrModule *m) {
    return m && m->cx && m->cx->options && m->cx->options->debug_variables;
}

static uint32_t sc_next_pow2(uint32_t n) {
    uint32_t p = 16;
    while (p < n) p <<= 1;
    return p;
}

static bool *sc_pinned_values(const IrModule *m, const IrFunc *f, Arena *arena) {
    uint32_t n = f->value_count ? f->value_count : 1;
    bool *pinned = ONE_NEW_N(arena, bool, n);
    if (!sc_keep_dbg(m)) return pinned;
    for (uint32_t s = 0; s < f->scopes.count; s++) {
        const IrValue *v = f->scopes.items[s]->value;
        if (v && v->id < f->value_count) pinned[v->id] = true;
    }
    return pinned;
}

static bool *sc_pinned_blocks(const IrModule *m, const IrFunc *f, Arena *arena) {
    uint32_t n = f->block_count ? f->block_count : 1;
    bool *pinned = ONE_NEW_N(arena, bool, n);
    if (!sc_keep_dbg(m)) return pinned;
    for (uint32_t s = 0; s < f->scopes.count; s++) {
        const IrValue *v = f->scopes.items[s]->value;
        if (!v) continue;
        const IrBlock *b = v->def ? v->def->block : v->block;
        if (b && b->id < f->block_count) pinned[b->id] = true;
    }
    return pinned;
}

static uint64_t sc_mask(uint32_t bits) {
    return bits >= 64u ? ~UINT64_C(0) : ((UINT64_C(1) << bits) - 1u);
}

static int64_t sc_sext(uint64_t v, uint32_t bits) {
    v &= sc_mask(bits);
    if (bits >= 64u) return (int64_t)v;
    uint64_t sign = UINT64_C(1) << (bits - 1u);
    return (int64_t)((v ^ sign) - sign);
}

static int64_t sc_smin_val(uint32_t bits) {
    return bits >= 64u ? INT64_MIN : -(INT64_C(1) << (bits - 1u));
}

static int64_t sc_smax_val(uint32_t bits) {
    return bits >= 64u ? INT64_MAX : (INT64_C(1) << (bits - 1u)) - 1;
}

static bool sc_int_bits(const Ty *ty, uint32_t *bits_out) {
    if (!ty || ty->kind != TY_BUILTIN) return false;
    StrView name = ty->as.builtin;
    if (sv_eq_cstr(name, "Word")) {
        *bits_out = 64u;
        return true;
    }
    if (!sv_starts_with_cstr(name, "Int") || name.len <= 3u) return false;
    uint32_t bits = 0;
    for (uint32_t k = 3u; k < name.len; k++) {
        unsigned d = (unsigned)(name.ptr[k] - '0');
        if (d > 9u) return false;
        bits = bits * 10u + d;
        if (bits > 64u) return false;
    }
    if (!bits) return false;
    *bits_out = bits;
    return true;
}

static bool sc_is_trivial_int(const IrValue *v, uint32_t *bits_out) {
    if (!v || v->is_addr || v->own != IR_NONE) return false;
    uint32_t bits = 0;
    if (!sc_int_bits(v->ty, &bits)) return false;
    if (bits_out) *bits_out = bits;
    return true;
}

static bool sc_get_int_const(const IrValue *v, uint64_t *val_out, uint32_t *bits_out) {
    uint32_t bits = 0;
    if (!sc_is_trivial_int(v, &bits)) return false;
    if (!v->def || v->def->op != IR_INTEGER_LITERAL_OP) return false;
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
    uint64_t mask = sc_mask(bits);
    if (neg) {
        if (val) {
            if (bits == 1u) {
                if (val != 1u) return false;
                val = 1u;
            } else if (bits < 64u) {
                if (val > (UINT64_C(1) << (bits - 1u))) return false;
                val = (0u - val) & mask;
            } else {
                if (val > (UINT64_C(1) << 63u)) return false;
                val = 0u - val;
            }
        }
    } else if (bits < 64u && (val & ~mask) != 0) {
        return false;
    }
    *val_out = val & mask;
    if (bits_out) *bits_out = bits;
    return true;
}

static IrValue *sc_emit_int(IrFunc *f, IrInst *before, const Ty *ty, uint32_t bits, uint64_t val) {
    char buf[32];
    int len = snprintf(buf, sizeof buf, "%llu", (unsigned long long)(val & sc_mask(bits)));
    if (len <= 0) return NULL;
    StrView text = arena_copy_sv(f->module->cx->arena, sv_make(buf, (uint32_t)len));
    IrInst *lit = ir_insert_before(before, IR_INTEGER_LITERAL_OP, NULL, 0,
                                   &(IrAttrs){.ty = ty, .text = text}, NULL, 0);
    return lit && lit->result_count == 1 ? lit->results[0] : NULL;
}

static IrValue *sc_emit_builtin(IrFunc *f, IrInst *before, const char *name,
                                const Ty *res_ty, IrValue *const *ops, uint32_t nops) {
    StrView text = arena_copy_sv(f->module->cx->arena, sv_make(name, (uint32_t)strlen(name)));
    IrInst *inst = ir_insert_before(before, IR_BUILTIN_OP, ops, nops,
                                    &(IrAttrs){.text = text}, &res_ty, 1);
    return inst && inst->result_count == 1 ? inst->results[0] : NULL;
}

static IrValue *sc_emit_bin_name(IrFunc *f, IrInst *before, const char *stem,
                                 const Ty *ty, IrValue *a, IrValue *b) {
    if (!ty || ty->kind != TY_BUILTIN) return NULL;
    char buf[64];
    int n = snprintf(buf, sizeof buf, "%s_%.*s", stem, (int)ty->as.builtin.len, ty->as.builtin.ptr);
    if (n <= 0 || (size_t)n >= sizeof buf) return NULL;
    IrValue *ops[2] = {a, b};
    return sc_emit_builtin(f, before, buf, ty, ops, 2);
}

static IrValue *sc_emit_cmp_name(IrFunc *f, IrInst *before, const char *stem,
                                 const Ty *op_ty, const Ty *res_ty, IrValue *a, IrValue *b) {
    if (!op_ty || op_ty->kind != TY_BUILTIN || !res_ty) return NULL;
    char buf[64];
    int n = snprintf(buf, sizeof buf, "%s_%.*s", stem, (int)op_ty->as.builtin.len, op_ty->as.builtin.ptr);
    if (n <= 0 || (size_t)n >= sizeof buf) return NULL;
    IrValue *ops[2] = {a, b};
    return sc_emit_builtin(f, before, buf, res_ty, ops, 2);
}

static IrValue *sc_emit_conv_name(IrFunc *f, IrInst *before, const char *stem,
                                  const Ty *src_ty, const Ty *dst_ty, IrValue *a) {
    if (!src_ty || !dst_ty || src_ty->kind != TY_BUILTIN || dst_ty->kind != TY_BUILTIN) return NULL;
    char buf[96];
    int n = snprintf(buf, sizeof buf, "%s_%.*s_%.*s", stem,
                     (int)src_ty->as.builtin.len, src_ty->as.builtin.ptr,
                     (int)dst_ty->as.builtin.len, dst_ty->as.builtin.ptr);
    if (n <= 0 || (size_t)n >= sizeof buf) return NULL;
    IrValue *ops[1] = {a};
    return sc_emit_builtin(f, before, buf, dst_ty, ops, 1);
}

/* ---- Comparison Predicate Helpers ---- */

typedef enum ScPred {
    SC_P_NONE = 0,
    SC_P_EQ, SC_P_NE,
    SC_P_SLT, SC_P_SLE, SC_P_SGT, SC_P_SGE,
    SC_P_ULT, SC_P_ULE, SC_P_UGT, SC_P_UGE,
} ScPred;

static ScPred sc_parse_cmp(StrView text) {
    if (!sv_starts_with_cstr(text, "cmp_")) return SC_P_NONE;
    StrView rest = sv_make(text.ptr + 4, text.len - 4);
    uint32_t ulen = 0;
    while (ulen < rest.len && rest.ptr[ulen] != '_') ulen++;
    StrView p = sv_make(rest.ptr, ulen);
    if (sv_eq_cstr(p, "eq"))  return SC_P_EQ;
    if (sv_eq_cstr(p, "ne"))  return SC_P_NE;
    if (sv_eq_cstr(p, "slt")) return SC_P_SLT;
    if (sv_eq_cstr(p, "sle")) return SC_P_SLE;
    if (sv_eq_cstr(p, "sgt")) return SC_P_SGT;
    if (sv_eq_cstr(p, "sge")) return SC_P_SGE;
    if (sv_eq_cstr(p, "ult")) return SC_P_ULT;
    if (sv_eq_cstr(p, "ule")) return SC_P_ULE;
    if (sv_eq_cstr(p, "ugt")) return SC_P_UGT;
    if (sv_eq_cstr(p, "uge")) return SC_P_UGE;
    return SC_P_NONE;
}

static const char *sc_pred_name(ScPred p) {
    switch (p) {
    case SC_P_EQ:  return "cmp_eq";
    case SC_P_NE:  return "cmp_ne";
    case SC_P_SLT: return "cmp_slt";
    case SC_P_SLE: return "cmp_sle";
    case SC_P_SGT: return "cmp_sgt";
    case SC_P_SGE: return "cmp_sge";
    case SC_P_ULT: return "cmp_ult";
    case SC_P_ULE: return "cmp_ule";
    case SC_P_UGT: return "cmp_ugt";
    case SC_P_UGE: return "cmp_uge";
    default:       return NULL;
    }
}

static ScPred sc_inv_pred(ScPred p) {
    switch (p) {
    case SC_P_EQ:  return SC_P_NE;
    case SC_P_NE:  return SC_P_EQ;
    case SC_P_SLT: return SC_P_SGE;
    case SC_P_SLE: return SC_P_SGT;
    case SC_P_SGT: return SC_P_SLE;
    case SC_P_SGE: return SC_P_SLT;
    case SC_P_ULT: return SC_P_UGE;
    case SC_P_ULE: return SC_P_UGT;
    case SC_P_UGT: return SC_P_ULE;
    case SC_P_UGE: return SC_P_ULT;
    default:       return SC_P_NONE;
    }
}

static ScPred sc_swap_pred(ScPred p) {
    switch (p) {
    case SC_P_EQ:  return SC_P_EQ;
    case SC_P_NE:  return SC_P_NE;
    case SC_P_SLT: return SC_P_SGT;
    case SC_P_SLE: return SC_P_SGE;
    case SC_P_SGT: return SC_P_SLT;
    case SC_P_SGE: return SC_P_SLE;
    case SC_P_ULT: return SC_P_UGT;
    case SC_P_ULE: return SC_P_UGE;
    case SC_P_UGT: return SC_P_ULT;
    case SC_P_UGE: return SC_P_ULE;
    default:       return SC_P_NONE;
    }
}

static bool sc_eval_cmp_pred(ScPred p, uint64_t a, uint64_t b, uint32_t bits, uint64_t *out) {
    uint64_t mask = sc_mask(bits);
    uint64_t ua = a & mask, ub = b & mask;
    int64_t sa = sc_sext(a, bits), sb = sc_sext(b, bits);
    switch (p) {
    case SC_P_EQ:  *out = (ua == ub); return true;
    case SC_P_NE:  *out = (ua != ub); return true;
    case SC_P_SLT: *out = (sa <  sb); return true;
    case SC_P_SLE: *out = (sa <= sb); return true;
    case SC_P_SGT: *out = (sa >  sb); return true;
    case SC_P_SGE: *out = (sa >= sb); return true;
    case SC_P_ULT: *out = (ua <  ub); return true;
    case SC_P_ULE: *out = (ua <= ub); return true;
    case SC_P_UGT: *out = (ua >  ub); return true;
    case SC_P_UGE: *out = (ua >= ub); return true;
    default: return false;
    }
}

static bool sc_eval_cmp_reflexive(ScPred p, uint64_t *out) {
    switch (p) {
    case SC_P_EQ: case SC_P_SLE: case SC_P_SGE: case SC_P_ULE: case SC_P_UGE:
        *out = 1u; return true;
    case SC_P_NE: case SC_P_SLT: case SC_P_SGT: case SC_P_ULT: case SC_P_UGT:
        *out = 0u; return true;
    default: return false;
    }
}

static bool sc_eval_overflow(IrBuiltin id, uint64_t a, uint64_t b, uint32_t bits,
                             uint64_t *val_out, uint64_t *ov_out) {
    uint64_t mask = sc_mask(bits);
    uint64_t ua = a & mask, ub = b & mask;
    int64_t sa = sc_sext(a, bits), sb = sc_sext(b, bits);
    int64_t smin = sc_smin_val(bits), smax = sc_smax_val(bits);
    switch (id) {
    case IR_BI_SADD_O: {
        int64_t r = 0;
        bool ov = __builtin_add_overflow(sa, sb, &r);
        if (!ov && (r < smin || r > smax)) ov = true;
        *val_out = (uint64_t)r & mask;
        *ov_out = ov ? 1u : 0u;
        return true;
    }
    case IR_BI_SSUB_O: {
        int64_t r = 0;
        bool ov = __builtin_sub_overflow(sa, sb, &r);
        if (!ov && (r < smin || r > smax)) ov = true;
        *val_out = (uint64_t)r & mask;
        *ov_out = ov ? 1u : 0u;
        return true;
    }
    case IR_BI_SMUL_O: {
        int64_t r = 0;
        bool ov = __builtin_mul_overflow(sa, sb, &r);
        if (!ov && (r < smin || r > smax)) ov = true;
        *val_out = (uint64_t)r & mask;
        *ov_out = ov ? 1u : 0u;
        return true;
    }
    case IR_BI_UADD_O: {
        uint64_t r = (ua + ub) & mask;
        *val_out = r;
        *ov_out = (r < ua) ? 1u : 0u;
        return true;
    }
    case IR_BI_USUB_O: {
        uint64_t r = (ua - ub) & mask;
        *val_out = r;
        *ov_out = (ua < ub) ? 1u : 0u;
        return true;
    }
    case IR_BI_UMUL_O: {
        uint64_t r = 0;
        bool ov = __builtin_mul_overflow(ua, ub, &r);
        if (!ov && bits < 64u && (r & ~mask) != 0) ov = true;
        *val_out = r & mask;
        *ov_out = ov ? 1u : 0u;
        return true;
    }
    default:
        return false;
    }
}

static bool sc_eval_binary(IrBuiltin id, uint64_t a, uint64_t b, uint32_t bits, uint64_t *out) {
    uint64_t mask = sc_mask(bits);
    uint64_t ua = a & mask, ub = b & mask;
    int64_t sa = sc_sext(a, bits), sb = sc_sext(b, bits);
    int64_t smin = sc_smin_val(bits);
    switch (id) {
    case IR_BI_ADD:  *out = (ua + ub) & mask; return true;
    case IR_BI_SUB:  *out = (ua - ub) & mask; return true;
    case IR_BI_MUL:  *out = (ua * ub) & mask; return true;
    case IR_BI_AND:  *out = ua & ub; return true;
    case IR_BI_OR:   *out = ua | ub; return true;
    case IR_BI_XOR:  *out = ua ^ ub; return true;
    case IR_BI_SHL:  if (ub >= bits) return false; *out = (ua << ub) & mask; return true;
    case IR_BI_LSHR: if (ub >= bits) return false; *out = ua >> ub; return true;
    case IR_BI_ASHR: if (ub >= bits) return false; *out = (uint64_t)(sa >> ub) & mask; return true;
    /* Strict trap preservation: never fold div/rem by 0 or signed MIN / -1. */
    case IR_BI_SDIV: if (sb == 0 || (sa == smin && sb == -1)) return false; *out = (uint64_t)(sa / sb) & mask; return true;
    case IR_BI_SREM: if (sb == 0 || (sa == smin && sb == -1)) return false; *out = (uint64_t)(sa % sb) & mask; return true;
    case IR_BI_UDIV: if (ub == 0) return false; *out = ua / ub; return true;
    case IR_BI_UREM: if (ub == 0) return false; *out = ua % ub; return true;
    default: return false;
    }
}

static bool sc_eval_bswap(uint64_t a, uint32_t bits, uint64_t *out) {
    uint64_t ua = a & sc_mask(bits);
    switch (bits) {
    case 16u: *out = (uint64_t)__builtin_bswap16((uint16_t)ua); return true;
    case 32u: *out = (uint64_t)__builtin_bswap32((uint32_t)ua); return true;
    case 64u: *out = __builtin_bswap64(ua); return true;
    default: return false;
    }
}

static bool sc_is_pow2(uint64_t v, uint32_t *shift_out) {
    if (v == 0 || (v & (v - 1u)) != 0) return false;
    *shift_out = (uint32_t)__builtin_ctzll(v);
    return true;
}

static bool sc_is_overflow_tuple_ty(const Ty *res_ty, const Ty *elem_ty, const Ty **int1_out) {
    if (!res_ty || res_ty->kind != TY_TUPLE || res_ty->as.tuple.count != 2) return false;
    if (res_ty->as.tuple.elems[0].type != elem_ty) return false;
    uint32_t b1 = 0;
    const Ty *t1 = res_ty->as.tuple.elems[1].type;
    if (!sc_int_bits(t1, &b1) || b1 != 1u) return false;
    if (int1_out) *int1_out = t1;
    return true;
}

static bool sc_is_ov_builtin(IrBuiltin id) {
    return id == IR_BI_SADD_O || id == IR_BI_UADD_O ||
           id == IR_BI_SSUB_O || id == IR_BI_USUB_O ||
           id == IR_BI_SMUL_O || id == IR_BI_UMUL_O;
}

static bool sc_is_trapping_builtin(IrBuiltin id) {
    return id == IR_BI_SDIV || id == IR_BI_UDIV || id == IR_BI_SREM || id == IR_BI_UREM;
}

static bool sc_is_pure_int_builtin(IrBuiltin id) {
    switch (id) {
    case IR_BI_ADD: case IR_BI_SUB: case IR_BI_MUL:
    case IR_BI_AND: case IR_BI_OR: case IR_BI_XOR:
    case IR_BI_SHL: case IR_BI_LSHR: case IR_BI_ASHR:
    case IR_BI_CMP:
    case IR_BI_TRUNC: case IR_BI_SEXT: case IR_BI_ZEXT:
    case IR_BI_TRUNC_OR: case IR_BI_SEXT_OR: case IR_BI_ZEXT_OR:
    case IR_BI_BITCAST:
    case IR_BI_SADD_O: case IR_BI_UADD_O:
    case IR_BI_SSUB_O: case IR_BI_USUB_O:
    case IR_BI_SMUL_O: case IR_BI_UMUL_O:
    case IR_BI_CTLZ: case IR_BI_CTTZ: case IR_BI_CTPOP: case IR_BI_BSWAP:
    case IR_BI_IS_NEGATIVE: case IR_BI_BIT_WIDTH:
    case IR_BI_ASSUME_NONNEG: case IR_BI_ASSUME_ALIGN: case IR_BI_EXPECT:
    case IR_BI_IS_CONSTANT:
        return true;
    default:
        return false;
    }
}

static bool sc_eval_type_query(const IrModule *m, const IrFunc *f, const IrInst *i,
                               IrBuiltin id, uint64_t *val_out, uint32_t *bits_out) {
    if (!i || i->op != IR_BUILTIN_OP || i->operand_count != 0 || i->result_count != 1)
        return false;
    const Substs *s = i->at.subs;
    if (!s || !s->types || (s->sig && s->sig->param_count == 0) || !ty_known(s->types[0]))
        return false;
    const Ty *t = s->types[0];
    uint32_t rbits = 0;
    if (!sc_int_bits(i->results[0]->ty, &rbits)) return false;
    OneCx *cx = m->cx;
    const GenSig *gen = f->generics;
    uint64_t val = 0;
    switch (id) {
    case IR_BI_CAN_BE_CLASS: {
        if (rbits != 8u) return false;
        int can = -1;
        switch (t->kind) {
        case TY_NOMINAL: can = ty_is_class(cx, t, gen) ? 1 : 0; break;
        case TY_SELF: can = 1; break;
        case TY_FUNC: can = (t->as.func.rep == TY_REP_BLOCK) ? 1 : 0; break;
        case TY_LFUNC: can = (t->as.lfunc->rep == IR_REP_BLOCK) ? 1 : 0; break;
        case TY_TUPLE: case TY_METATYPE: case TY_EXIST_META: can = 0; break;
        case TY_PARAM: case TY_ASSOC:
            if (ty_is_class(cx, t, gen)) can = 1;
            else return false; /* runtime check required */
            break;
        case TY_EXIST: {
            bool any = t->as.exist.any_object || t->as.exist.superclass;
            bool all_objc = true;
            for (uint32_t k = 0; k < t->as.exist.proto_count; k++) {
                uint32_t flags = t->as.exist.protos[k]->flags;
                if (flags & DCL_F_MARKER) continue;
                if (!(flags & DCL_F_OBJC)) { all_objc = false; break; }
                any = true;
            }
            can = (all_objc && any) ? 1 : 0;
            break;
        }
        default: return false;
        }
        if (can < 0 || can > 1) return false;
        val = (uint64_t)can;
        break;
    }
    case IR_BI_IS_CONCRETE:
        if (rbits != 1u || ty_is_dependent(t) || (t->flags & TY_HAS_OPAQUE)) return false;
        val = 1u;
        break;
    case IR_BI_IS_OPTIONAL:
        if (rbits != 1u) return false;
        if (ty_wrapped(cx, t)) val = 1u;
        else if (!ty_is_dependent(t) && !(t->flags & TY_HAS_OPAQUE)) val = 0u;
        else return false;
        break;
    case IR_BI_SIZEOF:
    case IR_BI_STRIDEOF:
    case IR_BI_ALIGNOF:
    case IR_BI_IS_POD:
    case IR_BI_IS_BT: {
        uint32_t want = (id == IR_BI_IS_POD || id == IR_BI_IS_BT) ? 1u : 64u;
        if (rbits != want || ty_is_dependent(t)) return false;
        const Ty *lowered = tl_lower(cx, t, tl_opaque());
        if (!ty_known(lowered)) return false;
        const TlInfo *info = tl_info(cx, lowered, gen);
        if (!info || !info->is.known || !info->fixed) return false;
        if (id == IR_BI_SIZEOF) val = info->size;
        else if (id == IR_BI_STRIDEOF) val = info->stride;
        else if (id == IR_BI_ALIGNOF) val = info->align;
        else if (id == IR_BI_IS_POD) val = info->is.trivial ? 1u : 0u;
        else val = info->takable ? 1u : 0u;
        break;
    }
    default:
        return false;
    }
    *val_out = val;
    *bits_out = rbits;
    return true;
}

static bool sc_is_pure_removable(const IrInst *i) {
    if (!i || !i->result_count) return false;
    if (ir_may_call(i) || ir_may_suspend(i) || ir_may_yield(i)) return false;
    for (uint32_t r = 0; r < i->result_count; r++) {
        if (i->results[r]->own != IR_NONE) return false;
    }
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_STRING_LITERAL_OP:
    case IR_FUNCTION_REF_OP:
    case IR_METATYPE_OP:
    case IR_UNDEF_OP:
        return true;
    case IR_BUILTIN_OP: {
        const IrBuiltin b = ir_find_builtin(i->at.text);
        if (sc_is_pure_int_builtin(b)) return true;
        switch (b) {
        case IR_BI_FADD:
        case IR_BI_FSUB:
        case IR_BI_FMUL:
        case IR_BI_FDIV:
        case IR_BI_FNEG:
        case IR_BI_FCMP:
        case IR_BI_FPEXT:
        case IR_BI_FPTRUNC:
        case IR_BI_SI_TO_FP:
        case IR_BI_UI_TO_FP:
        case IR_BI_FP_ABS:
        case IR_BI_FP_SQRT:
        case IR_BI_FP_COPYSIGN:
        case IR_BI_FP_MINNUM:
        case IR_BI_FP_MAXNUM:
        case IR_BI_PTR_TO_INT:
        case IR_BI_INT_TO_PTR:
        case IR_BI_ZERO:
            return true;
        default:
            return false;
        }
    }
    case IR_SELECT_ENUM_OP:
        if (i->operand_count >= 1 && i->operands[0]->own != IR_NONE && i->operands[0]->own != IR_GUARANTEED)
            return false;
        for (uint32_t k = 1; k < i->operand_count; k++) {
            if (i->operands[k]->own != IR_NONE) return false;
        }
        return true;
    case IR_STRUCT_OP:
    case IR_TUPLE_OP:
    case IR_ENUM_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_DESTRUCTURE_STRUCT_OP:
    case IR_DESTRUCTURE_TUPLE_OP:
    case IR_UNCHECKED_ENUM_DATA_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_TUPLE_ELEMENT_ADDR_OP:
    case IR_INDEX_ADDR_OP:
    case IR_INDEX_RAW_POINTER_OP:
    case IR_ADDRESS_TO_POINTER_OP:
    case IR_POINTER_TO_ADDRESS_OP:
    case IR_UNCHECKED_BITCAST_OP:
    case IR_VALUE_CAST_OP:
    case IR_CONVERT_FUNCTION_OP:
    case IR_CONVERT_ESCAPE_OP:
    case IR_THIN_TO_THICK_OP:
        for (uint32_t k = 0; k < i->operand_count; k++) {
            if (i->operands[k]->own != IR_NONE) return false;
        }
        return true;
    default:
        return false;
    }
}

/* A dead trivial read from parameter storage has no effect. Follow
 * field projections and static accesses inside that storage. Keep
 * the access scopes intact and stop at any index or raw pointer. */
static bool sc_unused_argument_load(const IrInst *i) {
    if (i->op != IR_LOAD_OP || i->at.flags != IR_F_TRIVIAL || i->operand_count != 1 ||
        i->result_count != 1 || i->results[0]->own != IR_NONE || i->results[0]->uses) return false;
    const IrFunc *f = i->block->func;
    const IrValue *v = i->operands[0];
    while (v->def) {
        const IrInst *d = v->def;
        if (d->operand_count != 1) return false;
        if (d->op == IR_BEGIN_ACCESS_OP) {
            if ((d->at.flags & IR_F_DYNAMIC) ||
                (d->at.number != IR_ACCESS_READ && d->at.number != IR_ACCESS_MODIFY)) return false;
        } else if (d->op != IR_STRUCT_ELEMENT_ADDR_OP && d->op != IR_TUPLE_ELEMENT_ADDR_OP) return false;
        v = d->operands[0];
    }
    if (!v->is_addr || !f->sig || v->block != f->blocks.items[0]) return false;
    uint32_t first = ir_sig_first_param(f->sig);
    if (v->index < first || v->index - first >= f->sig->param_count) return false;
    IrConv conv = f->sig->params[v->index - first].conv;
    return conv == IR_INDIRECT_IN_GUARANTEED || conv == IR_INDIRECT_INOUT || conv == IR_INDIRECT_ALIASABLE;
}

static bool sc_dead_pure(const IrInst *i, const bool *pinned, uint32_t pinned_n) {
    if (!i || !i->block || (!sc_is_pure_removable(i) && !sc_unused_argument_load(i))) return false;
    for (uint32_t r = 0; r < i->result_count; r++) {
        const IrValue *v = i->results[r];
        if (v->uses != 0) return false;
        if (v->id < pinned_n && pinned[v->id]) return false;
    }
    return true;
}

static bool sc_dce_local(const IrModule *m, IrFunc *f, Arena *arena) {
    bool *pinned = sc_pinned_values(m, f, arena);
    uint32_t pn = f->value_count;
    InstVec work = {0};
    InstVec ops = {0};
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (sc_dead_pure(i, pinned, pn)) *ONE_PUSH(arena, &work) = i;
        }
    }
    while (work.count) {
        IrInst *i = work.items[--work.count];
        if (!sc_dead_pure(i, pinned, pn)) continue;
        ops.count = 0;
        for (uint32_t k = 0; k < i->operand_count; k++) {
            IrInst *def = i->operands[k]->def;
            if (def && def->block && sc_is_pure_removable(def)) *ONE_PUSH(arena, &ops) = def;
        }
        ir_remove(i);
        changed = true;
        for (uint32_t k = 0; k < ops.count; k++) {
            if (sc_dead_pure(ops.items[k], pinned, pn)) *ONE_PUSH(arena, &work) = ops.items[k];
        }
    }
    return changed;
}

/* Remove unreachable blocks cleanly (preserving entry block 0 and scope-pinned blocks). */
typedef struct ScRepl {
    IrValue *old_v;
    IrValue *new_v;
} ScRepl;

typedef struct ScReplList {
    ONE_VEC(ScRepl) pairs;
} ScReplList;

static void sc_repl_add(Arena *arena, ScReplList *rl, IrValue *old_v, IrValue *new_v) {
    if (!old_v || !new_v || old_v == new_v) return;
    *ONE_PUSH(arena, &rl->pairs) = (ScRepl){.old_v = old_v, .new_v = new_v};
}

static bool sc_repl_apply(IrFunc *f, Arena *arena, ScReplList *rl) {
    if (!rl->pairs.count) return false;
    uint32_t vc = f->value_count;
    IrValue **by = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
    for (uint32_t k = 0; k < rl->pairs.count; k++) {
        ScRepl p = rl->pairs.items[k];
        if (p.old_v->id < vc && p.new_v->id < vc && p.old_v != p.new_v) {
            by[p.old_v->id] = p.new_v;
        }
    }
    ir_replace_uses(f, by);
    rl->pairs.count = 0;
    return true;
}

static bool sc_remove_unreachable(const IrModule *m, IrFunc *f, Arena *arena) {
    if (!f->blocks.count) return false;
    uint32_t rcount = 0;
    IrBlock *const *order = ir_order(f, arena, &rcount);
    bool *keep = ONE_NEW_N(arena, bool, f->block_count ? f->block_count : 1);
    for (uint32_t k = 0; k < rcount; k++) {
        if (order[k]->id < f->block_count) keep[order[k]->id] = true;
    }
    bool *pinned_b = sc_pinned_blocks(m, f, arena);
    uint32_t w = 0;
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        bool ok = b == 0 || (bb->id < f->block_count && (keep[bb->id] || pinned_b[bb->id]));
        if (ok) {
            f->blocks.items[w++] = bb;
        } else {
            for (IrInst *i = bb->first; i; i = i->next) {
                for (uint32_t n = 0; n < i->operand_count; n++) i->operands[n]->uses--;
                i->block = NULL;
            }
            bb->first = bb->last = NULL;
            changed = true;
        }
    }
    f->blocks.count = w;
    if (changed) ir_preds(f);
    return changed;
}

static bool sc_same_edge(const IrInst *term, const IrSucc *a, const IrSucc *b) {
    if (a->block != b->block || a->count != b->count) return false;
    for (uint32_t k = 0; k < a->count; k++) {
        if (term->operands[a->first + k] != term->operands[b->first + k]) return false;
    }
    return true;
}

static bool sc_rewrite_to_br(IrFunc *f, Arena *arena, IrInst *term, uint32_t succ_idx,
                             IrValue *extra_payload) {
    if (!term || !term->block || succ_idx >= term->at.succ_count) return false;
    const IrSucc *s = &term->at.succs[succ_idx];
    IrBlock *bb = term->block;
    IrBlock *dest = s->block;
    SrcLoc loc = term->loc;
    const IrScope *scope = term->scope;
    uint32_t nops = s->count + (extra_payload ? 1u : 0u);
    if (dest->params.count != nops) return false;
    IrValue **ops = nops ? ONE_NEW_N(arena, IrValue *, nops) : NULL;
    uint32_t idx = 0;
    if (extra_payload) ops[idx++] = extra_payload;
    for (uint32_t k = 0; k < s->count; k++) ops[idx++] = term->operands[s->first + k];
    IrSucc br_s = {.block = dest, .first = 0, .count = nops};
    IrAttrs at = {.succs = &br_s, .succ_count = 1};
    ir_remove(term);
    IrB br_b = {.m = f->module, .f = f, .block = bb, .loc = loc, .scope = scope};
    return irb_inst(&br_b, IR_BR_OP, ops, nops, &at, NULL, 0) != NULL;
}

/* ---- Dominator Tree Helper ---- */

typedef struct ScDomTree {
    uint32_t block_count;
    IrDom *dom;
    IrBlock **by_pos;     /* blocks ordered by dom->first */
    uint32_t *first_child;
    uint32_t *next_sib;
    uint32_t *parent;     /* parent block id, UINT32_MAX if root/unreachable */
    uint32_t reach_count;
} ScDomTree;

static bool sc_build_domtree_cached(IrFunc *f, Arena *arena, ScDomTree *dt,
                                    bool *preds_valid, bool *dom_valid,
                                    bool *dt_valid, IrDom **dom_out) {
    if (*dt_valid) return dt->reach_count != 0;
    *dt = (ScDomTree){0};
    dt->block_count = f->block_count;
    if (!f->blocks.count || !f->block_count) { *dt_valid = true; return false; }
    if (!*preds_valid) { ir_preds(f); *preds_valid = true; }
    if (!*dom_valid) { *dom_out = ir_dom(f, arena); *dom_valid = true; }
    dt->dom = *dom_out;
    uint32_t n = f->block_count;
    dt->by_pos = ONE_NEW_N(arena, IrBlock *, n + 1);
    dt->first_child = ONE_NEW_N(arena, uint32_t, n);
    dt->next_sib = ONE_NEW_N(arena, uint32_t, n);
    dt->parent = ONE_NEW_N(arena, uint32_t, n);
    for (uint32_t i = 0; i < n; i++) {
        dt->first_child[i] = UINT32_MAX;
        dt->next_sib[i] = UINT32_MAX;
        dt->parent[i] = UINT32_MAX;
    }
    /* Map each reachable block into DFS pre-order position in dom tree. */
    uint32_t rcount = 0;
    for (uint32_t k = 0; k < f->blocks.count; k++) {
        IrBlock *b = f->blocks.items[k];
        if (b->id < n && dt->dom->size[b->id]) {
            uint32_t p = dt->dom->first[b->id];
            if (p < n) {
                dt->by_pos[p] = b;
                if (p + 1 > rcount) rcount = p + 1;
            }
        }
    }
    dt->reach_count = rcount;
    /* Stack of ancestor positions to derive immediate dominators. */
    uint32_t *stk = ONE_NEW_N(arena, uint32_t, n + 1);
    uint32_t depth = 0;
    for (uint32_t p = 0; p < rcount; p++) {
        IrBlock *b = dt->by_pos[p];
        if (!b) continue;
        while (depth && p >= stk[depth - 1] + dt->dom->size[dt->by_pos[stk[depth - 1]]->id]) {
            depth--;
        }
        if (depth) {
            uint32_t pid = dt->by_pos[stk[depth - 1]]->id;
            dt->parent[b->id] = pid;
            dt->next_sib[b->id] = dt->first_child[pid];
            dt->first_child[pid] = b->id;
        }
        stk[depth++] = p;
    }
    *dt_valid = true;
    return dt->reach_count != 0;
}

typedef struct ScFuncCache {
    bool preds_valid;
    bool dom_valid;
    bool dt_valid;
    bool order_valid;
    bool bmap_valid;
    IrDom *dom;
    ScDomTree dt;
    IrBlock *const *order;
    uint32_t order_n;
    IrBlock **bmap;
    bool *pinned;
    uint32_t pinned_n;
} ScFuncCache;

typedef struct ScFuncScan {
    bool has_builtin;
    bool has_int_lit;
    bool has_enum;
    bool has_cond_term;
    bool has_load_borrow;
    bool has_zero_use;
    uint32_t builtin_count;
    uint32_t gvn_cand_count;
    uint32_t ic_cand_count;
} ScFuncScan;

static void sc_cache_invalidate(ScFuncCache *c) {
    c->preds_valid = false;
    c->dom_valid = false;
    c->dt_valid = false;
    c->order_valid = false;
    c->bmap_valid = false;
    c->dom = NULL;
    c->order = NULL;
    c->order_n = 0;
    c->bmap = NULL;
    c->pinned = NULL;
    c->pinned_n = 0;
}

static bool *sc_cache_pinned(const IrModule *m, const IrFunc *f, Arena *arena, ScFuncCache *c) {
    if (!c->pinned || c->pinned_n < f->value_count) {
        c->pinned = sc_pinned_values(m, f, arena);
        c->pinned_n = f->value_count;
    }
    return c->pinned;
}

static IrBlock *const *sc_cache_order(IrFunc *f, Arena *arena, ScFuncCache *c, uint32_t *n_out) {
    if (!c->order_valid) {
        c->order = ir_order(f, arena, &c->order_n);
        c->order_valid = true;
    }
    if (n_out) *n_out = c->order_n;
    return c->order;
}

static IrDom *sc_cache_dom(IrFunc *f, Arena *arena, ScFuncCache *c) {
    if (!c->preds_valid) { ir_preds(f); c->preds_valid = true; }
    if (!c->dom_valid) { c->dom = ir_dom(f, arena); c->dom_valid = true; }
    return c->dom;
}

static bool sc_cache_domtree(IrFunc *f, Arena *arena, ScFuncCache *c) {
    return sc_build_domtree_cached(f, arena, &c->dt, &c->preds_valid, &c->dom_valid,
                                   &c->dt_valid, &c->dom);
}

static IrBlock **sc_block_id_map(const IrFunc *f, Arena *arena);

static IrBlock **sc_cache_bmap(const IrFunc *f, Arena *arena, ScFuncCache *c) {
    if (!c->bmap_valid) {
        c->bmap = sc_block_id_map(f, arena);
        c->bmap_valid = true;
    }
    return c->bmap;
}

static bool sc_gvn_eligible(const IrInst *i, bool has_load_borrow, bool *is_load_out);

static ScFuncScan sc_scan_func(const IrFunc *f) {
    ScFuncScan s = {0};
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->result_count && i->results[0]->uses == 0) {
                s.has_zero_use = true;
                s.ic_cand_count++;
            }
            switch (i->op) {
            case IR_LOAD_BORROW_OP:
            case IR_STORE_BORROW_OP:
                s.has_load_borrow = true;
                break;
            case IR_INTEGER_LITERAL_OP:
                s.has_int_lit = true;
                s.gvn_cand_count++;
                break;
            case IR_FLOAT_LITERAL_OP:
            case IR_STRING_LITERAL_OP:
            case IR_METATYPE_OP:
            case IR_FUNCTION_REF_OP:
                s.gvn_cand_count++;
                break;
            case IR_ENUM_OP:
                s.has_enum = true;
                s.gvn_cand_count++;
                break;
            case IR_SELECT_ENUM_OP:
                s.has_enum = true;
                s.ic_cand_count++;
                s.gvn_cand_count++;
                break;
            case IR_SWITCH_ENUM_OP:
                s.has_enum = true;
                s.has_cond_term = true;
                break;
            case IR_COND_BR_OP:
            case IR_SWITCH_VALUE_OP:
                s.has_cond_term = true;
                break;
            case IR_COND_FAIL_OP:
                s.has_cond_term = true;
                s.ic_cand_count++;
                break;
            case IR_BUILTIN_OP:
                s.has_builtin = true;
                s.builtin_count++;
                s.ic_cand_count++;
                s.gvn_cand_count++;
                break;
            case IR_TUPLE_EXTRACT_OP:
            case IR_STRUCT_EXTRACT_OP:
            case IR_UNCHECKED_ENUM_DATA_OP:
            case IR_TUPLE_OP:
            case IR_STRUCT_OP:
                s.ic_cand_count++;
                s.gvn_cand_count++;
                break;
            case IR_LOAD_OP:
            case IR_STRUCT_ELEMENT_ADDR_OP:
            case IR_TUPLE_ELEMENT_ADDR_OP:
            case IR_REF_ELEMENT_ADDR_OP:
            case IR_INDEX_ADDR_OP:
            case IR_UNCHECKED_BITCAST_OP:
            case IR_VALUE_CAST_OP:
            case IR_INDEX_RAW_POINTER_OP:
            case IR_ADDRESS_TO_POINTER_OP:
            case IR_POINTER_TO_ADDRESS_OP:
                s.gvn_cand_count++;
                break;
            default:
                break;
            }
        }
    }
    return s;
}

static IrBlock *sc_block_by_id(const IrFunc *f, uint32_t id, IrBlock *const *id_map) {
    return id < f->block_count ? id_map[id] : NULL;
}

static IrBlock **sc_block_id_map(const IrFunc *f, Arena *arena) {
    IrBlock **map = ONE_NEW_N(arena, IrBlock *, f->block_count ? f->block_count : 1);
    for (uint32_t k = 0; k < f->blocks.count; k++) {
        IrBlock *b = f->blocks.items[k];
        if (b->id < f->block_count) map[b->id] = b;
    }
    return map;
}

/* ---- Pass 1: Sparse Conditional Constant Propagation (SCCP) ---- */

typedef enum ScLatKind {
    LAT_TOP = 0,
    LAT_INT,
    LAT_INT2,   /* overflow builtin tuple (val, ov_flag) */
    LAT_ENUM,
    LAT_BOTTOM,
} ScLatKind;

typedef struct ScLat {
    ScLatKind kind;
    uint32_t bits;
    uint64_t val;
    uint64_t ov;
    const Dcl *tag;
} ScLat;

static ScLat sc_lat_top(void)    { return (ScLat){.kind = LAT_TOP}; }
static ScLat sc_lat_bottom(void) { return (ScLat){.kind = LAT_BOTTOM}; }
static ScLat sc_lat_int(uint64_t val, uint32_t bits) {
    return (ScLat){.kind = LAT_INT, .bits = bits, .val = val & sc_mask(bits)};
}
static ScLat sc_lat_int2(uint64_t val, uint32_t bits, uint64_t ov) {
    return (ScLat){.kind = LAT_INT2, .bits = bits, .val = val & sc_mask(bits), .ov = ov & 1u};
}
static ScLat sc_lat_enum(const Dcl *tag) {
    return (ScLat){.kind = LAT_ENUM, .tag = tag};
}

static ScLat sc_lat_meet(ScLat a, ScLat b) {
    if (a.kind == LAT_TOP) return b;
    if (b.kind == LAT_TOP) return a;
    if (a.kind == LAT_BOTTOM || b.kind == LAT_BOTTOM) return sc_lat_bottom();
    if (a.kind != b.kind) return sc_lat_bottom();
    switch (a.kind) {
    case LAT_INT:
        return (a.bits == b.bits && a.val == b.val) ? a : sc_lat_bottom();
    case LAT_INT2:
        return (a.bits == b.bits && a.val == b.val && a.ov == b.ov) ? a : sc_lat_bottom();
    case LAT_ENUM:
        return (a.tag && a.tag == b.tag) ? a : sc_lat_bottom();
    default:
        return sc_lat_bottom();
    }
}

static bool sc_lat_eq(ScLat a, ScLat b) {
    if (a.kind != b.kind) return false;
    switch (a.kind) {
    case LAT_INT:  return a.bits == b.bits && a.val == b.val;
    case LAT_INT2: return a.bits == b.bits && a.val == b.val && a.ov == b.ov;
    case LAT_ENUM: return a.tag == b.tag;
    default: return true;
    }
}

typedef struct ScUseCSR {
    uint32_t vc;
    uint32_t *head;
    uint32_t *count;
    IrInst **insts;
} ScUseCSR;

static ScUseCSR sc_build_uses(const IrFunc *f, Arena *arena) {
    uint32_t vc = f->value_count;
    ScUseCSR u = {.vc = vc};
    u.head = ONE_NEW_N(arena, uint32_t, vc + 1);
    u.count = ONE_NEW_N(arena, uint32_t, vc);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                uint32_t id = i->operands[n]->id;
                if (id < vc) u.count[id]++;
            }
        }
    }
    uint32_t total = 0;
    for (uint32_t id = 0; id < vc; id++) {
        u.head[id] = total;
        total += u.count[id];
        u.count[id] = 0;
    }
    u.head[vc] = total;
    u.insts = ONE_NEW_N(arena, IrInst *, total ? total : 1);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                uint32_t id = i->operands[n]->id;
                if (id < vc) u.insts[u.head[id] + u.count[id]++] = i;
            }
        }
    }
    return u;
}

typedef struct ScSccpEdge {
    IrBlock *from;
    uint32_t succ_idx;
} ScSccpEdge;

typedef struct ScSccp {
    IrModule *m;
    IrFunc *f;
    Arena *arena;
    uint32_t vc;
    uint32_t bc;
    ScLat *lat;
    bool *bb_exec;
    ScUseCSR uses;
    ONE_VEC(ScSccpEdge) cfg_work;
    InstVec ssa_work;
    uint32_t *edge_base;
    bool *edge_exec;
    uint32_t visits;
} ScSccp;

static void sc_sccp_set(ScSccp *st, const IrValue *v, ScLat next) {
    if (!v || v->id >= st->vc) return;
    ScLat cur = st->lat[v->id];
    ScLat met = sc_lat_meet(cur, next);
    if (sc_lat_eq(cur, met)) return;
    st->lat[v->id] = met;
    uint32_t start = st->uses.head[v->id];
    uint32_t end = st->uses.head[v->id + 1];
    for (uint32_t k = start; k < end; k++) {
        IrInst *ui = st->uses.insts[k];
        if (ui->block && ui->block->id < st->bc && st->bb_exec[ui->block->id]) {
            *ONE_PUSH(st->arena, &st->ssa_work) = ui;
        }
    }
}

static uint32_t sc_implied_params(const IrInst *term, uint32_t succ_idx);
static ScLat sc_sccp_get(const ScSccp *st, const IrValue *v);

static void sc_sccp_mark_edge(ScSccp *st, IrBlock *from, uint32_t succ_idx) {
    if (!from || from->id >= st->bc || !from->last || succ_idx >= from->last->at.succ_count) return;
    uint32_t eidx = st->edge_base[from->id] + succ_idx;
    if (st->edge_exec[eidx]) {
        /* Edge already live: propagate updated edge argument lattices into target block params. */
        IrInst *t = from->last;
        const IrSucc *s = &t->at.succs[succ_idx];
        IrBlock *to = s->block;
        uint32_t implied = sc_implied_params(t, succ_idx);
        for (uint32_t k = 0; k < s->count && implied + k < to->params.count; k++) {
            ScLat argl = sc_sccp_get(st, t->operands[s->first + k]);
            sc_sccp_set(st, to->params.items[implied + k], argl);
        }
        return;
    }
    st->edge_exec[eidx] = true;
    *ONE_PUSH(st->arena, &st->cfg_work) = (ScSccpEdge){from, succ_idx};
}

static ScLat sc_sccp_get(const ScSccp *st, const IrValue *v) {
    if (!v || v->id >= st->vc) return sc_lat_bottom();
    return st->lat[v->id];
}

static void sc_sccp_eval_term(ScSccp *st, IrInst *t) {
    if (!t || !t->block || !t->at.succ_count) return;
    IrBlock *bb = t->block;
    if (t->op == IR_BR_OP) {
        sc_sccp_mark_edge(st, bb, 0);
        return;
    }
    if (t->op == IR_COND_BR_OP && t->at.succ_count == 2 && t->operand_count >= 1) {
        ScLat cl = sc_sccp_get(st, t->operands[0]);
        if (cl.kind == LAT_INT && cl.bits == 1u) {
            sc_sccp_mark_edge(st, bb, (cl.val & 1u) ? 0u : 1u);
        } else if (cl.kind == LAT_BOTTOM) {
            sc_sccp_mark_edge(st, bb, 0u);
            sc_sccp_mark_edge(st, bb, 1u);
        }
        return;
    }
    if (t->op == IR_SWITCH_VALUE_OP && t->operand_count >= 1) {
        ScLat sl = sc_sccp_get(st, t->operands[0]);
        if (sl.kind == LAT_INT) {
            uint64_t val = sl.val & sc_mask(sl.bits);
            uint32_t def_idx = UINT32_MAX;
            for (uint32_t k = 0; k < t->at.case_count && k < t->at.succ_count; k++) {
                const IrCase *c = &t->at.cases[k];
                if (c->is_default) def_idx = k;
                else if ((c->number & sc_mask(sl.bits)) == val) {
                    sc_sccp_mark_edge(st, bb, k);
                    return;
                }
            }
            if (def_idx != UINT32_MAX) sc_sccp_mark_edge(st, bb, def_idx);
            return;
        }
        if (sl.kind == LAT_BOTTOM) {
            for (uint32_t k = 0; k < t->at.succ_count; k++) sc_sccp_mark_edge(st, bb, k);
        }
        return;
    }
    if (t->op == IR_SWITCH_ENUM_OP && t->operand_count >= 1) {
        ScLat el = sc_sccp_get(st, t->operands[0]);
        if (el.kind == LAT_ENUM && el.tag) {
            uint32_t def_idx = UINT32_MAX;
            for (uint32_t k = 0; k < t->at.case_count && k < t->at.succ_count; k++) {
                const IrCase *c = &t->at.cases[k];
                if (c->is_default) def_idx = k;
                else if (c->decl == el.tag) {
                    sc_sccp_mark_edge(st, bb, k);
                    return;
                }
            }
            if (def_idx != UINT32_MAX) sc_sccp_mark_edge(st, bb, def_idx);
            return;
        }
        if (el.kind == LAT_BOTTOM) {
            for (uint32_t k = 0; k < t->at.succ_count; k++) sc_sccp_mark_edge(st, bb, k);
        }
        return;
    }
    for (uint32_t k = 0; k < t->at.succ_count; k++) sc_sccp_mark_edge(st, bb, k);
}

static void sc_sccp_eval_inst(ScSccp *st, IrInst *i) {
    if (!i || !i->block || i->block->id >= st->bc || !st->bb_exec[i->block->id]) return;
    if (++st->visits > SC_SCCP_MAX_VISITS) {
        for (uint32_t r = 0; r < i->result_count; r++) sc_sccp_set(st, i->results[r], sc_lat_bottom());
        if (i->at.succ_count) {
            for (uint32_t k = 0; k < i->at.succ_count; k++) sc_sccp_mark_edge(st, i->block, k);
        }
        return;
    }
    if (i->at.succ_count) {
        sc_sccp_eval_term(st, i);
        return;
    }
    if (!i->result_count) return;
    if (i->result_count != 1) {
        for (uint32_t r = 0; r < i->result_count; r++) sc_sccp_set(st, i->results[r], sc_lat_bottom());
        return;
    }
    IrValue *res = i->results[0];
    if (res->is_addr || res->own != IR_NONE) {
        sc_sccp_set(st, res, sc_lat_bottom());
        return;
    }
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP: {
        uint64_t val = 0;
        uint32_t bits = 0;
        if (sc_get_int_const(res, &val, &bits)) sc_sccp_set(st, res, sc_lat_int(val, bits));
        else sc_sccp_set(st, res, sc_lat_bottom());
        return;
    }
    case IR_ENUM_OP:
        if (i->at.decl) sc_sccp_set(st, res, sc_lat_enum(i->at.decl));
        else sc_sccp_set(st, res, sc_lat_bottom());
        return;
    case IR_COPY_VALUE_OP:
    case IR_MOVE_VALUE_OP:
    case IR_BEGIN_BORROW_OP:
    case IR_UNCHECKED_BITCAST_OP:
    case IR_VALUE_CAST_OP:
        if (i->operand_count == 1 && i->operands[0]->ty == res->ty &&
            !i->operands[0]->is_addr && i->operands[0]->own == IR_NONE) {
            sc_sccp_set(st, res, sc_sccp_get(st, i->operands[0]));
        } else {
            sc_sccp_set(st, res, sc_lat_bottom());
        }
        return;
    case IR_STRUCT_OP:
    case IR_TUPLE_OP: {
        sc_sccp_set(st, res, sc_lat_bottom());
        uint32_t start = st->uses.head[res->id];
        uint32_t end = st->uses.head[res->id + 1];
        for (uint32_t k = start; k < end; k++) {
            IrInst *ui = st->uses.insts[k];
            if ((ui->op == IR_STRUCT_EXTRACT_OP || ui->op == IR_TUPLE_EXTRACT_OP) &&
                ui->block && ui->block->id < st->bc && st->bb_exec[ui->block->id]) {
                *ONE_PUSH(st->arena, &st->ssa_work) = ui;
            }
        }
        return;
    }
    case IR_TUPLE_EXTRACT_OP: {
        if (i->operand_count == 1) {
            ScLat tl = sc_sccp_get(st, i->operands[0]);
            if (tl.kind == LAT_INT2) {
                if (i->at.index == 0) { sc_sccp_set(st, res, sc_lat_int(tl.val, tl.bits)); return; }
                if (i->at.index == 1) { sc_sccp_set(st, res, sc_lat_int(tl.ov, 1u)); return; }
            }
            IrInst *def = i->operands[0]->def;
            if (def && def->op == IR_TUPLE_OP && i->at.index < def->operand_count) {
                IrValue *elem = def->operands[i->at.index];
                if (!elem->is_addr && elem->own == IR_NONE && elem->ty == res->ty) {
                    sc_sccp_set(st, res, sc_sccp_get(st, elem));
                    return;
                }
            }
        }
        sc_sccp_set(st, res, sc_lat_bottom());
        return;
    }
    case IR_STRUCT_EXTRACT_OP: {
        if (i->operand_count == 1 && i->at.decl) {
            IrInst *def = i->operands[0]->def;
            if (def && def->op == IR_STRUCT_OP && def->at.ty) {
                const Dcl *decl = ty_decl(def->at.ty);
                DclList fields;
                if (decl && decl->kind == DCL_STRUCT && dcl_fields(st->m->cx, decl, &fields) &&
                    fields.count == def->operand_count) {
                    for (uint32_t k = 0; k < fields.count; k++) {
                        if (fields.items[k] != i->at.decl) continue;
                        IrValue *fv = def->operands[k];
                        if (!fv->is_addr && fv->own == IR_NONE && fv->ty == res->ty) {
                            sc_sccp_set(st, res, sc_sccp_get(st, fv));
                            return;
                        }
                        break;
                    }
                }
            }
        }
        sc_sccp_set(st, res, sc_lat_bottom());
        return;
    }
    case IR_SELECT_ENUM_OP: {
        if (i->operand_count >= 2) {
            ScLat sl = sc_sccp_get(st, i->operands[0]);
            if (sl.kind == LAT_ENUM && sl.tag) {
                IrValue *def_v = NULL;
                for (uint32_t k = 0; k < i->at.case_count && k + 1 < i->operand_count; k++) {
                    const IrCase *c = &i->at.cases[k];
                    if (c->is_default) def_v = i->operands[k + 1];
                    else if (c->decl == sl.tag) {
                        sc_sccp_set(st, res, sc_sccp_get(st, i->operands[k + 1]));
                        return;
                    }
                }
                if (def_v) { sc_sccp_set(st, res, sc_sccp_get(st, def_v)); return; }
            } else if (sl.kind == LAT_BOTTOM) {
                ScLat m = sc_lat_top();
                for (uint32_t k = 1; k < i->operand_count; k++) {
                    m = sc_lat_meet(m, sc_sccp_get(st, i->operands[k]));
                    if (m.kind == LAT_BOTTOM) break;
                }
                sc_sccp_set(st, res, m);
                return;
            }
            return;
        }
        sc_sccp_set(st, res, sc_lat_bottom());
        return;
    }
    case IR_BUILTIN_OP: {
        IrBuiltin id = ir_find_builtin(i->at.text);
        uint32_t rbits = 0;
        if (i->operand_count == 0) {
            uint64_t tq_val = 0;
            uint32_t tq_bits = 0;
            if (sc_eval_type_query(st->m, st->f, i, id, &tq_val, &tq_bits)) {
                sc_sccp_set(st, res, sc_lat_int(tq_val, tq_bits));
                return;
            }
            sc_sccp_set(st, res, sc_lat_bottom());
            return;
        }
        if (i->operand_count == 1 && sc_int_bits(res->ty, &rbits)) {
            ScLat a = sc_sccp_get(st, i->operands[0]);
            if (a.kind == LAT_INT) {
                uint64_t out = 0;
                switch (id) {
                case IR_BI_TRUNC: case IR_BI_TRUNC_OR:
                case IR_BI_ZEXT:  case IR_BI_ZEXT_OR:
                    out = a.val & sc_mask(rbits); break;
                case IR_BI_SEXT:  case IR_BI_SEXT_OR:
                    out = (uint64_t)sc_sext(a.val, a.bits) & sc_mask(rbits); break;
                case IR_BI_BITCAST:
                    if (a.bits != rbits) { sc_sccp_set(st, res, sc_lat_bottom()); return; }
                    out = a.val & sc_mask(rbits); break;
                case IR_BI_BSWAP:
                    if (!sc_eval_bswap(a.val, a.bits, &out)) { sc_sccp_set(st, res, sc_lat_bottom()); return; }
                    break;
                case IR_BI_ASSUME_NONNEG:
                    out = a.val & sc_mask(rbits); break;
                default:
                    sc_sccp_set(st, res, sc_lat_bottom()); return;
                }
                sc_sccp_set(st, res, sc_lat_int(out, rbits));
                return;
            }
            if (a.kind == LAT_BOTTOM) sc_sccp_set(st, res, sc_lat_bottom());
            return;
        }
        if (i->operand_count == 2 && sc_int_bits(res->ty, &rbits)) {
            uint32_t obits = 0;
            if (!sc_is_trivial_int(i->operands[0], &obits) || i->operands[0]->ty != i->operands[1]->ty) {
                sc_sccp_set(st, res, sc_lat_bottom());
                return;
            }
            ScLat a = sc_sccp_get(st, i->operands[0]);
            ScLat b = sc_sccp_get(st, i->operands[1]);
            if (id == IR_BI_CTLZ || id == IR_BI_CTTZ || id == IR_BI_CTPOP) {
                if (a.kind == LAT_INT && obits == rbits) {
                    uint64_t ua = a.val & sc_mask(obits);
                    uint64_t out = 0;
                    if (id == IR_BI_CTPOP) out = (uint64_t)__builtin_popcountll(ua);
                    else if (id == IR_BI_CTLZ) out = ua ? (uint64_t)(__builtin_clzll(ua) - (int)(64u - obits)) : obits;
                    else out = ua ? (uint64_t)__builtin_ctzll(ua) : obits;
                    sc_sccp_set(st, res, sc_lat_int(out, rbits));
                } else if (a.kind == LAT_BOTTOM) {
                    sc_sccp_set(st, res, sc_lat_bottom());
                }
                return;
            }
            if (id == IR_BI_CMP) {
                ScPred pred = sc_parse_cmp(i->at.text);
                uint64_t out = 0;
                if (pred == SC_P_NONE || rbits != 1u) { sc_sccp_set(st, res, sc_lat_bottom()); return; }
                if (a.kind == LAT_INT && b.kind == LAT_INT) {
                    if (sc_eval_cmp_pred(pred, a.val, b.val, obits, &out))
                        sc_sccp_set(st, res, sc_lat_int(out, 1u));
                    else
                        sc_sccp_set(st, res, sc_lat_bottom());
                } else if (i->operands[0] == i->operands[1]) {
                    if (sc_eval_cmp_reflexive(pred, &out))
                        sc_sccp_set(st, res, sc_lat_int(out, 1u));
                    else
                        sc_sccp_set(st, res, sc_lat_bottom());
                } else if (a.kind == LAT_BOTTOM || b.kind == LAT_BOTTOM) {
                    sc_sccp_set(st, res, sc_lat_bottom());
                }
                return;
            }
            if (obits != rbits) { sc_sccp_set(st, res, sc_lat_bottom()); return; }
            uint64_t mask = sc_mask(obits);
            if (a.kind == LAT_INT && b.kind == LAT_INT) {
                uint64_t out = 0;
                if (sc_eval_binary(id, a.val, b.val, obits, &out))
                    sc_sccp_set(st, res, sc_lat_int(out, obits));
                else
                    sc_sccp_set(st, res, sc_lat_bottom());
                return;
            }
            /* Absorbing elements work even when the other operand is BOTTOM. */
            if (id == IR_BI_MUL && ((a.kind == LAT_INT && a.val == 0) || (b.kind == LAT_INT && b.val == 0))) {
                sc_sccp_set(st, res, sc_lat_int(0, obits)); return;
            }
            if (id == IR_BI_AND && ((a.kind == LAT_INT && a.val == 0) || (b.kind == LAT_INT && b.val == 0))) {
                sc_sccp_set(st, res, sc_lat_int(0, obits)); return;
            }
            if (id == IR_BI_OR && ((a.kind == LAT_INT && a.val == mask) || (b.kind == LAT_INT && b.val == mask))) {
                sc_sccp_set(st, res, sc_lat_int(mask, obits)); return;
            }
            if ((id == IR_BI_SUB || id == IR_BI_XOR) && i->operands[0] == i->operands[1]) {
                sc_sccp_set(st, res, sc_lat_int(0, obits)); return;
            }
            if (a.kind == LAT_BOTTOM || b.kind == LAT_BOTTOM) sc_sccp_set(st, res, sc_lat_bottom());
            return;
        }
        if (i->operand_count == 3 && sc_is_ov_builtin(id)) {
            uint32_t obits = 0;
            const Ty *int1_ty = NULL;
            if (!sc_is_trivial_int(i->operands[0], &obits) || i->operands[0]->ty != i->operands[1]->ty ||
                !sc_is_overflow_tuple_ty(res->ty, i->operands[0]->ty, &int1_ty)) {
                sc_sccp_set(st, res, sc_lat_bottom());
                return;
            }
            ScLat a = sc_sccp_get(st, i->operands[0]);
            ScLat b = sc_sccp_get(st, i->operands[1]);
            if (a.kind == LAT_INT && b.kind == LAT_INT) {
                uint64_t val = 0, ov = 0;
                if (sc_eval_overflow(id, a.val, b.val, obits, &val, &ov)) {
                    sc_sccp_set(st, res, sc_lat_int2(val, obits, ov));
                } else {
                    sc_sccp_set(st, res, sc_lat_bottom());
                }
            } else if ((id == IR_BI_SMUL_O || id == IR_BI_UMUL_O) &&
                       ((a.kind == LAT_INT && a.val == 0) || (b.kind == LAT_INT && b.val == 0))) {
                sc_sccp_set(st, res, sc_lat_int2(0, obits, 0));
            } else if ((id == IR_BI_SSUB_O || id == IR_BI_USUB_O) && i->operands[0] == i->operands[1]) {
                sc_sccp_set(st, res, sc_lat_int2(0, obits, 0));
            } else if (a.kind == LAT_BOTTOM || b.kind == LAT_BOTTOM) {
                sc_sccp_set(st, res, sc_lat_bottom());
            }
            return;
        }
        sc_sccp_set(st, res, sc_lat_bottom());
        return;
    }
    default:
        sc_sccp_set(st, res, sc_lat_bottom());
        return;
    }
}

static uint32_t sc_implied_params(const IrInst *term, uint32_t succ_idx) {
    if (!term) return 0;
    const IrSucc *s = &term->at.succs[succ_idx];
    if (s->block->params.count >= s->count) return s->block->params.count - s->count;
    return 0;
}

/* In a single-path simulation, a trivial one-integer wrapper can travel
 * through block parameters as its field. Keep this out of the shared lattice. */
static bool sc_tail_value(ScSccp *s, IrInst *i) {
    if (i->op == IR_COND_FAIL_OP && i->operand_count == 1) {
        ScLat flag = sc_sccp_get(s, i->operands[0]);
        return flag.kind == LAT_INT && flag.bits == 1 && !flag.val;
    }
    if (i->result_count != 1 || i->results[0]->own != IR_NONE || i->results[0]->is_addr)
        return false;
    IrValue *v = i->results[0];
    if (i->op == IR_STRUCT_OP && i->operand_count == 1 && sc_is_trivial_int(i->operands[0], NULL)) {
        s->lat[v->id] = sc_sccp_get(s, i->operands[0]);
    } else if (i->op == IR_STRUCT_EXTRACT_OP && i->operand_count == 1 && sc_is_trivial_int(v, NULL)) {
        const Dcl *d = ty_decl(i->operands[0]->ty);
        DclList fields;
        if (!d || d->kind != DCL_STRUCT || !dcl_fields(s->m->cx, d, &fields) ||
            fields.count != 1 || fields.items[0] != i->at.decl) return false;
        s->lat[v->id] = sc_sccp_get(s, i->operands[0]);
    } else if (i->op == IR_INTEGER_LITERAL_OP || i->op == IR_TUPLE_EXTRACT_OP ||
               (i->op == IR_BUILTIN_OP && sc_is_pure_int_builtin(ir_find_builtin(i->at.text)))) {
        for (uint32_t k = 0; k < i->operand_count; k++) {
            ScLat input = sc_sccp_get(s, i->operands[k]);
            if (input.kind != LAT_INT && input.kind != LAT_INT2) return false;
        }
        sc_sccp_eval_inst(s, i);
    } else return false;
    return s->lat[v->id].kind == LAT_INT || s->lat[v->id].kind == LAT_INT2;
}

typedef struct ScTailResult {
    const Ty *ty, *wrapper;
    uint64_t value;
} ScTailResult;

static bool sc_constant_tail(ScSccp *s, IrInst *br, uint32_t arm, ScTailResult *out) {
    IrBlock *entry = br->block;
    memset(s->bb_exec, 0, sizeof(bool) * s->bc);
    memset(s->lat, 0, sizeof(ScLat) * s->vc);
    s->bb_exec[entry->id] = true;
    s->lat[br->operands[0]->id] = sc_lat_int(!arm, 1);
    for (IrInst *i = entry->first; i != br; i = i->next)
        if (i->op == IR_INTEGER_LITERAL_OP || i->op == IR_STRUCT_OP) (void)sc_tail_value(s, i);
    while (arm < br->at.succ_count) {
        const IrSucc *edge = &br->at.succs[arm];
        IrBlock *bb = edge->block;
        if (s->bb_exec[bb->id] || bb->params.count != edge->count) return false;
        s->bb_exec[bb->id] = true;
        for (uint32_t k = 0; k < edge->count; k++) {
            IrValue *p = bb->params.items[k];
            if (p->own != IR_NONE || p->is_addr) return false;
            s->lat[p->id] = sc_sccp_get(s, br->operands[edge->first + k]);
        }
        for (IrInst *i = bb->first; i != bb->last; i = i->next)
            if (!sc_tail_value(s, i)) return false;
        br = bb->last;
        if (br->op == IR_BR_OP) { arm = 0; continue; }
        if (br->op == IR_COND_BR_OP) {
            ScLat cond = sc_sccp_get(s, br->operands[0]);
            if (cond.kind != LAT_INT || cond.bits != 1) return false;
            arm = !cond.val;
            continue;
        }
        if (br->op != IR_RETURN_OP || br->operand_count != 1) return false;
        IrValue *ret = br->operands[0];
        ScLat val = sc_sccp_get(s, ret);
        if (val.kind != LAT_INT || ret->own != IR_NONE || ret->is_addr) return false;
        out->wrapper = NULL;
        if (ret->def && ret->def->op == IR_STRUCT_OP && ret->def->operand_count == 1) {
            out->wrapper = ret->ty;
            ret = ret->def->operands[0];
        }
        uint32_t bits;
        if (!sc_is_trivial_int(ret, &bits) || bits != val.bits) return false;
        out->ty = ret->ty;
        out->value = val.val;
        return true;
    }
    return false;
}

/* Keep the two outcomes of a reused predicate separate through short,
 * acyclic calculation tails. Ordinary SCCP merges them at the first join. */
static bool sc_fold_constant_tails(IrModule *m, IrFunc *f, Arena *arena) {
    IrBlock *entry = f->blocks.items[0];
    IrInst *br = entry->last;
    if (f->blocks.count < 3 || f->block_count > 24 || f->value_count > 256 || sc_keep_dbg(m) ||
        !br || br->op != IR_COND_BR_OP || br->at.succ_count != 2 || br->operands[0]->uses < 2)
        return false;
    IrValue *cond = br->operands[0];
    uint32_t bits;
    if (!sc_is_trivial_int(cond, &bits) || bits != 1 || (cond->def && cond->def->op == IR_INTEGER_LITERAL_OP))
        return false;
    ScSccp path = {.m = m, .f = f, .arena = arena, .vc = f->value_count, .bc = f->block_count};
    path.lat = ONE_NEW_N(arena, ScLat, path.vc);
    path.bb_exec = ONE_NEW_N(arena, bool, path.bc);
    /* Empty use lists: the simulation evaluates each instruction in order. */
    path.uses.head = ONE_NEW_N(arena, uint32_t, path.vc + 1);
    ScTailResult t, e;
    if (!sc_constant_tail(&path, br, 0, &t) || !sc_constant_tail(&path, br, 1, &e) ||
        t.ty != e.ty || t.wrapper != e.wrapper || !sc_int_bits(t.ty, &bits) ||
        !sv_starts_with_cstr(t.ty->as.builtin, "Int") ||
        (bits != 1 && bits != 8 && bits != 16 && bits != 32 && bits != 64)) return false;
    IrValue *v = sc_emit_int(f, br, e.ty, bits, e.value);
    if (t.value != e.value) {
        /* e ^ ((t ^ e) & -cond) */
        IrValue *mask = bits == 1 ? cond : sc_emit_conv_name(f, br, "sext", cond->ty, t.ty, cond);
        IrValue *diff = sc_emit_int(f, br, t.ty, bits, t.value ^ e.value);
        IrValue *sel = sc_emit_bin_name(f, br, "and", t.ty, mask, diff);
        v = sc_emit_bin_name(f, br, "xor", t.ty, sel, v);
    }
    if (t.wrapper)
        v = ir_insert_before(br, IR_STRUCT_OP, &v, 1, &(IrAttrs){.ty = t.wrapper}, NULL, 0)->results[0];
    IrB build = {.m = m, .f = f, .block = entry, .loc = br->loc, .scope = br->scope};
    ir_remove(br);
    irb_return(&build, v);
    sc_remove_unreachable(m, f, arena);
    sc_dce_local(m, f, arena);
    return true;
}

static bool sc_sccp_pass(IrModule *m, IrFunc *f, Arena *arena, ScFuncCache *cache) {
    if (!f->blocks.count || !f->value_count) return false;
    if (sc_fold_constant_tails(m, f, arena)) return true;
    if (f->blocks.count == 1) {
        bool has_foldable = false;
        for (const IrInst *i = f->blocks.items[0]->first; i; i = i->next) {
            if (i->op == IR_BUILTIN_OP || i->op == IR_COND_FAIL_OP ||
                i->op == IR_SELECT_ENUM_OP || i->op == IR_SWITCH_ENUM_OP) {
                has_foldable = true;
                break;
            }
        }
        if (!has_foldable) return false;
    }
    ScSccp st = {0};
    st.m = m;
    st.f = f;
    st.arena = arena;
    st.vc = f->value_count;
    st.bc = f->block_count;
    st.lat = ONE_NEW_N(arena, ScLat, st.vc);
    st.bb_exec = ONE_NEW_N(arena, bool, st.bc ? st.bc : 1);
    st.uses = sc_build_uses(f, arena);
    st.edge_base = ONE_NEW_N(arena, uint32_t, st.bc ? st.bc : 1);
    uint32_t total_edges = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (bb->id < st.bc) st.edge_base[bb->id] = total_edges;
        total_edges += bb->last ? bb->last->at.succ_count : 0;
    }
    st.edge_exec = ONE_NEW_N(arena, bool, total_edges ? total_edges : 1);

    IrBlock *entry = f->blocks.items[0];
    st.bb_exec[entry->id] = true;
    for (uint32_t p = 0; p < entry->params.count; p++) {
        sc_sccp_set(&st, entry->params.items[p], sc_lat_bottom());
    }
    for (IrInst *i = entry->first; i; i = i->next) *ONE_PUSH(arena, &st.ssa_work) = i;

    while (st.cfg_work.count || st.ssa_work.count) {
        while (st.cfg_work.count) {
            ScSccpEdge e = st.cfg_work.items[--st.cfg_work.count];
            IrInst *t = e.from->last;
            const IrSucc *s = &t->at.succs[e.succ_idx];
            IrBlock *to = s->block;
            bool first_visit = !st.bb_exec[to->id];
            st.bb_exec[to->id] = true;
            uint32_t implied = sc_implied_params(t, e.succ_idx);
            for (uint32_t p = 0; p < implied && p < to->params.count; p++) {
                sc_sccp_set(&st, to->params.items[p], sc_lat_bottom());
            }
            for (uint32_t k = 0; k < s->count && implied + k < to->params.count; k++) {
                ScLat argl = sc_sccp_get(&st, t->operands[s->first + k]);
                sc_sccp_set(&st, to->params.items[implied + k], argl);
            }
            if (first_visit) {
                for (IrInst *i = to->first; i; i = i->next) *ONE_PUSH(arena, &st.ssa_work) = i;
            }
        }
        while (st.ssa_work.count) {
            IrInst *i = st.ssa_work.items[--st.ssa_work.count];
            sc_sccp_eval_inst(&st, i);
        }
    }

    /* Materialize constants, fold terminators & select_enum, drop cond_fail(0). */
    bool *pinned = sc_cache_pinned(m, f, arena, cache);
    ScReplList rl = {0};
    bool changed = false;
    InstVec dead_side = {0};

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (bb->id >= st.bc || !st.bb_exec[bb->id]) continue;
        /* Block parameters that converged to an integer constant. */
        for (uint32_t p = 0; p < bb->params.count; p++) {
            IrValue *pv = bb->params.items[p];
            if (!pv->uses || pv->is_addr || pv->own != IR_NONE || pinned[pv->id]) continue;
            ScLat l = st.lat[pv->id];
            if (l.kind == LAT_INT && bb->first) {
                IrValue *lit = sc_emit_int(f, bb->first, pv->ty, l.bits, l.val);
                if (lit) sc_repl_add(arena, &rl, pv, lit);
            }
        }
        for (IrInst *i = bb->first; i; ) {
            IrInst *next = i->next;
            if (i->op == IR_COND_FAIL_OP && i->operand_count == 1) {
                ScLat fl = sc_sccp_get(&st, i->operands[0]);
                if (fl.kind == LAT_INT && fl.bits == 1u && fl.val == 0) {
                    *ONE_PUSH(arena, &dead_side) = i;
                }
                i = next;
                continue;
            }
            if (i->op == IR_SELECT_ENUM_OP && i->result_count == 1 && i->operand_count >= 2) {
                IrValue *res = i->results[0];
                ScLat sl = sc_sccp_get(&st, i->operands[0]);
                if (sl.kind == LAT_ENUM && sl.tag && !res->is_addr && res->own == IR_NONE && !pinned[res->id]) {
                    IrValue *pick = NULL, *def_v = NULL;
                    for (uint32_t k = 0; k < i->at.case_count && k + 1 < i->operand_count; k++) {
                        const IrCase *c = &i->at.cases[k];
                        if (c->is_default) def_v = i->operands[k + 1];
                        else if (c->decl == sl.tag) { pick = i->operands[k + 1]; break; }
                    }
                    if (!pick) pick = def_v;
                    if (pick && !pick->is_addr && pick->own == IR_NONE && pick->ty == res->ty) {
                        sc_repl_add(arena, &rl, res, pick);
                        i = next;
                        continue;
                    }
                }
            }
            if (i->result_count == 1 && i->op != IR_INTEGER_LITERAL_OP) {
                IrValue *res = i->results[0];
                if (res->uses && !res->is_addr && res->own == IR_NONE && !pinned[res->id]) {
                    bool can_mat = sc_is_pure_removable(i);
                    if (!can_mat && i->op == IR_BUILTIN_OP && i->operand_count == 0) {
                        uint64_t tv = 0;
                        uint32_t tb = 0;
                        can_mat = sc_eval_type_query(m, f, i, ir_find_builtin(i->at.text), &tv, &tb);
                    }
                    if (can_mat) {
                        ScLat l = st.lat[res->id];
                        if (l.kind == LAT_INT) {
                            IrValue *lit = sc_emit_int(f, i, res->ty, l.bits, l.val);
                            if (lit) sc_repl_add(arena, &rl, res, lit);
                        }
                    }
                }
            }
            i = next;
        }
    }
    if (sc_repl_apply(f, arena, &rl)) {
        changed = true;
    }
    for (uint32_t k = 0; k < dead_side.count; k++) {
        ir_remove(dead_side.items[k]);
        changed = true;
    }

    /* Fold terminators whose outcome SCCP uniquely determined. */
    bool cfg_changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (bb->id >= st.bc || !st.bb_exec[bb->id]) continue;
        IrInst *t = bb->last;
        if (!t) continue;
        if (t->op == IR_COND_BR_OP && t->at.succ_count == 2 && t->operand_count >= 1) {
            ScLat cl = sc_sccp_get(&st, t->operands[0]);
            int taken = -1;
            if (cl.kind == LAT_INT && cl.bits == 1u) taken = (cl.val & 1u) ? 0 : 1;
            else if (sc_same_edge(t, &t->at.succs[0], &t->at.succs[1])) taken = 0;
            if (taken >= 0 && sc_rewrite_to_br(f, arena, t, (uint32_t)taken, NULL)) cfg_changed = true;
        } else if (t->op == IR_SWITCH_VALUE_OP && t->operand_count >= 1) {
            ScLat sl = sc_sccp_get(&st, t->operands[0]);
            if (sl.kind == LAT_INT) {
                uint64_t val = sl.val & sc_mask(sl.bits);
                uint32_t match = UINT32_MAX, def_idx = UINT32_MAX;
                for (uint32_t k = 0; k < t->at.case_count && k < t->at.succ_count; k++) {
                    const IrCase *c = &t->at.cases[k];
                    if (c->is_default) def_idx = k;
                    else if ((c->number & sc_mask(sl.bits)) == val) { match = k; break; }
                }
                if (match == UINT32_MAX) match = def_idx;
                if (match != UINT32_MAX && sc_rewrite_to_br(f, arena, t, match, NULL)) cfg_changed = true;
            }
        } else if (t->op == IR_SWITCH_ENUM_OP && t->operand_count >= 1) {
            IrValue *scr = t->operands[0];
            ScLat el = sc_sccp_get(&st, scr);
            if (el.kind == LAT_ENUM && el.tag && scr->own == IR_NONE) {
                uint32_t match = UINT32_MAX, def_idx = UINT32_MAX;
                for (uint32_t k = 0; k < t->at.case_count && k < t->at.succ_count; k++) {
                    const IrCase *c = &t->at.cases[k];
                    if (c->is_default) def_idx = k;
                    else if (c->decl == el.tag) { match = k; break; }
                }
                bool is_def = (match == UINT32_MAX && def_idx != UINT32_MAX);
                if (is_def) match = def_idx;
                if (match != UINT32_MAX) {
                    const IrSucc *s = &t->at.succs[match];
                    IrValue *payload = NULL;
                    bool ok = true;
                    if (s->block->params.count == s->count) {
                        payload = NULL;
                    } else if (s->block->params.count == s->count + 1u) {
                        if (is_def) {
                            payload = scr;
                        } else if (scr->def && scr->def->op == IR_ENUM_OP &&
                                   scr->def->at.decl == el.tag && scr->def->operand_count == 1 &&
                                   scr->def->operands[0]->own == IR_NONE &&
                                   scr->def->operands[0]->ty == s->block->params.items[0]->ty) {
                            payload = scr->def->operands[0];
                        } else {
                            ok = false;
                        }
                    } else {
                        ok = false;
                    }
                    if (ok && sc_rewrite_to_br(f, arena, t, match, payload)) cfg_changed = true;
                }
            }
        }
    }
    if (cfg_changed) {
        changed = true;
        ir_preds(f);
        (void)sc_remove_unreachable(m, f, arena);
    } else if (changed) {
        (void)sc_remove_unreachable(m, f, arena);
    }
    if (changed) (void)sc_dce_local(m, f, arena);
    return changed;
}

/* ---- Pass 2: Worklist InstCombine ---- */

typedef struct ScIC {
    ScFuncCache *cache;
    IrModule *m;
    IrFunc *f;
    Arena *arena;
    bool *pinned;
    uint32_t pinned_n;
    InstVec work;
    uint32_t visits;
    bool changed;
} ScIC;

static void sc_ic_push_users(ScIC *ic, const IrValue *v) {
    if (!v || !v->uses) return;
    for (uint32_t b = 0; b < ic->f->blocks.count; b++) {
        for (IrInst *i = ic->f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n] == v) {
                    *ONE_PUSH(ic->arena, &ic->work) = i;
                    break;
                }
            }
        }
    }
}

static void sc_ic_replace(ScIC *ic, IrInst *inst, IrValue *with) {
    if (!inst || inst->result_count != 1 || !with) return;
    IrValue *old = inst->results[0];
    if (old == with) return;
    if (old->id < ic->pinned_n && ic->pinned[old->id]) return;
    /* Replace all uses of `old` with `with` in place so worklist stays consistent. */
    for (uint32_t b = 0; b < ic->f->blocks.count; b++) {
        for (IrInst *u = ic->f->blocks.items[b]->first; u; u = u->next) {
            bool hit = false;
            for (uint32_t n = 0; n < u->operand_count; n++) {
                if (u->operands[n] == old) {
                    u->operands[n] = with;
                    old->uses--;
                    with->uses++;
                    hit = true;
                }
            }
            if (hit && u != inst) *ONE_PUSH(ic->arena, &ic->work) = u;
        }
    }
    if (old->uses == 0 && sc_is_pure_removable(inst)) {
        for (uint32_t n = 0; n < inst->operand_count; n++) {
            IrInst *def = inst->operands[n]->def;
            if (def && def->block && sc_is_pure_removable(def)) *ONE_PUSH(ic->arena, &ic->work) = def;
        }
        ir_remove(inst);
    }
    ic->changed = true;
    (void)sc_ic_push_users;
}

static bool sc_is_comm_int(IrBuiltin id) {
    return id == IR_BI_ADD || id == IR_BI_MUL || id == IR_BI_AND || id == IR_BI_OR || id == IR_BI_XOR;
}

static bool sc_is_not_pattern(const IrValue *v, IrValue **inner_out) {
    if (!v || !v->def || v->def->op != IR_BUILTIN_OP || v->def->operand_count != 2) return false;
    IrBuiltin id = ir_find_builtin(v->def->at.text);
    if (id != IR_BI_XOR) return false;
    uint32_t bits = 0;
    if (!sc_is_trivial_int(v, &bits)) return false;
    uint64_t all1 = sc_mask(bits);
    uint64_t c = 0;
    if (sc_get_int_const(v->def->operands[1], &c, NULL) && c == all1) {
        *inner_out = v->def->operands[0];
        return true;
    }
    if (sc_get_int_const(v->def->operands[0], &c, NULL) && c == all1) {
        *inner_out = v->def->operands[1];
        return true;
    }
    return false;
}

static bool sc_is_neg_pattern(const IrValue *v, IrValue **inner_out) {
    if (!v || !v->def || v->def->op != IR_BUILTIN_OP || v->def->operand_count != 2) return false;
    if (ir_find_builtin(v->def->at.text) != IR_BI_SUB) return false;
    uint64_t c = 0;
    if (sc_get_int_const(v->def->operands[0], &c, NULL) && c == 0) {
        *inner_out = v->def->operands[1];
        return true;
    }
    return false;
}

static uint32_t sc_fp_width(const IrValue *v) {
    if (!v || v->is_addr || v->own != IR_NONE || !ty_is(v->ty, TY_BUILTIN)) return 0;
    if (sv_eq_cstr(v->ty->as.builtin, "FPIEEE32")) return 32;
    if (sv_eq_cstr(v->ty->as.builtin, "FPIEEE64")) return 64;
    return 0;
}

static uint32_t sc_fp_integer_width(const IrValue *v) {
    const IrInst *d = v->def;
    if (!d || d->op != IR_BUILTIN_OP || d->operand_count != 1 || !sc_fp_width(v)) return 0;
    IrBuiltin id = ir_find_builtin(d->at.text);
    if (id != IR_BI_SI_TO_FP && id != IR_BI_UI_TO_FP) return 0;
    uint32_t width;
    return sc_is_trivial_int(d->operands[0], &width) ? width : 0;
}

static bool sc_fp_constant(const IrValue *v, uint64_t *raw) {
    uint32_t bits = sc_fp_width(v), cb;
    const IrInst *d = v->def;
    if (!bits || !d) return false;
    if (d->op == IR_FLOAT_LITERAL_OP) {
        *raw = d->at.number & sc_mask(bits);
        return true;
    }
    return d->op == IR_BUILTIN_OP && d->operand_count == 1 &&
           ir_find_builtin(d->at.text) == IR_BI_BITCAST &&
           sc_get_int_const(d->operands[0], raw, &cb) && cb == bits;
}

static bool sc_fp_bound(ScIC *ic, const IrValue *v, bool lower, unsigned *budget, uint64_t *bound);

/* Take the maximum over every incoming edge, including distinct arguments
 * from a single conditional branch. Cycles exhaust the shared budget. */
static bool sc_fp_join(ScIC *ic, const IrValue *v, bool lower, unsigned *budget, uint64_t *bound) {
    const IrInst *extract = v->def;
    const IrValue *arg = v;
    uint32_t field = 0;
    if (extract) {
        if (extract->op != IR_STRUCT_EXTRACT_OP || extract->operand_count != 1) return false;
        arg = extract->operands[0];
        if (arg->def) return false;
        const Dcl *d = ty_decl(arg->ty);
        DclList fields;
        if (!d || d->kind != DCL_STRUCT || !dcl_fields(ic->m->cx, d, &fields)) return false;
        while (field < fields.count && fields.items[field] != extract->at.decl) ++field;
        if (field == fields.count) return false;
    }
    IrBlock *bb = arg->block;
    if (!bb || bb == ic->f->blocks.items[0] || arg->is_addr) return false;
    if (!ic->cache->preds_valid) { ir_preds(ic->f); ic->cache->preds_valid = true; }
    if (!bb->preds.count || bb->preds.count > *budget) return false;
    uint32_t pos = 0;
    while (pos < bb->params.count && bb->params.items[pos] != arg) ++pos;
    if (pos == bb->params.count) return false;
    *bound = 0;
    for (uint32_t j = 0; j < bb->preds.count; ++j) {
        const IrInst *term = bb->preds.items[j]->last;
        if (!term || (term->op != IR_BR_OP && term->op != IR_COND_BR_OP)) return false;
        bool found = false;
        for (uint32_t k = 0; k < term->at.succ_count; ++k) {
            const IrSucc *s = &term->at.succs[k];
            if (s->block != bb) continue;
            if (s->count != bb->params.count) return false;
            const IrValue *x = term->operands[s->first + pos];
            if (extract) {
                const IrInst *ctor = x->def;
                if (x->ty != arg->ty || !ctor || ctor->op != IR_STRUCT_OP || field >= ctor->operand_count)
                    return false;
                x = ctor->operands[field];
            }
            uint64_t limit;
            if (x->ty != v->ty || !sc_fp_bound(ic, x, lower, budget, &limit)) return false;
            if (limit > *bound) *bound = limit;
            found = true;
        }
        if (!found) return false;
    }
    return true;
}

/* Adding (sign_mask | 1) to a floating encoding steps one unit
 * towards positive infinity. Require an integer conversion here:
 * decrementing the encoding of negative zero would yield a NaN. */
static bool sc_fp_positive_step(const IrValue *raw, const IrValue *step, uint32_t bits) {
    const IrInst *op = step->def;
    uint64_t one, shift;
    if (step->ty != raw->ty || !op || op->op != IR_BUILTIN_OP || op->operand_count != 2 ||
        ir_find_builtin(op->at.text) != IR_BI_OR ||
        !sc_get_int_const(op->operands[1], &one, NULL) || one != 1) return false;
    const IrInst *shr = op->operands[0]->def;
    return op->operands[0]->ty == raw->ty && shr && shr->op == IR_BUILTIN_OP &&
           shr->operand_count == 2 && ir_find_builtin(shr->at.text) == IR_BI_ASHR &&
           shr->operands[0] == raw && sc_get_int_const(shr->operands[1], &shift, NULL) &&
           shift == bits - 1;
}

/* A finite, inclusive upper bound on the magnitude bits. Magnitudes of
 * finite numbers have the same order as their unsigned encodings.
 * For a lower limit only the magnitudes of negative inputs matter. */
static bool sc_fp_bound(ScIC *ic, const IrValue *v, bool lower, unsigned *budget, uint64_t *bound) {
    uint32_t bits = sc_fp_width(v);
    if (!bits || !*budget) return false;
    --*budget;
    uint64_t bias = bits == 32 ? 127 : 1023;
    uint32_t frac = bits == 32 ? 23 : 52;
    uint64_t raw, inf = (2 * bias + 1) << frac;
    if (sc_fp_constant(v, &raw)) {
        *bound = raw & sc_mask(bits - 1);
        return *bound < inf;
    }
    const IrInst *d = v->def;
    if (!d || d->op == IR_STRUCT_EXTRACT_OP) return sc_fp_join(ic, v, lower, budget, bound);
    if (d->op != IR_BUILTIN_OP) return false;
    uint32_t width = sc_fp_integer_width(v);
    if (width) {
        bool sign = ir_find_builtin(d->at.text) == IR_BI_SI_TO_FP;
        *bound = lower && !sign ? 0 : (bias + width - sign) << frac;
        return true;
    }
    IrBuiltin id = ir_find_builtin(d->at.text);
    if (id == IR_BI_BITCAST && d->operand_count == 1) {
        const IrInst *op = d->operands[0]->def;
        uint32_t wb;
        if (!sc_is_trivial_int(d->operands[0], &wb) || wb != bits || !op ||
            op->op != IR_BUILTIN_OP || op->operand_count != 2) return false;
        IrBuiltin kind = ir_find_builtin(op->at.text);
        if (kind != IR_BI_AND && kind != IR_BI_ADD) return false;
        for (unsigned k = 0; k < 2; ++k) {
            const IrValue *word = op->operands[k];
            const IrInst *src = word->def;
            if (word->ty != d->operands[0]->ty || !src || src->op != IR_BUILTIN_OP ||
                src->operand_count != 1 || ir_find_builtin(src->at.text) != IR_BI_BITCAST ||
                src->operands[0]->ty != v->ty) continue;
            const IrValue *fp = src->operands[0];
            /* Clearing bits can only decrease the magnitude and cannot set the sign. */
            if (kind == IR_BI_AND) {
                if (sc_fp_bound(ic, fp, lower, budget, bound)) return true;
            } else if (sc_fp_integer_width(fp) && sc_fp_positive_step(word, op->operands[1 - k], bits) &&
                       sc_fp_bound(ic, fp, lower, budget, bound)) {
                if (!lower) ++*bound;
                return *bound < inf;
            }
        }
    }
    if (id != IR_BI_FMUL || d->operand_count != 2 || d->operands[0]->ty != v->ty ||
        d->operands[1]->ty != v->ty) return false;
    for (unsigned k = 0; k < 2; ++k) {
        if (!sc_fp_constant(d->operands[k], &raw)) continue;
        raw &= sc_mask(bits - 1);
        if (!raw || raw >= inf || (raw & sc_mask(frac))) continue;
        /* Check both signs for overflow, even for a lower limit. */
        if (!sc_fp_bound(ic, d->operands[1 - k], false, budget, bound)) return false;
        /* Scaling by a normal power of two preserves the significand
         * unless the product underflows. Round that bound up to the
         * smallest normal, and decline any possible overflow. */
        uint64_t unit = UINT64_C(1) << frac;
        if (*bound < unit) *bound = unit;
        uint64_t sum = *bound + raw;
        *bound = sum < (bias + 1) * unit ? unit : sum - bias * unit;
        return *bound < inf;
    }
    return false;
}

static bool sc_ic_try_cast(ScIC *ic, IrInst *i, IrBuiltin id) {
    if (i->operand_count != 1 || i->result_count != 1) return false;
    IrValue *res = i->results[0], *op0 = i->operands[0];
    uint32_t ab = 0, rb = 0;
    if (id == IR_BI_LIT_TO_FP && sc_fp_width(res) && op0->def && op0->def->op == IR_INTEGER_LITERAL_OP &&
        sv_eq_cstr(op0->def->at.text, "0") && ty_is(op0->ty, TY_BUILTIN) &&
        sv_eq_cstr(op0->ty->as.builtin, "IntLiteral") &&
        (res->id >= ic->pinned_n || !ic->pinned[res->id])) {
        IrAttrs at = {.ty = res->ty, .number = 0};
        IrInst *zero = ir_insert_before(i, IR_FLOAT_LITERAL_OP, NULL, 0, &at, NULL, 0);
        sc_ic_replace(ic, i, zero->results[0]);
        /* The general conversion can call a helper. Zero never does. */
        if (i->block && !res->uses) ir_remove(i);
        return true;
    }
    /* Reinterpreting a fixed-width value twice preserves every bit,
     * including signed zeros and the payload of a non-finite value. */
    if (id == IR_BI_BITCAST && op0->def && op0->def->op == IR_BUILTIN_OP &&
        op0->def->operand_count == 1 && ir_find_builtin(op0->def->at.text) == IR_BI_BITCAST &&
        op0->def->operands[0]->ty == res->ty && !op0->def->operands[0]->is_addr &&
        ((sc_is_trivial_int(res, &rb) && sc_fp_width(op0) == rb) ||
         (sc_is_trivial_int(op0, &ab) && sc_fp_width(res) == ab))) {
        sc_ic_replace(ic, i, op0->def->operands[0]);
        return true;
    }
    if (!sc_is_trivial_int(res, &rb) || !sc_is_trivial_int(op0, &ab)) return false;

    uint64_t c = 0;
    if (sc_get_int_const(op0, &c, NULL)) {
        uint64_t out = 0;
        switch (id) {
        case IR_BI_TRUNC: case IR_BI_TRUNC_OR:
        case IR_BI_ZEXT:  case IR_BI_ZEXT_OR:
            out = c & sc_mask(rb); break;
        case IR_BI_SEXT:  case IR_BI_SEXT_OR:
            out = (uint64_t)sc_sext(c, ab) & sc_mask(rb); break;
        case IR_BI_BITCAST:
            if (ab != rb) return false;
            out = c & sc_mask(rb); break;
        default: return false;
        }
        IrValue *lit = sc_emit_int(ic->f, i, res->ty, rb, out);
        if (lit) { sc_ic_replace(ic, i, lit); return true; }
        return false;
    }

    if (ab == rb && (id == IR_BI_TRUNC || id == IR_BI_TRUNC_OR ||
                     id == IR_BI_ZEXT  || id == IR_BI_ZEXT_OR  ||
                     id == IR_BI_SEXT  || id == IR_BI_SEXT_OR  ||
                     id == IR_BI_BITCAST)) {
        if (op0->ty == res->ty) {
            sc_ic_replace(ic, i, op0);
            return true;
        }
    }

    if (!op0->def || op0->def->op != IR_BUILTIN_OP || op0->def->operand_count != 1) return false;
    IrBuiltin inner = ir_find_builtin(op0->def->at.text);
    IrValue *x = op0->def->operands[0];
    uint32_t xb = 0;
    if (!sc_is_trivial_int(x, &xb)) return false;

    /* trunc(zext/sext/trunc(x)) */
    if (id == IR_BI_TRUNC || id == IR_BI_TRUNC_OR) {
        if (inner == IR_BI_ZEXT || inner == IR_BI_ZEXT_OR ||
            inner == IR_BI_SEXT || inner == IR_BI_SEXT_OR) {
            if (rb == xb && x->ty == res->ty) {
                sc_ic_replace(ic, i, x);
                return true;
            }
            if (rb < xb) {
                IrValue *t = sc_emit_conv_name(ic->f, i, "trunc", x->ty, res->ty, x);
                if (t) { sc_ic_replace(ic, i, t); return true; }
            } else if (rb > xb) {
                const char *stem = (inner == IR_BI_ZEXT || inner == IR_BI_ZEXT_OR) ? "zext" : "sext";
                IrValue *e = sc_emit_conv_name(ic->f, i, stem, x->ty, res->ty, x);
                if (e) { sc_ic_replace(ic, i, e); return true; }
            }
        } else if (inner == IR_BI_TRUNC || inner == IR_BI_TRUNC_OR) {
            IrValue *t = sc_emit_conv_name(ic->f, i, "trunc", x->ty, res->ty, x);
            if (t) { sc_ic_replace(ic, i, t); return true; }
        }
    }
    /* trunc(and(x, m)) -> trunc(x) when m covers all bits of res, or 0 when disjoint. */
    if ((id == IR_BI_TRUNC || id == IR_BI_TRUNC_OR) && op0->def->op == IR_BUILTIN_OP &&
        op0->def->operand_count == 2 && ir_find_builtin(op0->def->at.text) == IR_BI_AND) {
        uint64_t m = 0;
        if (sc_get_int_const(op0->def->operands[1], &m, NULL)) {
            uint64_t rmask = sc_mask(rb);
            if ((m & rmask) == rmask) {
                IrValue *t = sc_emit_conv_name(ic->f, i, "trunc", op0->def->operands[0]->ty, res->ty,
                                               op0->def->operands[0]);
                if (t) { sc_ic_replace(ic, i, t); return true; }
            }
            if ((m & rmask) == 0u) {
                IrValue *z = sc_emit_int(ic->f, i, res->ty, rb, 0);
                if (z) { sc_ic_replace(ic, i, z); return true; }
            }
        }
    }
    /* zext(zext(x)) -> zext(x) */
    if ((id == IR_BI_ZEXT || id == IR_BI_ZEXT_OR) &&
        (inner == IR_BI_ZEXT || inner == IR_BI_ZEXT_OR) && rb > ab && ab > xb) {
        IrValue *e = sc_emit_conv_name(ic->f, i, "zext", x->ty, res->ty, x);
        if (e) { sc_ic_replace(ic, i, e); return true; }
    }
    /* sext(sext(x)) -> sext(x), sext(zext(x)) -> zext(x) when ab > xb */
    if (id == IR_BI_SEXT || id == IR_BI_SEXT_OR) {
        if ((inner == IR_BI_SEXT || inner == IR_BI_SEXT_OR) && rb > ab && ab > xb) {
            IrValue *e = sc_emit_conv_name(ic->f, i, "sext", x->ty, res->ty, x);
            if (e) { sc_ic_replace(ic, i, e); return true; }
        }
        if ((inner == IR_BI_ZEXT || inner == IR_BI_ZEXT_OR) && rb > ab && ab > xb) {
            IrValue *e = sc_emit_conv_name(ic->f, i, "zext", x->ty, res->ty, x);
            if (e) { sc_ic_replace(ic, i, e); return true; }
        }
    }
    return false;
}

/* Converting an integer of at most 64 bits to a 32- or 64-bit float
 * yields either +0 or a finite normal value of magnitude at least one.
 * Rounding up to the next power of two is included in the upper bound. */
static bool sc_ic_exponent_cmp(ScIC *ic, IrInst *i, ScPred pred, uint32_t bits, uint64_t rhs) {
    const IrInst *mask = i->operands[0]->def;
    if ((bits != 32 && bits != 64) || !mask || mask->op != IR_BUILTIN_OP ||
        mask->operand_count != 2 || ir_find_builtin(mask->at.text) != IR_BI_AND) return false;
    uint64_t field, shift, bias = bits == 32 ? 127 : 1023;
    if (!sc_get_int_const(mask->operands[1], &field, NULL) || field != 2 * bias + 1) return false;
    const IrInst *shr = mask->operands[0]->def;
    if (!shr || shr->op != IR_BUILTIN_OP || shr->operand_count != 2 ||
        ir_find_builtin(shr->at.text) != IR_BI_LSHR ||
        !sc_get_int_const(shr->operands[1], &shift, NULL) || shift != (bits == 32 ? 23u : 52u))
        return false;
    IrValue *raw = shr->operands[0];
    const IrInst *cast = raw->def;
    if (raw->ty != i->operands[0]->ty || !cast || cast->op != IR_BUILTIN_OP ||
        cast->operand_count != 1 || ir_find_builtin(cast->at.text) != IR_BI_BITCAST ||
        sc_fp_width(cast->operands[0]) != bits) return false;
    uint32_t width = sc_fp_integer_width(cast->operands[0]);
    uint64_t low = bias, high = bias + width, z, lo, hi;
    if (!width) {
        unsigned budget = 16;
        uint64_t bound;
        if (!sc_fp_bound(ic, cast->operands[0], false, &budget, &bound)) return false;
        /* Other finite values can have any exponent down to zero.
         * A zero exponent need not imply a zero bit pattern. */
        low = 0;
        high = bound >> shift;
    }
    if ((pred == SC_P_EQ || pred == SC_P_NE) && rhs >= low && rhs <= high) return false;
    if (!sc_eval_cmp_pred(pred, 0, rhs, bits, &z) ||
        !sc_eval_cmp_pred(pred, low, rhs, bits, &lo) ||
        !sc_eval_cmp_pred(pred, high, rhs, bits, &hi) || lo != hi) return false;
    IrValue *value;
    const Ty *bit = i->results[0]->ty;
    if (z == lo) value = sc_emit_int(ic->f, i, bit, 1, z);
    else {
        IrValue *zero = sc_emit_int(ic->f, i, raw->ty, bits, 0);
        value = sc_emit_cmp_name(ic->f, i, z ? "cmp_eq" : "cmp_ne", raw->ty, bit, raw, zero);
    }
    if (!value) return false;
    sc_ic_replace(ic, i, value);
    return true;
}

/* Divisibility by a signed power of two depends only on the low bits.
 * The remainder itself can be negative. Keep other uses and MIN % -1 intact. */
static bool sc_ic_divisibility(ScIC *ic, IrInst *cmp, IrValue *v, uint32_t bits) {
    IrInst *rem = v->def;
    uint64_t d;
    if (v->uses != 1 || (v->id < ic->pinned_n && ic->pinned[v->id]) ||
        !rem || rem->op != IR_BUILTIN_OP || rem->operand_count != 2 || rem->result_count != 1 ||
        ir_find_builtin(rem->at.text) != IR_BI_SREM ||
        rem->operands[0]->ty != v->ty || rem->operands[1]->ty != v->ty ||
        !sc_get_int_const(rem->operands[1], &d, NULL)) return false;
    if (d >> (bits - 1u)) d = (0u - d) & sc_mask(bits);
    uint32_t shift;
    if (!sc_is_pow2(d, &shift) || !shift) return false;
    IrValue *mask = sc_emit_int(ic->f, rem, v->ty, bits, d - 1u);
    IrValue *low = mask ? sc_emit_bin_name(ic->f, rem, "and", v->ty, rem->operands[0], mask) : NULL;
    if (!low) return false;
    cmp->operands[0] = low;
    low->uses++;
    v->uses--;
    ir_remove(rem);
    ic->changed = true;
    return true;
}

static bool sc_ic_try_cmp(ScIC *ic, IrInst *i) {
    if (i->operand_count != 2 || i->result_count != 1) return false;
    IrValue *res = i->results[0], *op0 = i->operands[0], *op1 = i->operands[1];
    uint32_t rbits = 0, obits = 0;
    if (!sc_is_trivial_int(res, &rbits) || rbits != 1u) return false;
    if (!sc_is_trivial_int(op0, &obits) || op0->ty != op1->ty) return false;
    ScPred pred = sc_parse_cmp(i->at.text);
    if (pred == SC_P_NONE) return false;

    uint64_t a = 0, b = 0;
    bool ha = sc_get_int_const(op0, &a, NULL);
    bool hb = sc_get_int_const(op1, &b, NULL);
    if (ha && hb) {
        uint64_t out = 0;
        if (sc_eval_cmp_pred(pred, a, b, obits, &out)) {
            IrValue *lit = sc_emit_int(ic->f, i, res->ty, 1u, out);
            if (lit) { sc_ic_replace(ic, i, lit); return true; }
        }
        return false;
    }
    if (op0 == op1) {
        uint64_t out = 0;
        if (sc_eval_cmp_reflexive(pred, &out)) {
            IrValue *lit = sc_emit_int(ic->f, i, res->ty, 1u, out);
            if (lit) { sc_ic_replace(ic, i, lit); return true; }
        }
        return false;
    }
    /* Canonicalize constant to RHS. */
    if (ha && !hb) {
        ScPred sp = sc_swap_pred(pred);
        const char *pn = sc_pred_name(sp);
        if (pn) {
            IrValue *nv = sc_emit_cmp_name(ic->f, i, pn, op0->ty, res->ty, op1, op0);
            if (nv) { sc_ic_replace(ic, i, nv); return true; }
        }
    }
    if (hb && sc_ic_exponent_cmp(ic, i, pred, obits, b)) return true;
    if (hb && !b && (pred == SC_P_EQ || pred == SC_P_NE) &&
        sc_ic_divisibility(ic, i, op0, obits)) return true;
    /* Int1 comparisons. */
    if (obits == 1u && hb) {
        if ((pred == SC_P_EQ && b == 1u) || (pred == SC_P_NE && b == 0)) {
            sc_ic_replace(ic, i, op0);
            return true;
        }
        if ((pred == SC_P_EQ && b == 0) || (pred == SC_P_NE && b == 1u)) {
            if (op0->def && op0->def->op == IR_BUILTIN_OP && op0->def->operand_count == 2) {
                ScPred ip = sc_parse_cmp(op0->def->at.text);
                if (ip != SC_P_NONE) {
                    const char *inv = sc_pred_name(sc_inv_pred(ip));
                    if (inv) {
                        IrValue *nv = sc_emit_cmp_name(ic->f, i, inv, op0->def->operands[0]->ty, res->ty,
                                                       op0->def->operands[0], op0->def->operands[1]);
                        if (nv) { sc_ic_replace(ic, i, nv); return true; }
                    }
                }
            }
            IrValue *one = sc_emit_int(ic->f, i, res->ty, 1u, 1u);
            IrValue *nv = one ? sc_emit_bin_name(ic->f, i, "xor", res->ty, op0, one) : NULL;
            if (nv) { sc_ic_replace(ic, i, nv); return true; }
        }
    }
    /* cmp_eq/ne(zext_Int1(b), 0/1). */
    if ((pred == SC_P_EQ || pred == SC_P_NE) && hb && op0->def &&
        op0->def->op == IR_BUILTIN_OP && op0->def->operand_count == 1) {
        IrBuiltin cid = ir_find_builtin(op0->def->at.text);
        if (cid == IR_BI_ZEXT || cid == IR_BI_ZEXT_OR) {
            IrValue *bv = op0->def->operands[0];
            uint32_t bb = 0;
            if (sc_is_trivial_int(bv, &bb) && bb == 1u && bv->ty == res->ty) {
                if ((pred == SC_P_EQ && b == 1u) || (pred == SC_P_NE && b == 0)) {
                    sc_ic_replace(ic, i, bv);
                    return true;
                }
                if ((pred == SC_P_EQ && b == 0) || (pred == SC_P_NE && b == 1u)) {
                    IrValue *one = sc_emit_int(ic->f, i, res->ty, 1u, 1u);
                    IrValue *nv = one ? sc_emit_bin_name(ic->f, i, "xor", res->ty, bv, one) : NULL;
                    if (nv) { sc_ic_replace(ic, i, nv); return true; }
                }
                if (b > 1u) {
                    IrValue *lit = sc_emit_int(ic->f, i, res->ty, 1u, pred == SC_P_NE ? 1u : 0u);
                    if (lit) { sc_ic_replace(ic, i, lit); return true; }
                }
            }
        }
    }
    /* Impossible mask comparisons & add/sub/xor constant peeling. */
    if ((pred == SC_P_EQ || pred == SC_P_NE) && hb && op0->def &&
        op0->def->op == IR_BUILTIN_OP && op0->def->operand_count == 2) {
        IrBuiltin aid = ir_find_builtin(op0->def->at.text);
        uint64_t m = 0;
        uint64_t mask = sc_mask(obits);
        if (sc_get_int_const(op0->def->operands[1], &m, NULL)) {
            IrValue *x = op0->def->operands[0];
            if (aid == IR_BI_AND && (b & ~m) != 0) {
                IrValue *lit = sc_emit_int(ic->f, i, res->ty, 1u, pred == SC_P_NE ? 1u : 0u);
                if (lit) { sc_ic_replace(ic, i, lit); return true; }
            }
            if (aid == IR_BI_OR && (b & m) != m) {
                IrValue *lit = sc_emit_int(ic->f, i, res->ty, 1u, pred == SC_P_NE ? 1u : 0u);
                if (lit) { sc_ic_replace(ic, i, lit); return true; }
            }
            if (aid == IR_BI_ADD || aid == IR_BI_SUB || aid == IR_BI_XOR) {
                uint64_t nc = (aid == IR_BI_ADD) ? ((b - m) & mask) :
                              (aid == IR_BI_SUB) ? ((b + m) & mask) : (b ^ m);
                IrValue *cv = sc_emit_int(ic->f, i, op0->ty, obits, nc);
                IrValue *nv = cv ? sc_emit_cmp_name(ic->f, i, sc_pred_name(pred), op0->ty, res->ty, x, cv) : NULL;
                if (nv) { sc_ic_replace(ic, i, nv); return true; }
            }
        }
    }
    /* Range-proven comparisons against constant RHS for and(x, m) and zext(x). */
    if (hb && op0->def && op0->def->op == IR_BUILTIN_OP) {
        IrBuiltin oid = ir_find_builtin(op0->def->at.text);
        uint64_t umax = sc_mask(obits);
        bool have_umax = false;
        if (oid == IR_BI_AND && op0->def->operand_count == 2) {
            uint64_t m = 0;
            if (sc_get_int_const(op0->def->operands[1], &m, NULL)) {
                umax = m & sc_mask(obits);
                have_umax = true;
            }
        } else if ((oid == IR_BI_ZEXT || oid == IR_BI_ZEXT_OR) && op0->def->operand_count == 1) {
            uint32_t sb = 0;
            if (sc_is_trivial_int(op0->def->operands[0], &sb) && sb < obits) {
                umax = sc_mask(sb);
                have_umax = true;
            }
        }
        if (have_umax) {
            int ans = -1;
            int64_t smax_all = sc_smax_val(obits);
            if (pred == SC_P_ULT && umax < b) ans = 1;
            else if (pred == SC_P_UGE && umax < b) ans = 0;
            else if (pred == SC_P_ULE && umax <= b) ans = 1;
            else if (pred == SC_P_UGT && umax <= b) ans = 0;
            else if (umax <= (uint64_t)smax_all) {
                int64_t sb = sc_sext(b, obits);
                if (pred == SC_P_SLT && sb <= 0) ans = 0;
                else if (pred == SC_P_SGE && sb <= 0) ans = 1;
                else if (pred == SC_P_SLT && (int64_t)umax < sb) ans = 1;
                else if (pred == SC_P_SGE && (int64_t)umax < sb) ans = 0;
                else if (pred == SC_P_SLE && (int64_t)umax <= sb) ans = 1;
                else if (pred == SC_P_SGT && (int64_t)umax <= sb) ans = 0;
            }
            if (ans >= 0) {
                IrValue *lit = sc_emit_int(ic->f, i, res->ty, 1u, (uint64_t)ans);
                if (lit) { sc_ic_replace(ic, i, lit); return true; }
            }
        }
    }
    return false;
}

/* The bound includes both endpoints because rounding may
 * carry the largest integer up to the next power of two. Compare the
 * magnitude bits of the constant without evaluating it in the compiler. */
static bool sc_ic_bounded_fp(ScIC *ic, IrInst *i, IrBuiltin id) {
    uint32_t rb = 0;
    IrValue *res = i->results[0];
    if (i->operands[0]->ty != i->operands[1]->ty ||
        (res->id < ic->pinned_n && ic->pinned[res->id]) ||
        (id == IR_BI_FCMP && (!sc_is_trivial_int(res, &rb) || rb != 1))) return false;
    for (unsigned k = 0; k < 2; ++k) {
        IrValue *v = i->operands[k], *other = i->operands[1 - k];
        uint32_t bits = sc_fp_width(v);
        uint64_t c;
        if (!bits || !sc_fp_constant(other, &c)) continue;
        if (id == IR_BI_FADD) {
            /* The conversion cannot produce -0, NaN or a subnormal. */
            if (c || res->ty != v->ty || !sc_fp_integer_width(v)) return false;
            sc_ic_replace(ic, i, v);
            return true;
        }
        uint64_t bias = bits == 32 ? 127 : 1023;
        uint32_t fraction = bits == 32 ? 23 : 52;
        uint64_t mag = c & sc_mask(bits - 1), bound;
        unsigned budget = 16;
        if (mag > ((2 * bias + 1) << fraction) || !sc_fp_bound(ic, v, c >> (bits - 1), &budget, &bound) ||
            mag <= bound) continue;
        bool less = (k == 0) != (bool)(c >> (bits - 1)), result;
        StrView name = i->at.text;
        if (sv_starts_with_cstr(name, "fcmp_olt_") || sv_starts_with_cstr(name, "fcmp_ole_")) result = less;
        else if (sv_starts_with_cstr(name, "fcmp_ogt_") || sv_starts_with_cstr(name, "fcmp_oge_")) result = !less;
        else if (sv_starts_with_cstr(name, "fcmp_oeq_")) result = false;
        else if (sv_starts_with_cstr(name, "fcmp_one_")) result = true;
        else return false;
        IrValue *flag = sc_emit_int(ic->f, i, res->ty, 1, result);
        if (!flag) return false;
        sc_ic_replace(ic, i, flag);
        return true;
    }
    return false;
}

static bool sc_ic_try_bin(ScIC *ic, IrInst *i, IrBuiltin id) {
    if (i->operand_count != 2 || i->result_count != 1) return false;
    if (id == IR_BI_FADD || id == IR_BI_FCMP) return sc_ic_bounded_fp(ic, i, id);
    IrValue *res = i->results[0], *op0 = i->operands[0], *op1 = i->operands[1];
    uint32_t bits = 0, rbits = 0;
    if (!sc_is_trivial_int(op0, &bits) || op0->ty != op1->ty || !sc_is_trivial_int(res, &rbits)) return false;

    if (id == IR_BI_CMP) return sc_ic_try_cmp(ic, i);
    if (bits != rbits) return false;
    uint64_t mask = sc_mask(bits);
    uint64_t a = 0, b = 0;
    bool ha = sc_get_int_const(op0, &a, NULL);
    bool hb = sc_get_int_const(op1, &b, NULL);

    if (id == IR_BI_CTLZ || id == IR_BI_CTTZ || id == IR_BI_CTPOP) {
        if (!ha) return false;
        uint64_t ua = a & mask, out = 0;
        if (id == IR_BI_CTPOP) out = (uint64_t)__builtin_popcountll(ua);
        else if (id == IR_BI_CTLZ) out = ua ? (uint64_t)(__builtin_clzll(ua) - (int)(64u - bits)) : bits;
        else out = ua ? (uint64_t)__builtin_ctzll(ua) : bits;
        IrValue *lit = sc_emit_int(ic->f, i, res->ty, bits, out);
        if (lit) { sc_ic_replace(ic, i, lit); return true; }
        return false;
    }

    if (ha && hb) {
        uint64_t out = 0;
        if (!sc_eval_binary(id, a, b, bits, &out)) return false;
        IrValue *lit = sc_emit_int(ic->f, i, res->ty, bits, out);
        if (lit) { sc_ic_replace(ic, i, lit); return true; }
        return false;
    }

    /* Canonicalize constant to RHS for commutative binary ops. */
    if (sc_is_comm_int(id) && ha && !hb) {
        IrValue *tmp = i->operands[0];
        i->operands[0] = i->operands[1];
        i->operands[1] = tmp;
        op0 = i->operands[0];
        op1 = i->operands[1];
        ha = false; hb = true;
        b = a;
        ic->changed = true;
    }

    /* Basic algebraic identities. */
    switch (id) {
    case IR_BI_ADD:
        if (hb && b == 0) { sc_ic_replace(ic, i, op0); return true; }
        break;
    case IR_BI_SUB:
        if (hb && b == 0) { sc_ic_replace(ic, i, op0); return true; }
        if (op0 == op1) {
            IrValue *z = sc_emit_int(ic->f, i, res->ty, bits, 0);
            if (z) { sc_ic_replace(ic, i, z); return true; }
        }
        break;
    case IR_BI_MUL:
        if (hb && b == 0) {
            IrValue *z = sc_emit_int(ic->f, i, res->ty, bits, 0);
            if (z) { sc_ic_replace(ic, i, z); return true; }
        }
        if (hb && b == 1) { sc_ic_replace(ic, i, op0); return true; }
        if (hb) {
            uint32_t sh = 0;
            if (sc_is_pow2(b, &sh) && sh > 0 && sh < bits) {
                IrValue *sv = sc_emit_int(ic->f, i, res->ty, bits, sh);
                IrValue *nv = sv ? sc_emit_bin_name(ic->f, i, "shl", res->ty, op0, sv) : NULL;
                if (nv) { sc_ic_replace(ic, i, nv); return true; }
            }
        }
        break;
    case IR_BI_AND:
        if (hb && b == 0) {
            IrValue *z = sc_emit_int(ic->f, i, res->ty, bits, 0);
            if (z) { sc_ic_replace(ic, i, z); return true; }
        }
        if (hb && b == mask) { sc_ic_replace(ic, i, op0); return true; }
        if (op0 == op1) { sc_ic_replace(ic, i, op0); return true; }
        /* Redundant mask on zext or lshr: and(zext(x: a->b), m) -> zext(x) when m covers low a bits. */
        if (hb && op0->def && op0->def->op == IR_BUILTIN_OP) {
            IrBuiltin oid = ir_find_builtin(op0->def->at.text);
            if ((oid == IR_BI_ZEXT || oid == IR_BI_ZEXT_OR) && op0->def->operand_count == 1) {
                uint32_t sb = 0;
                if (sc_is_trivial_int(op0->def->operands[0], &sb) && sb < bits) {
                    uint64_t smask = sc_mask(sb);
                    if ((b & smask) == smask) { sc_ic_replace(ic, i, op0); return true; }
                    if ((b & smask) == 0u) {
                        IrValue *z = sc_emit_int(ic->f, i, res->ty, bits, 0);
                        if (z) { sc_ic_replace(ic, i, z); return true; }
                    }
                }
            } else if (oid == IR_BI_LSHR && op0->def->operand_count == 2) {
                uint64_t sh = 0;
                if (sc_get_int_const(op0->def->operands[1], &sh, NULL) && sh < bits) {
                    uint64_t rmask = mask >> sh;
                    if ((b & rmask) == rmask) { sc_ic_replace(ic, i, op0); return true; }
                }
            }
        }
        break;
    case IR_BI_OR:
        if (hb && b == 0) { sc_ic_replace(ic, i, op0); return true; }
        if (hb && b == mask) {
            IrValue *m = sc_emit_int(ic->f, i, res->ty, bits, mask);
            if (m) { sc_ic_replace(ic, i, m); return true; }
        }
        if (op0 == op1) { sc_ic_replace(ic, i, op0); return true; }
        break;
    case IR_BI_XOR:
        if (hb && b == 0) { sc_ic_replace(ic, i, op0); return true; }
        if (op0 == op1) {
            IrValue *z = sc_emit_int(ic->f, i, res->ty, bits, 0);
            if (z) { sc_ic_replace(ic, i, z); return true; }
        }
        /* xor_Int1(cmp_P(a, b), 1) -> cmp_invP(a, b). */
        if (bits == 1u && hb && b == 1u && op0->def && op0->def->op == IR_BUILTIN_OP &&
            op0->def->operand_count == 2) {
            ScPred p = sc_parse_cmp(op0->def->at.text);
            if (p != SC_P_NONE) {
                const char *inv = sc_pred_name(sc_inv_pred(p));
                if (inv) {
                    IrValue *nv = sc_emit_cmp_name(ic->f, i, inv, op0->def->operands[0]->ty, res->ty,
                                                   op0->def->operands[0], op0->def->operands[1]);
                    if (nv) { sc_ic_replace(ic, i, nv); return true; }
                }
            }
        }
        break;
    case IR_BI_SHL: case IR_BI_LSHR: case IR_BI_ASHR:
        if (hb && b == 0) { sc_ic_replace(ic, i, op0); return true; }
        break;
    case IR_BI_UDIV:
        if (hb && b == 1) { sc_ic_replace(ic, i, op0); return true; }
        if (hb) {
            uint32_t sh = 0;
            if (sc_is_pow2(b, &sh) && sh > 0 && sh < bits) {
                IrValue *sv = sc_emit_int(ic->f, i, res->ty, bits, sh);
                IrValue *nv = sv ? sc_emit_bin_name(ic->f, i, "lshr", res->ty, op0, sv) : NULL;
                if (nv) { sc_ic_replace(ic, i, nv); return true; }
            }
        }
        break;
    case IR_BI_UREM:
        if (hb && b == 1) {
            IrValue *z = sc_emit_int(ic->f, i, res->ty, bits, 0);
            if (z) { sc_ic_replace(ic, i, z); return true; }
        }
        if (hb) {
            uint32_t sh = 0;
            if (sc_is_pow2(b, &sh) && sh > 0 && sh < bits) {
                IrValue *mv = sc_emit_int(ic->f, i, res->ty, bits, b - 1u);
                IrValue *nv = mv ? sc_emit_bin_name(ic->f, i, "and", res->ty, op0, mv) : NULL;
                if (nv) { sc_ic_replace(ic, i, nv); return true; }
            }
        }
        break;
    case IR_BI_SDIV:
        if (hb && b == 1) { sc_ic_replace(ic, i, op0); return true; }
        break;
    case IR_BI_SREM:
        if (hb && b == 1) {
            IrValue *z = sc_emit_int(ic->f, i, res->ty, bits, 0);
            if (z) { sc_ic_replace(ic, i, z); return true; }
        }
        break;
    default:
        break;
    }

    /* Complement & negation identities: x & ~x = 0, x | ~x = -1, x ^ ~x = -1, ~~x = x, --x = x. */
    IrValue *inner = NULL;
    if (id == IR_BI_XOR && hb && b == mask && sc_is_not_pattern(op0, &inner)) {
        sc_ic_replace(ic, i, inner); return true;
    }
    if (id == IR_BI_SUB && ha && a == 0 && sc_is_neg_pattern(op1, &inner)) {
        sc_ic_replace(ic, i, inner); return true;
    }
    /* Two's-complement bitwise NOT: (-1) - x -> x ^ (-1) so codegen folds bic/orn/eon. */
    if (id == IR_BI_SUB && ha && a == mask && !hb) {
        IrValue *nv = sc_emit_bin_name(ic->f, i, "xor", res->ty, op1, op0);
        if (nv) { sc_ic_replace(ic, i, nv); return true; }
    }
    if (id == IR_BI_ADD && sc_is_neg_pattern(op1, &inner)) {
        IrValue *nv = sc_emit_bin_name(ic->f, i, "sub", res->ty, op0, inner);
        if (nv) { sc_ic_replace(ic, i, nv); return true; }
    }
    if ((id == IR_BI_AND || id == IR_BI_OR || id == IR_BI_XOR) &&
        ((sc_is_not_pattern(op0, &inner) && inner == op1) ||
         (sc_is_not_pattern(op1, &inner) && inner == op0))) {
        uint64_t val = (id == IR_BI_AND) ? 0 : mask;
        IrValue *lit = sc_emit_int(ic->f, i, res->ty, bits, val);
        if (lit) { sc_ic_replace(ic, i, lit); return true; }
    }

    /* Two-level associative constant folding & absorption / cancellation. */
    if (op0->def && op0->def->op == IR_BUILTIN_OP && op0->def->operand_count == 2) {
        IrBuiltin id0 = ir_find_builtin(op0->def->at.text);
        IrValue *x = op0->def->operands[0], *y = op0->def->operands[1];
        uint64_t c0 = 0;
        bool hc0 = sc_get_int_const(y, &c0, NULL);

        /* (x + c0) + c1, (x - c0) - c1, (x + c0) - c1, (x - c0) + c1 */
        if (hb && hc0 && (id == IR_BI_ADD || id == IR_BI_SUB) && (id0 == IR_BI_ADD || id0 == IR_BI_SUB)) {
            uint64_t nc = 0;
            if (id == IR_BI_ADD && id0 == IR_BI_ADD) nc = (c0 + b) & mask;
            else if (id == IR_BI_ADD && id0 == IR_BI_SUB) nc = (b - c0) & mask;
            else if (id == IR_BI_SUB && id0 == IR_BI_ADD) nc = (c0 - b) & mask;
            else nc = (0u - (c0 + b)) & mask;
            IrValue *cv = sc_emit_int(ic->f, i, res->ty, bits, nc);
            IrValue *nv = cv ? sc_emit_bin_name(ic->f, i, "add", res->ty, x, cv) : NULL;
            if (nv) { sc_ic_replace(ic, i, nv); return true; }
        }
        /* (x op c0) op c1 for mul, and, or, xor. */
        if (hb && hc0 && id == id0 && (id == IR_BI_MUL || id == IR_BI_AND || id == IR_BI_OR || id == IR_BI_XOR)) {
            uint64_t nc = 0;
            if (sc_eval_binary(id, c0, b, bits, &nc)) {
                const char *stem = id == IR_BI_MUL ? "mul" : id == IR_BI_AND ? "and" : id == IR_BI_OR ? "or" : "xor";
                IrValue *cv = sc_emit_int(ic->f, i, res->ty, bits, nc);
                IrValue *nv = cv ? sc_emit_bin_name(ic->f, i, stem, res->ty, x, cv) : NULL;
                if (nv) { sc_ic_replace(ic, i, nv); return true; }
            }
        }
        /* (x sh c0) sh c1 ONLY when c0 < bits && c1 < bits && c0 + c1 < bits. */
        if (hb && hc0 && id == id0 && (id == IR_BI_SHL || id == IR_BI_LSHR || id == IR_BI_ASHR)) {
            if (c0 < bits && b < bits && c0 + b < bits) {
                const char *stem = id == IR_BI_SHL ? "shl" : id == IR_BI_LSHR ? "lshr" : "ashr";
                IrValue *cv = sc_emit_int(ic->f, i, res->ty, bits, c0 + b);
                IrValue *nv = cv ? sc_emit_bin_name(ic->f, i, stem, res->ty, x, cv) : NULL;
                if (nv) { sc_ic_replace(ic, i, nv); return true; }
            }
        }
        /* (x << k) >>u k -> x & (mask >> k), (x >>u k) << k -> x & (mask << k). */
        if (hb && hc0 && b == c0 && b > 0 && b < bits) {
            if (id == IR_BI_LSHR && id0 == IR_BI_SHL) {
                IrValue *mv = sc_emit_int(ic->f, i, res->ty, bits, mask >> b);
                IrValue *nv = mv ? sc_emit_bin_name(ic->f, i, "and", res->ty, x, mv) : NULL;
                if (nv) { sc_ic_replace(ic, i, nv); return true; }
            }
            if (id == IR_BI_SHL && id0 == IR_BI_LSHR) {
                IrValue *mv = sc_emit_int(ic->f, i, res->ty, bits, (mask << b) & mask);
                IrValue *nv = mv ? sc_emit_bin_name(ic->f, i, "and", res->ty, x, mv) : NULL;
                if (nv) { sc_ic_replace(ic, i, nv); return true; }
            }
        }
        /* (x & m) << k == 0 when (m << k) == 0; (x & m) >>u k == 0 when (m >> k) == 0. */
        if (hb && hc0 && id0 == IR_BI_AND && b < bits) {
            if ((id == IR_BI_SHL && ((c0 << b) & mask) == 0) ||
                (id == IR_BI_LSHR && ((c0 & mask) >> b) == 0)) {
                IrValue *z = sc_emit_int(ic->f, i, res->ty, bits, 0);
                if (z) { sc_ic_replace(ic, i, z); return true; }
            }
        }
        /* Cancellation: (x + y) - y -> x, (x - y) + y -> x, (x ^ y) ^ y -> x. */
        if ((id == IR_BI_SUB && id0 == IR_BI_ADD && (y == op1 || x == op1))) {
            sc_ic_replace(ic, i, y == op1 ? x : y); return true;
        }
        if (id == IR_BI_ADD && id0 == IR_BI_SUB && y == op1) {
            sc_ic_replace(ic, i, x); return true;
        }
        if (id == IR_BI_XOR && id0 == IR_BI_XOR && (y == op1 || x == op1)) {
            sc_ic_replace(ic, i, y == op1 ? x : y); return true;
        }
        /* Absorption: (x | y) & x -> x, (x & y) | x -> x. */
        if (((id == IR_BI_AND && id0 == IR_BI_OR) || (id == IR_BI_OR && id0 == IR_BI_AND)) &&
            (x == op1 || y == op1)) {
            sc_ic_replace(ic, i, op1); return true;
        }
        if (hb && hc0 && id == IR_BI_OR && id0 == IR_BI_AND && (c0 & b) == c0) {
            IrValue *cv = sc_emit_int(ic->f, i, res->ty, bits, b);
            if (cv) { sc_ic_replace(ic, i, cv); return true; }
        }
        if (hb && hc0 && id == IR_BI_AND && id0 == IR_BI_OR && (c0 | b) == c0) {
            IrValue *cv = sc_emit_int(ic->f, i, res->ty, bits, b);
            if (cv) { sc_ic_replace(ic, i, cv); return true; }
        }
    }

    /* Additional bit-twiddling & boolean range folds. */
    if (bits == 1u && (id == IR_BI_AND || id == IR_BI_OR) &&
        op0->def && op0->def->op == IR_BUILTIN_OP && op0->def->operand_count == 2 &&
        op1->def && op1->def->op == IR_BUILTIN_OP && op1->def->operand_count == 2) {
        ScPred p0 = sc_parse_cmp(op0->def->at.text);
        ScPred p1 = sc_parse_cmp(op1->def->at.text);
        IrValue *x = op0->def->operands[0];
        uint32_t xb = 0;
        uint64_t c0 = 0, c1 = 0;
        if (p0 != SC_P_NONE && p1 != SC_P_NONE &&
            x == op1->def->operands[0] && sc_is_trivial_int(x, &xb) &&
            xb >= 8u && xb <= 64u &&
            sc_get_int_const(op0->def->operands[1], &c0, NULL) &&
            sc_get_int_const(op1->def->operands[1], &c1, NULL)) {
            uint64_t xm = sc_mask(xb);
            c0 &= xm; c1 &= xm;
            if (id == IR_BI_AND) {
                bool is_s = false, ok_pair = false;
                uint64_t lo = 0, hi = 0;
                if ((p0 == SC_P_UGE || p0 == SC_P_UGT) && (p1 == SC_P_ULE || p1 == SC_P_ULT)) {
                    if ((p0 == SC_P_UGT && c0 == xm) || (p1 == SC_P_ULT && c1 == 0u)) {
                        IrValue *z = sc_emit_int(ic->f, i, res->ty, 1u, 0u);
                        if (z) { sc_ic_replace(ic, i, z); return true; }
                    }
                    lo = (p0 == SC_P_UGT) ? (c0 + 1u) : c0;
                    hi = (p1 == SC_P_ULT) ? (c1 - 1u) : c1;
                    ok_pair = true;
                } else if ((p1 == SC_P_UGE || p1 == SC_P_UGT) && (p0 == SC_P_ULE || p0 == SC_P_ULT)) {
                    if ((p1 == SC_P_UGT && c1 == xm) || (p0 == SC_P_ULT && c0 == 0u)) {
                        IrValue *z = sc_emit_int(ic->f, i, res->ty, 1u, 0u);
                        if (z) { sc_ic_replace(ic, i, z); return true; }
                    }
                    lo = (p1 == SC_P_UGT) ? (c1 + 1u) : c1;
                    hi = (p0 == SC_P_ULT) ? (c0 - 1u) : c0;
                    ok_pair = true;
                } else if ((p0 == SC_P_SGE || p0 == SC_P_SGT) && (p1 == SC_P_SLE || p1 == SC_P_SLT)) {
                    int64_t smin = sc_smin_val(xb), smax = sc_smax_val(xb);
                    if ((p0 == SC_P_SGT && sc_sext(c0, xb) == smax) ||
                        (p1 == SC_P_SLT && sc_sext(c1, xb) == smin)) {
                        IrValue *z = sc_emit_int(ic->f, i, res->ty, 1u, 0u);
                        if (z) { sc_ic_replace(ic, i, z); return true; }
                    }
                    lo = (p0 == SC_P_SGT) ? ((c0 + 1u) & xm) : c0;
                    hi = (p1 == SC_P_SLT) ? ((c1 - 1u) & xm) : c1;
                    is_s = true; ok_pair = true;
                } else if ((p1 == SC_P_SGE || p1 == SC_P_SGT) && (p0 == SC_P_SLE || p0 == SC_P_SLT)) {
                    int64_t smin = sc_smin_val(xb), smax = sc_smax_val(xb);
                    if ((p1 == SC_P_SGT && sc_sext(c1, xb) == smax) ||
                        (p0 == SC_P_SLT && sc_sext(c0, xb) == smin)) {
                        IrValue *z = sc_emit_int(ic->f, i, res->ty, 1u, 0u);
                        if (z) { sc_ic_replace(ic, i, z); return true; }
                    }
                    lo = (p1 == SC_P_SGT) ? ((c1 + 1u) & xm) : c1;
                    hi = (p0 == SC_P_SLT) ? ((c0 - 1u) & xm) : c0;
                    is_s = true; ok_pair = true;
                }
                if (ok_pair) {
                    bool empty = is_s ? (sc_sext(hi, xb) < sc_sext(lo, xb)) : (hi < lo);
                    if (empty) {
                        IrValue *z = sc_emit_int(ic->f, i, res->ty, 1u, 0u);
                        if (z) { sc_ic_replace(ic, i, z); return true; }
                    } else if (lo == hi) {
                        IrValue *lv = sc_emit_int(ic->f, i, x->ty, xb, lo);
                        IrValue *nv = lv ? sc_emit_cmp_name(ic->f, i, "cmp_eq", x->ty, res->ty, x, lv) : NULL;
                        if (nv) { sc_ic_replace(ic, i, nv); return true; }
                    } else if (!is_s && lo == 0u) {
                        IrValue *hv = sc_emit_int(ic->f, i, x->ty, xb, hi);
                        IrValue *nv = hv ? sc_emit_cmp_name(ic->f, i, "cmp_ule", x->ty, res->ty, x, hv) : NULL;
                        if (nv) { sc_ic_replace(ic, i, nv); return true; }
                    } else if (!is_s && hi == xm) {
                        IrValue *lv = sc_emit_int(ic->f, i, x->ty, xb, lo);
                        IrValue *nv = lv ? sc_emit_cmp_name(ic->f, i, "cmp_uge", x->ty, res->ty, x, lv) : NULL;
                        if (nv) { sc_ic_replace(ic, i, nv); return true; }
                    } else if (is_s && sc_sext(lo, xb) == sc_smin_val(xb) && sc_sext(hi, xb) == sc_smax_val(xb)) {
                        IrValue *o = sc_emit_int(ic->f, i, res->ty, 1u, 1u);
                        if (o) { sc_ic_replace(ic, i, o); return true; }
                    } else if (is_s && sc_sext(lo, xb) == sc_smin_val(xb)) {
                        IrValue *hv = sc_emit_int(ic->f, i, x->ty, xb, hi);
                        IrValue *nv = hv ? sc_emit_cmp_name(ic->f, i, "cmp_sle", x->ty, res->ty, x, hv) : NULL;
                        if (nv) { sc_ic_replace(ic, i, nv); return true; }
                    } else if (is_s && sc_sext(hi, xb) == sc_smax_val(xb)) {
                        IrValue *lv = sc_emit_int(ic->f, i, x->ty, xb, lo);
                        IrValue *nv = lv ? sc_emit_cmp_name(ic->f, i, "cmp_sge", x->ty, res->ty, x, lv) : NULL;
                        if (nv) { sc_ic_replace(ic, i, nv); return true; }
                    } else {
                        uint64_t span = (hi - lo) & xm;
                        IrValue *lv = sc_emit_int(ic->f, i, x->ty, xb, lo);
                        IrValue *sv = sc_emit_int(ic->f, i, x->ty, xb, span);
                        IrValue *df = (lv && sv) ? sc_emit_bin_name(ic->f, i, "sub", x->ty, x, lv) : NULL;
                        IrValue *nv = df ? sc_emit_cmp_name(ic->f, i, "cmp_ule", x->ty, res->ty, df, sv) : NULL;
                        if (nv) { sc_ic_replace(ic, i, nv); return true; }
                    }
                }
            } else { /* id == IR_BI_OR */
                if (p0 == SC_P_EQ && p1 == SC_P_EQ) {
                    if (c0 == c1) { sc_ic_replace(ic, i, op0); return true; }
                    if (((c1 - c0) & xm) == 1u || ((c0 - c1) & xm) == 1u) {
                        uint64_t lo = (((c1 - c0) & xm) == 1u) ? c0 : c1;
                        IrValue *lv = sc_emit_int(ic->f, i, x->ty, xb, lo);
                        IrValue *one = sc_emit_int(ic->f, i, x->ty, xb, 1u);
                        IrValue *df = (lv && one) ? sc_emit_bin_name(ic->f, i, "sub", x->ty, x, lv) : NULL;
                        IrValue *nv = df ? sc_emit_cmp_name(ic->f, i, "cmp_ule", x->ty, res->ty, df, one) : NULL;
                        if (nv) { sc_ic_replace(ic, i, nv); return true; }
                    }
                }
                bool is_s = false, ok_pair = false;
                uint64_t lo = 0, hi = 0;
                if ((p0 == SC_P_ULT || p0 == SC_P_ULE) && (p1 == SC_P_UGT || p1 == SC_P_UGE)) {
                    if ((p0 == SC_P_ULE && c0 == xm) || (p1 == SC_P_UGE && c1 == 0u)) {
                        IrValue *o = sc_emit_int(ic->f, i, res->ty, 1u, 1u);
                        if (o) { sc_ic_replace(ic, i, o); return true; }
                    }
                    lo = (p0 == SC_P_ULE) ? (c0 + 1u) : c0;
                    hi = (p1 == SC_P_UGE) ? (c1 - 1u) : c1;
                    ok_pair = true;
                } else if ((p1 == SC_P_ULT || p1 == SC_P_ULE) && (p0 == SC_P_UGT || p0 == SC_P_UGE)) {
                    if ((p1 == SC_P_ULE && c1 == xm) || (p0 == SC_P_UGE && c0 == 0u)) {
                        IrValue *o = sc_emit_int(ic->f, i, res->ty, 1u, 1u);
                        if (o) { sc_ic_replace(ic, i, o); return true; }
                    }
                    lo = (p1 == SC_P_ULE) ? (c1 + 1u) : c1;
                    hi = (p0 == SC_P_UGE) ? (c0 - 1u) : c0;
                    ok_pair = true;
                } else if ((p0 == SC_P_SLT || p0 == SC_P_SLE) && (p1 == SC_P_SGT || p1 == SC_P_SGE)) {
                    int64_t smin = sc_smin_val(xb), smax = sc_smax_val(xb);
                    if ((p0 == SC_P_SLE && sc_sext(c0, xb) == smax) ||
                        (p1 == SC_P_SGE && sc_sext(c1, xb) == smin)) {
                        IrValue *o = sc_emit_int(ic->f, i, res->ty, 1u, 1u);
                        if (o) { sc_ic_replace(ic, i, o); return true; }
                    }
                    lo = (p0 == SC_P_SLE) ? ((c0 + 1u) & xm) : c0;
                    hi = (p1 == SC_P_SGE) ? ((c1 - 1u) & xm) : c1;
                    is_s = true; ok_pair = true;
                } else if ((p1 == SC_P_SLT || p1 == SC_P_SLE) && (p0 == SC_P_SGT || p0 == SC_P_SGE)) {
                    int64_t smin = sc_smin_val(xb), smax = sc_smax_val(xb);
                    if ((p1 == SC_P_SLE && sc_sext(c1, xb) == smax) ||
                        (p0 == SC_P_SGE && sc_sext(c0, xb) == smin)) {
                        IrValue *o = sc_emit_int(ic->f, i, res->ty, 1u, 1u);
                        if (o) { sc_ic_replace(ic, i, o); return true; }
                    }
                    lo = (p1 == SC_P_SLE) ? ((c1 + 1u) & xm) : c1;
                    hi = (p0 == SC_P_SGE) ? ((c0 - 1u) & xm) : c0;
                    is_s = true; ok_pair = true;
                }
                if (ok_pair) {
                    bool always = is_s ? (sc_sext(hi, xb) < sc_sext(lo, xb)) : (hi < lo);
                    if (always) {
                        IrValue *o = sc_emit_int(ic->f, i, res->ty, 1u, 1u);
                        if (o) { sc_ic_replace(ic, i, o); return true; }
                    } else if (lo == hi) {
                        IrValue *lv = sc_emit_int(ic->f, i, x->ty, xb, lo);
                        IrValue *nv = lv ? sc_emit_cmp_name(ic->f, i, "cmp_ne", x->ty, res->ty, x, lv) : NULL;
                        if (nv) { sc_ic_replace(ic, i, nv); return true; }
                    } else if (!is_s && lo == 0u) {
                        IrValue *hv = sc_emit_int(ic->f, i, x->ty, xb, hi);
                        IrValue *nv = hv ? sc_emit_cmp_name(ic->f, i, "cmp_ugt", x->ty, res->ty, x, hv) : NULL;
                        if (nv) { sc_ic_replace(ic, i, nv); return true; }
                    } else if (!is_s && hi == xm) {
                        IrValue *lv = sc_emit_int(ic->f, i, x->ty, xb, lo);
                        IrValue *nv = lv ? sc_emit_cmp_name(ic->f, i, "cmp_ult", x->ty, res->ty, x, lv) : NULL;
                        if (nv) { sc_ic_replace(ic, i, nv); return true; }
                    } else {
                        uint64_t span = (hi - lo) & xm;
                        IrValue *lv = sc_emit_int(ic->f, i, x->ty, xb, lo);
                        IrValue *sv = sc_emit_int(ic->f, i, x->ty, xb, span);
                        IrValue *df = (lv && sv) ? sc_emit_bin_name(ic->f, i, "sub", x->ty, x, lv) : NULL;
                        IrValue *nv = df ? sc_emit_cmp_name(ic->f, i, "cmp_ugt", x->ty, res->ty, df, sv) : NULL;
                        if (nv) { sc_ic_replace(ic, i, nv); return true; }
                    }
                }
            }
        }
    }

    /* Symmetric cancellation/absorption when inner binop is on RHS (op1). */
    if (op1->def && op1->def->op == IR_BUILTIN_OP && op1->def->operand_count == 2) {
        IrBuiltin id1 = ir_find_builtin(op1->def->at.text);
        IrValue *x1 = op1->def->operands[0], *y1 = op1->def->operands[1];
        if (id == IR_BI_XOR && id1 == IR_BI_XOR && (x1 == op0 || y1 == op0)) {
            sc_ic_replace(ic, i, x1 == op0 ? y1 : x1); return true;
        }
        if (id == IR_BI_SUB && id1 == IR_BI_SUB && x1 == op0) {
            sc_ic_replace(ic, i, y1); return true;
        }
        if (id == IR_BI_ADD && id1 == IR_BI_SUB && y1 == op0) {
            sc_ic_replace(ic, i, x1); return true;
        }
        if (((id == IR_BI_AND && id1 == IR_BI_OR) || (id == IR_BI_OR && id1 == IR_BI_AND)) &&
            (x1 == op0 || y1 == op0)) {
            sc_ic_replace(ic, i, op0); return true;
        }
    }

    /* Distributive constant-mask folds & xor(or, and) -> xor. */
    if (op0->def && op0->def->op == IR_BUILTIN_OP && op0->def->operand_count == 2 &&
        op1->def && op1->def->op == IR_BUILTIN_OP && op1->def->operand_count == 2) {
        IrBuiltin id0 = ir_find_builtin(op0->def->at.text);
        IrBuiltin id1 = ir_find_builtin(op1->def->at.text);
        IrValue *x0 = op0->def->operands[0], *y0 = op0->def->operands[1];
        IrValue *x1 = op1->def->operands[0], *y1 = op1->def->operands[1];
        if (id == IR_BI_XOR &&
            ((id0 == IR_BI_OR && id1 == IR_BI_AND) || (id0 == IR_BI_AND && id1 == IR_BI_OR)) &&
            ((x0 == x1 && y0 == y1) || (x0 == y1 && y0 == x1))) {
            IrValue *nv = sc_emit_bin_name(ic->f, i, "xor", res->ty, x0, y0);
            if (nv) { sc_ic_replace(ic, i, nv); return true; }
        }
        uint64_t k0 = 0, k1 = 0;
        if (x0 == x1 && sc_get_int_const(y0, &k0, NULL) && sc_get_int_const(y1, &k1, NULL)) {
            if ((id == IR_BI_OR || id == IR_BI_XOR) && id0 == IR_BI_AND && id1 == IR_BI_AND) {
                uint64_t nk = (id == IR_BI_OR ? (k0 | k1) : (k0 ^ k1)) & mask;
                IrValue *kv = sc_emit_int(ic->f, i, res->ty, bits, nk);
                IrValue *nv = kv ? sc_emit_bin_name(ic->f, i, "and", res->ty, x0, kv) : NULL;
                if (nv) { sc_ic_replace(ic, i, nv); return true; }
            }
            if (id == IR_BI_AND && id0 == IR_BI_OR && id1 == IR_BI_OR) {
                IrValue *kv = sc_emit_int(ic->f, i, res->ty, bits, (k0 & k1) & mask);
                IrValue *nv = kv ? sc_emit_bin_name(ic->f, i, "or", res->ty, x0, kv) : NULL;
                if (nv) { sc_ic_replace(ic, i, nv); return true; }
            }
        }
        /* Mux fold: (e & f) ^ (~e & g) -> ((f ^ g) & e) ^ g when ~e has single use. */
        if (id == IR_BI_XOR && id0 == IR_BI_AND && id1 == IR_BI_AND) {
            IrValue *e_v = NULL, *f_v = NULL, *g_v = NULL;
            if (x1->uses == 1u && sc_is_not_pattern(x1, &e_v) && (x0 == e_v || y0 == e_v)) {
                f_v = (x0 == e_v) ? y0 : x0; g_v = y1;
            } else if (y1->uses == 1u && sc_is_not_pattern(y1, &e_v) && (x0 == e_v || y0 == e_v)) {
                f_v = (x0 == e_v) ? y0 : x0; g_v = x1;
            } else if (x0->uses == 1u && sc_is_not_pattern(x0, &e_v) && (x1 == e_v || y1 == e_v)) {
                f_v = (x1 == e_v) ? y1 : x1; g_v = y0;
            } else if (y0->uses == 1u && sc_is_not_pattern(y0, &e_v) && (x1 == e_v || y1 == e_v)) {
                f_v = (x1 == e_v) ? y1 : x1; g_v = x0;
            }
            if (e_v && f_v && g_v && e_v != f_v && e_v != g_v) {
                IrValue *fg = sc_emit_bin_name(ic->f, i, "xor", res->ty, f_v, g_v);
                IrValue *m = fg ? sc_emit_bin_name(ic->f, i, "and", res->ty, fg, e_v) : NULL;
                IrValue *nv = m ? sc_emit_bin_name(ic->f, i, "xor", res->ty, m, g_v) : NULL;
                if (nv) { sc_ic_replace(ic, i, nv); return true; }
            }
        }
    }
    return false;
}

static bool sc_ic_try_extract(ScIC *ic, IrInst *i) {
    if (i->result_count != 1 || i->operand_count != 1) return false;
    IrValue *res = i->results[0];
    if (res->is_addr || res->own != IR_NONE) return false;
    IrValue *agg = i->operands[0];
    if (!agg->def) return false;
    IrInst *def = agg->def;

    if (i->op == IR_TUPLE_EXTRACT_OP) {
        if (def->op == IR_TUPLE_OP && i->at.index < def->operand_count) {
            IrValue *elem = def->operands[i->at.index];
            if (!elem->is_addr && elem->own == IR_NONE && elem->ty == res->ty) {
                sc_ic_replace(ic, i, elem);
                return true;
            }
        }
        /* tuple_extract(ov_builtin(a, b, r), 0) -> wrapping add/sub/mul(a, b). */
        if (def->op == IR_BUILTIN_OP && def->operand_count == 3) {
            IrBuiltin bid = ir_find_builtin(def->at.text);
            if (sc_is_ov_builtin(bid)) {
                uint32_t bits = 0;
                const Ty *int1_ty = NULL;
                if (sc_is_trivial_int(def->operands[0], &bits) &&
                    def->operands[0]->ty == def->operands[1]->ty &&
                    sc_is_overflow_tuple_ty(agg->ty, def->operands[0]->ty, &int1_ty)) {
                    uint64_t a = 0, b = 0;
                    bool ha = sc_get_int_const(def->operands[0], &a, NULL);
                    bool hb = sc_get_int_const(def->operands[1], &b, NULL);
                    if (ha && hb) {
                        uint64_t val = 0, ov = 0;
                        if (sc_eval_overflow(bid, a, b, bits, &val, &ov)) {
                            IrValue *lit = sc_emit_int(ic->f, i, res->ty, i->at.index == 0 ? bits : 1u,
                                                       i->at.index == 0 ? val : ov);
                            if (lit) { sc_ic_replace(ic, i, lit); return true; }
                        }
                    } else if (i->at.index == 0 && res->ty == def->operands[0]->ty) {
                        const char *stem = (bid == IR_BI_SADD_O || bid == IR_BI_UADD_O) ? "add" :
                                           (bid == IR_BI_SSUB_O || bid == IR_BI_USUB_O) ? "sub" : "mul";
                        IrValue *nv = sc_emit_bin_name(ic->f, i, stem, res->ty,
                                                       def->operands[0], def->operands[1]);
                        if (nv) { sc_ic_replace(ic, i, nv); return true; }
                    } else if (i->at.index == 1) {
                        bool no_ov = false;
                        if ((bid == IR_BI_SADD_O || bid == IR_BI_UADD_O) &&
                            ((ha && a == 0) || (hb && b == 0))) no_ov = true;
                        else if ((bid == IR_BI_SSUB_O || bid == IR_BI_USUB_O) &&
                                 ((hb && b == 0) || def->operands[0] == def->operands[1])) no_ov = true;
                        else if ((bid == IR_BI_SMUL_O || bid == IR_BI_UMUL_O) &&
                                 ((ha && (a == 0 || a == 1)) || (hb && (b == 0 || b == 1)))) no_ov = true;
                        if (no_ov) {
                            IrValue *z = sc_emit_int(ic->f, i, res->ty, 1u, 0);
                            if (z) { sc_ic_replace(ic, i, z); return true; }
                        }
                    }
                }
            }
        }
        return false;
    }

    if (i->op == IR_STRUCT_EXTRACT_OP && def->op == IR_STRUCT_OP && def->at.ty && i->at.decl) {
        const Dcl *decl = ty_decl(def->at.ty);
        DclList fields;
        if (decl && decl->kind == DCL_STRUCT && dcl_fields(ic->m->cx, decl, &fields) &&
            fields.count == def->operand_count) {
            for (uint32_t k = 0; k < fields.count; k++) {
                if (fields.items[k] != i->at.decl) continue;
                IrValue *fv = def->operands[k];
                if (!fv->is_addr && fv->own == IR_NONE && fv->ty == res->ty) {
                    sc_ic_replace(ic, i, fv);
                    return true;
                }
                return false;
            }
        }
    }

    if (i->op == IR_UNCHECKED_ENUM_DATA_OP && def->op == IR_ENUM_OP &&
        def->at.decl && def->at.decl == i->at.decl && def->operand_count == 1) {
        IrValue *pv = def->operands[0];
        if (!pv->is_addr && pv->own == IR_NONE && pv->ty == res->ty) {
            sc_ic_replace(ic, i, pv);
            return true;
        }
    }
    return false;
}

/* struct(struct_extract(s, f0), struct_extract(s, f1), ...) -> s
 * tuple(tuple_extract(t, 0), tuple_extract(t, 1), ...) -> t */
static bool sc_ic_try_reconstruct(ScIC *ic, IrInst *i) {
    if (i->result_count != 1 || i->operand_count == 0) return false;
    IrValue *res = i->results[0];
    if (res->is_addr || res->own != IR_NONE) return false;

    if (i->op == IR_TUPLE_OP) {
        IrValue *op0 = i->operands[0];
        if (!op0->def || op0->def->op != IR_TUPLE_EXTRACT_OP || op0->def->at.index != 0) return false;
        IrValue *base = op0->def->operands[0];
        if (base->is_addr || base->own != IR_NONE || base->ty != res->ty) return false;
        if (!base->ty || base->ty->kind != TY_TUPLE || base->ty->as.tuple.count != i->operand_count) return false;
        for (uint32_t k = 1; k < i->operand_count; k++) {
            IrInst *d = i->operands[k]->def;
            if (!d || d->op != IR_TUPLE_EXTRACT_OP || d->at.index != k || d->operands[0] != base) return false;
        }
        sc_ic_replace(ic, i, base);
        return true;
    }

    if (i->op == IR_STRUCT_OP && i->at.ty) {
        const Dcl *decl = ty_decl(i->at.ty);
        DclList fields;
        if (!decl || decl->kind != DCL_STRUCT || !dcl_fields(ic->m->cx, decl, &fields) ||
            fields.count != i->operand_count) return false;
        IrValue *base = NULL;
        for (uint32_t k = 0; k < fields.count; k++) {
            IrInst *d = i->operands[k]->def;
            if (!d || d->op != IR_STRUCT_EXTRACT_OP || d->at.decl != fields.items[k]) return false;
            if (k == 0) {
                base = d->operands[0];
                if (base->is_addr || base->own != IR_NONE || base->ty != res->ty) return false;
            } else if (d->operands[0] != base) {
                return false;
            }
        }
        if (base) { sc_ic_replace(ic, i, base); return true; }
    }
    return false;
}

static bool sc_ic_try_select_enum(ScIC *ic, IrInst *i) {
    if (i->op != IR_SELECT_ENUM_OP || i->result_count != 1 || i->operand_count < 2) return false;
    IrValue *res = i->results[0];
    if (res->is_addr || res->own != IR_NONE) return false;
    IrValue *scr = i->operands[0];

    /* Known enum constructor. */
    if (scr->def && scr->def->op == IR_ENUM_OP && scr->def->at.decl) {
        const Dcl *tag = scr->def->at.decl;
        IrValue *def_v = NULL;
        for (uint32_t k = 0; k < i->at.case_count && k + 1 < i->operand_count; k++) {
            const IrCase *c = &i->at.cases[k];
            if (c->is_default) def_v = i->operands[k + 1];
            else if (c->decl == tag) {
                IrValue *pick = i->operands[k + 1];
                if (!pick->is_addr && pick->own == IR_NONE && pick->ty == res->ty) {
                    sc_ic_replace(ic, i, pick);
                    return true;
                }
                return false;
            }
        }
        if (def_v && !def_v->is_addr && def_v->own == IR_NONE && def_v->ty == res->ty) {
            sc_ic_replace(ic, i, def_v);
            return true;
        }
        return false;
    }

    /* All arms identical trivial value. */
    IrValue *same = i->operands[1];
    if (same->is_addr || same->own != IR_NONE || same->ty != res->ty) return false;
    for (uint32_t k = 2; k < i->operand_count; k++) {
        if (i->operands[k] != same) return false;
    }
    sc_ic_replace(ic, i, same);
    return true;
}

static bool sc_vector_candidate(const IrFunc *c);

/* Several transparent layers around a vector argument can each cost
 * a full copy. Collapse the projection chain only when the vector
 * occupies every byte of the original argument. Keep projections
 * visible in inline candidates for loop and aggregate analysis. */
static void sc_ic_vector_inputs(ScIC *ic, IrInst *op) {
    const GenSig *gen = ic->f->generics;
    OneCx *cx = ic->m->cx;
    const Ty *result = op->results[0]->ty;
    if (!ty_is(result, TY_BUILTIN) || !sv_starts_with_cstr(result->as.builtin, "Vec") ||
        !cx || !cx->options || cx->options->optimize != ONE_LEVEL_SPEED || sc_keep_dbg(ic->m) ||
        op->block != ic->f->blocks.items[0] || ic->f->inlinable_ext || ic->f->is_transparent ||
        ic->f->linkage == IR_SHARED || ic->f->linkage == IR_PUBLIC_NON_ABI || sc_vector_candidate(ic->f)) return;
    for (uint32_t k = 0; k < op->operand_count; ++k) {
        IrValue *leaf = op->operands[k];
        if (!ty_is(leaf->ty, TY_BUILTIN) || !sv_starts_with_cstr(leaf->ty->as.builtin, "Vec") ||
            !leaf->def || leaf->def->op != IR_STRUCT_EXTRACT_OP || leaf->uses != 1 ||
            leaf->is_addr || leaf->own != IR_NONE) continue;
        const TlInfo *vec = tl_info(cx, leaf->ty, gen);
        if (!vec || !vec->fixed || !vec->is.known || !vec->is.trivial ||
            vec->size < 32 || vec->stride != vec->size) continue;
        IrValue *root = leaf;
        unsigned depth = 0;
        while (root->def && root->def->op == IR_STRUCT_EXTRACT_OP && root->uses == 1) {
            const IrInst *i = root->def;
            if (i->operand_count != 1 || (root->id < ic->pinned_n && ic->pinned[root->id])) break;
            IrValue *base = i->operands[0];
            const Ty *ty = base->ty;
            const Dcl *d = ty_decl(ty);
            DclList fields;
            if (base->is_addr || base->own != IR_NONE || !d || d->kind != DCL_STRUCT ||
                ty_is_dependent(ty) || !dcl_fields(cx, d, &fields) || fields.count != 1 ||
                fields.items[0] != i->at.decl || ty_of_member(cx, ty, i->at.decl, gen) != root->ty) break;
            const TlInfo *t = tl_info(cx, ty, gen);
            uint32_t offset;
            if (!t || !t->is.known || !t->fixed || !t->is.trivial || !t->is.copyable ||
                t->is.address_only || t->raw_layout || t->addressable || t->size != vec->size ||
                t->size != t->stride || !tl_field_offset(cx, ty, i->at.decl, 0, gen, &offset) || offset) break;
            root = base;
            ++depth;
        }
        if (depth < 2 || root->def || root->block != op->block) continue;
        IrAttrs at = {.ty = leaf->ty};
        IrInst *cast = ir_insert_before(leaf->def, IR_UNCHECKED_BITCAST_OP, &root, 1, &at, NULL, 0);
        op->operands[k] = cast->results[0];
        ++cast->results[0]->uses;
        --leaf->uses;
        *ONE_PUSH(ic->arena, &ic->work) = leaf->def;
        ic->changed = true;
    }
}

static bool sc_instcombine_pass(IrModule *m, IrFunc *f, Arena *arena, ScFuncCache *cache) {
    if (!f->blocks.count) return false;
    ScIC ic = {.cache = cache};
    ic.m = m;
    ic.f = f;
    ic.arena = arena;
    ic.pinned = sc_cache_pinned(m, f, arena, cache);
    ic.pinned_n = cache->pinned_n;

    uint32_t bc = 0;
    IrBlock *const *order = sc_cache_order(f, arena, cache, &bc);
    for (uint32_t b = 0; b < bc; b++) {
        for (IrInst *i = order[b]->first; i; i = i->next) {
            if (i->op == IR_BUILTIN_OP || i->op == IR_COND_FAIL_OP ||
                i->op == IR_TUPLE_EXTRACT_OP || i->op == IR_STRUCT_EXTRACT_OP ||
                i->op == IR_UNCHECKED_ENUM_DATA_OP || i->op == IR_TUPLE_OP ||
                i->op == IR_STRUCT_OP || i->op == IR_SELECT_ENUM_OP ||
                sc_dead_pure(i, ic.pinned, ic.pinned_n)) {
                *ONE_PUSH(arena, &ic.work) = i;
            }
        }
    }
    if (!ic.work.count) return false;

    while (ic.work.count && ic.visits < SC_INSTCOMBINE_LIMIT) {
        IrInst *i = ic.work.items[--ic.work.count];
        if (!i || !i->block) continue;
        ic.visits++;
        if (sc_dead_pure(i, ic.pinned, ic.pinned_n)) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                IrInst *def = i->operands[n]->def;
                if (def && def->block && sc_is_pure_removable(def)) *ONE_PUSH(arena, &ic.work) = def;
            }
            ir_remove(i);
            ic.changed = true;
            continue;
        }
        if (i->op == IR_COND_FAIL_OP && i->operand_count == 1) {
            uint64_t flag = 0;
            if (sc_get_int_const(i->operands[0], &flag, NULL) && flag == 0) {
                ir_remove(i);
                ic.changed = true;
            }
            continue;
        }
        if (i->op == IR_BUILTIN_OP && i->result_count == 1) {
            sc_ic_vector_inputs(&ic, i);
            IrBuiltin id = ir_find_builtin(i->at.text);
            if (i->operand_count == 0) {
                uint64_t tq_val = 0;
                uint32_t tq_bits = 0;
                if (sc_eval_type_query(m, f, i, id, &tq_val, &tq_bits)) {
                    IrValue *lit = sc_emit_int(f, i, i->results[0]->ty, tq_bits, tq_val);
                    if (lit) {
                        sc_ic_replace(&ic, i, lit);
                        if (i->block && i->results[0]->uses == 0) ir_remove(i);
                    }
                }
            } else if (i->operand_count == 1) (void)sc_ic_try_cast(&ic, i, id);
            else if (i->operand_count == 2) (void)sc_ic_try_bin(&ic, i, id);
            continue;
        }
        if (i->op == IR_TUPLE_EXTRACT_OP || i->op == IR_STRUCT_EXTRACT_OP ||
            i->op == IR_UNCHECKED_ENUM_DATA_OP) {
            (void)sc_ic_try_extract(&ic, i);
            continue;
        }
        if (i->op == IR_TUPLE_OP || i->op == IR_STRUCT_OP) {
            (void)sc_ic_try_reconstruct(&ic, i);
            continue;
        }
        if (i->op == IR_SELECT_ENUM_OP) {
            (void)sc_ic_try_select_enum(&ic, i);
            continue;
        }
    }
    if (ic.changed) (void)sc_dce_local(m, f, arena);
    return ic.changed;
}

/* ---- Pass 3: Reassociate (wrapping integer trees only) ---- */

typedef struct ScLeaf {
    IrValue *v;
    bool neg;        /* only used for add/sub trees */
    uint32_t rank;   /* smaller rank = earlier (params / outer blocks first) */
} ScLeaf;

static uint32_t sc_leaf_rank(const IrValue *v, const IrDom *dom) {
    const IrBlock *b = v->def ? v->def->block : v->block;
    uint32_t dpos = (b && b->id < dom->block_count && dom->size[b->id]) ? dom->first[b->id] : 0;
    return (dpos << 16) | (v->id & 0xFFFFu);
}

static int sc_leaf_cmp(const void *pa, const void *pb) {
    const ScLeaf *a = (const ScLeaf *)pa;
    const ScLeaf *b = (const ScLeaf *)pb;
    if (a->rank != b->rank) return a->rank < b->rank ? -1 : 1;
    if (a->neg != b->neg) return a->neg ? 1 : -1;
    return 0;
}

static void sc_collect_leaves(IrValue *v, IrBlock *bb, IrBuiltin tree_id, bool neg,
                              const IrDom *dom, ScLeaf *leaves, uint32_t *nleaves,
                              uint64_t *c_acc, bool *has_c, uint32_t *c_count,
                              uint32_t bits, bool *saw_internal) {
    uint64_t c = 0;
    if (sc_get_int_const(v, &c, NULL)) {
        uint64_t mask = sc_mask(bits);
        if (!*has_c) {
            *has_c = true;
            *c_acc = (tree_id == IR_BI_ADD && neg) ? ((0u - c) & mask) : (c & mask);
        } else {
            switch (tree_id) {
            case IR_BI_ADD: *c_acc = neg ? ((*c_acc - c) & mask) : ((*c_acc + c) & mask); break;
            case IR_BI_MUL: *c_acc = (*c_acc * c) & mask; break;
            case IR_BI_AND: *c_acc &= c; break;
            case IR_BI_OR:  *c_acc |= c; break;
            case IR_BI_XOR: *c_acc ^= c; break;
            default: break;
            }
        }
        (*c_count)++;
        return;
    }
    IrInst *d = v->def;
    if (d && d->block == bb && d->op == IR_BUILTIN_OP && d->operand_count == 2 &&
        v->uses == 1 && *nleaves < SC_REASSOC_MAX_LEAVES) {
        IrBuiltin did = ir_find_builtin(d->at.text);
        if (did == tree_id || (tree_id == IR_BI_ADD && did == IR_BI_SUB)) {
            *saw_internal = true;
            bool rneg = (did == IR_BI_SUB) ? !neg : neg;
            sc_collect_leaves(d->operands[0], bb, tree_id, neg, dom, leaves, nleaves,
                              c_acc, has_c, c_count, bits, saw_internal);
            sc_collect_leaves(d->operands[1], bb, tree_id, rneg, dom, leaves, nleaves,
                              c_acc, has_c, c_count, bits, saw_internal);
            return;
        }
    }
    if (*nleaves < SC_REASSOC_MAX_LEAVES) {
        leaves[(*nleaves)++] = (ScLeaf){.v = v, .neg = neg, .rank = sc_leaf_rank(v, dom)};
    }
}

static bool sc_reassoc_inst(IrFunc *f, Arena *arena, IrInst *root, const IrDom *dom,
                            const bool *pinned, uint32_t pinned_n) {
    if (!root || root->op != IR_BUILTIN_OP || root->operand_count != 2 || root->result_count != 1) return false;
    IrValue *res = root->results[0];
    uint32_t bits = 0;
    if (!sc_is_trivial_int(res, &bits) || (res->id < pinned_n && pinned[res->id])) return false;
    if (root->operands[0]->ty != res->ty || root->operands[1]->ty != res->ty) return false;

    IrBuiltin id = ir_find_builtin(root->at.text);
    IrBuiltin tree_id = (id == IR_BI_SUB) ? IR_BI_ADD : id;
    if (tree_id != IR_BI_ADD && tree_id != IR_BI_MUL &&
        tree_id != IR_BI_AND && tree_id != IR_BI_OR  && tree_id != IR_BI_XOR) {
        return false;
    }

    ScLeaf leaves[SC_REASSOC_MAX_LEAVES];
    uint32_t nleaves = 0, c_count = 0;
    uint64_t c_acc = 0;
    bool has_c = false, saw_internal = false;
    uint64_t mask = sc_mask(bits);

    sc_collect_leaves(root->operands[0], root->block, tree_id, false, dom, leaves, &nleaves,
                      &c_acc, &has_c, &c_count, bits, &saw_internal);
    sc_collect_leaves(root->operands[1], root->block, tree_id, (id == IR_BI_SUB), dom, leaves, &nleaves,
                      &c_acc, &has_c, &c_count, bits, &saw_internal);

    /* Bail if we didn't flatten at least one inner node or overflowed the leaf cap. */
    if (!saw_internal || nleaves >= SC_REASSOC_MAX_LEAVES) return false;

    /* Only rebuild if flattening actually merges >=2 constants, cancels/dedups leaves,
     * or hits an absorbing constant. */
    bool shrunk = (c_count >= 2);
    if (tree_id == IR_BI_ADD) {
        for (uint32_t i = 0; i < nleaves; i++) {
            if (!leaves[i].v) continue;
            for (uint32_t j = i + 1; j < nleaves; j++) {
                if (leaves[j].v == leaves[i].v && leaves[j].neg != leaves[i].neg) {
                    leaves[i].v = NULL;
                    leaves[j].v = NULL;
                    shrunk = true;
                    break;
                }
            }
        }
    } else if (tree_id == IR_BI_AND || tree_id == IR_BI_OR) {
        if (has_c && ((tree_id == IR_BI_AND && c_acc == 0) || (tree_id == IR_BI_OR && c_acc == mask))) {
            shrunk = true;
            nleaves = 0;
        }
        for (uint32_t i = 0; i < nleaves; i++) {
            if (!leaves[i].v) continue;
            for (uint32_t j = i + 1; j < nleaves; j++) {
                if (leaves[j].v == leaves[i].v) { leaves[j].v = NULL; shrunk = true; }
            }
        }
    } else if (tree_id == IR_BI_XOR) {
        for (uint32_t i = 0; i < nleaves; i++) {
            if (!leaves[i].v) continue;
            for (uint32_t j = i + 1; j < nleaves; j++) {
                if (leaves[j].v == leaves[i].v) {
                    leaves[i].v = NULL;
                    leaves[j].v = NULL;
                    shrunk = true;
                    break;
                }
            }
        }
    } else if (tree_id == IR_BI_MUL && has_c && c_acc == 0) {
        shrunk = true;
        nleaves = 0;
    }

    if (!shrunk) return false;

    ScLeaf kept[SC_REASSOC_MAX_LEAVES];
    uint32_t nk = 0;
    for (uint32_t i = 0; i < nleaves; i++) {
        if (leaves[i].v) kept[nk++] = leaves[i];
    }
    if (nk > 1) qsort(kept, nk, sizeof kept[0], sc_leaf_cmp);

    uint64_t identity = (tree_id == IR_BI_MUL) ? 1u : (tree_id == IR_BI_AND) ? mask : 0;
    bool keep_c = has_c && (nk == 0 || (c_acc & mask) != identity);

    const char *stem = tree_id == IR_BI_ADD ? "add" :
                       tree_id == IR_BI_MUL ? "mul" :
                       tree_id == IR_BI_AND ? "and" :
                       tree_id == IR_BI_OR  ? "or"  : "xor";

    IrValue *acc = NULL;
    uint32_t start = 0;
    if (nk > 0 && !kept[0].neg) {
        acc = kept[0].v;
        start = 1;
    } else if (tree_id == IR_BI_ADD && nk > 0) {
        /* Start with first positive term if available, else 0. */
        uint32_t pos = UINT32_MAX;
        for (uint32_t i = 0; i < nk; i++) {
            if (!kept[i].neg) { pos = i; break; }
        }
        if (pos != UINT32_MAX) {
            ScLeaf tmp = kept[0];
            kept[0] = kept[pos];
            kept[pos] = tmp;
            acc = kept[0].v;
            start = 1;
        } else {
            acc = sc_emit_int(f, root, res->ty, bits, keep_c ? c_acc : 0);
            keep_c = false;
            start = 0;
        }
    } else if (keep_c) {
        acc = sc_emit_int(f, root, res->ty, bits, c_acc);
        keep_c = false;
    } else {
        acc = sc_emit_int(f, root, res->ty, bits, identity);
    }
    if (!acc) return false;

    for (uint32_t i = start; i < nk; i++) {
        if (tree_id == IR_BI_ADD && kept[i].neg) {
            acc = sc_emit_bin_name(f, root, "sub", res->ty, acc, kept[i].v);
        } else {
            acc = sc_emit_bin_name(f, root, stem, res->ty, acc, kept[i].v);
        }
        if (!acc) return false;
    }
    if (keep_c) {
        IrValue *cv = sc_emit_int(f, root, res->ty, bits, c_acc);
        acc = cv ? sc_emit_bin_name(f, root, stem, res->ty, acc, cv) : NULL;
        if (!acc) return false;
    }

    IrValue **by = ONE_NEW_N(arena, IrValue *, f->value_count);
    by[res->id] = acc;
    ir_replace_uses(f, by);
    return true;
}

static bool sc_reassociate_pass(IrModule *m, IrFunc *f, Arena *arena, ScFuncCache *cache) {
    if (!f->blocks.count || !f->value_count) return false;
    IrDom *dom = sc_cache_dom(f, arena, cache);
    bool *pinned = sc_cache_pinned(m, f, arena, cache);
    uint32_t pn = cache->pinned_n;
    bool changed = false;

    uint32_t bc = 0;
    IrBlock *const *order = sc_cache_order(f, arena, cache, &bc);
    for (uint32_t b = 0; b < bc; b++) {
        InstVec cands = {0};
        for (IrInst *i = order[b]->first; i; i = i->next) {
            if (i->op == IR_BUILTIN_OP && i->operand_count == 2 && i->result_count == 1) {
                IrBuiltin id = ir_find_builtin(i->at.text);
                if (id == IR_BI_ADD || id == IR_BI_SUB || id == IR_BI_MUL ||
                    id == IR_BI_AND || id == IR_BI_OR  || id == IR_BI_XOR) {
                    *ONE_PUSH(arena, &cands) = i;
                }
            }
        }
        for (uint32_t k = cands.count; k > 0; k--) {
            IrInst *i = cands.items[k - 1];
            if (!i->block || !i->results[0]->uses) continue;
            if (sc_reassoc_inst(f, arena, i, dom, pinned, pn)) changed = true;
        }
    }
    if (changed) (void)sc_dce_local(m, f, arena);
    return changed;
}

/* ---- Pass 4: Dominator-Tree GVN / CSE + Pure-Load CSE ---- */

typedef struct ScGvnEntry {
    const IrInst *inst;
    IrValue *val;
    uint64_t hash;
    uint32_t op0_id;
    uint32_t op1_id;
    uint32_t epoch;     /* used for pure loads; 0 for pure expressions */
    bool is_load;
} ScGvnEntry;

static bool sc_is_borrow_derived(const IrValue *v) {
    for (int d = 0; d < 12 && v && v->def; d++) {
        IrOp op = v->def->op;
        if (op == IR_LOAD_BORROW_OP || op == IR_BEGIN_BORROW_OP ||
            op == IR_STORE_BORROW_OP || op == IR_BEGIN_ACCESS_OP) return true;
        if (op == IR_STRUCT_ELEMENT_ADDR_OP || op == IR_TUPLE_ELEMENT_ADDR_OP ||
            op == IR_REF_ELEMENT_ADDR_OP || op == IR_INDEX_ADDR_OP ||
            op == IR_POINTER_TO_ADDRESS_OP || op == IR_ADDRESS_TO_POINTER_OP ||
            op == IR_INDEX_RAW_POINTER_OP || op == IR_UNCHECKED_ADDR_CAST_OP) {
            if (v->def->operand_count >= 1) { v = v->def->operands[0]; continue; }
        }
        break;
    }
    return false;
}

static bool sc_gvn_eligible(const IrInst *i, bool has_load_borrow, bool *is_load_out) {
    (void)has_load_borrow;
    *is_load_out = false;
    if (!i || i->result_count != 1) return false;
    const IrValue *res = i->results[0];
    if (res->own != IR_NONE) return false;

    if (i->op == IR_LOAD_OP && i->operand_count == 1 && (i->at.flags & IR_F_TRIVIAL) &&
        !res->is_addr && !sc_is_borrow_derived(i->operands[0])) {
        *is_load_out = true;
        return true;
    }
    if (res->is_addr) {
        switch (i->op) {
        case IR_STRUCT_ELEMENT_ADDR_OP:
        case IR_TUPLE_ELEMENT_ADDR_OP:
        case IR_REF_ELEMENT_ADDR_OP:
        case IR_INDEX_ADDR_OP:
        case IR_POINTER_TO_ADDRESS_OP:
        case IR_UNCHECKED_ADDR_CAST_OP:
            return i->operand_count >= 1 && !sc_is_borrow_derived(i->operands[0]);
        default:
            return false;
        }
    }
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_STRING_LITERAL_OP:
    case IR_METATYPE_OP:
    case IR_FUNCTION_REF_OP:
        return i->operand_count == 0;
    case IR_BUILTIN_OP: {
        IrBuiltin id = ir_find_builtin(i->at.text);
        if (id == IR_BI_BRIDGE_BITS) return i->operand_count == 1;
        /* Trapping div/rem IS safe to GVN across dominance: if the dominating one
         * didn't trap, the dominated identical one cannot trap either! */
        return sc_is_pure_int_builtin(id) || sc_is_trapping_builtin(id) ||
               id == IR_BI_FADD || id == IR_BI_FSUB || id == IR_BI_FMUL || id == IR_BI_FDIV ||
               id == IR_BI_FNEG || id == IR_BI_FCMP || id == IR_BI_FPEXT || id == IR_BI_FPTRUNC ||
               id == IR_BI_SI_TO_FP || id == IR_BI_UI_TO_FP || id == IR_BI_FP_ABS ||
               id == IR_BI_FP_SQRT || id == IR_BI_FP_COPYSIGN ||
               id == IR_BI_FP_MINNUM || id == IR_BI_FP_MAXNUM ||
               id == IR_BI_PTR_TO_INT || id == IR_BI_INT_TO_PTR;
    }
    case IR_STRUCT_OP:
    case IR_TUPLE_OP:
    case IR_ENUM_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_UNCHECKED_ENUM_DATA_OP:
    case IR_SELECT_ENUM_OP:
    case IR_UNCHECKED_BITCAST_OP:
    case IR_VALUE_CAST_OP:
    case IR_INDEX_RAW_POINTER_OP:
    case IR_ADDRESS_TO_POINTER_OP:
    case IR_POINTER_TO_ADDRESS_OP:
        for (uint32_t k = 0; k < i->operand_count; k++) {
            if (i->operands[k]->own != IR_NONE) return false;
        }
        return true;
    default:
        return false;
    }
}

static bool sc_gvn_commutes(const IrInst *i) {
    if (i->op != IR_BUILTIN_OP || i->operand_count != 2) return false;
    IrBuiltin id = ir_find_builtin(i->at.text);
    if (sc_is_comm_int(id)) return true;
    if (id == IR_BI_CMP) {
        ScPred p = sc_parse_cmp(i->at.text);
        return p == SC_P_EQ || p == SC_P_NE;
    }
    return false;
}

static bool sc_may_clobber_mem(const IrInst *i) {
    if (ir_may_call(i) || ir_may_suspend(i) || ir_may_yield(i)) return true;
    switch (i->op) {
    case IR_LOAD_OP:
    case IR_LOAD_BORROW_OP:
    case IR_ALLOC_STACK_OP:
    case IR_DEALLOC_STACK_OP:
    case IR_BEGIN_ACCESS_OP:
    case IR_END_ACCESS_OP:
    case IR_BEGIN_BORROW_OP:
    case IR_END_BORROW_OP:
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_STRING_LITERAL_OP:
    case IR_FUNCTION_REF_OP:
    case IR_METATYPE_OP:
    case IR_STRUCT_OP:
    case IR_TUPLE_OP:
    case IR_ENUM_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_DESTRUCTURE_STRUCT_OP:
    case IR_DESTRUCTURE_TUPLE_OP:
    case IR_UNCHECKED_ENUM_DATA_OP:
    case IR_SELECT_ENUM_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_TUPLE_ELEMENT_ADDR_OP:
    case IR_REF_ELEMENT_ADDR_OP:
    case IR_INDEX_ADDR_OP:
    case IR_INDEX_RAW_POINTER_OP:
    case IR_ADDRESS_TO_POINTER_OP:
    case IR_POINTER_TO_ADDRESS_OP:
    case IR_UNCHECKED_BITCAST_OP:
    case IR_VALUE_CAST_OP:
    case IR_COND_FAIL_OP:
    case IR_DEBUG_VALUE_OP:
    case IR_FIX_LIFETIME_OP:
    case IR_BR_OP:
    case IR_COND_BR_OP:
    case IR_SWITCH_VALUE_OP:
    case IR_SWITCH_ENUM_OP:
    case IR_RETURN_OP:
    case IR_UNREACHABLE_OP:
        return false;
    case IR_BUILTIN_OP:
        return (ir_effects_builtin(i) &
                (IR_EFF_WRITE_MEM | IR_EFF_BARRIER | IR_EFF_RELEASE |
                 IR_EFF_MAY_CALL | IR_EFF_UNKNOWN)) != 0;
    default:
        return true;
    }
}

static IrValue *sc_vn_lookup(IrValue *v, IrValue *const *vn, uint32_t vc) {
    for (uint32_t steps = 0; steps < 32 && v && v->id < vc && vn[v->id] && vn[v->id] != v; steps++) {
        v = vn[v->id];
    }
    return v;
}

static bool sc_reload_boundary(const IrInst *i) {
    if (i->op == IR_LOAD_OP) return i->at.flags & IR_F_TAKE;
    if (i->op == IR_DEALLOC_STACK_OP) {
        const IrValue *slot = i->operands[0];
        return !slot->def || slot->def->op != IR_ALLOC_STACK_OP || slot->uses != 1;
    }
    if (i->op == IR_END_ACCESS_OP) {
        IrInst *begin = i->operands[0]->def;
        return !begin || begin->op != IR_BEGIN_ACCESS_OP || (begin->at.flags & IR_F_DYNAMIC);
    }
    return false;
}

static IrInst *sc_element_index(IrValue *addr) {
    IrInst *i = addr->def;
    if (!i) return NULL;
    if (i->op == IR_INDEX_ADDR_OP) return i;
    if (i->op != IR_POINTER_TO_ADDRESS_OP) return NULL;
    i = i->operands[0]->def;
    return i && i->op == IR_INDEX_RAW_POINTER_OP ? i : NULL;
}

/* After strength reduction the offsets are bytes. Require an integral
 * element step so distinct addresses cannot partially overlap. */
static bool sc_element_step(const IrInst *i, uint32_t stride) {
    if (i->op == IR_INDEX_ADDR_OP || stride == 1) return true;
    IrInst *scale = i->operands[1]->def;
    uint64_t shift;
    return scale && scale->op == IR_BUILTIN_OP && scale->operand_count == 2 &&
           sv_eq_cstr(scale->at.text, "shl_Int64") &&
           sc_get_int_const(scale->operands[1], &shift, NULL) &&
           shift < 32 && (1u << shift) == stride;
}

/* A store kills the current load epoch, but we still know the value
 * written at its exact address. Account for a pair of exchanged elements
 * too: same-base indices are disjoint or identical at a power-of-two
 * stride. In the identical case the two source values must agree. */
static IrValue *sc_indexed_reload(IrFunc *f, IrInst *load, IrInst *last, IrInst *first,
                                  IrValue *const *vn, uint32_t vc) {
    if (load->at.flags & IR_F_TAKE) return NULL;
    IrValue *addr = sc_vn_lookup(load->operands[0], vn, vc);
    IrInst *lhs = sc_element_index(addr);
    if (!lhs) return NULL;
    IrValue *other = sc_vn_lookup(last->operands[1], vn, vc);
    IrValue *x = sc_vn_lookup(last->operands[0], vn, vc);
    if (x->ty != addr->ty || x->ty != load->results[0]->ty || x->own != IR_NONE || x->is_addr)
        return NULL;
    if (addr == other) return x;
    if (!first || sc_vn_lookup(first->operands[1], vn, vc) != addr) return NULL;
    IrInst *rhs = sc_element_index(other);
    if (!rhs || lhs->op != rhs->op ||
        sc_vn_lookup(lhs->operands[0], vn, vc) != sc_vn_lookup(rhs->operands[0], vn, vc)) return NULL;
    IrValue *y = sc_vn_lookup(first->operands[0], vn, vc);
    IrInst *a = x->def, *b = y->def;
    if (!a || !b || a == b || a->op != IR_LOAD_OP || b->op != IR_LOAD_OP ||
        a->block != load->block || b->block != load->block ||
        !(a->at.flags & b->at.flags & IR_F_TRIVIAL) || ((a->at.flags | b->at.flags) & IR_F_TAKE) ||
        y->ty != x->ty || y->own != IR_NONE || y->is_addr ||
        sc_vn_lookup(a->operands[0], vn, vc) != addr ||
        sc_vn_lookup(b->operands[0], vn, vc) != other) return NULL;
    const TlInfo *t = tl_info(f->module->cx, addr->ty, f->generics);
    if (!t || !t->fixed || !t->is.known || !t->is.trivial || t->addressable || t->is.address_only ||
        !t->size || t->size != t->stride || (t->stride & (t->stride - 1))) return NULL;
    if (!sc_element_step(lhs, t->stride) || !sc_element_step(rhs, t->stride)) return NULL;
    /* Both source loads must observe the state before either store.
     * Bounds checks remain at their original positions. */
    unsigned left = 2, budget = 64;
    for (IrInst *i = first->prev; i && budget--; i = i->prev) {
        if (sc_may_clobber_mem(i) || sc_reload_boundary(i)) break;
        if ((i == a || i == b) && !--left) return y;
    }
    return NULL;
}

/* Copies and borrows preserve the bits of the references in an aggregate.
 * Number only the resulting integer. Keep the original ownership scopes
 * and stop at any memory read, even a second read of the same address. */
typedef struct {
    const IrValue *base;
    const IrInst *path[12];
    unsigned count;
} ScRefPath;

static void sc_ref_path(const IrValue *v, ScRefPath *p) {
    p->count = 0;
    for (unsigned k = 0; k < sizeof p->path / sizeof p->path[0] && v->def; ++k) {
        const IrInst *i = v->def;
        if (i->operand_count != 1 || v->is_addr || i->operands[0]->is_addr) break;
        if (i->op == IR_STRUCT_EXTRACT_OP || i->op == IR_TUPLE_EXTRACT_OP)
            p->path[p->count++] = i;
        else if ((i->op != IR_COPY_VALUE_OP && i->op != IR_BEGIN_BORROW_OP) ||
                 i->operands[0]->ty != v->ty) break;
        v = i->operands[0];
    }
    p->base = v;
}

static bool sc_ref_bits(const IrInst *i) {
    return i->op == IR_BUILTIN_OP && i->operand_count == 1 &&
           ir_find_builtin(i->at.text) == IR_BI_BRIDGE_BITS;
}

static uint64_t sc_gvn_hash(const IrInst *i, IrValue *const *vn, uint32_t vc,
                            uint32_t epoch, uint32_t *op0_out, uint32_t *op1_out) {
    uint64_t h = sc_mix64((uint64_t)i->op, (uint64_t)(uintptr_t)i->results[0]->ty);
    h = sc_mix64(h, (uint64_t)(i->at.flags & ~IR_F_IMPLICIT));
    h = sc_mix64(h, (uint64_t)i->at.index);
    h = sc_mix64(h, i->at.number);
    h = sc_mix64(h, (uint64_t)(uintptr_t)i->at.ty);
    h = sc_mix64(h, (uint64_t)(uintptr_t)i->at.decl);
    h = sc_mix64(h, (uint64_t)(uintptr_t)i->at.func);
    h = sc_mix64(h, (uint64_t)(uintptr_t)i->at.global);
    h = sc_mix64(h, (uint64_t)(uintptr_t)i->at.sig);
    h = sc_mix64(h, (uint64_t)epoch);
    if (i->at.text.len) h = sc_hash_sv(h, i->at.text);
    for (uint32_t k = 0; k < i->at.case_count; k++) {
        h = sc_mix64(h, (uint64_t)(uintptr_t)i->at.cases[k].decl);
        h = sc_mix64(h, i->at.cases[k].number);
        h = sc_mix64(h, i->at.cases[k].is_default ? 1u : 0u);
    }
    uint32_t o0 = 0, o1 = 0;
    if (sc_ref_bits(i)) {
        ScRefPath p;
        sc_ref_path(i->operands[0], &p);
        h = sc_mix64(h, p.base->id);
        for (unsigned k = 0; k < p.count; ++k) {
            h = sc_mix64(h, (uintptr_t)p.path[k]->at.decl);
            h = sc_mix64(h, p.path[k]->at.index);
        }
    } else if (i->operand_count == 2 && sc_gvn_commutes(i)) {
        uint32_t a = sc_vn_lookup(i->operands[0], vn, vc)->id;
        uint32_t b = sc_vn_lookup(i->operands[1], vn, vc)->id;
        if (a > b) { uint32_t tmp = a; a = b; b = tmp; }
        o0 = a; o1 = b;
        h = sc_mix64(sc_mix64(h, a), b);
    } else {
        for (uint32_t k = 0; k < i->operand_count; k++) {
            uint32_t oid = sc_vn_lookup(i->operands[k], vn, vc)->id;
            if (k == 0) o0 = oid;
            if (k == 1) o1 = oid;
            h = sc_mix64(h, oid);
        }
    }
    *op0_out = o0;
    *op1_out = o1;
    return h;
}

static bool sc_gvn_same(const ScGvnEntry *e, const IrInst *i, IrValue *const *vn, uint32_t vc,
                        uint32_t epoch, uint32_t o0, uint32_t o1) {
    const IrInst *a = e->inst;
    if (a->op != i->op || a->operand_count != i->operand_count) return false;
    if (e->epoch != epoch) return false;
    if (a->results[0]->ty != i->results[0]->ty) return false;
    if ((a->at.flags & ~IR_F_IMPLICIT) != (i->at.flags & ~IR_F_IMPLICIT) ||
        a->at.index != i->at.index || a->at.number != i->at.number) return false;
    if (a->at.ty != i->at.ty || a->at.decl != i->at.decl || a->at.func != i->at.func ||
        a->at.global != i->at.global || a->at.sig != i->at.sig) return false;
    if (!sc_sv_same(a->at.text, i->at.text)) return false;
    if (a->at.case_count != i->at.case_count) return false;
    for (uint32_t k = 0; k < a->at.case_count; k++) {
        if (a->at.cases[k].decl != i->at.cases[k].decl ||
            a->at.cases[k].number != i->at.cases[k].number ||
            a->at.cases[k].is_default != i->at.cases[k].is_default) return false;
    }
    if (sc_ref_bits(i)) {
        ScRefPath x, y;
        sc_ref_path(a->operands[0], &x);
        sc_ref_path(i->operands[0], &y);
        if (x.base != y.base || x.count != y.count) return false;
        for (unsigned k = 0; k < x.count; ++k) {
            const IrInst *l = x.path[k], *r = y.path[k];
            if (l->op != r->op || l->at.decl != r->at.decl || l->at.index != r->at.index) return false;
        }
        return true;
    }
    if (i->operand_count == 2 && sc_gvn_commutes(i)) {
        return e->op0_id == o0 && e->op1_id == o1;
    }
    for (uint32_t k = 0; k < i->operand_count; k++) {
        if (sc_vn_lookup(a->operands[k], vn, vc)->id != sc_vn_lookup(i->operands[k], vn, vc)->id) return false;
    }
    return true;
}

typedef struct ScGvnFrame {
    uint32_t block_id;
    uint32_t undo_top;
    uint32_t next_child;
    uint32_t mem_epoch;
    bool entered;
} ScGvnFrame;

static bool sc_gvn_pass(IrModule *m, IrFunc *f, Arena *arena, ScFuncCache *cache,
                        bool has_load_borrow, uint32_t elig_count) {
    if (!f->blocks.count || !f->value_count || elig_count < 2u) return false;
    if (!sc_cache_domtree(f, arena, cache)) return false;
    ScDomTree dt = cache->dt;
    IrBlock **bmap = sc_cache_bmap(f, arena, cache);
    bool *pinned = sc_cache_pinned(m, f, arena, cache);
    uint32_t vc = f->value_count;

    uint32_t cap = sc_next_pow2(elig_count * 2u + 16u);
    uint32_t mask = cap - 1u;
    ScGvnEntry *ht = ONE_NEW_N(arena, ScGvnEntry, cap);
    uint32_t *undo = ONE_NEW_N(arena, uint32_t, cap);
    uint32_t undo_top = 0;

    IrValue **vn = ONE_NEW_N(arena, IrValue *, vc);
    IrValue **by = ONE_NEW_N(arena, IrValue *, vc);
    InstVec dead = {0};
    bool any = false;

    ScGvnFrame *stk = ONE_NEW_N(arena, ScGvnFrame, dt.block_count + 1);
    uint32_t depth = 0;
    stk[depth++] = (ScGvnFrame){
        .block_id = f->blocks.items[0]->id,
        .undo_top = 0,
        .next_child = dt.first_child[f->blocks.items[0]->id],
        .mem_epoch = 1u,
        .entered = false,
    };
    uint32_t next_epoch = 2u;

    while (depth) {
        ScGvnFrame *fr = &stk[depth - 1];
        if (!fr->entered) {
            fr->entered = true;
            fr->undo_top = undo_top;
            IrBlock *bb = sc_block_by_id(f, fr->block_id, bmap);
            uint32_t cur_epoch = (bb && bb->preds.count == 1) ? fr->mem_epoch : next_epoch++;
            if (bb) {
                IrInst *last_store = NULL, *prev_store = NULL;
                for (IrInst *i = bb->first; i; i = i->next) {
                    bool is_load = false;
                    if (sc_gvn_eligible(i, has_load_borrow, &is_load)) {
                        IrValue *res = i->results[0];
                        if (is_load && last_store && !pinned[res->id]) {
                            IrValue *value = sc_indexed_reload(f, i, last_store, prev_store, vn, vc);
                            if (value) {
                                vn[res->id] = by[res->id] = value;
                                *ONE_PUSH(arena, &dead) = i;
                                any = true;
                                continue;
                            }
                        }
                        uint32_t o0 = 0, o1 = 0;
                        uint32_t ep = is_load ? cur_epoch : 0;
                        uint64_t h = sc_gvn_hash(i, vn, vc, ep, &o0, &o1);
                        uint32_t slot = (uint32_t)h & mask;
                        bool found = false;
                        while (ht[slot].inst) {
                            if (ht[slot].hash == h && sc_gvn_same(&ht[slot], i, vn, vc, ep, o0, o1)) {
                                IrValue *rep = ht[slot].val;
                                if (rep != res && !pinned[res->id]) {
                                    vn[res->id] = rep;
                                    by[res->id] = rep;
                                    *ONE_PUSH(arena, &dead) = i;
                                    any = true;
                                }
                                found = true;
                                break;
                            }
                            slot = (slot + 1u) & mask;
                        }
                        if (!found && undo_top + 1 < cap / 2u) {
                            ht[slot] = (ScGvnEntry){
                                .inst = i, .val = res, .hash = h,
                                .op0_id = o0, .op1_id = o1,
                                .epoch = ep, .is_load = is_load,
                            };
                            undo[undo_top++] = slot;
                        }
                    }
                    if (sc_may_clobber_mem(i)) {
                        cur_epoch = next_epoch++;
                        prev_store = last_store;
                        last_store = i->op == IR_STORE_OP && (i->at.flags & IR_F_TRIVIAL) ? i : NULL;
                    } else if (last_store && sc_reload_boundary(i)) {
                        prev_store = last_store = NULL;
                    }
                }
            }
            fr->mem_epoch = cur_epoch;
        }
        if (fr->next_child != UINT32_MAX) {
            uint32_t cid = fr->next_child;
            fr->next_child = dt.next_sib[cid];
            stk[depth++] = (ScGvnFrame){
                .block_id = cid,
                .undo_top = undo_top,
                .next_child = dt.first_child[cid],
                .mem_epoch = fr->mem_epoch,
                .entered = false,
            };
        } else {
            while (undo_top > fr->undo_top) {
                ht[undo[--undo_top]].inst = NULL;
            }
            depth--;
        }
    }

    if (any) {
        ir_replace_uses(f, by);
        for (uint32_t k = 0; k < dead.count; k++) {
            IrInst *di = dead.items[k];
            if (!di->block) continue;
            if (di->result_count && di->results[0]->uses != 0) continue;
            ir_remove(di);
        }
        (void)sc_dce_local(m, f, arena);
    }
    return any;
}

/* ---- Pass 5: Correlated Value Propagation / Constraint Elimination (CVP) ---- */

typedef struct ScRange {
    uint32_t bits;
    int64_t smin, smax;
    uint64_t umin, umax;
} ScRange;

static ScRange sc_range_full(uint32_t bits) {
    return (ScRange){
        .bits = bits,
        .smin = sc_smin_val(bits),
        .smax = sc_smax_val(bits),
        .umin = 0,
        .umax = sc_mask(bits),
    };
}

static bool sc_range_empty(ScRange r) {
    return r.smin > r.smax || r.umin > r.umax;
}

static ScRange sc_range_intersect(ScRange a, ScRange b) {
    ScRange r = a;
    if (b.smin > r.smin) r.smin = b.smin;
    if (b.smax < r.smax) r.smax = b.smax;
    if (b.umin > r.umin) r.umin = b.umin;
    if (b.umax < r.umax) r.umax = b.umax;
    if (!sc_range_empty(r)) {
        if (r.smin >= 0) {
            if ((uint64_t)r.smin > r.umin) r.umin = (uint64_t)r.smin;
            if ((uint64_t)r.smax < r.umax) r.umax = (uint64_t)r.smax;
        }
        if (r.umax <= (uint64_t)sc_smax_val(r.bits)) {
            if ((int64_t)r.umin > r.smin) r.smin = (int64_t)r.umin;
            if ((int64_t)r.umax < r.smax) r.smax = (int64_t)r.umax;
        }
    }
    return r;
}

static bool sc_range_eval_cmp(ScPred p, ScRange a, ScRange b, int *res_out) {
    /* No integer range is available for a raw pointer. Its zero-initialized
     * bounds do not mean that it is equal to every other pointer. */
    if (!a.bits || a.bits != b.bits || sc_range_empty(a) || sc_range_empty(b)) return false;
    switch (p) {
    case SC_P_SLT:
        if (a.smax < b.smin) { *res_out = 1; return true; }
        if (a.smin >= b.smax) { *res_out = 0; return true; }
        return false;
    case SC_P_SLE:
        if (a.smax <= b.smin) { *res_out = 1; return true; }
        if (a.smin > b.smax) { *res_out = 0; return true; }
        return false;
    case SC_P_SGT:
        if (a.smin > b.smax) { *res_out = 1; return true; }
        if (a.smax <= b.smin) { *res_out = 0; return true; }
        return false;
    case SC_P_SGE:
        if (a.smin >= b.smax) { *res_out = 1; return true; }
        if (a.smax < b.smin) { *res_out = 0; return true; }
        return false;
    case SC_P_ULT:
        if (a.umax < b.umin) { *res_out = 1; return true; }
        if (a.umin >= b.umax) { *res_out = 0; return true; }
        return false;
    case SC_P_ULE:
        if (a.umax <= b.umin) { *res_out = 1; return true; }
        if (a.umin > b.umax) { *res_out = 0; return true; }
        return false;
    case SC_P_UGT:
        if (a.umin > b.umax) { *res_out = 1; return true; }
        if (a.umax <= b.umin) { *res_out = 0; return true; }
        return false;
    case SC_P_UGE:
        if (a.umin >= b.umax) { *res_out = 1; return true; }
        if (a.umax < b.umin) { *res_out = 0; return true; }
        return false;
    case SC_P_EQ:
        if (a.umin == a.umax && b.umin == b.umax && a.umin == b.umin) { *res_out = 1; return true; }
        if (a.smax < b.smin || a.smin > b.smax || a.umax < b.umin || a.umin > b.umax) { *res_out = 0; return true; }
        return false;
    case SC_P_NE:
        if (a.umin == a.umax && b.umin == b.umax && a.umin == b.umin) { *res_out = 0; return true; }
        if (a.smax < b.smin || a.smin > b.smax || a.umax < b.umin || a.umin > b.umax) { *res_out = 1; return true; }
        return false;
    default:
        return false;
    }
}

static ScRange sc_range_union(ScRange a, ScRange b) {
    if (sc_range_empty(a)) return b;
    if (sc_range_empty(b)) return a;
    return (ScRange){
        .bits = a.bits,
        .smin = a.smin < b.smin ? a.smin : b.smin,
        .smax = a.smax > b.smax ? a.smax : b.smax,
        .umin = a.umin < b.umin ? a.umin : b.umin,
        .umax = a.umax > b.umax ? a.umax : b.umax,
    };
}

static bool sc_range_is_full(ScRange r) {
    return r.smin <= sc_smin_val(r.bits) && r.smax >= sc_smax_val(r.bits) &&
           r.umin == 0 && r.umax >= sc_mask(r.bits);
}

static ScRange sc_range_sync(ScRange r) {
    if (sc_range_empty(r)) return r;
    if (r.smin >= 0) {
        if ((uint64_t)r.smin > r.umin) r.umin = (uint64_t)r.smin;
        if ((uint64_t)r.smax < r.umax) r.umax = (uint64_t)r.smax;
    }
    if (r.umax <= (uint64_t)sc_smax_val(r.bits)) {
        if ((int64_t)r.umin > r.smin) r.smin = (int64_t)r.umin;
        if ((int64_t)r.umax < r.smax) r.smax = (int64_t)r.umax;
    }
    return r;
}

static int64_t sc_ashr64(int64_t v, uint32_t sh) {
    if (sh == 0) return v;
    if (sh >= 64u) return v < 0 ? -1 : 0;
    if (v >= 0) return v >> sh;
    return (int64_t)(((uint64_t)v >> sh) | (~UINT64_C(0) << (64u - sh)));
}

static uint64_t sc_low_mask_of(uint64_t d);

typedef struct ScKnownBits {
    uint32_t bits;
    uint64_t zero;
    uint64_t one;
} ScKnownBits;

static ScKnownBits sc_kb_unknown(uint32_t bits) {
    return (ScKnownBits){.bits = bits, .zero = 0, .one = 0};
}

static ScKnownBits sc_kb_const(uint32_t bits, uint64_t v) {
    uint64_t mask = sc_mask(bits);
    v &= mask;
    return (ScKnownBits){.bits = bits, .zero = (~v) & mask, .one = v};
}

static ScKnownBits sc_kb_intersect_range(ScKnownBits kb, ScRange r) {
    if (!kb.bits || sc_range_empty(r) || r.umin > r.umax) return kb;
    uint64_t mask = sc_mask(kb.bits);
    uint64_t diff = (r.umin ^ r.umax) & mask;
    uint64_t known = diff ? (~sc_low_mask_of(diff) & mask) : mask;
    uint64_t z = kb.zero | ((~r.umin) & known);
    uint64_t o = kb.one  | (r.umin & known);
    if (z & o) return sc_kb_unknown(kb.bits);
    kb.zero = z & mask;
    kb.one  = o & mask;
    return kb;
}

/* Pairwise relation fact: `pred(a, b)` holds, OR `tag_fact` holds (`scr_id` has enum `tag`). */
typedef struct ScFact {
    uint32_t a_id;
    uint32_t b_id;
    ScPred pred;
    const Dcl *tag;
    bool is_bool;
    uint8_t bool_val;
} ScFact;

typedef struct ScRangeUndo {
    uint32_t val_id;
    IrValue *val;
    ScRange prev;
    bool had_prev;
} ScRangeUndo;

typedef struct ScCvp {
    IrModule *m;
    IrFunc *f;
    Arena *arena;
    uint32_t vc;
    bool *pinned;
    ScRange *ranges;
    bool *has_range;
    ScRange *r_memo;
    uint32_t *r_memo_gen;
    ScKnownBits *kb_memo;
    uint32_t *kb_memo_gen;
    uint32_t memo_gen;
    bool memo_dirty;
    ScRangeUndo *r_undo;
    uint32_t r_top;
    ScFact facts[SC_CVP_MAX_RELS];
    uint32_t f_top;
    ScReplList rl;
    InstVec dead;
    bool any;
} ScCvp;

static void sc_cvp_bump_memo(ScCvp *cv) {
    if (!cv->memo_dirty) return;
    cv->memo_dirty = false;
    cv->memo_gen++;
    if (cv->memo_gen == 0) {
        cv->memo_gen = 1u;
        memset(cv->r_memo_gen, 0, cv->vc * sizeof(uint32_t));
        memset(cv->kb_memo_gen, 0, cv->vc * sizeof(uint32_t));
    }
}

static ScKnownBits sc_cvp_get_kb_rec(ScCvp *cv, const IrValue *v, uint32_t depth) {
    uint32_t bits = 0;
    if (!sc_is_trivial_int(v, &bits)) return sc_kb_unknown(0);
    uint64_t mask = sc_mask(bits);
    uint64_t c = 0;
    if (sc_get_int_const(v, &c, NULL)) return sc_kb_const(bits, c);
    if (v->id < cv->vc && cv->kb_memo_gen[v->id] == cv->memo_gen) return cv->kb_memo[v->id];

    ScKnownBits kb = sc_kb_unknown(bits);
    const IrInst *d = v->def;
    if (depth < SC_CVP_MAX_DEPTH && d && d->op == IR_BUILTIN_OP) {
        IrBuiltin id = ir_find_builtin(d->at.text);
        if (d->operand_count == 2) {
            if (id == IR_BI_AND || id == IR_BI_OR || id == IR_BI_XOR) {
                ScKnownBits a = sc_cvp_get_kb_rec(cv, d->operands[0], depth + 1u);
                ScKnownBits b = sc_cvp_get_kb_rec(cv, d->operands[1], depth + 1u);
                if (a.bits == bits && b.bits == bits) {
                    if (id == IR_BI_AND) {
                        kb.zero = (a.zero | b.zero) & mask;
                        kb.one  = (a.one & b.one) & mask;
                    } else if (id == IR_BI_OR) {
                        kb.zero = (a.zero & b.zero) & mask;
                        kb.one  = (a.one | b.one) & mask;
                    } else {
                        kb.zero = ((a.zero & b.zero) | (a.one & b.one)) & mask;
                        kb.one  = ((a.zero & b.one) | (a.one & b.zero)) & mask;
                    }
                }
            } else if (id == IR_BI_SHL || id == IR_BI_LSHR || id == IR_BI_ASHR) {
                uint64_t sh = 0;
                if (sc_get_int_const(d->operands[1], &sh, NULL) && sh < bits) {
                    ScKnownBits a = sc_cvp_get_kb_rec(cv, d->operands[0], depth + 1u);
                    if (a.bits == bits) {
                        if (id == IR_BI_SHL) {
                            uint64_t lo_z = sh ? ((UINT64_C(1) << sh) - 1u) : 0;
                            kb.zero = ((a.zero << sh) | lo_z) & mask;
                            kb.one  = (a.one << sh) & mask;
                        } else if (id == IR_BI_LSHR) {
                            uint64_t hi_z = sh ? (mask ^ (mask >> sh)) : 0;
                            kb.zero = ((a.zero >> sh) | hi_z) & mask;
                            kb.one  = (a.one >> sh) & mask;
                        } else {
                            uint64_t hi = sh ? (mask ^ (mask >> sh)) : 0;
                            uint64_t sbit = UINT64_C(1) << (bits - 1u);
                            kb.zero = (a.zero >> sh) & mask;
                            kb.one  = (a.one >> sh) & mask;
                            if (a.zero & sbit) kb.zero |= hi;
                            else if (a.one & sbit) kb.one |= hi;
                        }
                    }
                }
            } else if (id == IR_BI_ADD) {
                ScKnownBits a = sc_cvp_get_kb_rec(cv, d->operands[0], depth + 1u);
                ScKnownBits b = sc_cvp_get_kb_rec(cv, d->operands[1], depth + 1u);
                if (a.bits == bits && b.bits == bits) {
                    uint64_t u_a = (~(a.zero | a.one)) & mask;
                    uint64_t u_b = (~(b.zero | b.one)) & mask;
                    uint64_t max_a = (~a.zero) & mask;
                    uint64_t max_b = (~b.zero) & mask;
                    uint64_t min_sum = (a.one + b.one) & mask;
                    uint64_t max_sum = (max_a + max_b) & mask;
                    uint64_t c_min = (a.one ^ b.one ^ min_sum) & mask;
                    uint64_t c_max = (max_a ^ max_b ^ max_sum) & mask;
                    uint64_t known = mask & ~(u_a | u_b | (c_min ^ c_max));
                    kb.one  = min_sum & known;
                    kb.zero = (~min_sum) & known;
                }
            } else if (id == IR_BI_UREM) {
                uint64_t dv = 0;
                if (sc_get_int_const(d->operands[1], &dv, NULL) && dv > 0) {
                    uint64_t hi = dv - 1u;
                    uint64_t diff = hi & mask;
                    kb.zero = (diff ? (~sc_low_mask_of(diff) & mask) : mask);
                }
            }
        } else if (d->operand_count == 1) {
            if (id == IR_BI_ZEXT || id == IR_BI_ZEXT_OR) {
                uint32_t sb = 0;
                if (sc_is_trivial_int(d->operands[0], &sb) && sb <= bits) {
                    ScKnownBits a = sc_cvp_get_kb_rec(cv, d->operands[0], depth + 1u);
                    if (a.bits == sb) {
                        uint64_t smask = sc_mask(sb);
                        uint64_t hi_z = mask & ~smask;
                        kb.zero = ((a.zero & smask) | hi_z) & mask;
                        kb.one  = (a.one & smask) & mask;
                    }
                }
            } else if (id == IR_BI_SEXT || id == IR_BI_SEXT_OR) {
                uint32_t sb = 0;
                if (sc_is_trivial_int(d->operands[0], &sb) && sb <= bits) {
                    ScKnownBits a = sc_cvp_get_kb_rec(cv, d->operands[0], depth + 1u);
                    if (a.bits == sb) {
                        uint64_t smask = sc_mask(sb);
                        uint64_t hi = mask & ~smask;
                        uint64_t sbit = UINT64_C(1) << (sb - 1u);
                        kb.zero = (a.zero & smask) & mask;
                        kb.one  = (a.one & smask) & mask;
                        if (a.zero & sbit) kb.zero |= hi;
                        else if (a.one & sbit) kb.one |= hi;
                    }
                }
            }
        }
    }
    if (v->id < cv->vc && cv->has_range[v->id]) {
        kb = sc_kb_intersect_range(kb, cv->ranges[v->id]);
    }
    if (kb.zero & kb.one) kb = sc_kb_unknown(bits);
    if (v->id < cv->vc) {
        cv->kb_memo[v->id] = kb;
        cv->kb_memo_gen[v->id] = cv->memo_gen;
        cv->memo_dirty = true;
    }
    return kb;
}

static ScKnownBits sc_cvp_get_kb(ScCvp *cv, const IrValue *v) {
    return sc_cvp_get_kb_rec(cv, v, 0);
}

static ScRange sc_cvp_get_range_rec(ScCvp *cv, const IrValue *v, uint32_t depth) {
    uint32_t bits = 0;
    if (!sc_is_trivial_int(v, &bits)) return (ScRange){0};
    uint64_t c = 0;
    if (sc_get_int_const(v, &c, NULL)) {
        int64_t sc = sc_sext(c, bits);
        return (ScRange){.bits = bits, .smin = sc, .smax = sc, .umin = c, .umax = c};
    }
    if (v->id < cv->vc && cv->r_memo_gen[v->id] == cv->memo_gen) return cv->r_memo[v->id];

    ScRange r = sc_range_full(bits);
    int64_t smin_w = sc_smin_val(bits), smax_w = sc_smax_val(bits);
    uint64_t umax_w = sc_mask(bits);
    const IrInst *d = v->def;

    if (depth < SC_CVP_MAX_DEPTH && d) {
        if (d->op == IR_BUILTIN_OP) {
            IrBuiltin id = ir_find_builtin(d->at.text);
            if ((id == IR_BI_ZEXT || id == IR_BI_ZEXT_OR) && d->operand_count == 1) {
                uint32_t sb = 0;
                if (sc_is_trivial_int(d->operands[0], &sb) && sb <= bits) {
                    ScRange sr = sc_cvp_get_range_rec(cv, d->operands[0], depth + 1u);
                    if (!sc_range_empty(sr)) {
                        if (sb < bits) {
                            r.umin = sr.umin;
                            r.umax = sr.umax & sc_mask(sb);
                            r.smin = (int64_t)r.umin;
                            r.smax = (int64_t)r.umax;
                        } else {
                            r = sr;
                        }
                    }
                }
            } else if ((id == IR_BI_SEXT || id == IR_BI_SEXT_OR) && d->operand_count == 1) {
                uint32_t sb = 0;
                if (sc_is_trivial_int(d->operands[0], &sb) && sb <= bits) {
                    ScRange sr = sc_cvp_get_range_rec(cv, d->operands[0], depth + 1u);
                    if (!sc_range_empty(sr)) {
                        if (sb < bits) {
                            r.smin = sr.smin;
                            r.smax = sr.smax;
                            if (sr.smin >= 0) {
                                r.umin = (uint64_t)sr.smin;
                                r.umax = (uint64_t)sr.smax;
                            }
                        } else {
                            r = sr;
                        }
                    }
                }
            } else if (id == IR_BI_ADD && d->operand_count == 2) {
                ScRange ra = sc_cvp_get_range_rec(cv, d->operands[0], depth + 1u);
                ScRange rb = sc_cvp_get_range_rec(cv, d->operands[1], depth + 1u);
                if (!sc_range_empty(ra) && !sc_range_empty(rb)) {
                    __int128 lo = (__int128)ra.smin + (__int128)rb.smin;
                    __int128 hi = (__int128)ra.smax + (__int128)rb.smax;
                    if (lo >= (__int128)smin_w && hi <= (__int128)smax_w) {
                        r.smin = (int64_t)lo;
                        r.smax = (int64_t)hi;
                    }
                    unsigned __int128 uhi = (unsigned __int128)ra.umax + (unsigned __int128)rb.umax;
                    if (uhi <= (unsigned __int128)umax_w) {
                        r.umin = ra.umin + rb.umin;
                        r.umax = (uint64_t)uhi;
                    }
                }
            } else if (id == IR_BI_SUB && d->operand_count == 2) {
                ScRange ra = sc_cvp_get_range_rec(cv, d->operands[0], depth + 1u);
                ScRange rb = sc_cvp_get_range_rec(cv, d->operands[1], depth + 1u);
                if (!sc_range_empty(ra) && !sc_range_empty(rb)) {
                    __int128 lo = (__int128)ra.smin - (__int128)rb.smax;
                    __int128 hi = (__int128)ra.smax - (__int128)rb.smin;
                    if (lo >= (__int128)smin_w && hi <= (__int128)smax_w) {
                        r.smin = (int64_t)lo;
                        r.smax = (int64_t)hi;
                    }
                    if (ra.umin >= rb.umax) {
                        r.umin = ra.umin - rb.umax;
                        r.umax = ra.umax - rb.umin;
                    }
                }
            } else if (id == IR_BI_MUL && d->operand_count == 2) {
                ScRange ra = sc_cvp_get_range_rec(cv, d->operands[0], depth + 1u);
                ScRange rb = sc_cvp_get_range_rec(cv, d->operands[1], depth + 1u);
                if (!sc_range_empty(ra) && !sc_range_empty(rb)) {
                    __int128 p0 = (__int128)ra.smin * (__int128)rb.smin;
                    __int128 p1 = (__int128)ra.smin * (__int128)rb.smax;
                    __int128 p2 = (__int128)ra.smax * (__int128)rb.smin;
                    __int128 p3 = (__int128)ra.smax * (__int128)rb.smax;
                    __int128 lo = p0, hi = p0;
                    if (p1 < lo) lo = p1; if (p1 > hi) hi = p1;
                    if (p2 < lo) lo = p2; if (p2 > hi) hi = p2;
                    if (p3 < lo) lo = p3; if (p3 > hi) hi = p3;
                    if (lo >= (__int128)smin_w && hi <= (__int128)smax_w) {
                        r.smin = (int64_t)lo;
                        r.smax = (int64_t)hi;
                    }
                    unsigned __int128 uhi = (unsigned __int128)ra.umax * (unsigned __int128)rb.umax;
                    if (uhi <= (unsigned __int128)umax_w) {
                        r.umin = (uint64_t)((unsigned __int128)ra.umin * (unsigned __int128)rb.umin);
                        r.umax = (uint64_t)uhi;
                    }
                }
            } else if (id == IR_BI_SHL && d->operand_count == 2) {
                uint64_t sh = 0;
                if (sc_get_int_const(d->operands[1], &sh, NULL) && sh < bits) {
                    ScRange ra = sc_cvp_get_range_rec(cv, d->operands[0], depth + 1u);
                    if (!sc_range_empty(ra)) {
                        __int128 factor = ((__int128)1) << sh;
                        __int128 lo = (__int128)ra.smin * factor;
                        __int128 hi = (__int128)ra.smax * factor;
                        if (lo >= (__int128)smin_w && hi <= (__int128)smax_w) {
                            r.smin = (int64_t)lo;
                            r.smax = (int64_t)hi;
                        }
                        unsigned __int128 uhi = (unsigned __int128)ra.umax * ((unsigned __int128)1 << sh);
                        if (uhi <= (unsigned __int128)umax_w) {
                            r.umin = ra.umin << sh;
                            r.umax = (uint64_t)uhi;
                        }
                    }
                } else {
                    /* A bounded variable shift is monotone in both operands until bits are lost. */
                    ScRange amount = sc_cvp_get_range_rec(cv, d->operands[1], depth + 1u);
                    ScRange x = sc_cvp_get_range_rec(cv, d->operands[0], depth + 1u);
                    if (amount.bits && x.bits == bits && !sc_range_empty(amount) && !sc_range_empty(x) &&
                        amount.umax < bits && x.umax <= (umax_w >> amount.umax)) {
                        r.umin = x.umin << amount.umin;
                        r.umax = x.umax << amount.umax;
                    }
                }
            } else if (id == IR_BI_LSHR && d->operand_count == 2) {
                uint64_t sh = 0;
                if (sc_get_int_const(d->operands[1], &sh, NULL) && sh < bits) {
                    ScRange ra = sc_cvp_get_range_rec(cv, d->operands[0], depth + 1u);
                    if (!sc_range_empty(ra)) {
                        r.umin = ra.umin >> sh;
                        r.umax = ra.umax >> sh;
                    }
                }
            } else if (id == IR_BI_ASHR && d->operand_count == 2) {
                uint64_t sh = 0;
                if (sc_get_int_const(d->operands[1], &sh, NULL) && sh < bits) {
                    ScRange ra = sc_cvp_get_range_rec(cv, d->operands[0], depth + 1u);
                    if (!sc_range_empty(ra)) {
                        r.smin = sc_ashr64(ra.smin, (uint32_t)sh);
                        r.smax = sc_ashr64(ra.smax, (uint32_t)sh);
                        if (r.smin >= 0) {
                            r.umin = (uint64_t)r.smin;
                            r.umax = (uint64_t)r.smax;
                        }
                    }
                }
            } else if (id == IR_BI_SDIV && d->operand_count == 2) {
                uint64_t dv = 0;
                if (sc_get_int_const(d->operands[1], &dv, NULL)) {
                    int64_t sd = sc_sext(dv, bits);
                    if (sd != 0) {
                        ScRange ra = sc_cvp_get_range_rec(cv, d->operands[0], depth + 1u);
                        if (!sc_range_empty(ra) && !(sd == -1 && ra.smin == smin_w)) {
                            int64_t q1 = ra.smin / sd;
                            int64_t q2 = ra.smax / sd;
                            r.smin = q1 < q2 ? q1 : q2;
                            r.smax = q1 > q2 ? q1 : q2;
                            if (r.smin >= 0) {
                                r.umin = (uint64_t)r.smin;
                                r.umax = (uint64_t)r.smax;
                            }
                        }
                    }
                }
            } else if (id == IR_BI_UDIV && d->operand_count == 2) {
                uint64_t dv = 0;
                if (sc_get_int_const(d->operands[1], &dv, NULL) && dv != 0) {
                    ScRange ra = sc_cvp_get_range_rec(cv, d->operands[0], depth + 1u);
                    if (!sc_range_empty(ra)) {
                        r.umin = ra.umin / dv;
                        r.umax = ra.umax / dv;
                    }
                }
            } else if (id == IR_BI_UREM && d->operand_count == 2) {
                uint64_t dv = 0;
                if (sc_get_int_const(d->operands[1], &dv, NULL) && dv > 0) {
                    ScRange ra = sc_cvp_get_range_rec(cv, d->operands[0], depth + 1u);
                    if (!sc_range_empty(ra) && ra.umin / dv == ra.umax / dv) {
                        r.umin = ra.umin % dv;
                        r.umax = ra.umax % dv;
                    } else {
                        r.umin = 0;
                        r.umax = dv - 1u;
                        if (!sc_range_empty(ra) && ra.umax < r.umax) r.umax = ra.umax;
                    }
                } else {
                    ScRange x = sc_cvp_get_range_rec(cv, d->operands[0], depth + 1u);
                    ScRange divisor = sc_cvp_get_range_rec(cv, d->operands[1], depth + 1u);
                    if (x.bits == bits && !sc_range_empty(x)) r.umax = x.umax;
                    if (divisor.bits == bits && !sc_range_empty(divisor) && divisor.umax &&
                        divisor.umax - 1 < r.umax) r.umax = divisor.umax - 1;
                }
            } else if (id == IR_BI_AND && d->operand_count == 2) {
                uint64_t m = 0;
                if (sc_get_int_const(d->operands[1], &m, NULL)) {
                    r.umin = 0;
                    r.umax = m & umax_w;
                } else if (sc_get_int_const(d->operands[0], &m, NULL)) {
                    r.umin = 0;
                    r.umax = m & umax_w;
                }
            } else if ((id == IR_BI_CTPOP || id == IR_BI_CTLZ || id == IR_BI_CTTZ) &&
                       d->operand_count >= 1 && d->operand_count <= 2) {
                r.umin = 0;
                r.umax = bits;
            }
        } else if (d->op == IR_SELECT_ENUM_OP && d->operand_count >= 2) {
            bool have = false, all_ok = true;
            ScRange hull = {0};
            for (uint32_t k = 1; k < d->operand_count; k++) {
                uint32_t ab = 0;
                if (!sc_is_trivial_int(d->operands[k], &ab) || ab != bits) { all_ok = false; break; }
                ScRange ar = sc_cvp_get_range_rec(cv, d->operands[k], depth + 1u);
                if (!have) { hull = ar; have = true; }
                else hull = sc_range_union(hull, ar);
            }
            if (all_ok && have) r = hull;
        }
    }

    r = sc_range_sync(r);
    if (v->id < cv->vc && cv->has_range[v->id]) {
        r = sc_range_intersect(r, cv->ranges[v->id]);
    }
    ScKnownBits kb = sc_cvp_get_kb(cv, v);
    if (kb.bits == bits && (kb.zero || kb.one)) {
        uint64_t kb_lo = kb.one & umax_w;
        uint64_t kb_hi = (~kb.zero) & umax_w;
        uint64_t sbit = UINT64_C(1) << (bits - 1u);
        ScRange kr = {.bits = bits, .smin = smin_w, .smax = smax_w, .umin = kb_lo, .umax = kb_hi};
        if (kb.zero & sbit) {
            kr.smin = (int64_t)kb_lo;
            kr.smax = (int64_t)kb_hi;
        } else if (kb.one & sbit) {
            kr.smin = sc_sext(kb_lo, bits);
            kr.smax = sc_sext(kb_hi, bits);
        }
        r = sc_range_intersect(r, kr);
    }
    if (v->id < cv->vc) {
        cv->r_memo[v->id] = r;
        cv->r_memo_gen[v->id] = cv->memo_gen;
        cv->memo_dirty = true;
    }
    return r;
}

static ScRange sc_cvp_get_range(ScCvp *cv, const IrValue *v) {
    return sc_cvp_get_range_rec(cv, v, 0);
}

static void sc_cvp_narrow(ScCvp *cv, const IrValue *v, ScRange nr) {
    uint32_t bits = 0;
    if (!sc_is_trivial_int(v, &bits) || v->id >= cv->vc) return;
    ScRange cur = sc_cvp_get_range(cv, v);
    ScRange next = sc_range_intersect(cur, nr);
    if (next.smin == cur.smin && next.smax == cur.smax && next.umin == cur.umin && next.umax == cur.umax) return;
    if (cv->r_top < SC_CVP_MAX_RANGE_MAP) {
        cv->r_undo[cv->r_top++] = (ScRangeUndo){
            .val_id = v->id,
            .val = (IrValue *)v,
            .prev = cv->ranges[v->id],
            .had_prev = cv->has_range[v->id],
        };
        cv->ranges[v->id] = next;
        cv->has_range[v->id] = true;
        sc_cvp_bump_memo(cv);
    }
}

static void sc_cvp_push_fact(ScCvp *cv, ScFact fact) {
    if (cv->f_top < SC_CVP_MAX_RELS) cv->facts[cv->f_top++] = fact;
}

static void sc_cvp_assume_bool(ScCvp *cv, const IrValue *cond, bool is_true) {
    if (!cond || cond->id >= cv->vc) return;
    sc_cvp_push_fact(cv, (ScFact){.a_id = cond->id, .is_bool = true, .bool_val = is_true ? 1u : 0u});
    const IrInst *d = cond->def;
    if (!d || d->op != IR_BUILTIN_OP || d->operand_count != 2) return;
    ScPred p = sc_parse_cmp(d->at.text);
    if (p == SC_P_NONE) return;
    if (!is_true) p = sc_inv_pred(p);
    const IrValue *a = d->operands[0], *b = d->operands[1];
    uint32_t bits = 0;
    if (!sc_is_trivial_int(a, &bits) || a->ty != b->ty) return;
    sc_cvp_push_fact(cv, (ScFact){.a_id = a->id, .b_id = b->id, .pred = p});
    uint64_t ca = 0, cb = 0;
    bool ha = sc_get_int_const(a, &ca, NULL);
    bool hb = sc_get_int_const(b, &cb, NULL);
    if (ha && !hb) {
        p = sc_swap_pred(p);
        const IrValue *tmp = a; a = b; b = tmp;
        cb = ca;
        hb = true;
    }
    if (hb) {
        int64_t sb = sc_sext(cb, bits);
        ScRange r = sc_range_full(bits);
        int64_t smin = sc_smin_val(bits), smax = sc_smax_val(bits);
        uint64_t umax = sc_mask(bits);
        switch (p) {
        case SC_P_EQ: r.smin = r.smax = sb; r.umin = r.umax = cb; break;
        case SC_P_NE:
            if (sb == smin && smin < smax) r.smin = smin + 1;
            else if (sb == smax && smin < smax) r.smax = smax - 1;
            if (cb == 0 && umax > 0) r.umin = 1u;
            else if (cb == umax && umax > 0) r.umax = umax - 1u;
            break;
        case SC_P_SLT: if (sb > smin) r.smax = sb - 1; else r.smin = 1, r.smax = 0; break;
        case SC_P_SLE: r.smax = sb; break;
        case SC_P_SGT: if (sb < smax) r.smin = sb + 1; else r.smin = 1, r.smax = 0; break;
        case SC_P_SGE: r.smin = sb; break;
        case SC_P_ULT: if (cb > 0) r.umax = cb - 1u; else r.umin = 1u, r.umax = 0; break;
        case SC_P_ULE: r.umax = cb; break;
        case SC_P_UGT: if (cb < umax) r.umin = cb + 1u; else r.umin = 1u, r.umax = 0; break;
        case SC_P_UGE: r.umin = cb; break;
        default: break;
        }
        sc_cvp_narrow(cv, a, r);
    }
}

static bool sc_pred_implies(ScPred have, ScPred want) {
    if (have == want) return true;
    switch (have) {
    case SC_P_EQ:  return want == SC_P_SLE || want == SC_P_SGE || want == SC_P_ULE || want == SC_P_UGE;
    case SC_P_SLT: return want == SC_P_SLE || want == SC_P_NE;
    case SC_P_SGT: return want == SC_P_SGE || want == SC_P_NE;
    case SC_P_ULT: return want == SC_P_ULE || want == SC_P_NE;
    case SC_P_UGT: return want == SC_P_UGE || want == SC_P_NE;
    default: return false;
    }
}

static bool sc_pred_contradicts(ScPred have, ScPred want) {
    return sc_pred_implies(have, sc_inv_pred(want));
}

static bool sc_cvp_rel_check(const ScCvp *cv, uint32_t a_id, uint32_t b_id, ScPred p, int *out) {
    for (uint32_t k = cv->f_top; k > 0; k--) {
        const ScFact *ft = &cv->facts[k - 1];
        if (ft->is_bool || ft->tag) continue;
        if (ft->a_id == a_id && ft->b_id == b_id) {
            if (sc_pred_implies(ft->pred, p))     { *out = 1; return true; }
            if (sc_pred_contradicts(ft->pred, p)) { *out = 0; return true; }
        }
        if (ft->a_id == b_id && ft->b_id == a_id) {
            ScPred sp = sc_swap_pred(ft->pred);
            if (sc_pred_implies(sp, p))     { *out = 1; return true; }
            if (sc_pred_contradicts(sp, p)) { *out = 0; return true; }
        }
    }
    return false;
}

static bool sc_pred_chain(ScPred ab, ScPred bc, ScPred *ac_out) {
    if (ab == SC_P_EQ) { *ac_out = bc; return true; }
    if (bc == SC_P_EQ) { *ac_out = ab; return true; }
    if (ab == SC_P_SLT && (bc == SC_P_SLT || bc == SC_P_SLE)) { *ac_out = SC_P_SLT; return true; }
    if (ab == SC_P_SLE && bc == SC_P_SLT) { *ac_out = SC_P_SLT; return true; }
    if (ab == SC_P_SLE && bc == SC_P_SLE) { *ac_out = SC_P_SLE; return true; }
    if (ab == SC_P_SGT && (bc == SC_P_SGT || bc == SC_P_SGE)) { *ac_out = SC_P_SGT; return true; }
    if (ab == SC_P_SGE && bc == SC_P_SGT) { *ac_out = SC_P_SGT; return true; }
    if (ab == SC_P_SGE && bc == SC_P_SGE) { *ac_out = SC_P_SGE; return true; }
    if (ab == SC_P_ULT && (bc == SC_P_ULT || bc == SC_P_ULE)) { *ac_out = SC_P_ULT; return true; }
    if (ab == SC_P_ULE && bc == SC_P_ULT) { *ac_out = SC_P_ULT; return true; }
    if (ab == SC_P_ULE && bc == SC_P_ULE) { *ac_out = SC_P_ULE; return true; }
    if (ab == SC_P_UGT && (bc == SC_P_UGT || bc == SC_P_UGE)) { *ac_out = SC_P_UGT; return true; }
    if (ab == SC_P_UGE && bc == SC_P_UGT) { *ac_out = SC_P_UGT; return true; }
    if (ab == SC_P_UGE && bc == SC_P_UGE) { *ac_out = SC_P_UGE; return true; }
    return false;
}

static bool sc_cvp_query_bool(ScCvp *cv, const IrValue *v, int *out) {
    for (uint32_t k = cv->f_top; k > 0; k--) {
        const ScFact *ft = &cv->facts[k - 1];
        if (ft->is_bool && ft->a_id == v->id) { *out = ft->bool_val; return true; }
    }
    const IrInst *d = v->def;
    if (!d || d->op != IR_BUILTIN_OP || d->operand_count != 2) return false;
    ScPred p = sc_parse_cmp(d->at.text);
    if (p == SC_P_NONE) return false;
    const IrValue *a = d->operands[0], *b = d->operands[1];
    ScRange ra = sc_cvp_get_range(cv, a);
    ScRange rb = sc_cvp_get_range(cv, b);
    if (sc_range_eval_cmp(p, ra, rb, out)) return true;
    /* Reaching the comparison implies that the divisor was nonzero. */
    for (unsigned side = 0; side < 2; ++side) {
        const IrInst *rem = (side ? b : a)->def;
        if (!rem || rem->op != IR_BUILTIN_OP || rem->operand_count != 2 ||
            ir_find_builtin(rem->at.text) != IR_BI_UREM || rem->operands[1] != (side ? a : b)) continue;
        ScPred pred = side ? sc_swap_pred(p) : p;
        ScRange divisor = side ? ra : rb;
        if (!divisor.bits || sc_range_empty(divisor)) continue;
        if (sc_pred_implies(SC_P_ULT, pred)) { *out = 1; return true; }
        if (sc_pred_contradicts(SC_P_ULT, pred)) { *out = 0; return true; }
        if (divisor.smin >= 0) {
            if (sc_pred_implies(SC_P_SLT, pred)) { *out = 1; return true; }
            if (sc_pred_contradicts(SC_P_SLT, pred)) { *out = 0; return true; }
        }
    }
    if (p == SC_P_EQ || p == SC_P_NE) {
        uint64_t cv_lit = 0;
        const IrValue *nonc = NULL;
        if (sc_get_int_const(b, &cv_lit, NULL)) nonc = a;
        else if (sc_get_int_const(a, &cv_lit, NULL)) nonc = b;
        if (nonc) {
            ScKnownBits kb = sc_cvp_get_kb(cv, nonc);
            uint64_t mask = sc_mask(kb.bits);
            if (kb.bits && (((cv_lit & mask) & kb.zero) != 0 || ((~cv_lit & mask) & kb.one) != 0)) {
                *out = (p == SC_P_NE) ? 1 : 0;
                return true;
            }
        }
    }
    if (sc_cvp_rel_check(cv, a->id, b->id, p, out)) return true;

    /* 1-hop transitivity over known relational facts. */
    for (uint32_t i = cv->f_top; i > 0; i--) {
        const ScFact *f1 = &cv->facts[i - 1];
        if (f1->is_bool || f1->tag) continue;
        uint32_t mid = UINT32_MAX;
        ScPred p1 = SC_P_NONE;
        if (f1->a_id == a->id)      { mid = f1->b_id; p1 = f1->pred; }
        else if (f1->b_id == a->id) { mid = f1->a_id; p1 = sc_swap_pred(f1->pred); }
        else continue;
        for (uint32_t j = cv->f_top; j > 0; j--) {
            const ScFact *f2 = &cv->facts[j - 1];
            if (f2->is_bool || f2->tag) continue;
            ScPred p2 = SC_P_NONE;
            if (f2->a_id == mid && f2->b_id == b->id)      p2 = f2->pred;
            else if (f2->b_id == mid && f2->a_id == b->id) p2 = sc_swap_pred(f2->pred);
            else continue;
            ScPred ac = SC_P_NONE;
            if (sc_pred_chain(p1, p2, &ac)) {
                if (sc_pred_implies(ac, p))     { *out = 1; return true; }
                if (sc_pred_contradicts(ac, p)) { *out = 0; return true; }
            }
        }
    }
    return false;
}

static const Dcl *sc_cvp_query_tag(const ScCvp *cv, const IrValue *scr) {
    for (uint32_t k = cv->f_top; k > 0; k--) {
        const ScFact *ft = &cv->facts[k - 1];
        if (ft->tag && ft->a_id == scr->id) return ft->tag;
    }
    return NULL;
}

static bool sc_cvp_ov_proven_safe(ScCvp *cv, IrBuiltin id, const IrValue *a, const IrValue *b, uint32_t bits) {
    ScRange ra = sc_cvp_get_range(cv, a);
    ScRange rb = sc_cvp_get_range(cv, b);
    if (sc_range_empty(ra) || sc_range_empty(rb)) return false;
    int64_t smin = sc_smin_val(bits), smax = sc_smax_val(bits);
    uint64_t umax = sc_mask(bits);
    int64_t tmp = 0;
    switch (id) {
    case IR_BI_SADD_O:
        return !__builtin_add_overflow(ra.smin, rb.smin, &tmp) && tmp >= smin &&
               !__builtin_add_overflow(ra.smax, rb.smax, &tmp) && tmp <= smax;
    case IR_BI_SSUB_O: {
        /* Signed ordering discharges one side of the overflow test.
         * Retain the range check on the other side for opposite signs. */
        int ordered = 0;
        bool lower = (!__builtin_sub_overflow(ra.smin, rb.smax, &tmp) && tmp >= smin) ||
                     (sc_cvp_rel_check(cv, a->id, b->id, SC_P_SGE, &ordered) && ordered);
        return lower && ((!__builtin_sub_overflow(ra.smax, rb.smin, &tmp) && tmp <= smax) ||
                         (sc_cvp_rel_check(cv, a->id, b->id, SC_P_SLE, &ordered) && ordered));
    }
    case IR_BI_SMUL_O: {
        __int128 p0 = (__int128)ra.smin * (__int128)rb.smin;
        __int128 p1 = (__int128)ra.smin * (__int128)rb.smax;
        __int128 p2 = (__int128)ra.smax * (__int128)rb.smin;
        __int128 p3 = (__int128)ra.smax * (__int128)rb.smax;
        __int128 lo = p0, hi = p0;
        if (p1 < lo) lo = p1; if (p1 > hi) hi = p1;
        if (p2 < lo) lo = p2; if (p2 > hi) hi = p2;
        if (p3 < lo) lo = p3; if (p3 > hi) hi = p3;
        return lo >= (__int128)smin && hi <= (__int128)smax;
    }
    case IR_BI_UADD_O: {
        uint64_t u = 0;
        return !__builtin_add_overflow(ra.umax, rb.umax, &u) && u <= umax;
    }
    case IR_BI_USUB_O: {
        int ordered = 0;
        return ra.umin >= rb.umax ||
               (sc_cvp_rel_check(cv, a->id, b->id, SC_P_UGE, &ordered) && ordered);
    }
    case IR_BI_UMUL_O: {
        unsigned __int128 prod = (unsigned __int128)ra.umax * (unsigned __int128)rb.umax;
        return prod <= (unsigned __int128)umax;
    }
    default:
        return false;
    }
}

typedef struct ScSnapRange {
    uint32_t val_id;
    IrValue *val;
    ScRange r;
} ScSnapRange;

typedef struct ScBlockSnap {
    ScSnapRange *ranges;
    uint32_t n_ranges;
    ScFact *facts;
    uint32_t n_facts;
    bool valid;
} ScBlockSnap;

static bool sc_cvp_fact_eq(ScFact a, ScFact b) {
    return a.a_id == b.a_id && a.b_id == b.b_id && a.pred == b.pred &&
           a.tag == b.tag && a.is_bool == b.is_bool && a.bool_val == b.bool_val;
}

static bool sc_cvp_val_dom(const IrDom *dom, const IrValue *v, const IrBlock *bb) {
    if (!v) return false;
    const IrBlock *db = v->def ? v->def->block : v->block;
    return db && ir_dominates(dom, db, bb);
}

static bool sc_cvp_fact_dom(const IrDom *dom, IrValue *const *val_by_id, uint32_t vc,
                            ScFact ft, const IrBlock *bb) {
    if (ft.a_id >= vc || !sc_cvp_val_dom(dom, val_by_id[ft.a_id], bb)) return false;
    if (!ft.is_bool && !ft.tag) {
        if (ft.b_id >= vc || !sc_cvp_val_dom(dom, val_by_id[ft.b_id], bb)) return false;
    }
    return true;
}

static void sc_cvp_edge_refine(IrBlock *pred, IrBlock *bb,
                               ScSnapRange *rs, uint32_t *nr, uint32_t rcap,
                               ScFact *fs, uint32_t *nf, uint32_t fcap) {
    IrInst *pt = pred->last;
    if (!pt) return;
    if (pt->op == IR_COND_BR_OP && pt->at.succ_count == 2 &&
        pt->at.succs[0].block != pt->at.succs[1].block) {
        bool is_true = false;
        if (pt->at.succs[0].block == bb) is_true = true;
        else if (pt->at.succs[1].block == bb) is_true = false;
        else return;
        const IrValue *cond = pt->operands[0];
        if (*nf < fcap) {
            fs[(*nf)++] = (ScFact){.a_id = cond->id, .is_bool = true, .bool_val = is_true ? 1u : 0u};
        }
        const IrInst *d = cond->def;
        if (!d || d->op != IR_BUILTIN_OP || d->operand_count != 2) return;
        ScPred p = sc_parse_cmp(d->at.text);
        if (p == SC_P_NONE) return;
        if (!is_true) p = sc_inv_pred(p);
        const IrValue *a = d->operands[0], *b = d->operands[1];
        uint32_t bits = 0;
        if (!sc_is_trivial_int(a, &bits) || a->ty != b->ty) return;
        if (*nf < fcap) {
            fs[(*nf)++] = (ScFact){.a_id = a->id, .b_id = b->id, .pred = p};
        }
        uint64_t ca = 0, cb = 0;
        bool ha = sc_get_int_const(a, &ca, NULL);
        bool hb = sc_get_int_const(b, &cb, NULL);
        if (ha && !hb) {
            p = sc_swap_pred(p);
            const IrValue *tmp = a; a = b; b = tmp;
            cb = ca;
            hb = true;
        }
        if (hb) {
            int64_t sb = sc_sext(cb, bits);
            ScRange r = sc_range_full(bits);
            int64_t smin = sc_smin_val(bits), smax = sc_smax_val(bits);
            uint64_t umax = sc_mask(bits);
            switch (p) {
            case SC_P_EQ: r.smin = r.smax = sb; r.umin = r.umax = cb; break;
            case SC_P_NE:
                if (sb == smin && smin < smax) r.smin = smin + 1;
                else if (sb == smax && smin < smax) r.smax = smax - 1;
                if (cb == 0 && umax > 0) r.umin = 1u;
                else if (cb == umax && umax > 0) r.umax = umax - 1u;
                break;
            case SC_P_SLT: if (sb > smin) r.smax = sb - 1; else r.smin = 1, r.smax = 0; break;
            case SC_P_SLE: r.smax = sb; break;
            case SC_P_SGT: if (sb < smax) r.smin = sb + 1; else r.smin = 1, r.smax = 0; break;
            case SC_P_SGE: r.smin = sb; break;
            case SC_P_ULT: if (cb > 0) r.umax = cb - 1u; else r.umin = 1u, r.umax = 0; break;
            case SC_P_ULE: r.umax = cb; break;
            case SC_P_UGT: if (cb < umax) r.umin = cb + 1u; else r.umin = 1u, r.umax = 0; break;
            case SC_P_UGE: r.umin = cb; break;
            default: break;
            }
            bool merged = false;
            for (uint32_t k = 0; k < *nr; k++) {
                if (rs[k].val_id == a->id) {
                    rs[k].r = sc_range_intersect(rs[k].r, r);
                    merged = true;
                    break;
                }
            }
            if (!merged && *nr < rcap) {
                rs[(*nr)++] = (ScSnapRange){.val_id = a->id, .val = (IrValue *)a, .r = r};
            }
        }
    } else if (pt->op == IR_SWITCH_VALUE_OP) {
        uint32_t hits = 0, hit_k = 0;
        for (uint32_t k = 0; k < pt->at.case_count && k < pt->at.succ_count; k++) {
            if (pt->at.succs[k].block == bb) { hits++; hit_k = k; }
        }
        if (hits == 1u && !pt->at.cases[hit_k].is_default) {
            uint32_t bits = 0;
            if (sc_is_trivial_int(pt->operands[0], &bits)) {
                uint64_t val = pt->at.cases[hit_k].number & sc_mask(bits);
                int64_t sv = sc_sext(val, bits);
                ScRange r = {.bits = bits, .smin = sv, .smax = sv, .umin = val, .umax = val};
                bool merged = false;
                for (uint32_t k = 0; k < *nr; k++) {
                    if (rs[k].val_id == pt->operands[0]->id) {
                        rs[k].r = sc_range_intersect(rs[k].r, r);
                        merged = true;
                        break;
                    }
                }
                if (!merged && *nr < rcap) {
                    rs[(*nr)++] = (ScSnapRange){
                        .val_id = pt->operands[0]->id, .val = pt->operands[0], .r = r,
                    };
                }
            }
        }
    } else if (pt->op == IR_SWITCH_ENUM_OP) {
        uint32_t hits = 0, hit_k = 0;
        for (uint32_t k = 0; k < pt->at.case_count && k < pt->at.succ_count; k++) {
            if (pt->at.succs[k].block == bb) { hits++; hit_k = k; }
        }
        if (hits == 1u && !pt->at.cases[hit_k].is_default && pt->at.cases[hit_k].decl && *nf < fcap) {
            fs[(*nf)++] = (ScFact){.a_id = pt->operands[0]->id, .tag = pt->at.cases[hit_k].decl};
        }
    }
}

typedef struct ScCvpFrame {
    uint32_t block_id;
    uint32_t r_top;
    uint32_t f_top;
    uint32_t next_child;
    bool entered;
} ScCvpFrame;

typedef struct ScCfgFold {
    IrInst *term;
    uint32_t succ_idx;
} ScCfgFold;

static bool sc_cvp_pass(IrModule *m, IrFunc *f, Arena *arena, ScFuncCache *cache) {
    if (!f->blocks.count || !f->value_count) return false;
    /* Fast exit before building dominator tree or allocating range/memo tables. */
    bool has_cvp_site = false;
    for (uint32_t b = 0; b < f->blocks.count && !has_cvp_site; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (i->op == IR_COND_FAIL_OP || i->op == IR_COND_BR_OP ||
                i->op == IR_SELECT_ENUM_OP) {
                has_cvp_site = true;
                break;
            }
            if (i->op == IR_TUPLE_EXTRACT_OP && i->at.index == 1) {
                has_cvp_site = true;
                break;
            }
            if (i->op == IR_BUILTIN_OP && i->operand_count == 2) {
                IrBuiltin bid = ir_find_builtin(i->at.text);
                if (bid == IR_BI_CMP || bid == IR_BI_AND || bid == IR_BI_OR || bid == IR_BI_XOR) {
                    has_cvp_site = true;
                    break;
                }
            }
        }
    }
    if (!has_cvp_site) return false;
    if (!sc_cache_domtree(f, arena, cache)) return false;
    bool has_multi_pred = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        if (f->blocks.items[b]->preds.count >= 2 &&
            f->blocks.items[b]->preds.count <= SC_CVP_MAX_MULTI_PREDS) {
            has_multi_pred = true;
            break;
        }
    }
    ScDomTree dt = cache->dt;
    IrBlock **bmap = sc_cache_bmap(f, arena, cache);
    uint32_t *rpo_pos = NULL;
    uint32_t *sorted_first = dt.first_child;
    uint32_t *sorted_next  = dt.next_sib;
    IrValue **val_by_id = NULL;
    if (has_multi_pred) {
        uint32_t rpo_n = 0;
        IrBlock *const *order = sc_cache_order(f, arena, cache, &rpo_n);
        rpo_pos = ONE_NEW_N(arena, uint32_t, dt.block_count ? dt.block_count : 1);
        for (uint32_t i = 0; i < dt.block_count; i++) rpo_pos[i] = UINT32_MAX;
        for (uint32_t k = 0; k < rpo_n; k++) {
            if (order[k]->id < dt.block_count) rpo_pos[order[k]->id] = k;
        }

        /* Sort each dominator-tree node's children in ascending RPO so acyclic
         * multi-pred predecessors are visited before their join block. */
        sorted_first = ONE_NEW_N(arena, uint32_t, dt.block_count);
        sorted_next  = ONE_NEW_N(arena, uint32_t, dt.block_count);
        for (uint32_t i = 0; i < dt.block_count; i++) {
            sorted_first[i] = UINT32_MAX;
            sorted_next[i]  = UINT32_MAX;
        }
        for (uint32_t pid = 0; pid < dt.block_count; pid++) {
            uint32_t cur = dt.first_child[pid];
            if (cur == UINT32_MAX) continue;
            if (dt.next_sib[cur] == UINT32_MAX) {
                sorted_first[pid] = cur;
                continue;
            }
            while (cur != UINT32_MAX) {
                uint32_t nxt = dt.next_sib[cur];
                uint32_t *link = &sorted_first[pid];
                while (*link != UINT32_MAX && rpo_pos[*link] <= rpo_pos[cur]) {
                    link = &sorted_next[*link];
                }
                sorted_next[cur] = *link;
                *link = cur;
                cur = nxt;
            }
        }

        val_by_id = ONE_NEW_N(arena, IrValue *, f->value_count);
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            IrBlock *bb = f->blocks.items[b];
            for (uint32_t p = 0; p < bb->params.count; p++) {
                IrValue *v = bb->params.items[p];
                if (v->id < f->value_count) val_by_id[v->id] = v;
            }
            for (IrInst *i = bb->first; i; i = i->next) {
                for (uint32_t r = 0; r < i->result_count; r++) {
                    IrValue *v = i->results[r];
                    if (v->id < f->value_count) val_by_id[v->id] = v;
                }
            }
        }
    }

    ScCvp cv = {0};
    cv.m = m;
    cv.f = f;
    cv.arena = arena;
    cv.vc = f->value_count;
    cv.pinned = sc_cache_pinned(m, f, arena, cache);
    cv.ranges = ONE_NEW_N(arena, ScRange, cv.vc);
    cv.has_range = ONE_NEW_N(arena, bool, cv.vc);
    cv.r_memo = ONE_NEW_N(arena, ScRange, cv.vc);
    cv.r_memo_gen = ONE_NEW_N(arena, uint32_t, cv.vc);
    cv.kb_memo = ONE_NEW_N(arena, ScKnownBits, cv.vc);
    cv.kb_memo_gen = ONE_NEW_N(arena, uint32_t, cv.vc);
    cv.memo_gen = 1u;
    cv.r_undo = ONE_NEW_N(arena, ScRangeUndo, SC_CVP_MAX_RANGE_MAP);
    ScBlockSnap *snaps = has_multi_pred ? ONE_NEW_N(arena, ScBlockSnap, dt.block_count) : NULL;
    ONE_VEC(ScCfgFold) folds = {0};

    ScCvpFrame *stk = ONE_NEW_N(arena, ScCvpFrame, dt.block_count + 1);
    uint32_t depth = 0;
    stk[depth++] = (ScCvpFrame){
        .block_id = f->blocks.items[0]->id,
        .next_child = sorted_first[f->blocks.items[0]->id],
    };

    while (depth) {
        ScCvpFrame *fr = &stk[depth - 1];
        if (!fr->entered) {
            fr->entered = true;
            fr->r_top = cv.r_top;
            fr->f_top = cv.f_top;
            IrBlock *bb = sc_block_by_id(f, fr->block_id, bmap);
            /* Inherit edge facts for unique non-backedge predecessor. */
            if (bb && bb->preds.count == 1 && bb->preds.items[0] != bb &&
                !ir_dominates(dt.dom, bb, bb->preds.items[0])) {
                IrBlock *pred = bb->preds.items[0];
                IrInst *pt = pred->last;
                if (pt && pt->op == IR_COND_BR_OP && pt->at.succ_count == 2 &&
                    pt->at.succs[0].block != pt->at.succs[1].block) {
                    if (pt->at.succs[0].block == bb) sc_cvp_assume_bool(&cv, pt->operands[0], true);
                    else if (pt->at.succs[1].block == bb) sc_cvp_assume_bool(&cv, pt->operands[0], false);
                } else if (pt && pt->op == IR_SWITCH_VALUE_OP) {
                    uint32_t hits = 0, hit_k = 0;
                    for (uint32_t k = 0; k < pt->at.case_count && k < pt->at.succ_count; k++) {
                        if (pt->at.succs[k].block == bb) { hits++; hit_k = k; }
                    }
                    if (hits == 1u && !pt->at.cases[hit_k].is_default) {
                        uint32_t bits = 0;
                        if (sc_is_trivial_int(pt->operands[0], &bits)) {
                            uint64_t val = pt->at.cases[hit_k].number & sc_mask(bits);
                            int64_t sv = sc_sext(val, bits);
                            sc_cvp_narrow(&cv, pt->operands[0], (ScRange){
                                .bits = bits, .smin = sv, .smax = sv, .umin = val, .umax = val,
                            });
                        }
                    }
                } else if (pt && pt->op == IR_SWITCH_ENUM_OP) {
                    uint32_t hits = 0, hit_k = 0;
                    for (uint32_t k = 0; k < pt->at.case_count && k < pt->at.succ_count; k++) {
                        if (pt->at.succs[k].block == bb) { hits++; hit_k = k; }
                    }
                    if (hits == 1u && !pt->at.cases[hit_k].is_default && pt->at.cases[hit_k].decl) {
                        sc_cvp_push_fact(&cv, (ScFact){
                            .a_id = pt->operands[0]->id,
                            .tag = pt->at.cases[hit_k].decl,
                        });
                    }
                }
            } else if (has_multi_pred && bb && bb->preds.count >= 2 &&
                       bb->preds.count <= SC_CVP_MAX_MULTI_PREDS &&
                       rpo_pos[bb->id] != UINT32_MAX) {
                /* Acyclic multi-pred join: never merge across backedges or unvisited preds. */
                bool acyclic_ready = true;
                for (uint32_t p = 0; p < bb->preds.count; p++) {
                    IrBlock *pred = bb->preds.items[p];
                    if (!pred || pred == bb || pred->id >= dt.block_count ||
                        ir_dominates(dt.dom, bb, pred) ||
                        rpo_pos[pred->id] == UINT32_MAX ||
                        rpo_pos[pred->id] >= rpo_pos[bb->id] ||
                        !snaps[pred->id].valid) {
                        acyclic_ready = false;
                        break;
                    }
                }
                if (acyclic_ready) {
                    enum { CAP_R = SC_CVP_MAX_SNAP_RANGES + 4u, CAP_F = SC_CVP_MAX_SNAP_FACTS + 4u };
                    ScSnapRange prs[SC_CVP_MAX_MULTI_PREDS][CAP_R];
                    uint32_t pnr[SC_CVP_MAX_MULTI_PREDS] = {0};
                    ScFact pfs[SC_CVP_MAX_MULTI_PREDS][CAP_F];
                    uint32_t pnf[SC_CVP_MAX_MULTI_PREDS] = {0};
                    uint32_t np = bb->preds.count;
                    for (uint32_t p = 0; p < np; p++) {
                        IrBlock *pred = bb->preds.items[p];
                        const ScBlockSnap *sn = &snaps[pred->id];
                        for (uint32_t k = 0; k < sn->n_ranges && pnr[p] < CAP_R; k++) {
                            prs[p][pnr[p]++] = sn->ranges[k];
                        }
                        for (uint32_t k = 0; k < sn->n_facts && pnf[p] < CAP_F; k++) {
                            pfs[p][pnf[p]++] = sn->facts[k];
                        }
                        sc_cvp_edge_refine(pred, bb, prs[p], &pnr[p], CAP_R, pfs[p], &pnf[p], CAP_F);
                    }
                    /* Union hull of ranges present in ALL predecessors. */
                    for (uint32_t k = 0; k < pnr[0]; k++) {
                        uint32_t vid = prs[0][k].val_id;
                        IrValue *v = prs[0][k].val;
                        if (!v || !sc_cvp_val_dom(dt.dom, v, bb)) continue;
                        ScRange u = prs[0][k].r;
                        bool in_all = true;
                        for (uint32_t p = 1; p < np; p++) {
                            bool found = false;
                            for (uint32_t j = 0; j < pnr[p]; j++) {
                                if (prs[p][j].val_id == vid) {
                                    u = sc_range_union(u, prs[p][j].r);
                                    found = true;
                                    break;
                                }
                            }
                            if (!found) { in_all = false; break; }
                        }
                        if (in_all && !sc_range_empty(u) && !sc_range_is_full(u)) {
                            sc_cvp_narrow(&cv, v, u);
                        }
                    }
                    /* Intersection of facts present in ALL predecessors. */
                    for (uint32_t k = 0; k < pnf[0]; k++) {
                        ScFact ft = pfs[0][k];
                        if (!sc_cvp_fact_dom(dt.dom, val_by_id, cv.vc, ft, bb)) continue;
                        bool in_all = true;
                        for (uint32_t p = 1; p < np; p++) {
                            bool found = false;
                            for (uint32_t j = 0; j < pnf[p]; j++) {
                                if (sc_cvp_fact_eq(ft, pfs[p][j])) { found = true; break; }
                            }
                            if (!found) { in_all = false; break; }
                        }
                        if (in_all) sc_cvp_push_fact(&cv, ft);
                    }
                }
            }
            if (bb) {
                for (IrInst *i = bb->first; i; i = i->next) {
                    if (i->op == IR_COND_FAIL_OP && i->operand_count == 1) {
                        uint64_t fc = 0;
                        int val = -1;
                        if ((sc_get_int_const(i->operands[0], &fc, NULL) && fc == 0) ||
                            (sc_cvp_query_bool(&cv, i->operands[0], &val) && val == 0)) {
                            *ONE_PUSH(arena, &cv.dead) = i;
                            cv.any = true;
                        } else {
                            /* After cond_fail(cond), cond == 0 strictly dominates what follows! */
                            sc_cvp_assume_bool(&cv, i->operands[0], false);
                        }
                        continue;
                    }
                    if (i->op == IR_COND_BR_OP && i->at.succ_count == 2 && i->operand_count >= 1) {
                        int val = -1;
                        if (sc_cvp_query_bool(&cv, i->operands[0], &val)) {
                            *ONE_PUSH(arena, &folds) = (ScCfgFold){.term = i, .succ_idx = val ? 0u : 1u};
                            cv.any = true;
                        }
                        continue;
                    }
                    if (i->op == IR_BUILTIN_OP && i->operand_count == 2 && i->result_count == 1 &&
                        !cv.pinned[i->results[0]->id]) {
                        IrBuiltin bid = ir_find_builtin(i->at.text);
                        if (bid == IR_BI_CMP) {
                            int val = -1;
                            if (sc_cvp_query_bool(&cv, i->results[0], &val)) {
                                IrValue *lit = sc_emit_int(f, i, i->results[0]->ty, 1u, val ? 1u : 0u);
                                if (lit) {
                                    sc_repl_add(arena, &cv.rl, i->results[0], lit);
                                    cv.any = true;
                                }
                            }
                        } else if (bid == IR_BI_AND || bid == IR_BI_OR || bid == IR_BI_XOR) {
                            uint32_t bits = 0;
                            if (sc_is_trivial_int(i->results[0], &bits)) {
                                uint64_t c = 0;
                                IrValue *x = NULL;
                                if (sc_get_int_const(i->operands[1], &c, NULL)) x = i->operands[0];
                                else if (sc_get_int_const(i->operands[0], &c, NULL)) x = i->operands[1];
                                if (x) {
                                    uint64_t mask = sc_mask(bits);
                                    c &= mask;
                                    ScKnownBits kb = sc_cvp_get_kb(&cv, x);
                                    if (kb.bits == bits) {
                                        if (bid == IR_BI_AND) {
                                            if ((c & kb.zero) == c) {
                                                IrValue *z = sc_emit_int(f, i, i->results[0]->ty, bits, 0);
                                                if (z) { sc_repl_add(arena, &cv.rl, i->results[0], z); cv.any = true; }
                                            } else if ((((~kb.zero) & mask) & ~c) == 0 && x->ty == i->results[0]->ty) {
                                                sc_repl_add(arena, &cv.rl, i->results[0], x);
                                                cv.any = true;
                                            }
                                        } else if (bid == IR_BI_OR) {
                                            if ((c & kb.one) == c && x->ty == i->results[0]->ty) {
                                                sc_repl_add(arena, &cv.rl, i->results[0], x);
                                                cv.any = true;
                                            } else if ((kb.zero | kb.one) == mask) {
                                                IrValue *lit = sc_emit_int(f, i, i->results[0]->ty, bits, kb.one | c);
                                                if (lit) { sc_repl_add(arena, &cv.rl, i->results[0], lit); cv.any = true; }
                                            }
                                        } else if (bid == IR_BI_XOR) {
                                            if (c == 0 && x->ty == i->results[0]->ty) {
                                                sc_repl_add(arena, &cv.rl, i->results[0], x);
                                                cv.any = true;
                                            } else if ((kb.zero | kb.one) == mask) {
                                                IrValue *lit = sc_emit_int(f, i, i->results[0]->ty, bits, kb.one ^ c);
                                                if (lit) { sc_repl_add(arena, &cv.rl, i->results[0], lit); cv.any = true; }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                        continue;
                    }
                    if (i->op == IR_TUPLE_EXTRACT_OP && i->operand_count == 1 && i->at.index == 1 &&
                        i->result_count == 1 && !cv.pinned[i->results[0]->id]) {
                        IrInst *def = i->operands[0]->def;
                        if (def && def->op == IR_BUILTIN_OP && def->operand_count == 3) {
                            IrBuiltin oid = ir_find_builtin(def->at.text);
                            uint32_t bits = 0;
                            if (sc_is_ov_builtin(oid) && sc_is_trivial_int(def->operands[0], &bits) &&
                                sc_cvp_ov_proven_safe(&cv, oid, def->operands[0], def->operands[1], bits)) {
                                IrValue *z = sc_emit_int(f, i, i->results[0]->ty, 1u, 0);
                                if (z) {
                                    sc_repl_add(arena, &cv.rl, i->results[0], z);
                                    cv.any = true;
                                }
                            }
                        }
                        continue;
                    }
                    if (i->op == IR_SELECT_ENUM_OP && i->result_count == 1 && i->operand_count >= 2 &&
                        !cv.pinned[i->results[0]->id]) {
                        const Dcl *tag = sc_cvp_query_tag(&cv, i->operands[0]);
                        if (tag) {
                            IrValue *pick = NULL, *def_v = NULL;
                            for (uint32_t k = 0; k < i->at.case_count && k + 1 < i->operand_count; k++) {
                                const IrCase *c = &i->at.cases[k];
                                if (c->is_default) def_v = i->operands[k + 1];
                                else if (c->decl == tag) { pick = i->operands[k + 1]; break; }
                            }
                            if (!pick) pick = def_v;
                            if (pick && !pick->is_addr && pick->own == IR_NONE && pick->ty == i->results[0]->ty) {
                                sc_repl_add(arena, &cv.rl, i->results[0], pick);
                                cv.any = true;
                            }
                        }
                    }
                }
                /* Record exit snapshot if any successor is an eligible multi-pred join. */
                bool feeds_join = false;
                if (has_multi_pred && bb->last) {
                    for (uint32_t s = 0; s < bb->last->at.succ_count; s++) {
                        IrBlock *dst = bb->last->at.succs[s].block;
                        if (dst && dst->preds.count >= 2 && dst->preds.count <= SC_CVP_MAX_MULTI_PREDS) {
                            feeds_join = true;
                            break;
                        }
                    }
                }
                if (feeds_join) {
                    ScBlockSnap *sn = &snaps[bb->id];
                    sn->valid = true;
                    uint32_t rn = 0;
                    ScSnapRange *sr = ONE_NEW_N(arena, ScSnapRange, SC_CVP_MAX_SNAP_RANGES);
                    for (uint32_t k = cv.r_top; k > 0 && rn < SC_CVP_MAX_SNAP_RANGES; k--) {
                        uint32_t vid = cv.r_undo[k - 1].val_id;
                        IrValue *v = cv.r_undo[k - 1].val;
                        bool dup = false;
                        for (uint32_t j = 0; j < rn; j++) {
                            if (sr[j].val_id == vid) { dup = true; break; }
                        }
                        if (!dup && v && cv.has_range[vid]) {
                            sr[rn++] = (ScSnapRange){.val_id = vid, .val = v, .r = cv.ranges[vid]};
                        }
                    }
                    sn->ranges = sr;
                    sn->n_ranges = rn;
                    uint32_t fn = cv.f_top < SC_CVP_MAX_SNAP_FACTS ? cv.f_top : SC_CVP_MAX_SNAP_FACTS;
                    sn->facts = fn ? ONE_NEW_N(arena, ScFact, fn) : NULL;
                    for (uint32_t k = 0; k < fn; k++) {
                        sn->facts[k] = cv.facts[cv.f_top - fn + k];
                    }
                    sn->n_facts = fn;
                }
            }
        }
        if (fr->next_child != UINT32_MAX) {
            uint32_t cid = fr->next_child;
            fr->next_child = sorted_next[cid];
            stk[depth++] = (ScCvpFrame){
                .block_id = cid,
                .next_child = sorted_first[cid],
            };
        } else {
            cv.f_top = fr->f_top;
            bool popped = cv.r_top > fr->r_top;
            while (cv.r_top > fr->r_top) {
                ScRangeUndo u = cv.r_undo[--cv.r_top];
                cv.ranges[u.val_id] = u.prev;
                cv.has_range[u.val_id] = u.had_prev;
            }
            if (popped) sc_cvp_bump_memo(&cv);
            depth--;
        }
    }

    if (cv.any) {
        (void)sc_repl_apply(f, arena, &cv.rl);
        for (uint32_t k = 0; k < cv.dead.count; k++) {
            if (cv.dead.items[k]->block) ir_remove(cv.dead.items[k]);
        }
        if (folds.count) {
            for (uint32_t k = 0; k < folds.count; k++) {
                if (folds.items[k].term->block) {
                    (void)sc_rewrite_to_br(f, arena, folds.items[k].term, folds.items[k].succ_idx, NULL);
                }
            }
            ir_preds(f);
            (void)sc_remove_unreachable(m, f, arena);
        }
        (void)sc_dce_local(m, f, arena);
    }
    return cv.any;
}

/* ---- Cross-block DivRemPairs Helper ---- */

typedef struct ScDivEntry {
    IrBuiltin div_id;
    uint32_t a_id;
    uint32_t d_id;
    IrValue *q_val;
} ScDivEntry;

typedef struct ScDivFrame {
    uint32_t block_id;
    uint32_t top;
    uint32_t next_child;
    bool entered;
} ScDivFrame;

static bool sc_divrem_pairs_pass(IrModule *m, IrFunc *f, Arena *arena, ScFuncCache *cache) {
    if (!f->blocks.count || !f->value_count) return false;
    bool has_div = false, has_rem = false;
    for (uint32_t b = 0; b < f->blocks.count && !(has_div && has_rem); b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_BUILTIN_OP || i->operand_count != 2 || i->result_count != 1) continue;
            IrBuiltin id = ir_find_builtin(i->at.text);
            if (id == IR_BI_SDIV || id == IR_BI_UDIV) has_div = true;
            else if (id == IR_BI_SREM || id == IR_BI_UREM) has_rem = true;
        }
    }
    if (!has_div || !has_rem) return false;
    if (!sc_cache_domtree(f, arena, cache)) return false;
    ScDomTree dt = cache->dt;
    IrBlock **bmap = sc_cache_bmap(f, arena, cache);
    bool *pinned = sc_cache_pinned(m, f, arena, cache);

    enum { DIV_CAP = 64 };
    ScDivEntry divs[DIV_CAP];
    uint32_t dtop = 0;
    ScReplList rl = {0};
    InstVec dead = {0};
    bool any = false;

    ScDivFrame *stk = ONE_NEW_N(arena, ScDivFrame, dt.block_count + 1);
    uint32_t depth = 0;
    stk[depth++] = (ScDivFrame){
        .block_id = f->blocks.items[0]->id,
        .next_child = dt.first_child[f->blocks.items[0]->id],
    };

    while (depth) {
        ScDivFrame *fr = &stk[depth - 1];
        if (!fr->entered) {
            fr->entered = true;
            fr->top = dtop;
            IrBlock *bb = sc_block_by_id(f, fr->block_id, bmap);
            if (bb) {
                for (IrInst *i = bb->first; i; i = i->next) {
                    if (i->op != IR_BUILTIN_OP || i->operand_count != 2 || i->result_count != 1) continue;
                    IrBuiltin id = ir_find_builtin(i->at.text);
                    uint32_t bits = 0;
                    if (!sc_is_trivial_int(i->results[0], &bits)) continue;
                    IrValue *a = i->operands[0], *d = i->operands[1];
                    if (id == IR_BI_SDIV || id == IR_BI_UDIV) {
                        if (dtop < DIV_CAP) {
                            divs[dtop++] = (ScDivEntry){
                                .div_id = id, .a_id = a->id, .d_id = d->id, .q_val = i->results[0],
                            };
                        }
                    } else if ((id == IR_BI_SREM || id == IR_BI_UREM) && !pinned[i->results[0]->id]) {
                        if (id == IR_BI_UREM) {
                            uint64_t dc = 0;
                            uint32_t sh = 0;
                            if (sc_get_int_const(d, &dc, NULL) && sc_is_pow2(dc, &sh)) continue;
                        }
                        IrBuiltin want = (id == IR_BI_SREM) ? IR_BI_SDIV : IR_BI_UDIV;
                        IrValue *q = NULL;
                        for (uint32_t k = dtop; k > 0; k--) {
                            if (divs[k - 1].div_id == want &&
                                divs[k - 1].a_id == a->id &&
                                divs[k - 1].d_id == d->id) {
                                q = divs[k - 1].q_val;
                                break;
                            }
                        }
                        if (q && q->ty == i->results[0]->ty) {
                            IrValue *prod = sc_emit_bin_name(f, i, "mul", i->results[0]->ty, q, d);
                            IrValue *rem = prod ? sc_emit_bin_name(f, i, "sub", i->results[0]->ty, a, prod) : NULL;
                            if (rem) {
                                sc_repl_add(arena, &rl, i->results[0], rem);
                                *ONE_PUSH(arena, &dead) = i;
                                any = true;
                            }
                        }
                    }
                }
            }
        }
        if (fr->next_child != UINT32_MAX) {
            uint32_t cid = fr->next_child;
            fr->next_child = dt.next_sib[cid];
            stk[depth++] = (ScDivFrame){
                .block_id = cid,
                .next_child = dt.first_child[cid],
            };
        } else {
            dtop = fr->top;
            depth--;
        }
    }

    if (any) {
        (void)sc_repl_apply(f, arena, &rl);
        for (uint32_t k = 0; k < dead.count; k++) {
            if (dead.items[k]->block) ir_remove(dead.items[k]);
        }
        (void)sc_dce_local(m, f, arena);
    }
    return any;
}

/* ---- Pass 6: BDCE (Demanded-Bits Dead Code Elimination) ---- */

static uint64_t sc_low_mask_of(uint64_t d) {
    if (!d) return 0;
    int lz = __builtin_clzll(d);
    int msb = 63 - lz;
    return msb >= 63 ? ~UINT64_C(0) : ((UINT64_C(1) << (msb + 1)) - 1u);
}

static bool sc_bdce_pass(IrModule *m, IrFunc *f, Arena *arena, ScFuncCache *cache) {
    uint32_t vc = f->value_count;
    if (!vc || !f->blocks.count) return false;
    bool has_cand = false;
    for (uint32_t b = 0; b < f->blocks.count && !has_cand; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_BUILTIN_OP || i->result_count != 1) continue;
            if (i->operand_count == 2) {
                const IrValue *rhs = i->operands[1];
                if (!rhs || !rhs->def || rhs->def->op != IR_INTEGER_LITERAL_OP) continue;
                IrBuiltin id = ir_find_builtin(i->at.text);
                if (id == IR_BI_AND || id == IR_BI_OR || id == IR_BI_XOR ||
                    id == IR_BI_SHL || id == IR_BI_LSHR || id == IR_BI_ASHR) {
                    has_cand = true;
                    break;
                }
            } else if (i->operand_count == 1) {
                IrBuiltin id = ir_find_builtin(i->at.text);
                if (id == IR_BI_TRUNC || id == IR_BI_TRUNC_OR) {
                    has_cand = true;
                    break;
                }
            }
        }
    }
    if (!has_cand) return false;
    bool *pinned = sc_cache_pinned(m, f, arena, cache);
    uint64_t *dem = ONE_NEW_N(arena, uint64_t, vc);
    ValVec work = {0};
    bool *in_work = ONE_NEW_N(arena, bool, vc);

    /* Only defer demand for shapes the backward walk below can visit.
     * A bitcast to floating point or an extension past 64 bits otherwise
     * leaves its live integer input with zero demand. */
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            bool demands_all = true;
            if (i->op == IR_BUILTIN_OP && i->result_count == 1 &&
                sc_is_trivial_int(i->results[0], NULL) && !ir_may_call(i)) {
                IrBuiltin id = ir_find_builtin(i->at.text);
                bool binary = i->operand_count == 2 && i->operands[0]->ty == i->results[0]->ty &&
                              i->operands[1]->ty == i->results[0]->ty;
                if (i->operand_count == 1 || binary)
                    demands_all = !sc_is_pure_int_builtin(id) || id == IR_BI_CMP ||
                                  id == IR_BI_CTLZ || id == IR_BI_CTTZ ||
                                  id == IR_BI_CTPOP || id == IR_BI_BSWAP;
            }
            if (demands_all) {
                for (uint32_t n = 0; n < i->operand_count; n++) {
                    IrValue *v = i->operands[n];
                    uint32_t bits = 0;
                    if (!sc_is_trivial_int(v, &bits) || v->id >= vc) continue;
                    uint64_t all = sc_mask(bits);
                    if ((dem[v->id] | all) != dem[v->id]) {
                        dem[v->id] |= all;
                        if (!in_work[v->id]) { in_work[v->id] = true; *ONE_PUSH(arena, &work) = v; }
                    }
                }
            }
        }
    }
    /* Block params and pinned values demand all their bits for simplicity & soundness. */
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (uint32_t p = 0; p < bb->params.count; p++) {
            IrValue *pv = bb->params.items[p];
            uint32_t bits = 0;
            if (sc_is_trivial_int(pv, &bits) && pv->id < vc) {
                dem[pv->id] = sc_mask(bits);
                if (!in_work[pv->id]) { in_work[pv->id] = true; *ONE_PUSH(arena, &work) = pv; }
            }
        }
    }
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t r = 0; r < i->result_count; r++) {
                IrValue *rv = i->results[r];
                uint32_t bits = 0;
                if (rv->id < vc && pinned[rv->id] && sc_is_trivial_int(rv, &bits)) {
                    dem[rv->id] = sc_mask(bits);
                    if (!in_work[rv->id]) { in_work[rv->id] = true; *ONE_PUSH(arena, &work) = rv; }
                }
            }
        }
    }

    /* Propagate demanded bits backward through pure integer ops. */
    while (work.count) {
        IrValue *rv = work.items[--work.count];
        in_work[rv->id] = false;
        IrInst *i = rv->def;
        if (!i || i->result_count != 1 || i->op != IR_BUILTIN_OP) continue;
        uint32_t rbits = 0;
        if (!sc_is_trivial_int(rv, &rbits)) continue;
        uint64_t d = dem[rv->id] & sc_mask(rbits);
        if (!d) continue;
        IrBuiltin id = ir_find_builtin(i->at.text);

        if (i->operand_count == 1) {
            IrValue *a = i->operands[0];
            uint32_t ab = 0;
            if (!sc_is_trivial_int(a, &ab) || a->id >= vc) continue;
            uint64_t da = 0;
            switch (id) {
            case IR_BI_TRUNC: case IR_BI_TRUNC_OR:
                da = d & sc_mask(rbits); break;
            case IR_BI_ZEXT: case IR_BI_ZEXT_OR:
                da = d & sc_mask(ab); break;
            case IR_BI_SEXT: case IR_BI_SEXT_OR:
                da = d & sc_mask(ab);
                if (d & ~sc_mask(ab)) da |= (UINT64_C(1) << (ab - 1u));
                break;
            case IR_BI_BITCAST:
                da = d & sc_mask(ab); break;
            default:
                da = sc_mask(ab); break;
            }
            if ((dem[a->id] | da) != dem[a->id]) {
                dem[a->id] |= da;
                if (!in_work[a->id]) { in_work[a->id] = true; *ONE_PUSH(arena, &work) = a; }
            }
            continue;
        }
        if (i->operand_count == 2) {
            IrValue *a = i->operands[0], *b = i->operands[1];
            uint32_t ab = 0;
            if (!sc_is_trivial_int(a, &ab) || a->ty != b->ty || ab != rbits) continue;
            uint64_t mask = sc_mask(ab);
            uint64_t da = d, db = d;
            uint64_t ca = 0, cb = 0;
            bool ha = sc_get_int_const(a, &ca, NULL);
            bool hb = sc_get_int_const(b, &cb, NULL);
            switch (id) {
            case IR_BI_AND:
                if (hb) da = d & cb;
                if (ha) db = d & ca;
                break;
            case IR_BI_OR:
                if (hb) da = d & ~cb;
                if (ha) db = d & ~ca;
                break;
            case IR_BI_XOR:
                da = d; db = d;
                break;
            case IR_BI_ADD: case IR_BI_SUB: case IR_BI_MUL:
                da = sc_low_mask_of(d) & mask;
                db = da;
                break;
            case IR_BI_SHL:
                if (hb && cb < ab) { da = (d >> cb) & mask; db = mask; }
                else { da = mask; db = mask; }
                break;
            case IR_BI_LSHR:
                if (hb && cb < ab) { da = (d << cb) & mask; db = mask; }
                else { da = mask; db = mask; }
                break;
            case IR_BI_ASHR:
                if (hb && cb < ab) {
                    da = (d << cb) & mask;
                    uint64_t hi = mask & ~sc_mask(ab - (uint32_t)cb);
                    if (d & hi) da |= (UINT64_C(1) << (ab - 1u));
                    db = mask;
                } else {
                    da = mask; db = mask;
                }
                break;
            default:
                da = mask; db = mask;
                break;
            }
            if (a->id < vc && (dem[a->id] | da) != dem[a->id]) {
                dem[a->id] |= da;
                if (!in_work[a->id]) { in_work[a->id] = true; *ONE_PUSH(arena, &work) = a; }
            }
            if (b->id < vc && (dem[b->id] | db) != dem[b->id]) {
                dem[b->id] |= db;
                if (!in_work[b->id]) { in_work[b->id] = true; *ONE_PUSH(arena, &work) = b; }
            }
        }
    }

    /* Simplify ops whose non-demanded bits make them redundant or dead. */
    ScReplList rl = {0};
    bool any = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_BUILTIN_OP || i->result_count != 1) continue;
            IrValue *rv = i->results[0];
            uint32_t bits = 0;
            if (!rv->uses || !sc_is_trivial_int(rv, &bits) || rv->id >= vc || pinned[rv->id]) continue;
            IrBuiltin id = ir_find_builtin(i->at.text);
            if (!sc_is_pure_int_builtin(id) || sc_is_ov_builtin(id)) continue;
            uint64_t d = dem[rv->id] & sc_mask(bits);
            if (d == 0) {
                IrValue *z = sc_emit_int(f, i, rv->ty, bits, 0);
                if (z) { sc_repl_add(arena, &rl, rv, z); any = true; }
                continue;
            }
            if (i->operand_count == 2) {
                uint64_t c = 0;
                if (sc_get_int_const(i->operands[1], &c, NULL) &&
                    i->operands[0]->ty == rv->ty) {
                    if (id == IR_BI_AND && (d & c) == d) {
                        sc_repl_add(arena, &rl, rv, i->operands[0]); any = true;
                    } else if (id == IR_BI_AND && (d & c) == 0) {
                        IrValue *z = sc_emit_int(f, i, rv->ty, bits, 0);
                        if (z) { sc_repl_add(arena, &rl, rv, z); any = true; }
                    } else if ((id == IR_BI_OR || id == IR_BI_XOR) && (d & c) == 0) {
                        sc_repl_add(arena, &rl, rv, i->operands[0]); any = true;
                    }
                }
            }
        }
    }
    if (any) {
        (void)sc_repl_apply(f, arena, &rl);
        (void)sc_dce_local(m, f, arena);
    }
    return any;
}

/* ---- Pass 7: ADCE (Aggressive Dead Code Elimination) ---- */

static bool sc_adce_is_root(const IrInst *i, const bool *pinned, uint32_t pn) {
    if (!i) return false;
    for (uint32_t r = 0; r < i->result_count; r++) {
        if (i->results[r]->id < pn && pinned[i->results[r]->id]) return true;
    }
    if (i->op == IR_RETURN_OP || i->op == IR_THROW_OP || i->op == IR_UNWIND_OP ||
        i->op == IR_UNREACHABLE_OP || i->op == IR_COND_FAIL_OP ||
        i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP) {
        return true;
    }
    if (i->at.succ_count) return true;
    return !sc_is_pure_removable(i);
}

static bool sc_adce_pass(IrModule *m, IrFunc *f, Arena *arena, ScFuncCache *cache) {
    uint32_t bc = f->block_count;
    uint32_t vc = f->value_count;
    if (!f->blocks.count || !vc) return false;
    bool *pinned = sc_cache_pinned(m, f, arena, cache);
    uint32_t pn = cache->pinned_n;
    bool any_zero_use = false;
    for (uint32_t b = 0; b < f->blocks.count && !any_zero_use; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (!i->result_count) continue;
            bool z = true;
            for (uint32_t r = 0; r < i->result_count; r++) {
                if (i->results[r]->uses != 0 || (i->results[r]->id < pn && pinned[i->results[r]->id])) {
                    z = false;
                    break;
                }
            }
            if (z && sc_is_pure_removable(i)) { any_zero_use = true; break; }
        }
    }
    if (!any_zero_use) return false;

    bool *val_live = ONE_NEW_N(arena, bool, vc);
    bool *blk_live = ONE_NEW_N(arena, bool, bc ? bc : 1);
    InstVec work = {0};

    /* Seed worklist with all side-effecting roots + any value passed on block edges. */
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *i = bb->first; i; i = i->next) {
            if (sc_adce_is_root(i, pinned, pn)) {
                *ONE_PUSH(arena, &work) = i;
                if (bb->id < bc) blk_live[bb->id] = true;
            }
        }
    }

    /* Compute reverse-reachable live blocks via CFG control-dependence approximation:
     * keep terminators of every live block and every predecessor of a live block so
     * control flow (including infinite pure loops & trap ordering) stays exact. */
    while (work.count) {
        IrInst *i = work.items[--work.count];
        for (uint32_t n = 0; n < i->operand_count; n++) {
            IrValue *op = i->operands[n];
            if (op->id >= vc || val_live[op->id]) continue;
            val_live[op->id] = true;
            IrInst *def = op->def;
            if (def && def->block) {
                if (def->block->id < bc) blk_live[def->block->id] = true;
                *ONE_PUSH(arena, &work) = def;
            }
        }
    }

    /* Sweep every pure removable instruction whose results are all dead. */
    bool changed = false;
    for (uint32_t b = f->blocks.count; b > 0; b--) {
        IrBlock *bb = f->blocks.items[b - 1];
        for (IrInst *i = bb->last; i; ) {
            IrInst *prev = i->prev;
            if (sc_is_pure_removable(i)) {
                bool any_live = false;
                for (uint32_t r = 0; r < i->result_count; r++) {
                    IrValue *rv = i->results[r];
                    if (rv->id < vc && (val_live[rv->id] || pinned[rv->id])) {
                        any_live = true;
                        break;
                    }
                }
                if (!any_live) {
                    /* Detach even dead pure cycles cleanly by zeroing uses only when all
                     * uses are inside dead pure ops (already guaranteed because !val_live). */
                    bool zero_uses = true;
                    for (uint32_t r = 0; r < i->result_count; r++) {
                        if (i->results[r]->uses != 0) { zero_uses = false; break; }
                    }
                    if (zero_uses) {
                        ir_remove(i);
                        changed = true;
                    }
                }
            }
            i = prev;
        }
    }
    /* One more local sweep catches instructions freed by the reverse pass above. */
    if (changed) (void)sc_dce_local(m, f, arena);
    (void)blk_live;
    return changed;
}

/* ---- Public Entry Points ---- */

/* A vector operator can have a bound type context even when its signature
 * and every value in its body are concrete. Look through single-field
 * projections, constructors and trivial inout updates to expose one such
 * operation. Record the entire expansion before changing the caller. */
enum { SC_VEC_LIMIT = 32, SC_VEC_ARGS = 4 };
typedef struct {
    const IrInst *inst;
    uint32_t arg[SC_VEC_ARGS - 1];
} ScVecStep;

typedef struct {
    ScVecStep steps[SC_VEC_LIMIT];
    uint32_t next, operations;
} ScVecPlan;

/* These operations can be copied at the call site, even when the
 * rounding environment prevents us from discarding an unused result. */
static bool sc_vector_operation(const IrInst *i) {
    switch (ir_find_builtin(i->at.text)) {
    case IR_BI_FP_CEIL: case IR_BI_FP_FLOOR: case IR_BI_FP_TRUNC:
    case IR_BI_FP_ROUND: case IR_BI_FP_RINT: case IR_BI_FP_NEARBYINT:
    case IR_BI_FP_FMA:
        return true;
    default:
        return sc_is_pure_removable(i);
    }
}

/* A comparison followed by an extension of its sole result is one
 * full-width vector mask. Preserve the pair in the expansion plan. */
static bool sc_mask_extension(const IrInst *i) {
    if (i->operand_count != 1 || i->operands[0]->uses != 1 || !i->prev ||
        i->operands[0]->def != i->prev || i->prev->op != IR_BUILTIN_OP) return false;
    IrBuiltin op = ir_find_builtin(i->at.text), cmp = ir_find_builtin(i->prev->at.text);
    return (cmp == IR_BI_CMP || cmp == IR_BI_FCMP) &&
           (op == IR_BI_SEXT || op == IR_BI_ZEXT || op == IR_BI_SEXT_OR || op == IR_BI_ZEXT_OR);
}

static bool sc_vector_candidate(const IrFunc *c) {
    if (!c || c->blocks.count != 1 || c->value_count > SC_VEC_LIMIT || c->is_declaration ||
        c->stage != IR_CANONICAL || c->refused || c->is_dynamic_replaceable || c->context ||
        c->is_thunk || c->file_bound || c->inlinable_ext == 2 || c->defers.count ||
        dcl_inline_hint(c->decl) == DCL_INLINE_NEVER || !c->sig || c->sig->generics ||
        c->sig->async || c->sig->error || c->sig->caller_iso || c->sig->erased_iso ||
        c->sig->coro != IR_CORO_NONE || (c->sig->rep != IR_REP_THIN && c->sig->rep != IR_REP_METHOD))
        return false;
    return true;
}

static bool sc_vector_plan(ScVecPlan *plan, const IrInst *call, const uint32_t *args,
                           uint32_t *result, uint32_t depth) {
    if (depth > 4 || call->operand_count < 2 || call->operand_count > SC_VEC_ARGS ||
        call->at.subs || call->at.flags || call->result_count > 1) return false;
    const IrInst *ref = call->operands[0]->def;
    const IrFunc *c = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    if (!sc_vector_candidate(c)) return false;
    const IrBlock *entry = c->blocks.items[0];
    if (entry->params.count + 1 != call->operand_count || !entry->last ||
        entry->last->op != IR_RETURN_OP || entry->last->operand_count != call->result_count) return false;
    uint32_t map[SC_VEC_LIMIT] = {0};
    for (uint32_t k = 0; k < entry->params.count; ++k) {
        const IrValue *p = entry->params.items[k], *v = call->operands[k + 1];
        if (p->ty != v->ty || p->is_addr != v->is_addr || p->own != IR_NONE || v->own != IR_NONE ||
            !ty_known(p->ty) || ty_is_dependent(p->ty)) return false;
        map[p->id] = args[k];
    }
    for (const IrInst *i = entry->first; i; i = i->next) {
        if (i->result_count > 1 || i->operand_count > SC_VEC_ARGS) return false;
        const IrValue *v = i->result_count ? i->results[0] : NULL;
        if (i->op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC)) {
            map[v->id] = map[i->operands[0]->id];
            continue;
        }
        if (i->op == IR_END_ACCESS_OP) continue;
        if (v && (v->own != IR_NONE || v->is_addr || !ty_known(v->ty) || ty_is_dependent(v->ty)))
            return false;
        if (i->op == IR_FUNCTION_REF_OP || (i->op == IR_METATYPE_OP && i->at.number == TY_META_THIN))
            continue;   /* never materialized unless consumed, which rejects the plan */
        uint32_t in[SC_VEC_ARGS] = {0};
        for (uint32_t k = 0; k < i->operand_count; ++k) {
            in[k] = map[i->operands[k]->id];
            if (!in[k] && i->op != IR_APPLY_OP) return false;
        }
        switch (i->op) {
        case IR_RETURN_OP:
            if (call->result_count) {
                if (call->results[0]->ty != i->operands[0]->ty || call->results[0]->own != IR_NONE ||
                    call->results[0]->is_addr) return false;
                *result = in[0];
            }
            return true;
        case IR_APPLY_OP: {
            uint32_t nested = 0;
            if (!sc_vector_plan(plan, i, in + 1, &nested, depth + 1)) return false;
            if (v) map[v->id] = nested;
            continue;
        }
        case IR_STRUCT_OP: case IR_STRUCT_EXTRACT_OP:
            if (i->operand_count != 1) return false;
            break;
        case IR_LOAD_OP: case IR_STORE_OP:
            if (i->at.flags != IR_F_TRIVIAL) return false;
            break;
        case IR_BUILTIN_OP:
            if (!v || !ty_is(v->ty, TY_BUILTIN) || !sv_starts_with_cstr(v->ty->as.builtin, "Vec") ||
                !sc_vector_operation(i) || i->at.subs ||
                (!sc_mask_extension(i) && ++plan->operations > 1)) return false;
            break;
        default: return false;
        }
        if (i->operand_count >= SC_VEC_ARGS || plan->next == SC_VEC_LIMIT) return false;
        if (v) map[v->id] = plan->next;
        plan->steps[plan->next++] = (ScVecStep){i, {in[0], in[1], in[2]}};
    }
    return false;
}

static bool sc_expose_vector_ops(IrFunc *f, Arena *arena) {
    InstVec dead = {0};
    ValVec replacements = {0};
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *call = f->blocks.items[b]->first; call; call = call->next) {
            if (call->op != IR_APPLY_OP) continue;
            ScVecPlan plan;
            plan.next = SC_VEC_ARGS;
            plan.operations = 0;
            uint32_t result = 0;
            if (!sc_vector_plan(&plan, call, (uint32_t[]){1, 2, 3}, &result, 0) || !plan.operations) continue;
            IrValue *vals[SC_VEC_LIMIT] = {0};
            for (uint32_t k = 1; k < call->operand_count; ++k) vals[k] = call->operands[k];
            for (uint32_t s = SC_VEC_ARGS; s < plan.next; ++s) {
                const ScVecStep *step = &plan.steps[s];
                const IrInst *i = step->inst;
                IrValue *ops[SC_VEC_ARGS - 1];
                for (uint32_t k = 0; k < i->operand_count; ++k) ops[k] = vals[step->arg[k]];
                const Ty *ty = i->op == IR_BUILTIN_OP ? i->results[0]->ty : NULL;
                IrInst *copy = ir_insert_before(call, i->op, ops, i->operand_count, &i->at,
                                                ty ? &ty : NULL, ty ? 1 : 0);
                if (i->result_count) vals[s] = copy->results[0];
            }
            *ONE_PUSH(arena, &dead) = call;
            *ONE_PUSH(arena, &replacements) = vals[result];
        }
    }
    if (!dead.count) return false;
    IrValue **by = ONE_NEW_N(arena, IrValue *, f->value_count);
    for (uint32_t k = 0; k < dead.count; ++k)
        if (replacements.items[k]) by[dead.items[k]->results[0]->id] = replacements.items[k];
    ir_replace_uses(f, by);
    for (uint32_t k = 0; k < dead.count; ++k) ir_remove(dead.items[k]);
    return true;
}

/* Reject cycles between a projection and its use. Bounded backwards
 * traversal avoids multiplying work by moving it into a nested loop. */
static bool sc_reaches_once(const IrBlock *def, const IrBlock *use, unsigned *budget) {
    if (def == use) return true;
    if (!*budget || !use->preds.count) return false;
    --*budget;
    for (uint32_t k = 0; k < use->preds.count; ++k)
        if (!sc_reaches_once(def, use->preds.items[k], budget)) return false;
    return true;
}

/* A guaranteed argument lives through every call. Defer projecting a
 * borrowed field used only by a conditional call until that path is taken. */
static bool sc_sink_call_fields(IrFunc *f, ScFuncCache *cache) {
    bool changed = false;
    for (uint32_t k = 1; k < f->blocks.count; ++k) {
        IrBlock *bb = f->blocks.items[k];
        for (IrInst *call = bb->first; call; call = call->next) {
            if (call->op != IR_APPLY_OP) continue;
            for (uint32_t j = 1; j < call->operand_count; ++j) {
                IrValue *v = call->operands[j];
                IrInst *i = v->def;
                if (!i || i->op != IR_STRUCT_EXTRACT_OP || v->own != IR_GUARANTEED ||
                    v->uses != 1 || i->block == bb || i->block->last->op != IR_COND_BR_OP) continue;
                IrValue *base = i->operands[0];
                if (base->def || base->block != f->blocks.items[0] || base->own != IR_GUARANTEED)
                    continue;
                if (!cache->preds_valid) { ir_preds(f); cache->preds_valid = true; }
                unsigned budget = 24;
                if (!sc_reaches_once(i->block, bb, &budget)) continue;
                if (i->prev) i->prev->next = i->next;
                else i->block->first = i->next;
                i->next->prev = i->prev;
                i->block = bb;
                i->prev = call->prev;
                i->next = call;
                if (call->prev) call->prev->next = i;
                else bb->first = i;
                call->prev = i;
                changed = true;
            }
        }
    }
    return changed;
}

bool ir_opt_scalar_pass_with(IrModule *m, IrFunc *f, Arena *arena, uint32_t mask) {
    if (!m || !f || !arena || !mask) return false;
    if (f->is_declaration || f->refused || f->stage != IR_CANONICAL) return false;
    if (!f->blocks.count || !f->value_count) return false;
    if (m->cx && m->cx->options && m->cx->options->optimize == ONE_LEVEL_NONE) return false;

    bool any = (mask & IR_SCALAR_INSTCOMBINE) && !sc_keep_dbg(m) &&
               m->cx && m->cx->options && m->cx->options->optimize == ONE_LEVEL_SPEED &&
               sc_expose_vector_ops(f, arena);
    ScFuncCache cache = {0};
    uint32_t prev_changed = 0;
    for (int round = 0; round < SC_MAX_OUTER_ROUNDS; round++) {
        if (round == 2 && !(prev_changed & (IR_SCALAR_SCCP | IR_SCALAR_CVP))) break;
        ScFuncScan scan = sc_scan_func(f);
        uint32_t rc = 0;
        bool want_sccp = (round == 0)
            ? (f->blocks.count > 1 || scan.has_int_lit || scan.has_enum || scan.has_builtin)
            : ((mask == IR_SCALAR_SCCP) ||
               ((prev_changed & (IR_SCALAR_INSTCOMBINE | IR_SCALAR_REASSOCIATE |
                                 IR_SCALAR_GVN | IR_SCALAR_CVP | IR_SCALAR_BDCE)) &&
                ((prev_changed & (IR_SCALAR_SCCP | IR_SCALAR_CVP)) || f->blocks.count > 1)));
        if ((mask & IR_SCALAR_SCCP) && want_sccp) {
            if (sc_sccp_pass(m, f, arena, &cache)) { rc |= IR_SCALAR_SCCP; sc_cache_invalidate(&cache); }
        }
        bool want_ic = (round == 0)
            ? (scan.ic_cand_count != 0)
            : ((mask == IR_SCALAR_INSTCOMBINE) ||
               (rc & IR_SCALAR_SCCP) ||
               (prev_changed & (IR_SCALAR_SCCP | IR_SCALAR_REASSOCIATE |
                                IR_SCALAR_GVN | IR_SCALAR_CVP | IR_SCALAR_BDCE)));
        if ((mask & IR_SCALAR_INSTCOMBINE) && want_ic) {
            if (sc_instcombine_pass(m, f, arena, &cache)) { rc |= IR_SCALAR_INSTCOMBINE; sc_cache_invalidate(&cache); }
        }
        if ((mask & IR_SCALAR_REASSOCIATE) && round == 0 && scan.builtin_count >= 2u) {
            if (sc_reassociate_pass(m, f, arena, &cache)) { rc |= IR_SCALAR_REASSOCIATE; sc_cache_invalidate(&cache); }
        }
        bool want_gvn = (round == 0)
            ? (scan.gvn_cand_count >= 2u)
            : (scan.gvn_cand_count >= 2u &&
               ((mask == IR_SCALAR_GVN) ||
                (rc & (IR_SCALAR_SCCP | IR_SCALAR_INSTCOMBINE)) ||
                (prev_changed & (IR_SCALAR_SCCP | IR_SCALAR_INSTCOMBINE | IR_SCALAR_REASSOCIATE | IR_SCALAR_CVP))));
        if ((mask & IR_SCALAR_GVN) && want_gvn) {
            if (sc_gvn_pass(m, f, arena, &cache, scan.has_load_borrow, scan.gvn_cand_count)) {
                rc |= IR_SCALAR_GVN;
                sc_cache_invalidate(&cache);
            }
        }
        bool want_cvp = (round == 0)
            ? (scan.has_cond_term || scan.has_builtin)
            : ((scan.has_cond_term || scan.has_builtin) &&
               ((mask == IR_SCALAR_CVP) ||
                (rc & (IR_SCALAR_SCCP | IR_SCALAR_INSTCOMBINE | IR_SCALAR_GVN)) ||
                (prev_changed & (IR_SCALAR_SCCP | IR_SCALAR_INSTCOMBINE | IR_SCALAR_GVN))));
        if ((mask & IR_SCALAR_CVP) && want_cvp) {
            if (sc_cvp_pass(m, f, arena, &cache)) { rc |= IR_SCALAR_CVP; sc_cache_invalidate(&cache); }
        }
        if ((mask & (IR_SCALAR_CVP | IR_SCALAR_GVN)) && scan.has_builtin) {
            if (sc_divrem_pairs_pass(m, f, arena, &cache)) {
                rc |= (mask & IR_SCALAR_CVP) ? IR_SCALAR_CVP : IR_SCALAR_GVN;
                sc_cache_invalidate(&cache);
            }
        }
        if ((mask & IR_SCALAR_BDCE) && round == 0 && scan.has_builtin) {
            if (sc_bdce_pass(m, f, arena, &cache)) { rc |= IR_SCALAR_BDCE; sc_cache_invalidate(&cache); }
        }
        if ((mask & IR_SCALAR_ADCE) && round == 0 && scan.has_zero_use) {
            if (sc_adce_pass(m, f, arena, &cache)) { rc |= IR_SCALAR_ADCE; sc_cache_invalidate(&cache); }
        }
        if (!rc) break;
        prev_changed = rc;
        any = true;
    }
    if ((mask & IR_SCALAR_INSTCOMBINE) && !sc_keep_dbg(m) && m->cx && m->cx->options &&
        m->cx->options->optimize == ONE_LEVEL_SPEED && sc_sink_call_fields(f, &cache)) any = true;
    return any;
}

bool ir_opt_scalar_pass(IrModule *m, IrFunc *f, Arena *arena) {
    return ir_opt_scalar_pass_with(m, f, arena, IR_SCALAR_ALL);
}
