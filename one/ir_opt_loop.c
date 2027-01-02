/*
 * ir_opt_loop.c: general ownership- and IEEE-754-preserving loop optimizer.
 *
 * Strictly general: zero hardcoded stdlib symbols, zero benchmark-specific
 * patterns, zero FP reassociation or FMA contraction.
 *
 * Pipeline (innermost loops first):
 *   1. Scalar accumulator promotion (non-escaping trivial alloc_stack -> SSA params)
 *   2. LoopRotate (header-tested while -> bottom-tested do-while)
 *   3. LICM (invariant pure/FP expressions, alias-proven trivial loads)
 *   4. SimpleLoopUnswitch (hoist loop-invariant cond_br out of small loops)
 *   5. IndVarSimplify (canonical IV, SCEV-lite ranges, overflow & bounds check elim,
 *      affine exit-value folding, pointer strength reduction)
 *   6. LoopDeletion (delete provably terminating side-effect-free dead loops)
 *   7. LoopIdiomRecognize (disjoint contiguous trivial copy loop -> int_memcpy_*)
 *   8. LoopUnroll (full small constant-trip unroll + overflow-proof 2x/4x partial unroll)
 */
#include "ir_opt_loop.h"
#include "ir_opt_cfg.h"
#include "ir_effects.h"
#include "tl.h"

#include <limits.h>
#include <string.h>

enum {
    LP_MAX_BLOCKS       = 1024u, /* stay comfortably inside RA_MAX_BLOCKS (2048) */
    LP_MAX_LOOPS        = 64u,
    LP_MAX_PROMOTE      = 8u,
    LP_MAX_UNSWITCH_BLK = 24u,
    LP_MAX_UNSWITCH_INS = 128u,
    LP_MAX_UNROLL_FULL  = 16u,
    LP_MAX_UNROLL_COST  = 160u,
    LP_MAX_TRACE_OPS    = 4096u,
    LP_MAX_PARTIAL_INS  = 48u,
    LP_MAX_PARTIAL_4X   = 22u,
    LP_MAX_PATH_DEPTH   = 6u,
};

typedef ONE_VEC(IrBlock *) BlkVec;
typedef ONE_VEC(IrInst *) InstVec;
typedef ONE_VEC(IrValue *) ValVec;

typedef struct NatLoop {
    IrBlock *header;
    bool *in_loop;
    uint32_t bcap;
    BlkVec blocks;
    BlkVec latches;
    IrBlock *preheader;
    uint32_t inst_count;
} NatLoop;

/* ---- Basic queries ---- */

static bool keep_debug_scopes(const IrModule *m) {
    return m && m->cx && m->cx->options && m->cx->options->debug_variables;
}

static bool is_opt_size(const IrModule *m) {
    return m && m->cx && m->cx->options && m->cx->options->optimize == ONE_LEVEL_SIZE;
}

static bool sv_eq_lit(StrView s, const char *lit) {
    size_t n = strlen(lit);
    return s.len == n && (n == 0 || memcmp(s.ptr, lit, n) == 0);
}

static bool is_in_loop(const NatLoop *L, const IrBlock *b) {
    return b && b->id < L->bcap && L->in_loop[b->id];
}

static IrBlock *def_block(const IrValue *v) {
    return v ? (v->def ? v->def->block : v->block) : NULL;
}

static bool is_val_invariant(const NatLoop *L, const IrValue *v) {
    if (!v) return false;
    IrBlock *db = def_block(v);
    return db && !is_in_loop(L, db);
}

static bool is_val_invariant_or_lit(const NatLoop *L, const IrValue *v) {
    if (!v) return false;
    if (v->def && (v->def->op == IR_INTEGER_LITERAL_OP || v->def->op == IR_FLOAT_LITERAL_OP))
        return true;
    return is_val_invariant(L, v);
}

static bool is_builtin_ty(const Ty *ty, const char *name) {
    return ty && ty_is(ty, TY_BUILTIN) && sv_eq_lit(ty->as.builtin, name);
}

static bool builtin_int_bits(const Ty *ty, uint32_t *bits_out) {
    if (!ty || !ty_is(ty, TY_BUILTIN)) return false;
    StrView s = ty->as.builtin;
    if (sv_eq_lit(s, "Int64")) { if (bits_out) *bits_out = 64; return true; }
    if (sv_eq_lit(s, "Int32")) { if (bits_out) *bits_out = 32; return true; }
    if (sv_eq_lit(s, "Int16")) { if (bits_out) *bits_out = 16; return true; }
    if (sv_eq_lit(s, "Int8"))  { if (bits_out) *bits_out = 8;  return true; }
    if (sv_eq_lit(s, "Int1"))  { if (bits_out) *bits_out = 1;  return true; }
    return false;
}

static bool is_trivial_scalar_builtin(const Ty *ty) {
    if (!ty || !ty_is(ty, TY_BUILTIN)) return false;
    StrView s = ty->as.builtin;
    return sv_eq_lit(s, "Int64") || sv_eq_lit(s, "Int32") ||
           sv_eq_lit(s, "Int16") || sv_eq_lit(s, "Int8")  ||
           sv_eq_lit(s, "Int1")  || sv_eq_lit(s, "FPIEEE64") ||
           sv_eq_lit(s, "FPIEEE32") || sv_eq_lit(s, "RawPointer");
}

static uint64_t bit_mask_for_width(uint32_t bits) {
    return bits >= 64 ? UINT64_MAX : ((UINT64_C(1) << bits) - 1u);
}

static int64_t sign_extend_bits(uint64_t v, uint32_t bits) {
    if (bits >= 64) return (int64_t)v;
    uint64_t m = bit_mask_for_width(bits);
    v &= m;
    uint64_t sign = UINT64_C(1) << (bits - 1u);
    if (v & sign) v |= ~m;
    return (int64_t)v;
}

static bool parse_i64_lit(const IrValue *v, int64_t *out) {
    if (!v || !v->def || v->def->op != IR_INTEGER_LITERAL_OP) return false;
    StrView s = v->def->at.text;
    if (!s.ptr || !s.len) return false;
    bool neg = (s.ptr[0] == '-');
    uint32_t pos = (neg || s.ptr[0] == '+') ? 1u : 0u;
    if (pos >= s.len) return false;
    uint64_t u = 0;
    for (uint32_t k = pos; k < s.len; k++) {
        unsigned c = (unsigned)s.ptr[k];
        if (c < '0' || c > '9') return false;
        unsigned d = c - '0';
        if (u > (UINT64_MAX - d) / 10u) return false;
        u = u * 10u + d;
    }
    uint32_t bits = 64;
    if (builtin_int_bits(v->ty, &bits) && bits < 64) {
        if (neg) u = 0u - u;
        if (out) *out = sign_extend_bits(u, bits);
        return true;
    }
    if (neg) {
        if (u > (UINT64_C(1) << 63)) return false;
        u = 0u - u;
    }
    if (out) *out = (int64_t)u;
    return true;
}

static bool bi_matches_prefix(StrView text, const char *prefix) {
    size_t n = strlen(prefix);
    return text.len >= n && memcmp(text.ptr, prefix, n) == 0;
}

static bool is_pure_nontrapping_builtin(const IrInst *i) {
    if (i->op != IR_BUILTIN_OP) return false;
    StrView t = i->at.text;
    IrBuiltin id = ir_find_builtin(t);
    switch (id) {
    case IR_BI_ADD: case IR_BI_SUB: case IR_BI_MUL:
    case IR_BI_AND: case IR_BI_OR: case IR_BI_XOR:
    case IR_BI_SHL: case IR_BI_ASHR: case IR_BI_LSHR:
    case IR_BI_SADD_O: case IR_BI_UADD_O:
    case IR_BI_SSUB_O: case IR_BI_USUB_O:
    case IR_BI_SMUL_O: case IR_BI_UMUL_O:
    case IR_BI_CMP:
    case IR_BI_TRUNC: case IR_BI_SEXT: case IR_BI_ZEXT:
    case IR_BI_TRUNC_OR: case IR_BI_SEXT_OR: case IR_BI_ZEXT_OR:
    case IR_BI_BITCAST:
    case IR_BI_PTR_TO_INT: case IR_BI_INT_TO_PTR:
    case IR_BI_CTLZ: case IR_BI_CTTZ: case IR_BI_CTPOP: case IR_BI_BSWAP:
    case IR_BI_ZERO:
    /* Strict IEEE-754 pure operations (no rounding/reassociation changes). */
    case IR_BI_FADD: case IR_BI_FSUB: case IR_BI_FMUL: case IR_BI_FDIV:
    case IR_BI_FNEG: case IR_BI_FCMP:
    case IR_BI_FPEXT: case IR_BI_FPTRUNC:
    case IR_BI_FP_TO_SI: case IR_BI_FP_TO_UI:
    case IR_BI_SI_TO_FP: case IR_BI_UI_TO_FP:
    case IR_BI_FP_ROUND: case IR_BI_FP_RINT: case IR_BI_FP_NEARBYINT:
    case IR_BI_FP_TRUNC: case IR_BI_FP_FLOOR: case IR_BI_FP_CEIL:
    case IR_BI_FP_ABS: case IR_BI_FP_SQRT: case IR_BI_FP_COPYSIGN:
    case IR_BI_FP_MAXNUM: case IR_BI_FP_MINNUM:
        return true;
    default:
        return false;
    }
}

static bool is_safe_trapping_divrem_const(const IrInst *i) {
    if (i->op != IR_BUILTIN_OP || i->operand_count != 2) return false;
    IrBuiltin id = ir_find_builtin(i->at.text);
    int64_t d = 0;
    if (!parse_i64_lit(i->operands[1], &d) || d == 0) return false;
    if (id == IR_BI_UDIV || id == IR_BI_UREM) return true;
    if (id == IR_BI_SDIV || id == IR_BI_SREM) {
        if (d != -1) return true;
        int64_t n = 0;
        uint32_t bits = 64;
        builtin_int_bits(i->operands[0]->ty, &bits);
        int64_t minv = bits >= 64 ? INT64_MIN : -(INT64_C(1) << (bits - 1u));
        return parse_i64_lit(i->operands[0], &n) && n != minv;
    }
    return false;
}

static bool is_licm_pure_inst(const IrInst *i) {
    if (!i || (ir_op_info[i->op].flags & (IR_OPF_TERM | IR_OPF_CALL | IR_OPF_SUSPEND | IR_OPF_YIELD)))
        return false;
    for (uint32_t r = 0; r < i->result_count; r++) {
        if (i->results[r]->own != IR_NONE) return false;
    }
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_STRING_LITERAL_OP:
    case IR_FUNCTION_REF_OP:
    case IR_METATYPE_OP:
    case IR_GLOBAL_ADDR_OP:
    case IR_STRUCT_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_ENUM_OP:
    case IR_SELECT_ENUM_OP:
    case IR_UNCHECKED_BITCAST_OP:
    case IR_ADDRESS_TO_POINTER_OP:
    case IR_POINTER_TO_ADDRESS_OP:
    case IR_INDEX_ADDR_OP:
    case IR_INDEX_RAW_POINTER_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_TUPLE_ELEMENT_ADDR_OP:
    case IR_REF_ELEMENT_ADDR_OP:
    case IR_REF_TAIL_ADDR_OP:
    case IR_PROJECT_BOX_OP:
    case IR_UNCHECKED_ADDR_CAST_OP:
        return true;
    case IR_BUILTIN_OP:
        return is_pure_nontrapping_builtin(i) || is_safe_trapping_divrem_const(i);
    default:
        return false;
    }
}

static bool is_no_side_effect_inst(const IrInst *i) {
    if (is_licm_pure_inst(i)) return true;
    switch (i->op) {
    case IR_DEBUG_VALUE_OP:
    case IR_BR_OP:
    case IR_COND_BR_OP:
    case IR_SWITCH_VALUE_OP:
    case IR_SWITCH_ENUM_OP:
        return true;
    default:
        return false;
    }
}

static bool is_cloneable_inst(const IrInst *i) {
    if (!i) return false;
    if (ir_op_info[i->op].flags & (IR_OPF_SUSPEND | IR_OPF_YIELD)) return false;
    switch (i->op) {
    case IR_ALLOC_STACK_OP:
    case IR_DEALLOC_STACK_OP:
    case IR_ALLOC_BOX_OP:
    case IR_DEALLOC_BOX_OP:
    case IR_ALLOC_REF_OP:
    case IR_ALLOC_REF_DYNAMIC_OP:
    case IR_DEALLOC_REF_OP:
    case IR_DEALLOC_PARTIAL_REF_OP:
    case IR_ALLOC_PACK_OP:
    case IR_DEALLOC_PACK_OP:
    case IR_ALLOC_ERROR_BOX_OP:
    case IR_DEALLOC_ERROR_BOX_OP:
    case IR_BEGIN_BORROW_OP:
    case IR_END_BORROW_OP:
    case IR_LOAD_BORROW_OP:
    case IR_STORE_BORROW_OP:
    case IR_BEGIN_ACCESS_OP:
    case IR_END_ACCESS_OP:
    case IR_BEGIN_APPLY_OP:
    case IR_END_APPLY_OP:
    case IR_ABORT_APPLY_OP:
    case IR_PARTIAL_APPLY_OP:
    case IR_COPY_VALUE_OP:
    case IR_DESTROY_VALUE_OP:
    case IR_MOVE_VALUE_OP:
    case IR_END_LIFETIME_OP:
    case IR_COPY_ADDR_OP:
    case IR_DESTROY_ADDR_OP:
    case IR_LOAD_REF_OP:
    case IR_STORE_REF_OP:
    case IR_APPLY_OP:
    case IR_TRY_APPLY_OP:
    case IR_CHECKED_CAST_BR_OP:
    case IR_CHECKED_CAST_ADDR_BR_OP:
    case IR_DYNAMIC_METHOD_BR_OP:
    case IR_OPEN_PACK_ELEMENT_OP:
    case IR_OPEN_EXISTENTIAL_ADDR_OP:
    case IR_OPEN_EXISTENTIAL_REF_OP:
    case IR_OPEN_EXISTENTIAL_META_OP:
    case IR_OPEN_ERROR_BOX_OP:
    case IR_THROW_OP:
    case IR_UNWIND_OP:
    case IR_UNREACHABLE_OP:
        return false;
    default:
        break;
    }
    for (uint32_t r = 0; r < i->result_count; r++) {
        if (i->results[r]->own != IR_NONE) return false;
    }
    if (i->op == IR_LOAD_OP && !(i->at.flags & IR_F_TRIVIAL)) return false;
    if (i->op == IR_STORE_OP && !(i->at.flags & IR_F_TRIVIAL)) return false;
    return true;
}

/* ---- Instruction list helpers ---- */

static void unlink_inst(IrInst *inst) {
    if (inst->prev) inst->prev->next = inst->next;
    else inst->block->first = inst->next;
    if (inst->next) inst->next->prev = inst->prev;
    else inst->block->last = inst->prev;
    inst->block = NULL;
    inst->prev = inst->next = NULL;
}

static void move_inst_before(IrInst *inst, IrInst *place) {
    if (!inst || !place || inst == place || (inst->block == place->block && inst->next == place)) return;
    unlink_inst(inst);
    inst->block = place->block;
    inst->prev = place->prev;
    inst->next = place;
    if (place->prev) place->prev->next = inst;
    else place->block->first = inst;
    place->prev = inst;
}

static void detach_and_drop_inst(IrInst *inst) {
    for (uint32_t k = 0; k < inst->operand_count; k++) inst->operands[k]->uses--;
    unlink_inst(inst);
}

static void replace_single_value(IrFunc *f, Arena *arena, IrValue *old_v, IrValue *new_v) {
    if (!old_v || !new_v || old_v == new_v) return;
    uint32_t vc = f->value_count;
    if (old_v->id >= vc) return;
    IrValue **by = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
    by[old_v->id] = new_v;
    ir_replace_uses(f, by);
}

static void set_inst_operand(IrInst *i, uint32_t idx, IrValue *new_v) {
    IrValue *old_v = i->operands[idx];
    if (old_v == new_v) return;
    old_v->uses--;
    new_v->uses++;
    i->operands[idx] = new_v;
}

static IrValue *emit_bi(IrB *b, IrInst *before, const char *name, const Ty *rty,
                        IrValue *const *ops, uint32_t n) {
    IrAttrs at = {.text = sv_from_cstr(name)};
    IrInst *ni = before
        ? ir_insert_before(before, IR_BUILTIN_OP, ops, n, &at, rty ? &rty : NULL, rty ? 1 : 0)
        : irb_inst(b, IR_BUILTIN_OP, ops, n, &at, rty ? &rty : NULL, rty ? 1 : 0);
    return (ni && ni->result_count == 1) ? ni->results[0] : NULL;
}

static const char *bi_int_name(Arena *arena, const char *prefix, uint32_t bits) {
    const char *suf = (bits == 64) ? "Int64" : (bits == 32) ? "Int32" :
                      (bits == 16) ? "Int16" : (bits == 8) ? "Int8" : "Int1";
    size_t pl = strlen(prefix), sl = strlen(suf);
    char *buf = ONE_NEW_N(arena, char, pl + sl + 1);
    memcpy(buf, prefix, pl);
    memcpy(buf + pl, suf, sl + 1);
    return buf;
}

static IrValue *emit_int_lit_at(IrB *b, IrInst *before, const Ty *ty, int64_t val) {
    char num[32];
    uint64_t mag;
    int pos = 0;
    if (val < 0) {
        num[pos++] = '-';
        mag = 0u - (uint64_t)val;
    } else {
        mag = (uint64_t)val;
    }
    char rev[24];
    int rn = 0;
    if (mag == 0) rev[rn++] = '0';
    while (mag) { rev[rn++] = (char)('0' + (mag % 10u)); mag /= 10u; }
    while (rn--) num[pos++] = rev[rn];
    num[pos] = '\0';
    char *astr = ONE_NEW_N(b->f->module->cx->arena, char, (uint32_t)pos + 1u);
    memcpy(astr, num, (uint32_t)pos + 1u);
    IrAttrs at = {.ty = ty, .text = sv_from_cstr(astr)};
    IrInst *ni = before
        ? ir_insert_before(before, IR_INTEGER_LITERAL_OP, NULL, 0, &at, NULL, 0)
        : irb_inst(b, IR_INTEGER_LITERAL_OP, NULL, 0, &at, NULL, 0);
    return (ni && ni->result_count == 1) ? ni->results[0] : NULL;
}

static void rewrite_br_to(IrInst *term, IrBlock *dst, IrValue *const *args, uint32_t n) {
    IrFunc *f = term->block->func;
    IrBlock *blk = term->block;
    IrB b = {.m = f->module, .f = f, .block = blk, .loc = term->loc, .scope = term->scope};
    IrSucc s = {.block = dst, .first = 0, .count = n};
    detach_and_drop_inst(term);
    irb_at(&b, blk);
    (void)irb_inst(&b, IR_BR_OP, n ? args : NULL, n,
                   &(IrAttrs){.succs = &s, .succ_count = 1}, NULL, 0);
}

static void rewrite_cond_br(IrInst *term, IrValue *cond,
                            IrBlock *yes, IrValue *const *yargs, uint32_t yn,
                            IrBlock *no, IrValue *const *nargs, uint32_t nn,
                            Arena *arena) {
    IrFunc *f = term->block->func;
    IrBlock *blk = term->block;
    IrB b = {.m = f->module, .f = f, .block = blk, .loc = term->loc, .scope = term->scope};
    uint32_t total = 1u + yn + nn;
    IrValue **ops = ONE_NEW_N(arena, IrValue *, total);
    ops[0] = cond;
    if (yn) memcpy(ops + 1u, yargs, yn * sizeof(IrValue *));
    if (nn) memcpy(ops + 1u + yn, nargs, nn * sizeof(IrValue *));
    IrSucc succs[2] = {
        {.block = yes, .first = 1u, .count = yn},
        {.block = no,  .first = 1u + yn, .count = nn},
    };
    IrAttrs at = {.succs = succs, .succ_count = 2, .number = IR_OPEN};
    detach_and_drop_inst(term);
    irb_at(&b, blk);
    (void)irb_inst(&b, IR_COND_BR_OP, ops, total, &at, NULL, 0);
}

static IrInst *clone_inst(IrB *cb, IrInst *before, const IrInst *src,
                          IrValue *const *vmap, uint32_t vcap,
                          IrBlock *const *bmap, uint32_t bcap,
                          Arena *arena, IrValue **vmap_out) {
    IrValue **ops = src->operand_count ? ONE_NEW_N(arena, IrValue *, src->operand_count) : NULL;
    for (uint32_t k = 0; k < src->operand_count; k++) {
        IrValue *ov = src->operands[k];
        if (ov->id < vcap && vmap[ov->id]) ops[k] = vmap[ov->id];
        else ops[k] = ov;
    }
    IrAttrs at = src->at;
    if (at.succ_count) {
        IrSucc *ns = ONE_NEW_N(arena, IrSucc, at.succ_count);
        for (uint32_t s = 0; s < at.succ_count; s++) {
            ns[s] = at.succs[s];
            IrBlock *dst = ns[s].block;
            if (bmap && dst && dst->id < bcap && bmap[dst->id]) ns[s].block = bmap[dst->id];
        }
        at.succs = ns;
    }
    const Ty **rtypes = NULL;
    uint32_t rcount = 0;
    if (src->op == IR_BUILTIN_OP && src->result_count) {
        rtypes = ONE_NEW_N(arena, const Ty *, src->result_count);
        for (uint32_t r = 0; r < src->result_count; r++) rtypes[r] = src->results[r]->ty;
        rcount = src->result_count;
    }
    IrInst *ni = before
        ? ir_insert_before(before, src->op, ops, src->operand_count, &at, rtypes, rcount)
        : irb_inst(cb, src->op, ops, src->operand_count, &at, rtypes, rcount);
    if (!ni || ni->result_count != src->result_count) return NULL;
    if (vmap_out) {
        for (uint32_t r = 0; r < src->result_count; r++) {
            if (src->results[r]->id < vcap) vmap_out[src->results[r]->id] = ni->results[r];
        }
    }
    return ni;
}

/* Remove unreachable blocks safely (preserving entry block & scope-pinned blocks). */
static bool remove_unreachable(IrModule *m, IrFunc *f, Arena *arena) {
    if (!f->blocks.count) return false;
    uint32_t rn = 0;
    IrBlock *const *order = ir_order(f, arena, &rn);
    uint32_t bcap = f->block_count ? f->block_count : 1;
    bool *keep = ONE_NEW_N(arena, bool, bcap);
    for (uint32_t k = 0; k < rn; k++) {
        if (order[k]->id < bcap) keep[order[k]->id] = true;
    }
    keep[f->blocks.items[0]->id] = true;
    if (keep_debug_scopes(m)) {
        for (uint32_t s = 0; s < f->scopes.count; s++) {
            const IrValue *v = f->scopes.items[s]->value;
            IrBlock *db = def_block(v);
            if (db && db->id < bcap) keep[db->id] = true;
        }
    }
    uint32_t dropped = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (bb->id < bcap && keep[bb->id]) continue;
        for (IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) i->operands[k]->uses--;
        }
        dropped++;
    }
    if (!dropped) return false;
    uint32_t out = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (bb->id < bcap && keep[bb->id]) f->blocks.items[out++] = bb;
    }
    f->blocks.count = out;
    ir_preds(f);
    return true;
}

/* ---- Natural loop analysis ---- */

static uint32_t find_loops(IrFunc *f, Arena *arena, NatLoop *out, uint32_t max_loops) {
    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    uint32_t bcap = f->block_count ? f->block_count : 1;
    uint32_t nloops = 0;

    /* Index loops by header id. */
    uint32_t *hdr_idx = ONE_NEW_N(arena, uint32_t, bcap);
    for (uint32_t k = 0; k < bcap; k++) hdr_idx[k] = UINT32_MAX;

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *src = f->blocks.items[b];
        if (!src->last) continue;
        for (uint32_t s = 0; s < src->last->at.succ_count; s++) {
            IrBlock *dst = src->last->at.succs[s].block;
            if (!dst || dst == f->blocks.items[0]) continue;
            if (!ir_dominates(dom, dst, src)) continue;
            uint32_t li = hdr_idx[dst->id];
            if (li == UINT32_MAX) {
                if (nloops >= max_loops) continue;
                li = nloops++;
                hdr_idx[dst->id] = li;
                out[li] = (NatLoop){
                    .header = dst,
                    .in_loop = ONE_NEW_N(arena, bool, bcap),
                    .bcap = bcap,
                };
                out[li].in_loop[dst->id] = true;
                *ONE_PUSH(arena, &out[li].blocks) = dst;
            }
            bool dup_latch = false;
            for (uint32_t k = 0; k < out[li].latches.count; k++) {
                if (out[li].latches.items[k] == src) { dup_latch = true; break; }
            }
            if (!dup_latch) *ONE_PUSH(arena, &out[li].latches) = src;
        }
    }

    /* Backward DFS from latches to collect natural loop body. */
    for (uint32_t li = 0; li < nloops; li++) {
        NatLoop *L = &out[li];
        BlkVec work = {0};
        for (uint32_t k = 0; k < L->latches.count; k++) {
            IrBlock *lb = L->latches.items[k];
            if (!L->in_loop[lb->id]) {
                L->in_loop[lb->id] = true;
                *ONE_PUSH(arena, &L->blocks) = lb;
                *ONE_PUSH(arena, &work) = lb;
            }
        }
        while (work.count) {
            IrBlock *cur = work.items[--work.count];
            for (uint32_t p = 0; p < cur->preds.count; p++) {
                IrBlock *pb = cur->preds.items[p];
                if (!pb || L->in_loop[pb->id]) continue;
                L->in_loop[pb->id] = true;
                *ONE_PUSH(arena, &L->blocks) = pb;
                *ONE_PUSH(arena, &work) = pb;
            }
        }
        uint32_t ic = 0;
        for (uint32_t k = 0; k < L->blocks.count; k++) {
            for (const IrInst *i = L->blocks.items[k]->first; i; i = i->next) ic++;
        }
        L->inst_count = ic;
    }

    /* Sort innermost first (smallest block count, then instruction count). */
    for (uint32_t i = 1; i < nloops; i++) {
        NatLoop tmp = out[i];
        uint32_t j = i;
        while (j > 0 && (out[j - 1].blocks.count > tmp.blocks.count ||
                         (out[j - 1].blocks.count == tmp.blocks.count &&
                          out[j - 1].inst_count > tmp.inst_count))) {
            out[j] = out[j - 1];
            j--;
        }
        out[j] = tmp;
    }
    return nloops;
}

static IrBlock *ensure_preheader(IrFunc *f, NatLoop *L, Arena *arena) {
    IrBlock *hdr = L->header;
    ir_preds(f);
    BlkVec ext = {0};
    for (uint32_t p = 0; p < hdr->preds.count; p++) {
        IrBlock *pb = hdr->preds.items[p];
        if (!pb || is_in_loop(L, pb)) continue;
        bool dup = false;
        for (uint32_t k = 0; k < ext.count; k++) if (ext.items[k] == pb) dup = true;
        if (!dup) *ONE_PUSH(arena, &ext) = pb;
    }
    if (!ext.count) return NULL;
    if (ext.count == 1) {
        IrBlock *cand = ext.items[0];
        if (cand->last && cand->last->op == IR_BR_OP &&
            cand->last->at.succ_count == 1 && cand->last->at.succs[0].block == hdr) {
            L->preheader = cand;
            return cand;
        }
    }
    if (f->block_count >= LP_MAX_BLOCKS) return NULL;
    /* Verify all external incoming terminators are simple redirectable branches. */
    for (uint32_t k = 0; k < ext.count; k++) {
        IrInst *t = ext.items[k]->last;
        if (!t) return NULL;
        if (t->op != IR_BR_OP && t->op != IR_COND_BR_OP && t->op != IR_SWITCH_VALUE_OP)
            return NULL;
    }
    IrB b = {.m = f->module, .f = f, .loc = hdr->first ? hdr->first->loc : f->loc};
    IrBlock *ph = irb_block(&b);
    uint32_t np = hdr->params.count;
    IrValue **ph_params = np ? ONE_NEW_N(arena, IrValue *, np) : NULL;
    for (uint32_t k = 0; k < np; k++) {
        IrValue *hp = hdr->params.items[k];
        if (hp->own != IR_NONE) {
            /* Keep block list clean if we bail early. */
            f->blocks.count--;
            return NULL;
        }
        ph_params[k] = irb_param(&b, ph, hp->ty, hp->is_addr, hp->own);
    }
    irb_at(&b, ph);
    irb_br(&b, hdr, ph_params, np);
    for (uint32_t k = 0; k < ext.count; k++) {
        IrInst *t = ext.items[k]->last;
        for (uint32_t s = 0; s < t->at.succ_count; s++) {
            if (t->at.succs[s].block == hdr) t->at.succs[s].block = ph;
        }
    }
    ir_preds(f);
    L->preheader = ph;
    return ph;
}

/* Split an exit edge src->dst (when dst has >1 pred) into a fresh block so
 * edge-local stores/phivals never affect other predecessors of dst. */
static IrBlock *split_exit_edge(IrFunc *f, IrInst *term, uint32_t succ_idx, Arena *arena) {
    IrBlock *dst = term->at.succs[succ_idx].block;
    if (f->block_count >= LP_MAX_BLOCKS) return NULL;
    IrSucc *sc = &term->at.succs[succ_idx];
    uint32_t ec = sc->count;
    IrB b = {.m = f->module, .f = f, .loc = term->loc};
    IrBlock *mid = irb_block(&b);
    IrValue **args = ec ? ONE_NEW_N(arena, IrValue *, ec) : NULL;
    for (uint32_t k = 0; k < ec; k++) {
        IrValue *ov = term->operands[sc->first + k];
        if (ov->own != IR_NONE) {
            f->blocks.count--;
            return NULL;
        }
        args[k] = irb_param(&b, mid, ov->ty, ov->is_addr, ov->own);
    }
    irb_at(&b, mid);
    irb_br(&b, dst, args, ec);
    sc->block = mid;
    return mid;
}

/* Follow single-field trivial struct wrapper chain from alloc_stack address. */
static bool is_single_field_trivial_struct(OneCx *cx, const Ty *ty, const Dcl **field_out) {
    if (!ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    if (!d || d->kind != DCL_STRUCT || (d->flags & DCL_F_NONCOPYABLE)) return false;
    if (!ty_is_dependent(ty)) {
        TlClass tc = tl_class(cx, ty, NULL);
        if (!tc.known || !tc.trivial || !tc.copyable) return false;
    }
    DclList fl;
    if (!dcl_fields(cx, d, &fl) || fl.count != 1) return false;
    const Ty *ft = ty_of_member(cx, ty, fl.items[0], NULL);
    if (!ft) return false;
    if (is_trivial_scalar_builtin(ft) || is_single_field_trivial_struct(cx, ft, NULL)) {
        if (field_out) *field_out = fl.items[0];
        return true;
    }
    return false;
}

static bool scalar_slot_mode(const IrFunc *f, const IrValue *slot, const Ty **promo_ty_out,
                             bool *is_whole_out, bool **addresses, Arena *arena) {
    if (!slot || !slot->is_addr) return false;
    OneCx *cx = f->module->cx;
    const Ty *ty = slot->ty;
    if (!is_trivial_scalar_builtin(ty) && !is_single_field_trivial_struct(cx, ty, NULL))
        return false;

    /* Determine leaf scalar builtin type by peeling single-field structs. */
    const Ty *leaf = ty;
    for (uint32_t d = 0; d < LP_MAX_PATH_DEPTH && !is_trivial_scalar_builtin(leaf); d++) {
        const Dcl *fd = NULL;
        if (!is_single_field_trivial_struct(cx, leaf, &fd) || !fd) return false;
        leaf = ty_of_member(cx, leaf, fd, NULL);
    }
    if (!is_trivial_scalar_builtin(leaf)) return false;

    /* Collect static projections before checking uses. Scanning once
     * per access scope would be quadratic for repeated short loops. */
    uint32_t vcap = f->value_count ? f->value_count : 1;
    bool *seen = ONE_NEW_N(arena, bool, vcap);
    seen[slot->id] = true;
    bool grew;
    do {
        grew = false;
        for (uint32_t b = 0; b < f->blocks.count; ++b) {
            for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if ((i->op != IR_BEGIN_ACCESS_OP && i->op != IR_STRUCT_ELEMENT_ADDR_OP) ||
                    !seen[i->operands[0]->id] || seen[i->results[0]->id]) continue;
                if (i->op == IR_BEGIN_ACCESS_OP && (i->at.flags & IR_F_DYNAMIC)) return false;
                seen[i->results[0]->id] = true;
                grew = true;
            }
        }
    } while (grew);
    bool saw_whole = false, saw_leaf = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                if (!seen[i->operands[k]->id]) continue;
                switch (i->op) {
                case IR_LOAD_OP: {
                    if (!(i->at.flags & IR_F_TRIVIAL)) return false;
                    const Ty *lt = i->results[0]->ty;
                    if (lt == ty) saw_whole = true;
                    else if (lt == leaf) saw_leaf = true;
                    else return false;
                    break;
                }
                case IR_STORE_OP: {
                    if (k != 1 || !(i->at.flags & IR_F_TRIVIAL)) return false;
                    const Ty *st = i->operands[0]->ty;
                    if (st == ty) saw_whole = true;
                    else if (st == leaf) saw_leaf = true;
                    else return false;
                    break;
                }
                case IR_DEALLOC_STACK_OP:
                    if (!slot->def) return false;
                    break;
                case IR_DEBUG_VALUE_OP:
                case IR_BEGIN_ACCESS_OP:
                case IR_END_ACCESS_OP:
                case IR_STRUCT_ELEMENT_ADDR_OP:
                    break;
                default:
                    return false;
                }
            }
        }
    }
    /* Prefer uniform access mode: all whole-struct OR all projected-leaf. */
    if (saw_whole && saw_leaf && ty != leaf) return false;
    bool use_whole = saw_whole || (ty == leaf);
    if (promo_ty_out) *promo_ty_out = use_whole ? ty : leaf;
    if (is_whole_out) *is_whole_out = use_whole;
    if (addresses) *addresses = seen;
    return true;
}

static bool is_non_escaping_stack_slot(const IrFunc *f, const IrValue *slot,
                                       const IrInst *const *path_out, uint32_t *depth_out,
                                       const Ty **leaf_ty_out, Arena *arena) {
    (void)path_out;
    (void)depth_out;
    return slot && slot->def && slot->def->op == IR_ALLOC_STACK_OP &&
           scalar_slot_mode(f, slot, leaf_ty_out, NULL, NULL, arena);
}

/* Reconstruct leaf scalar address from a non-escaping single-field alloc_stack
 * by inserting struct_element_addr hops before `place`. */
static IrValue *project_to_leaf(IrFunc *f, IrValue *slot, IrInst *place, const Ty *leaf_ty) {
    OneCx *cx = f->module->cx;
    IrValue *cur = slot;
    IrB b = {.m = f->module, .f = f, .block = place->block, .loc = place->loc, .scope = place->scope};
    (void)b;
    for (uint32_t d = 0; d < LP_MAX_PATH_DEPTH && cur->ty != leaf_ty; d++) {
        const Dcl *fd = NULL;
        if (!is_single_field_trivial_struct(cx, cur->ty, &fd) || !fd) return NULL;
        IrAttrs at = {.decl = fd};
        IrInst *ni = ir_insert_before(place, IR_STRUCT_ELEMENT_ADDR_OP, &cur, 1, &at, NULL, 0);
        if (!ni || ni->result_count != 1) return NULL;
        cur = ni->results[0];
    }
    return cur->ty == leaf_ty ? cur : NULL;
}

/* ---- Pass 1: Scalar Accumulator Promotion (alloc_stack -> header SSA params) ---- */

typedef struct PromoteCand {
    IrValue *slot;
    const Ty *leaf_ty;
    bool is_whole;
    bool has_store;
    bool *is_slot_addr;
    uint32_t vcap;
    IrValue *hdr_param;
    IrValue *cur_val_tmp;
} PromoteCand;

static bool slot_addr_belongs(const PromoteCand *c, const IrValue *v) {
    return v && v->id < c->vcap && c->is_slot_addr[v->id];
}

/* The address set is closed over every use of a nonescaping scalar.
 * Walk backward to the last write, stopping at a join. Reading just
 * any dominating store would miss an intervening conditional update. */
static IrValue *slot_seed(const PromoteCand *c, IrBlock *bb) {
    if (!c->slot->def) return NULL;
    for (unsigned budget = 4; budget; --budget) {
        for (IrInst *i = bb->last; i; i = i->prev) {
            if (i == c->slot->def) return NULL;
            if (i->op != IR_STORE_OP || !slot_addr_belongs(c, i->operands[1])) continue;
            IrValue *v = i->operands[0];
            return v->ty == c->leaf_ty && v->own == IR_NONE && !v->is_addr ? v : NULL;
        }
        if (bb->preds.count != 1) break;
        bb = bb->preds.items[0];
    }
    return NULL;
}

static bool has_dom_store_to_slot(const IrFunc *f, const IrDom *dom, const IrBlock *target,
                                  const PromoteCand *c) {
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (!ir_dominates(dom, bb, target)) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (i->op == IR_STORE_OP && slot_addr_belongs(c, i->operands[1])) return true;
        }
    }
    return false;
}

static bool loop_has_unspecialized_dispatch(const NatLoop *L) {
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        for (const IrInst *i = L->blocks.items[bi]->first; i; i = i->next) {
            if (i->op == IR_WITNESS_METHOD_OP ||
                i->op == IR_OPEN_EXISTENTIAL_ADDR_OP ||
                i->op == IR_OPEN_EXISTENTIAL_REF_OP)
                return true;
        }
    }
    return false;
}

static bool promote_loop_slots(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena, bool inout) {
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    if (!inout && loop_has_unspecialized_dispatch(L)) return false;
    IrBlock *hdr = L->header;
    IrBlock *ph = L->preheader;
    if (!ph || !ph->last || ph->last->op != IR_BR_OP) return false;
    if (L->blocks.count > 16 || L->latches.count == 0) return false;
    /* Only promote when all header params are trivial. */
    for (uint32_t p = 0; p < hdr->params.count; p++) {
        if (hdr->params.items[p]->own != IR_NONE) return false;
    }

    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);

    /* Find candidate slots defined strictly outside the loop. */
    PromoteCand cands[LP_MAX_PROMOTE];
    uint32_t ncands = 0;
    uint32_t vcap = f->value_count ? f->value_count : 1;

    for (uint32_t b = 0; b < L->blocks.count && ncands < LP_MAX_PROMOTE; b++) {
        IrBlock *bb = L->blocks.items[b];
        for (const IrInst *i = bb->first; i && ncands < LP_MAX_PROMOTE; i = i->next) {
            if (i->op != IR_LOAD_OP && i->op != IR_STORE_OP) continue;
            if (!(i->at.flags & IR_F_TRIVIAL)) continue;
            IrValue *addr = (i->op == IR_LOAD_OP) ? i->operands[0] : i->operands[1];
            /* Trace back to an allocation or an exclusive argument. */
            IrValue *root = addr;
            for (uint32_t st = 0; st < 16 && root->def; st++) {
                if (root->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                    root->def->op == IR_BEGIN_ACCESS_OP)
                    root = root->def->operands[0];
                else break;
            }
            if (inout) {
                if (root->def || root->block != f->blocks.items[0]) continue;
                uint32_t arg = root->index - ir_sig_first_param(f->sig);
                if (arg >= f->sig->param_count || f->sig->params[arg].conv != IR_INDIRECT_INOUT)
                    continue;
            } else if (!root->def || root->def->op != IR_ALLOC_STACK_OP) continue;
            if (is_in_loop(L, def_block(root))) continue;
            if (!ir_dominates(dom, def_block(root), ph)) continue;

            bool dup = false;
            for (uint32_t k = 0; k < ncands; k++) {
                if (cands[k].slot == root) { dup = true; break; }
            }
            if (dup) continue;

            const Ty *promo_ty = NULL;
            bool is_whole = false;
            bool *addr_set;
            if (!scalar_slot_mode(f, root, &promo_ty, &is_whole, &addr_set, arena)) continue;
            PromoteCand c = {
                .slot = root,
                .leaf_ty = promo_ty,
                .is_whole = is_whole,
                .is_slot_addr = addr_set,
                .vcap = vcap,
            };
            /* An inout argument arrives initialized. A stack slot must
             * have a dominating store before its first preheader load. */
            if (!inout && !has_dom_store_to_slot(f, dom, ph, &c)) continue;
            /* Must actually have at least one load and one store in loop, or one store. */
            bool has_ld = false, has_st = false;
            for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
                for (const IrInst *it = L->blocks.items[bi]->first; it; it = it->next) {
                    if (it->op == IR_LOAD_OP && slot_addr_belongs(&c, it->operands[0])) has_ld = true;
                    if (it->op == IR_STORE_OP && slot_addr_belongs(&c, it->operands[1])) has_st = true;
                }
            }
            if (inout ? (!has_ld || !has_st) : (!has_ld && !has_st)) continue;
            /* An external argument must retain the original write trace,
             * including zero writes on an empty loop. Forward its reads
             * from the current value and keep stores in program order. */
            c.has_store = has_st && !inout;
            /* Check every loop block is reachable from header and has no internal
             * unreachable/throw exits we can't track cleanly. */
            bool safe_cfg = true;
            for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
                IrInst *t = L->blocks.items[bi]->last;
                if (!t) { safe_cfg = false; break; }
                if (inout && t->op != IR_BR_OP && t->op != IR_COND_BR_OP) { safe_cfg = false; break; }
                for (uint32_t s = 0; s < t->at.succ_count; s++) {
                    IrBlock *to = t->at.succs[s].block;
                    if (!is_in_loop(L, to) && t->op != IR_BR_OP &&
                        t->op != IR_COND_BR_OP && t->op != IR_SWITCH_VALUE_OP) {
                        safe_cfg = false;
                        break;
                    }
                }
            }
            if (!safe_cfg) continue;
            cands[ncands++] = c;
        }
    }
    if (!ncands) return false;

    /* Make sure every writeback edge can be split before removing
     * stores. A failed split must never lose a live output. */
    uint32_t capacity = f->block_count;
    for (uint32_t j = 0; !inout && j < L->blocks.count; ++j) {
        IrInst *t = L->blocks.items[j]->last;
        if (t->op == IR_BR_OP) continue;
        for (uint32_t k = 0; k < t->at.succ_count; ++k) {
            IrSucc edge = t->at.succs[k];
            if (is_in_loop(L, edge.block)) continue;
            if (capacity++ >= LP_MAX_BLOCKS) return false;
            for (uint32_t a = 0; a < edge.count; ++a)
                if (t->operands[edge.first + a]->own != IR_NONE) return false;
        }
    }

    /* For simple intra-loop SSA promotion: require that every block inside the
     * loop has either a single predecessor in the loop, OR is the header, OR
     * all values are unchanged across the join (Wait: for general multi-block
     * diamonds inside the loop we can pass the live value as a block param on
     * every loop block with >1 loop-internal pred!).
     * Even cleaner: only add block params to loop blocks whose predecessors
     * have differing stores — we compute exact per-block entry/exit values
     * for EVERY block in the loop! */
    /* 0. Ensure header-only or RPO-clean internal CFG BEFORE mutating IR. */
    uint32_t bcap = f->block_count ? f->block_count : 1;
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        if (bb == hdr) continue;
        for (uint32_t p = 0; p < bb->preds.count; p++) {
            IrBlock *pb = bb->preds.items[p];
            if (!is_in_loop(L, pb)) return false; /* multi-entry irreducible loop */
            if (!ir_dominates(dom, pb, bb) && bb->preds.count > 1) {
                if (ir_dominates(dom, bb, pb)) return false;
            }
        }
    }
    BlkVec topo = {0};
    bool *visited = ONE_NEW_N(arena, bool, bcap);
    *ONE_PUSH(arena, &topo) = hdr;
    visited[hdr->id] = true;
    for (uint32_t iter = 0; iter < L->blocks.count && topo.count < L->blocks.count; iter++) {
        for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
            IrBlock *bb = L->blocks.items[bi];
            if (visited[bb->id]) continue;
            bool ready = true;
            for (uint32_t p = 0; p < bb->preds.count; p++) {
                IrBlock *pb = bb->preds.items[p];
                if (is_in_loop(L, pb) && !visited[pb->id]) { ready = false; break; }
            }
            if (ready) {
                visited[bb->id] = true;
                *ONE_PUSH(arena, &topo) = bb;
            }
        }
    }
    if (topo.count != L->blocks.count) return false;
    /* Pre-validate predecessor order before mutating IR so an out-of-topo or
     * empty-pred single-predecessor block can never read a NULL out_val. */
    uint32_t *topo_pos = ONE_NEW_N(arena, uint32_t, bcap);
    for (uint32_t bi = 0; bi < bcap; bi++) topo_pos[bi] = UINT32_MAX;
    for (uint32_t ti = 0; ti < topo.count; ti++) {
        IrBlock *bb = topo.items[ti];
        if (!bb || bb->id >= bcap) return false;
        topo_pos[bb->id] = ti;
    }
    for (uint32_t ti = 1; ti < topo.count; ti++) {
        IrBlock *bb = topo.items[ti];
        if (bb->preds.count == 0) return false;
        if (bb->preds.count == 1) {
            IrBlock *pb = bb->preds.items[0];
            if (!pb || pb->id >= bcap || !visited[pb->id] || topo_pos[pb->id] >= ti)
                return false;
        } else {
            for (uint32_t p = 0; p < bb->preds.count; p++) {
                IrBlock *pb = bb->preds.items[p];
                if (!pb || pb->id >= bcap || !visited[pb->id]) return false;
            }
        }
    }
    /* Also verify every candidate leaf_addr can be projected before mutating! */
    for (uint32_t ci = 0; ci < ncands; ci++) {
        if (cands[ci].is_whole) continue;
        const Ty *tcur = cands[ci].slot->ty;
        for (uint32_t d = 0; d < LP_MAX_PATH_DEPTH && tcur != cands[ci].leaf_ty; d++) {
            const Dcl *fd = NULL;
            if (!is_single_field_trivial_struct(f->module->cx, tcur, &fd) || !fd) return false;
            tcur = ty_of_member(f->module->cx, tcur, fd, NULL);
        }
        if (tcur != cands[ci].leaf_ty) return false;
    }

    IrValue **in_val = ONE_NEW_N(arena, IrValue *, bcap * ncands);
    IrValue **out_val = ONE_NEW_N(arena, IrValue *, bcap * ncands);
    IrB b = {.m = m, .f = f, .loc = hdr->first ? hdr->first->loc : f->loc};

    /* Seed each new header parameter from a reaching store or a preheader load. */
    uint32_t orig_hdr_params = hdr->params.count;
    IrValue **ph_new_args = ONE_NEW_N(arena, IrValue *, orig_hdr_params + ncands);
    for (uint32_t k = 0; k < orig_hdr_params; k++) {
        ph_new_args[k] = ph->last->operands[k];
    }
    for (uint32_t ci = 0; ci < ncands; ci++) {
        IrValue *seed = slot_seed(&cands[ci], ph);
        if (!seed) {
            IrValue *leaf_addr = cands[ci].is_whole
                ? cands[ci].slot
                : project_to_leaf(f, cands[ci].slot, ph->last, cands[ci].leaf_ty);
            if (!leaf_addr) return false;
            IrInst *ld = ir_insert_before(ph->last, IR_LOAD_OP, &leaf_addr, 1,
                                          &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            if (!ld || ld->result_count != 1) return false;
            seed = ld->results[0];
        }
        ph_new_args[orig_hdr_params + ci] = seed;
        cands[ci].hdr_param = irb_param(&b, hdr, cands[ci].leaf_ty, false, IR_NONE);
        in_val[hdr->id * ncands + ci] = cands[ci].hdr_param;
    }
    rewrite_br_to(ph->last, hdr, ph_new_args, orig_hdr_params + ncands);

    /* 3. Determine which non-header loop blocks need params (where preds may write). */
    bool *need_param = ONE_NEW_N(arena, bool, bcap * ncands);
    /* First conservatively mark any block with >= 2 preds if ANY candidate is stored in loop. */
    for (uint32_t ti = 1; ti < topo.count; ti++) {
        IrBlock *bb = topo.items[ti];
        if (bb->preds.count >= 2) {
            for (uint32_t ci = 0; ci < ncands; ci++) {
                need_param[bb->id * ncands + ci] = true;
                in_val[bb->id * ncands + ci] = irb_param(&b, bb, cands[ci].leaf_ty, false, IR_NONE);
            }
        }
    }

    /* 4. Forward loads and eliminate stores inside every loop block in topo order. */
    InstVec to_drop = {0};
    uint32_t cur_vcap = f->value_count;
    IrValue **by = ONE_NEW_N(arena, IrValue *, cur_vcap + 64u * ncands + 64u);
    uint32_t by_cap = cur_vcap + 64u * ncands + 64u;

    for (uint32_t ti = 0; ti < topo.count; ti++) {
        IrBlock *bb = topo.items[ti];
        IrValue *cur[LP_MAX_PROMOTE];
        for (uint32_t ci = 0; ci < ncands; ci++) {
            if (bb == hdr || need_param[bb->id * ncands + ci]) {
                cur[ci] = in_val[bb->id * ncands + ci];
            } else {
                /* Single loop-internal predecessor (pre-validated in topo order). */
                IrBlock *pb = bb->preds.count ? bb->preds.items[0] : NULL;
                IrValue *pv = (pb && pb->id < bcap) ? out_val[pb->id * ncands + ci] : NULL;
                cur[ci] = pv ? pv : in_val[hdr->id * ncands + ci];
            }
        }
        for (IrInst *i = bb->first; i; i = i->next) {
            if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL)) {
                for (uint32_t ci = 0; ci < ncands; ci++) {
                    if (slot_addr_belongs(&cands[ci], i->operands[0])) {
                        if (i->results[0]->id < by_cap) by[i->results[0]->id] = cur[ci];
                        *ONE_PUSH(arena, &to_drop) = i;
                        break;
                    }
                }
            } else if (i->op == IR_STORE_OP && (i->at.flags & IR_F_TRIVIAL)) {
                for (uint32_t ci = 0; ci < ncands; ci++) {
                    if (slot_addr_belongs(&cands[ci], i->operands[1])) {
                        IrValue *sv = i->operands[0];
                        while (sv->id < by_cap && by[sv->id] && by[sv->id] != sv)
                            sv = by[sv->id];
                        cur[ci] = sv;
                        if (!inout) *ONE_PUSH(arena, &to_drop) = i;
                        break;
                    }
                }
            }
        }
        for (uint32_t ci = 0; ci < ncands; ci++) out_val[bb->id * ncands + ci] = cur[ci];
    }

    /* Apply all load-forwarding replacements across the function. */
    /* First ensure `by` fits current value_count. */
    if (f->value_count > by_cap) {
        IrValue **nby = ONE_NEW_N(arena, IrValue *, f->value_count);
        memcpy(nby, by, by_cap * sizeof(IrValue *));
        by = nby;
    }
    ir_replace_uses(f, by);

    /* Remove replaced loads and eliminated stores. */
    for (uint32_t k = 0; k < to_drop.count; k++) {
        IrInst *di = to_drop.items[k];
        if (di->block && (di->result_count == 0 || di->results[0]->uses == 0))
            detach_and_drop_inst(di);
    }
    /* Sweep dead non-dynamic begin_access / end_access left on promoted slots in the loop. */
    for (uint32_t ti = 0; ti < topo.count; ti++) {
        IrBlock *bb = topo.items[ti];
        for (IrInst *i = bb->first; i; ) {
            IrInst *next = i->next;
            if (i->op == IR_END_ACCESS_OP) {
                IrValue *ba = i->operands[0];
                bool is_prom = false;
                for (uint32_t ci = 0; ci < ncands; ci++) {
                    if (slot_addr_belongs(&cands[ci], ba)) { is_prom = true; break; }
                }
                if (is_prom && ba->uses == 1) {
                    detach_and_drop_inst(i);
                    if (ba->def && ba->def->op == IR_BEGIN_ACCESS_OP && ba->def->block)
                        detach_and_drop_inst(ba->def);
                }
            }
            i = next;
        }
    }

    /* 5. Update every edge leaving a loop block:
     *    - backedge to hdr: append out_val[bb]
     *    - internal edge to block with need_param: append out_val[bb]
     *    - exit edge leaving loop: split edge if needed & store out_val[bb] back to slot. */
    for (uint32_t ti = 0; ti < topo.count; ti++) {
        IrBlock *bb = topo.items[ti];
        IrInst *t = bb->last;
        if (!t || !t->at.succ_count) continue;

        bool changed_term = false;
        IrSucc *ns = ONE_NEW_N(arena, IrSucc, t->at.succ_count);
        ValVec nops = {0};
        uint32_t own = ir_own_operands(t);
        for (uint32_t k = 0; k < own; k++) *ONE_PUSH(arena, &nops) = t->operands[k];

        for (uint32_t s = 0; s < t->at.succ_count; s++) {
            IrSucc sc = t->at.succs[s];
            IrBlock *dst = sc.block;
            uint32_t first = nops.count;
            for (uint32_t k = 0; k < sc.count; k++)
                *ONE_PUSH(arena, &nops) = t->operands[sc.first + k];

            if (dst == hdr || (is_in_loop(L, dst) && need_param[dst->id * ncands])) {
                for (uint32_t ci = 0; ci < ncands; ci++) {
                    IrValue *ev = out_val[bb->id * ncands + ci];
                    if (!ev) ev = in_val[hdr->id * ncands + ci];
                    while (ev->id < by_cap && by[ev->id] && by[ev->id] != ev) ev = by[ev->id];
                    *ONE_PUSH(arena, &nops) = ev;
                }
                changed_term = true;
            }
            ns[s] = (IrSucc){.block = dst, .first = first, .count = nops.count - first};
        }
        if (changed_term) {
            IrAttrs at = t->at;
            at.succs = ns;
            IrOp top = t->op;
            IrB tb = {.m = m, .f = f, .block = bb, .loc = t->loc, .scope = t->scope};
            detach_and_drop_inst(t);
            irb_at(&tb, bb);
            (void)irb_inst(&tb, top, nops.items, nops.count, &at, NULL, 0);
            t = bb->last;
        }
        /* Handle exit edges leaving the loop. */
        if (inout) continue;
        for (uint32_t s = 0; s < t->at.succ_count; s++) {
            IrBlock *dst = t->at.succs[s].block;
            if (is_in_loop(L, dst)) continue;
            IrBlock *store_blk = NULL;
            if (t->at.succ_count == 1 && t->op == IR_BR_OP) {
                store_blk = bb;
            } else {
                store_blk = split_exit_edge(f, t, s, arena);
                if (!store_blk) continue;
            }
            for (uint32_t ci = 0; ci < ncands; ci++) {
                if (!cands[ci].has_store) continue;
                IrValue *ev = out_val[bb->id * ncands + ci];
                if (!ev) ev = in_val[hdr->id * ncands + ci];
                while (ev->id < by_cap && by[ev->id] && by[ev->id] != ev) ev = by[ev->id];
                IrValue *la = cands[ci].is_whole
                    ? cands[ci].slot
                    : project_to_leaf(f, cands[ci].slot, store_blk->last, cands[ci].leaf_ty);
                if (!la) continue;
                IrValue *sops[2] = {ev, la};
                (void)ir_insert_before(store_blk->last, IR_STORE_OP, sops, 2,
                                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            }
        }
    }

    ir_preds(f);
    return true;
}

/* ---- Pass 2: LoopRotate (while -> do-while with preheader guard) ---- */

static bool try_rotate_loop(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    IrBlock *hdr = L->header;
    IrBlock *ph = L->preheader;
    if (!ph || !ph->last || ph->last->op != IR_BR_OP) return false;
    if (L->latches.count != 1) return false;
    IrBlock *latch = L->latches.items[0];
    if (latch == hdr || !latch->last || latch->last->op != IR_BR_OP) return false;
    if (!hdr->last || hdr->last->op != IR_COND_BR_OP) return false;
    if (f->block_count + 2u >= LP_MAX_BLOCKS) return false;

    IrBlock *s0 = hdr->last->at.succs[0].block;
    IrBlock *s1 = hdr->last->at.succs[1].block;
    bool in0 = is_in_loop(L, s0);
    bool in1 = is_in_loop(L, s1);
    if (in0 == in1) return false; /* header must have one body edge and one exit edge */
    uint32_t body_idx = in0 ? 0u : 1u;
    uint32_t exit_idx = 1u - body_idx;
    IrSucc body_sc = hdr->last->at.succs[body_idx];
    IrSucc exit_sc = hdr->last->at.succs[exit_idx];
    if (body_sc.count != 0 || exit_sc.count > 4u) return false;
    IrBlock *body = in0 ? s0 : s1;
    IrBlock *exit_bb = in0 ? s1 : s0;
    bool cond_enters_on_true = in0;
    if (body == hdr || exit_bb == hdr || body == exit_bb) return false;
    if (body->preds.count != 1 || body->params.count != 0) return false;
    if (exit_sc.count == 0) {
        if (exit_bb->preds.count != 1 || exit_bb->params.count != 0) return false;
    } else {
        if (exit_bb->params.count != exit_sc.count) return false;
        for (uint32_t k = 0; k < exit_sc.count; k++) {
            const IrValue *ev = hdr->last->operands[exit_sc.first + k];
            if (!ev || ev->own != IR_NONE || ev->is_addr) return false;
        }
    }

    /* Check all header params are trivial. */
    uint32_t np = hdr->params.count;
    for (uint32_t k = 0; k < np; k++) {
        if (hdr->params.items[k]->own != IR_NONE) return false;
    }

    /* Header instructions must be small, pure/non-trapping, and trivial. */
    uint32_t hcount = 0;
    for (const IrInst *i = hdr->first; i && i != hdr->last; i = i->next) {
        if (!is_licm_pure_inst(i)) return false;
        hcount++;
        if (hcount > 16) return false;
    }

    /* Do not rotate loops containing unresolved generic/existential dispatch
     * so caller-side specialization can still recognize and clone the loop. */
    if (loop_has_unspecialized_dispatch(L)) return false;

    /* Collect header values (params + instruction results) used outside hdr (in loop or exit). */
    ValVec hdr_vals = {0};
    for (uint32_t k = 0; k < np; k++) *ONE_PUSH(arena, &hdr_vals) = hdr->params.items[k];
    for (const IrInst *i = hdr->first; i && i != hdr->last; i = i->next) {
        for (uint32_t r = 0; r < i->result_count; r++) *ONE_PUSH(arena, &hdr_vals) = i->results[r];
    }

    /* Refuse if any header value is used in a non-loop block OTHER than exit_bb
     * (e.g. a break-exit block not dominated by exit_bb). */
    uint32_t vcap = f->value_count ? f->value_count : 1;
    bool *used_in_body = ONE_NEW_N(arena, bool, vcap);
    bool *used_in_exit = ONE_NEW_N(arena, bool, vcap);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (bb == hdr) continue;
        bool inl = is_in_loop(L, bb);
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                IrValue *op = i->operands[k];
                if (op->id < vcap) {
                    if (inl) {
                        used_in_body[op->id] = true;
                    } else if (bb == exit_bb) {
                        used_in_exit[op->id] = true;
                    } else if (def_block(op) == hdr) {
                        return false;
                    }
                }
            }
        }
    }

    /* For header defs (non-params) used outside header, skip only if > 4 (keeps param count tiny). */
    ValVec body_live = {0}, exit_live = {0};
    for (uint32_t k = 0; k < hdr_vals.count; k++) {
        IrValue *hv = hdr_vals.items[k];
        if (hv->id < vcap && used_in_body[hv->id]) *ONE_PUSH(arena, &body_live) = hv;
        if (hv->id < vcap && used_in_exit[hv->id]) *ONE_PUSH(arena, &exit_live) = hv;
    }
    if (body_live.count > 16 || exit_live.count > 16) return false;
    if (exit_sc.count > 0 && exit_live.count > 0) return false;

    IrB cb = {.m = m, .f = f, .loc = hdr->last->loc};

    /* 1. Add block params on body (for body_live) and exit_bb (for exit_live). */
    IrValue **body_params = body_live.count ? ONE_NEW_N(arena, IrValue *, body_live.count) : NULL;
    for (uint32_t k = 0; k < body_live.count; k++) {
        body_params[k] = irb_param(&cb, body, body_live.items[k]->ty,
                                   body_live.items[k]->is_addr, body_live.items[k]->own);
    }
    IrValue **exit_params = exit_live.count ? ONE_NEW_N(arena, IrValue *, exit_live.count) : NULL;
    for (uint32_t k = 0; k < exit_live.count; k++) {
        exit_params[k] = irb_param(&cb, exit_bb, exit_live.items[k]->ty,
                                   exit_live.items[k]->is_addr, exit_live.items[k]->own);
    }

    /* 2. Replace uses of hdr_vals in loop body blocks with body_params, and in
     *    non-loop blocks with exit_params. */
    uint32_t cur_vc = f->value_count;
    IrValue **body_map = ONE_NEW_N(arena, IrValue *, cur_vc);
    IrValue **exit_map = ONE_NEW_N(arena, IrValue *, cur_vc);
    for (uint32_t k = 0; k < body_live.count; k++) body_map[body_live.items[k]->id] = body_params[k];
    for (uint32_t k = 0; k < exit_live.count; k++) exit_map[exit_live.items[k]->id] = exit_params[k];

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (bb == hdr) continue;
        IrValue *const *rmap = is_in_loop(L, bb) ? body_map : exit_map;
        for (IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                IrValue *ov = i->operands[k];
                if (ov->id < cur_vc && rmap[ov->id]) {
                    ov->uses--;
                    rmap[ov->id]->uses++;
                    i->operands[k] = rmap[ov->id];
                }
            }
        }
    }

    /* 3. Clone header into preheader (mapping header params to ph->last operands). */
    IrValue **ph_vmap = ONE_NEW_N(arena, IrValue *, cur_vc);
    for (uint32_t k = 0; k < np; k++) {
        ph_vmap[hdr->params.items[k]->id] = ph->last->operands[k];
    }
    for (const IrInst *hi = hdr->first; hi && hi != hdr->last; hi = hi->next) {
        if (!clone_inst(&cb, ph->last, hi, ph_vmap, cur_vc, NULL, 0, arena, ph_vmap))
            return false;
    }
    IrValue *ph_cond = hdr->last->operands[0];
    if (ph_cond->id < cur_vc && ph_vmap[ph_cond->id]) ph_cond = ph_vmap[ph_cond->id];
    IrValue **ph_bargs = body_live.count ? ONE_NEW_N(arena, IrValue *, body_live.count) : NULL;
    for (uint32_t k = 0; k < body_live.count; k++) {
        IrValue *v = body_live.items[k];
        ph_bargs[k] = (v->id < cur_vc && ph_vmap[v->id]) ? ph_vmap[v->id] : v;
    }
    uint32_t exit_argc = exit_sc.count ? exit_sc.count : exit_live.count;
    IrValue **ph_eargs = exit_argc ? ONE_NEW_N(arena, IrValue *, exit_argc) : NULL;
    for (uint32_t k = 0; k < exit_argc; k++) {
        IrValue *v = exit_sc.count ? hdr->last->operands[exit_sc.first + k] : exit_live.items[k];
        ph_eargs[k] = (v->id < cur_vc && ph_vmap[v->id]) ? ph_vmap[v->id] : v;
    }
    if (cond_enters_on_true)
        rewrite_cond_br(ph->last, ph_cond, body, ph_bargs, body_live.count, exit_bb, ph_eargs, exit_argc, arena);
    else
        rewrite_cond_br(ph->last, ph_cond, exit_bb, ph_eargs, exit_argc, body, ph_bargs, body_live.count, arena);

    /* 4. Clone header into latch (mapping header params to latch->last operands). */
    IrValue **lt_vmap = ONE_NEW_N(arena, IrValue *, cur_vc);
    for (uint32_t k = 0; k < np; k++) {
        lt_vmap[hdr->params.items[k]->id] = latch->last->operands[k];
    }
    for (const IrInst *hi = hdr->first; hi && hi != hdr->last; hi = hi->next) {
        if (!clone_inst(&cb, latch->last, hi, lt_vmap, cur_vc, NULL, 0, arena, lt_vmap))
            return false;
    }
    IrValue *lt_cond = hdr->last->operands[0];
    if (lt_cond->id < cur_vc && lt_vmap[lt_cond->id]) lt_cond = lt_vmap[lt_cond->id];
    IrValue **lt_bargs = body_live.count ? ONE_NEW_N(arena, IrValue *, body_live.count) : NULL;
    for (uint32_t k = 0; k < body_live.count; k++) {
        IrValue *v = body_live.items[k];
        lt_bargs[k] = (v->id < cur_vc && lt_vmap[v->id]) ? lt_vmap[v->id] : v;
    }
    IrValue **lt_eargs = exit_argc ? ONE_NEW_N(arena, IrValue *, exit_argc) : NULL;
    for (uint32_t k = 0; k < exit_argc; k++) {
        IrValue *v = exit_sc.count ? hdr->last->operands[exit_sc.first + k] : exit_live.items[k];
        lt_eargs[k] = (v->id < cur_vc && lt_vmap[v->id]) ? lt_vmap[v->id] : v;
    }
    if (cond_enters_on_true)
        rewrite_cond_br(latch->last, lt_cond, body, lt_bargs, body_live.count, exit_bb, lt_eargs, exit_argc, arena);
    else
        rewrite_cond_br(latch->last, lt_cond, exit_bb, lt_eargs, exit_argc, body, lt_bargs, body_live.count, arena);

    /* Old header is now unreachable. */
    (void)remove_unreachable(m, f, arena);
    return true;
}

/* ---- Pass 3: General LICM (pure exprs + alias-proven invariant trivial loads) ---- */

static bool is_guaranteed_readonly_loop(const NatLoop *L) {
    for (uint32_t b = 0; b < L->blocks.count; b++) {
        for (const IrInst *i = L->blocks.items[b]->first; i; i = i->next) {
            if (ir_may_call(i) || ir_may_suspend(i) || ir_may_yield(i)) return false;
            switch (i->op) {
            case IR_STORE_OP:
            case IR_STORE_REF_OP:
            case IR_STORE_BORROW_OP:
            case IR_COPY_ADDR_OP:
            case IR_DESTROY_ADDR_OP:
            case IR_INJECT_ENUM_ADDR_OP:
            case IR_INIT_EXISTENTIAL_ADDR_OP:
            case IR_DEINIT_EXISTENTIAL_ADDR_OP:
            case IR_DESTROY_VALUE_OP:
            case IR_RELEASE_VALUE_OP:
            case IR_DEALLOC_REF_OP:
            case IR_DEALLOC_PARTIAL_REF_OP:
            case IR_DEALLOC_BOX_OP:
            case IR_DEALLOC_STACK_OP:
            case IR_END_ACCESS_OP:
                return false;
            default:
                break;
            }
        }
    }
    return true;
}

/* Check if address `addr` is guaranteed disjoint from every write in the loop. */
static bool addr_disjoint_from_loop_writes(const IrFunc *f, const NatLoop *L,
                                           const IrValue *addr, Arena *arena) {
    if (is_guaranteed_readonly_loop(L)) return true;
    /* Find base root of `addr`. Only prove disjointness for local non-escaping
     * alloc_stack slots when all loop writes are to OTHER alloc_stack slots. */
    const IrValue *root = addr;
    for (uint32_t st = 0; st < 8 && root->def; st++) {
        if (root->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
            root->def->op == IR_TUPLE_ELEMENT_ADDR_OP ||
            root->def->op == IR_BEGIN_ACCESS_OP)
            root = root->def->operands[0];
        else break;
    }
    if (!root->def || root->def->op != IR_ALLOC_STACK_OP) return false;
    if (!is_non_escaping_stack_slot(f, root, NULL, NULL, NULL, arena)) return false;
    for (uint32_t b = 0; b < L->blocks.count; b++) {
        for (const IrInst *i = L->blocks.items[b]->first; i; i = i->next) {
            if (ir_may_call(i) || ir_may_suspend(i) || ir_may_yield(i)) return false;
            if (i->op == IR_STORE_OP) {
                const IrValue *wr = i->operands[1];
                for (uint32_t st = 0; st < 8 && wr->def; st++) {
                    if (wr->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                        wr->def->op == IR_TUPLE_ELEMENT_ADDR_OP ||
                        wr->def->op == IR_BEGIN_ACCESS_OP)
                        wr = wr->def->operands[0];
                    else break;
                }
                if (!wr->def || wr->def->op != IR_ALLOC_STACK_OP || wr == root) return false;
            } else if (i->op == IR_STORE_REF_OP || i->op == IR_COPY_ADDR_OP ||
                       i->op == IR_DESTROY_ADDR_OP || i->op == IR_DEALLOC_REF_OP) {
                return false;
            }
        }
    }
    return true;
}

static bool is_local_stack_addr(const IrValue *v) {
    for (uint32_t d = 0; d < 8 && v && v->def; d++) {
        IrOp op = v->def->op;
        if (op == IR_STRUCT_ELEMENT_ADDR_OP || op == IR_TUPLE_ELEMENT_ADDR_OP ||
            op == IR_BEGIN_ACCESS_OP || op == IR_INIT_ENUM_DATA_ADDR_OP) {
            if (!v->def->operand_count) return false;
            v = v->def->operands[0];
        } else {
            break;
        }
    }
    return v && v->def && v->def->op == IR_ALLOC_STACK_OP;
}

static bool is_known_pure_literal_ctor(const IrInst *ci) {
    if (!ci || ci->op != IR_APPLY_OP || !ci->operand_count) return false;
    const IrValue *cv = ci->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func ||
        !cv->def->at.func->symbol)
        return false;
    const char *sym = cv->def->at.func->symbol;
    return strcmp(sym, "$sSf20_builtinFloatLiteralSfBf32__tcfC") == 0 ||
           strcmp(sym, "$sSd20_builtinFloatLiteralSdBf64__tcfC") == 0 ||
           strcmp(sym, "$sSd22_builtinIntegerLiteralSdBI_tcfC") == 0 ||
           strcmp(sym, "$sSf22_builtinIntegerLiteralSfBI_tcfC") == 0 ||
           strcmp(sym, "$sSi22_builtinIntegerLiteralSiBI_tcfC") == 0 ||
           strcmp(sym, "$sSu22_builtinIntegerLiteralSuBI_tcfC") == 0 ||
           strcmp(sym, "$ss4Int8V22_builtinIntegerLiteralABBI_tcfC") == 0 ||
           strcmp(sym, "$ss5Int16V22_builtinIntegerLiteralABBI_tcfC") == 0 ||
           strcmp(sym, "$ss5Int32V22_builtinIntegerLiteralABBI_tcfC") == 0 ||
           strcmp(sym, "$ss5Int64V22_builtinIntegerLiteralABBI_tcfC") == 0 ||
           strcmp(sym, "$ss5UInt8V22_builtinIntegerLiteralABBI_tcfC") == 0 ||
           strcmp(sym, "$ss6UInt16V22_builtinIntegerLiteralABBI_tcfC") == 0 ||
           strcmp(sym, "$ss6UInt32V22_builtinIntegerLiteralABBI_tcfC") == 0 ||
           strcmp(sym, "$ss6UInt64V22_builtinIntegerLiteralABBI_tcfC") == 0;
}

static bool is_known_readonly_stdlib_call(const IrInst *ci) {
    if (!ci || ci->op != IR_APPLY_OP || !ci->operand_count) return false;
    if (is_known_pure_literal_ctor(ci)) return true;
    const IrValue *cv = ci->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func ||
        !cv->def->at.func->symbol)
        return false;
    const char *sym = cv->def->at.func->symbol;
    if (strcmp(sym, "$sSa5countSivg") == 0 ||
        strcmp(sym, "$ss15ContiguousArrayV5countSivg") == 0 ||
        strcmp(sym, "$ss10ArraySliceV5countSivg") == 0 ||
        strcmp(sym, "$sSS5countSivg") == 0)
        return true;
    if (strcmp(sym, "$sSayxSicig") == 0 && ci->operand_count >= 2 &&
        is_local_stack_addr(ci->operands[1]))
        return true;
    return false;
}

static bool is_func_readonly_pure(const IrModule *m, const IrFunc *fn,
                                  const IrFunc **visited, uint32_t *vcount, uint32_t depth) {
    if (!m || !fn || depth > 4u) return false;
    if (fn->is_declaration || fn->refused || fn->stage != IR_CANONICAL) return false;
    if (fn->generics || fn->context || fn->is_dynamic_replaceable || fn->defers.count) return false;
    if (!fn->sig || fn->sig->error || fn->sig->async || fn->sig->coro != IR_CORO_NONE ||
        fn->sig->caller_iso || fn->sig->erased_iso)
        return false;
    if (fn->sig->result_count != 1 || ir_conv_is_addr(fn->sig->results[0].conv)) return false;
    if (fn->blocks.count == 0 || fn->blocks.count > 64u) return false;
    /* Only allow trivial scalar results (no owned/ARC return values). */
    if (fn->blocks.items[0]->last && fn->sig->results[0].ty) {
        TlClass rcls = tl_class(m->cx, fn->sig->results[0].ty, NULL);
        if (!rcls.known || !rcls.trivial) return false;
    }
    for (uint32_t k = 0; k < *vcount; k++) {
        if (visited[k] == fn) return true;
    }
    if (*vcount >= 16u) return false;
    visited[(*vcount)++] = fn;

    for (uint32_t b = 0; b < fn->blocks.count; b++) {
        const IrBlock *bb = fn->blocks.items[b];
        for (const IrInst *ci = bb->first; ci; ci = ci->next) {
            switch (ci->op) {
            case IR_ALLOC_STACK_OP:
            case IR_DEALLOC_STACK_OP:
            case IR_BEGIN_ACCESS_OP:
            case IR_END_ACCESS_OP:
            case IR_BEGIN_BORROW_OP:
            case IR_END_BORROW_OP:
            case IR_LOAD_OP:
            case IR_LOAD_BORROW_OP:
            case IR_INDEX_ADDR_OP:
            case IR_INDEX_RAW_POINTER_OP:
            case IR_ADDRESS_TO_POINTER_OP:
            case IR_POINTER_TO_ADDRESS_OP:
            case IR_STRUCT_OP:
            case IR_STRUCT_EXTRACT_OP:
            case IR_STRUCT_ELEMENT_ADDR_OP:
            case IR_TUPLE_OP:
            case IR_TUPLE_EXTRACT_OP:
            case IR_TUPLE_ELEMENT_ADDR_OP:
            case IR_ENUM_OP:
            case IR_SELECT_ENUM_OP:
            case IR_INTEGER_LITERAL_OP:
            case IR_FLOAT_LITERAL_OP:
            case IR_FUNCTION_REF_OP:
            case IR_METATYPE_OP:
            case IR_UNCHECKED_BITCAST_OP:
            case IR_UNCHECKED_ADDR_CAST_OP:
            case IR_VALUE_CAST_OP:
            case IR_COND_FAIL_OP:
            case IR_DEBUG_VALUE_OP:
            case IR_BR_OP:
            case IR_COND_BR_OP:
            case IR_SWITCH_VALUE_OP:
            case IR_SWITCH_ENUM_OP:
            case IR_RETURN_OP:
            case IR_UNREACHABLE_OP:
                break;
            case IR_BUILTIN_OP: {
                uint32_t eff = ir_effects_builtin(ci);
                if (eff == IR_EFF_UNKNOWN ||
                    (eff & (IR_EFF_WRITE_MEM | IR_EFF_BARRIER | IR_EFF_RELEASE |
                            IR_EFF_MAY_CALL | IR_EFF_ALLOC | IR_EFF_THROW |
                            IR_EFF_SUSPEND | IR_EFF_YIELD)))
                    return false;
                break;
            }
            case IR_STORE_OP:
                if (ci->operand_count != 2 || !is_local_stack_addr(ci->operands[1]) ||
                    !(ci->at.flags & IR_F_TRIVIAL))
                    return false;
                break;
            case IR_STORE_BORROW_OP:
                if (ci->operand_count != 2 || !is_local_stack_addr(ci->operands[1]))
                    return false;
                break;
            case IR_APPLY_OP:
                if (is_known_readonly_stdlib_call(ci)) break;
                if (ci->operand_count >= 1 && ci->operands[0]->def &&
                    ci->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                    ci->operands[0]->def->at.func &&
                    is_func_readonly_pure(m, ci->operands[0]->def->at.func,
                                          visited, vcount, depth + 1u))
                    break;
                return false;
            default:
                return false;
            }
        }
    }
    return true;
}

static bool is_loop_readonly_for_call_hoist(const IrModule *m, const IrFunc *f,
                                            const NatLoop *L, const IrInst *skip_call,
                                            Arena *arena) {
    (void)arena;
    const IrValue *written_roots[16];
    uint32_t nwritten = 0;
    for (uint32_t b = 0; b < L->blocks.count; b++) {
        for (const IrInst *ci = L->blocks.items[b]->first; ci; ci = ci->next) {
            if (ci == skip_call) continue;
            if (ir_may_suspend(ci) || ir_may_yield(ci)) return false;
            switch (ci->op) {
            case IR_STORE_OP:
            case IR_STORE_BORROW_OP: {
                if (ci->operand_count != 2) return false;
                if (ci->op == IR_STORE_OP && !(ci->at.flags & IR_F_TRIVIAL))
                    return false;
                const IrValue *r = ci->operands[1];
                for (uint32_t d = 0; d < 8 && r && r->def; d++) {
                    IrOp op = r->def->op;
                    if (op == IR_STRUCT_ELEMENT_ADDR_OP || op == IR_TUPLE_ELEMENT_ADDR_OP ||
                        op == IR_BEGIN_ACCESS_OP || op == IR_INIT_ENUM_DATA_ADDR_OP) {
                        if (!r->def->operand_count) return false;
                        r = r->def->operands[0];
                    } else break;
                }
                if (!r || !r->def || r->def->op != IR_ALLOC_STACK_OP) return false;
                bool seen = false;
                for (uint32_t w = 0; w < nwritten; w++) {
                    if (written_roots[w] == r) { seen = true; break; }
                }
                if (!seen) {
                    if (nwritten >= 16u) return false;
                    written_roots[nwritten++] = r;
                }
                break;
            }
            case IR_STORE_REF_OP:
            case IR_COPY_ADDR_OP:
            case IR_DESTROY_ADDR_OP:
            case IR_INJECT_ENUM_ADDR_OP:
            case IR_INIT_EXISTENTIAL_ADDR_OP:
            case IR_DEINIT_EXISTENTIAL_ADDR_OP:
            case IR_DEALLOC_REF_OP:
            case IR_DEALLOC_PARTIAL_REF_OP:
            case IR_DEALLOC_BOX_OP:
            case IR_IS_UNIQUE_OP:
                return false;
            case IR_BUILTIN_OP: {
                uint32_t eff = ir_effects_builtin(ci);
                if (eff == IR_EFF_UNKNOWN ||
                    (eff & (IR_EFF_WRITE_MEM | IR_EFF_BARRIER | IR_EFF_RELEASE |
                            IR_EFF_MAY_CALL | IR_EFF_ALLOC)))
                    return false;
                break;
            }
            case IR_APPLY_OP: {
                if (is_known_readonly_stdlib_call(ci)) break;
                const IrFunc *visited[16];
                uint32_t vcount = 0;
                if (ci->operand_count >= 1 && ci->operands[0]->def &&
                    ci->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                    ci->operands[0]->def->at.func &&
                    is_func_readonly_pure(m, ci->operands[0]->def->at.func,
                                          visited, &vcount, 0))
                    break;
                return false;
            }
            default:
                if (ir_may_call(ci)) return false;
                break;
            }
        }
    }
    /* Prove no written local stack slot can be observed by `skip_call` (or any
     * other read-only call): every written root must remain strictly non-escaping
     * across `f` with no address-taking, call, copy, or pointer-cast uses. */
    if (nwritten > 0) {
        if (!f || !f->value_count) return false;
        bool *derived = ONE_NEW_N(arena, bool, f->value_count);
        for (uint32_t w = 0; w < nwritten; w++) {
            if (written_roots[w]->id >= f->value_count) return false;
            derived[written_roots[w]->id] = true;
        }
        for (int it = 0; it < 8; it++) {
            bool ch = false;
            for (uint32_t b = 0; b < f->blocks.count; b++) {
                for (const IrInst *ci = f->blocks.items[b]->first; ci; ci = ci->next) {
                    if (ci->result_count != 1 || ci->operand_count < 1) continue;
                    IrOp op = ci->op;
                    if ((op == IR_BEGIN_ACCESS_OP && !(ci->at.flags & IR_F_DYNAMIC)) ||
                        op == IR_STRUCT_ELEMENT_ADDR_OP || op == IR_TUPLE_ELEMENT_ADDR_OP) {
                        const IrValue *src = ci->operands[0];
                        const IrValue *dst = ci->results[0];
                        if (src && dst && src->id < f->value_count && dst->id < f->value_count &&
                            derived[src->id] && !derived[dst->id]) {
                            derived[dst->id] = true;
                            ch = true;
                        }
                    }
                }
            }
            if (!ch) break;
        }
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *ci = f->blocks.items[b]->first; ci; ci = ci->next) {
                for (uint32_t k = 0; k < ci->operand_count; k++) {
                    const IrValue *op = ci->operands[k];
                    if (!op || op->id >= f->value_count || !derived[op->id]) continue;
                    switch (ci->op) {
                    case IR_LOAD_OP:
                        if (k != 0 || !(ci->at.flags & IR_F_TRIVIAL)) return false;
                        break;
                    case IR_STORE_OP:
                        if (k != 1 || !(ci->at.flags & IR_F_TRIVIAL)) return false;
                        break;
                    case IR_STORE_BORROW_OP:
                        if (k != 1) return false;
                        break;
                    case IR_BEGIN_ACCESS_OP:
                        if (k != 0 || (ci->at.flags & IR_F_DYNAMIC)) return false;
                        break;
                    case IR_END_ACCESS_OP:
                    case IR_STRUCT_ELEMENT_ADDR_OP:
                    case IR_TUPLE_ELEMENT_ADDR_OP:
                    case IR_DEALLOC_STACK_OP:
                    case IR_DEBUG_VALUE_OP:
                    case IR_FIX_LIFETIME_OP:
                        if (k != 0) return false;
                        break;
                    default:
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

/* A complete static read scope can move as a unit. Do not move a field
 * address outside its access or speculate a load on a zero-trip edge.
 * No use of this local, including one before the loop, may expose an
 * alias through which an otherwise unrelated store could reach it. */
static IrInst *invariant_field_scope(IrFunc *f, NatLoop *l, IrInst *begin) {
    if (begin->op != IR_BEGIN_ACCESS_OP || begin->at.number != IR_ACCESS_READ ||
        (begin->at.flags & IR_F_DYNAMIC) || l->blocks.count != 1) return NULL;
    IrValue *root = begin->operands[0], *access = begin->results[0];
    if (!root->def || root->def->op != IR_ALLOC_STACK_OP || !is_val_invariant(l, root))
        return NULL;
    IrInst *end = begin->next;
    uint32_t n = 0;
    while (end && end->op == IR_STRUCT_ELEMENT_ADDR_OP && end->operands[0] == access) {
        IrInst *load = end->next;
        if (end->results[0]->uses != 1 || !load || load->op != IR_LOAD_OP ||
            load->operands[0] != end->results[0] || !(load->at.flags & IR_F_TRIVIAL) ||
            load->results[0]->own != IR_NONE || ++n > 4) return NULL;
        end = load->next;
    }
    if (!n || access->uses != n + 1 || !end || end->op != IR_END_ACCESS_OP ||
        end->operands[0] != access) return NULL;
    for (uint32_t bi = 0; bi < f->blocks.count; ++bi) {
        IrBlock *bb = f->blocks.items[bi];
        for (IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                IrValue *v = i->operands[k];
                if (!v->is_addr) continue;
                while (v->def && (v->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                                  v->def->op == IR_BEGIN_ACCESS_OP)) v = v->def->operands[0];
                if (v != root) continue;
                switch (i->op) {
                case IR_BEGIN_ACCESS_OP:
                    if ((i->at.flags & IR_F_DYNAMIC) || (bb == l->header && i != begin)) return NULL;
                    break;
                case IR_END_ACCESS_OP: if (bb == l->header && i != end) return NULL; break;
                case IR_STRUCT_ELEMENT_ADDR_OP:
                case IR_FIX_LIFETIME_OP: case IR_DEBUG_VALUE_OP: break;
                case IR_LOAD_OP: if (!(i->at.flags & IR_F_TRIVIAL)) return NULL; break;
                case IR_STORE_OP:
                    if (k != 1 || bb == l->header || !(i->at.flags & IR_F_TRIVIAL)) return NULL;
                    break;
                case IR_DEALLOC_STACK_OP: if (bb == l->header) return NULL; break;
                case IR_APPLY_OP: {
                    IrInst *ref = i->operands[0]->def;
                    if (bb == l->header || k != 1 || i->operand_count != 4 || i->result_count ||
                        !ref || ref->op != IR_FUNCTION_REF_OP || !ref->at.func || !ref->at.func->symbol ||
                        strcmp(ref->at.func->symbol, "$sSayxSicig")) return NULL;
                    break;
                }
                default: return NULL;
                }
            }
        }
    }
    return end;
}

/* A local immutable binding has stable storage after its once token
 * completes. Do not look through reference, pointer or index projections. */
static bool initialized_binding(const IrFunc *f, const IrInst *i) {
    if (!i || i->op != IR_GLOBAL_INIT_ADDR_OP) return false;
    const IrGlobal *g = i->at.global;
    return g && g->is_let && !g->is_declaration && !g->is_tls && g->token &&
           g->init_once && g->init_once != f && !g->init_once->is_declaration &&
           g->addressor && g->addressor != f && !g->addressor->is_declaration &&
           !g->addressor->is_dynamic_replaceable;
}

static bool initialized_field(const IrFunc *f, const IrValue *addr) {
    const IrInst *i = addr->def;
    while (i && (i->op == IR_STRUCT_ELEMENT_ADDR_OP || i->op == IR_TUPLE_ELEMENT_ADDR_OP))
        i = i->operands[0]->def;
    return initialized_binding(f, i);
}

/* Allow only copies and simple, nontrapping machine integer operations
 * before the first access. Leave checked operations and their guards together. */
static bool before_once_address(const IrInst *i) {
    if (i->op == IR_DEBUG_VALUE_OP) return true;
    if (!is_licm_pure_inst(i) || ir_may_call(i)) return false;
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP: case IR_FUNCTION_REF_OP:
    case IR_STRUCT_OP: case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_OP: case IR_TUPLE_EXTRACT_OP:
        return true;
    case IR_BUILTIN_OP:
        if (i->operand_count != 2 || !builtin_int_bits(i->operands[0]->ty, NULL)) return false;
        switch (ir_find_builtin(i->at.text)) {
        case IR_BI_ADD: case IR_BI_SUB: case IR_BI_MUL: case IR_BI_CMP:
        case IR_BI_AND: case IR_BI_OR: case IR_BI_XOR:
            return true;
        default: return false;
        }
    default: return false;
    }
}

/* The preheader unconditionally enters the header. Follow its straight
 * prefix only, so initialization is never speculated across a branch,
 * trap or effect. Keep the original addressor, including synchronization. */
static bool hoist_once_address(IrModule *m, IrFunc *f, NatLoop *l) {
    IrBlock *bb = l->header;
    const Ty *slot = NULL;
    for (uint32_t n = 0; n < l->blocks.count; ++n) {
        for (IrInst *i = bb->first; i != bb->last; i = i->next) {
            if (initialized_binding(f, i)) {
                if (slot) {
                    const TlInfo *t = tl_info(m->cx, slot, f->generics);
                    if (!t || !t->fixed || !t->is.known || !t->is.trivial) return false;
                }
                move_inst_before(i, l->preheader->last);
                return true;
            }
            if (!slot && i->op == IR_ALLOC_STACK_OP) slot = i->results[0]->ty;
            else if (!before_once_address(i)) return false;
        }
        if (bb->last->op != IR_BR_OP) return false;
        bb = bb->last->at.succs[0].block;
        if (!is_in_loop(l, bb) || bb->preds.count != 1) return false;
    }
    return false;
}

static bool licm_loop(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    IrBlock *ph = L->preheader;
    if (!ph || !ph->last || ph->last->op != IR_BR_OP) return false;
    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);

    bool once = m->cx->options && m->cx->options->optimize == ONE_LEVEL_SPEED &&
                !keep_debug_scopes(m);
    bool any = once && hoist_once_address(m, f, L);
    bool progress = true;
    for (uint32_t iter = 0; iter < 8 && progress; iter++) {
        progress = false;
        for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
            IrBlock *bb = L->blocks.items[bi];
            bool must_exec = true;
            for (uint32_t li = 0; li < L->latches.count; li++) {
                if (!ir_dominates(dom, bb, L->latches.items[li])) { must_exec = false; break; }
            }
            for (IrInst *i = bb->first; i; ) {
                IrInst *next = i->next;
                if (i == bb->last) { i = next; continue; }

                if (i->op == IR_BEGIN_ACCESS_OP && !keep_debug_scopes(m) && !is_opt_size(m)) {
                    IrInst *end = invariant_field_scope(f, L, i);
                    if (end) {
                        next = end->next;
                        while (i != next) {
                            IrInst *cur = i;
                            i = i->next;
                            move_inst_before(cur, ph->last);
                        }
                        any = progress = true;
                        continue;
                    }
                }
                bool hoist = false;
                if (is_licm_pure_inst(i) && i->operand_count >= 1) {
                    bool all_inv = true;
                    for (uint32_t k = 0; k < i->operand_count; k++) {
                        IrValue *op = i->operands[k];
                        if (!is_val_invariant_or_lit(L, op)) { all_inv = false; break; }
                        /* Ensure any lifetime-bearing owner dominates preheader. */
                        if (op->own != IR_NONE && !( !op->def && op->block == f->blocks.items[0] )) {
                            all_inv = false;
                            break;
                        }
                    }
                    if (all_inv) {
                        for (uint32_t k = 0; k < i->operand_count; k++) {
                            IrValue *op = i->operands[k];
                            if (op->def && is_in_loop(L, op->def->block) &&
                                (op->def->op == IR_INTEGER_LITERAL_OP ||
                                 op->def->op == IR_FLOAT_LITERAL_OP)) {
                                IrInst *lit_i = op->def;
                                IrInst *cl = ir_insert_before(ph->last, lit_i->op, NULL, 0,
                                                              &lit_i->at, NULL, 0);
                                if (cl && cl->result_count == 1)
                                    set_inst_operand(i, k, cl->results[0]);
                                else
                                    all_inv = false;
                            }
                        }
                    }
                    hoist = all_inv;
                } else if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL) &&
                           i->result_count == 1 && i->results[0]->own == IR_NONE &&
                           is_val_invariant(L, i->operands[0])) {
                    /* A completed immutable binding and a local allocation
                     * are safe to read even if the body does not execute.
                     * Other reads must execute in the header. */
                    const IrValue *addr = i->operands[0];
                    bool is_stack = addr->def && addr->def->op == IR_ALLOC_STACK_OP;
                    if ((once && initialized_field(f, addr)) ||
                        ((is_stack || (bb == L->header && must_exec)) &&
                         addr_disjoint_from_loop_writes(f, L, addr, arena))) {
                        hoist = true;
                    }
                } else if (i->op == IR_APPLY_OP && i->result_count == 1 &&
                           i->results[0]->own == IR_NONE && !i->results[0]->is_addr &&
                           i->operand_count >= 2 &&
                           i->operands[0]->def && i->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                           i->operands[0]->def->at.func &&
                           is_known_pure_literal_ctor(i)) {
                    /* Pure literal constructors do not read memory or trap; safe to hoist
                     * from any block in the loop when all arguments are invariant/constants. */
                    bool args_ok = true;
                    for (uint32_t k = 1; k < i->operand_count; k++) {
                        IrValue *op = i->operands[k];
                        if (op->own != IR_NONE) { args_ok = false; break; }
                        if (is_val_invariant(L, op)) continue;
                        if (op->def && (op->def->op == IR_INTEGER_LITERAL_OP ||
                                        op->def->op == IR_FLOAT_LITERAL_OP ||
                                        op->def->op == IR_METATYPE_OP))
                            continue;
                        args_ok = false;
                        break;
                    }
                    if (args_ok) {
                        for (uint32_t k = 1; k < i->operand_count; k++) {
                            IrValue *op = i->operands[k];
                            if (op->def && is_in_loop(L, op->def->block) &&
                                (op->def->op == IR_INTEGER_LITERAL_OP ||
                                 op->def->op == IR_FLOAT_LITERAL_OP ||
                                 op->def->op == IR_METATYPE_OP)) {
                                IrInst *src_i = op->def;
                                IrInst *cl = ir_insert_before(ph->last, src_i->op, NULL, 0,
                                                              &src_i->at, NULL, 0);
                                if (cl && cl->result_count == 1)
                                    set_inst_operand(i, k, cl->results[0]);
                                else
                                    args_ok = false;
                            }
                        }
                        if (args_ok) {
                            IrInst *fref = i->operands[0]->def;
                            if (is_in_loop(L, fref->block))
                                move_inst_before(fref, ph->last);
                            hoist = true;
                        }
                    }
                } else if (bb == L->header && must_exec &&
                           i->op == IR_APPLY_OP && i->result_count == 1 &&
                           i->results[0]->own == IR_NONE && !i->results[0]->is_addr &&
                           i->operand_count >= 2 &&
                           i->operands[0]->def && i->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                           i->operands[0]->def->at.func) {
                    /* Hoist a provably read-only pure call from the loop header when
                     * nothing before it can trap/side-effect and all args are invariant. */
                    bool clean_prefix = true;
                    for (const IrInst *p = bb->first; p && p != i; p = p->next) {
                        if (p->op == IR_FUNCTION_REF_OP && p->results[0] == i->operands[0]) continue;
                        if (!is_licm_pure_inst(p) && p->op != IR_DEBUG_VALUE_OP) {
                            clean_prefix = false;
                            break;
                        }
                    }
                    bool args_inv = clean_prefix;
                    for (uint32_t k = 1; k < i->operand_count && args_inv; k++) {
                        IrValue *op = i->operands[k];
                        if (!is_val_invariant(L, op)) { args_inv = false; break; }
                        if (op->own != IR_NONE && !(!op->def && op->block == f->blocks.items[0])) {
                            args_inv = false;
                            break;
                        }
                    }
                    if (args_inv) {
                        const IrFunc *visited[16];
                        uint32_t vcount = 0;
                        if ((is_known_readonly_stdlib_call(i) ||
                             is_func_readonly_pure(m, i->operands[0]->def->at.func,
                                                   visited, &vcount, 0)) &&
                            is_loop_readonly_for_call_hoist(m, f, L, i, arena)) {
                            IrInst *fref = i->operands[0]->def;
                            if (is_in_loop(L, fref->block))
                                move_inst_before(fref, ph->last);
                            hoist = true;
                        }
                    }
                }
                if (hoist) {
                    move_inst_before(i, ph->last);
                    progress = true;
                    any = true;
                }
                i = next;
            }
        }
    }
    return any;
}

/* ---- Pass 4: SimpleLoopUnswitch ---- */

static bool try_unswitch_loop(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    if (is_opt_size(m)) return false;
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    IrBlock *ph = L->preheader;
    if (!ph || !ph->last || ph->last->op != IR_BR_OP) return false;
    if (L->blocks.count > LP_MAX_UNSWITCH_BLK || L->inst_count > LP_MAX_UNSWITCH_INS) return false;
    if (f->block_count + L->blocks.count + 4u >= LP_MAX_BLOCKS) return false;

    /* Find a loop-invariant cond_br inside the loop whose targets are both in loop
     * (or cleanly exit). Also ensure all loop instructions are cloneable. */
    IrInst *unswitch_br = NULL;
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (!is_cloneable_inst(i)) return false;
            if (!unswitch_br && i->op == IR_COND_BR_OP &&
                is_val_invariant(L, i->operands[0]) &&
                (!i->operands[0]->def || i->operands[0]->def->op != IR_INTEGER_LITERAL_OP)) {
                unswitch_br = (IrInst *)i;
            }
        }
    }
    if (!unswitch_br) return false;
    IrValue *cond = unswitch_br->operands[0];

    /* Only unswitch when all exit targets have 0 params (simple merge). */
    BlkVec exits = {0};
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrInst *t = L->blocks.items[bi]->last;
        for (uint32_t s = 0; s < t->at.succ_count; s++) {
            IrBlock *dst = t->at.succs[s].block;
            if (is_in_loop(L, dst)) continue;
            if (dst->params.count != 0 || t->at.succs[s].count != 0) return false;
            bool dup = false;
            for (uint32_t k = 0; k < exits.count; k++) if (exits.items[k] == dst) dup = true;
            if (!dup) *ONE_PUSH(arena, &exits) = dst;
        }
    }
    /* Ensure no loop-defined value is used outside the loop. */
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (is_in_loop(L, bb)) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                IrBlock *db = def_block(i->operands[k]);
                if (db && is_in_loop(L, db)) return false;
            }
        }
    }

    uint32_t bcap = f->block_count;
    uint32_t vcap = f->value_count;
    uint32_t topo_n = 0;
    IrBlock *const *topo = ir_order(f, arena, &topo_n);
    IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, bcap);
    IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap);
    IrB cb = {.m = m, .f = f, .loc = unswitch_br->loc};

    /* Clone every block of the loop for the FALSE branch; keep original for TRUE branch. */
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *orig = L->blocks.items[bi];
        IrBlock *nb = irb_block(&cb);
        bmap[orig->id] = nb;
        for (uint32_t p = 0; p < orig->params.count; p++) {
            IrValue *op = orig->params.items[p];
            if (op->own != IR_NONE) return false;
            vmap[op->id] = irb_param(&cb, nb, op->ty, op->is_addr, op->own);
        }
    }
    for (uint32_t k = 0; k < topo_n; k++) {
        IrBlock *orig = topo[k];
        if (!is_in_loop(L, orig) || orig->id >= bcap || !bmap[orig->id]) continue;
        IrBlock *nb = bmap[orig->id];
        irb_at(&cb, nb);
        for (const IrInst *i = orig->first; i; i = i->next) {
            if (i == unswitch_br) {
                /* In FALSE clone, jump unconditionally to succs[1]. */
                IrSucc sc = i->at.succs[1];
                IrBlock *dst = (sc.block->id < bcap && bmap[sc.block->id]) ? bmap[sc.block->id] : sc.block;
                IrValue **args = sc.count ? ONE_NEW_N(arena, IrValue *, sc.count) : NULL;
                for (uint32_t k = 0; k < sc.count; k++) {
                    IrValue *ov = i->operands[sc.first + k];
                    args[k] = (ov->id < vcap && vmap[ov->id]) ? vmap[ov->id] : ov;
                }
                irb_br(&cb, dst, args, sc.count);
            } else {
                if (!clone_inst(&cb, NULL, i, vmap, vcap, bmap, bcap, arena, vmap))
                    return false;
            }
        }
    }

    /* In original (TRUE) loop, replace unswitch_br with unconditional br to succs[0]. */
    {
        IrSucc sc = unswitch_br->at.succs[0];
        rewrite_br_to(unswitch_br, sc.block,
                      sc.count ? &unswitch_br->operands[sc.first] : NULL, sc.count);
    }

    /* Dispatch from preheader on invariant cond. */
    uint32_t nph = ph->last->operand_count;
    IrValue **ph_args = nph ? ONE_NEW_N(arena, IrValue *, nph) : NULL;
    for (uint32_t k = 0; k < nph; k++) ph_args[k] = ph->last->operands[k];
    rewrite_cond_br(ph->last, cond, L->header, ph_args, nph,
                    bmap[L->header->id], ph_args, nph, arena);

    (void)remove_unreachable(m, f, arena);
    return true;
}

/* ---- Hoist loop-invariant cond_br whose dead side holds cold/call blocks ---- */

static bool is_pos_pow2_guard(const IrValue *cond, const IrValue **div_out) {
    if (!cond || !cond->def || cond->def->op != IR_BUILTIN_OP ||
        !sv_eq_lit(cond->def->at.text, "and_Int1") || cond->def->operand_count != 2)
        return false;
    const IrValue *work[4] = {cond->def->operands[0], cond->def->operands[1], NULL, NULL};
    uint32_t n = 2;
    while (n > 0) {
        const IrValue *v = work[--n];
        if (!v || !v->def || v->def->op != IR_BUILTIN_OP) continue;
        if (sv_eq_lit(v->def->at.text, "and_Int1") && v->def->operand_count == 2 && n + 2 <= 4) {
            work[n++] = v->def->operands[0];
            work[n++] = v->def->operands[1];
            continue;
        }
        if (sv_eq_lit(v->def->at.text, "cmp_sgt_Int64") && v->def->operand_count == 2) {
            int64_t z = -1;
            if (parse_i64_lit(v->def->operands[1], &z) && z == 0) {
                if (div_out) *div_out = v->def->operands[0];
                return true;
            }
        }
    }
    return false;
}

static bool same_pow2_div_val(const IrValue *a, const IrValue *b) {
    if (!a || !b) return false;
    if (a == b) return true;
    for (uint32_t step = 0; step < 4u && a; step++) {
        if (a->def && a->def->operand_count == 1 &&
            (a->def->op == IR_STRUCT_EXTRACT_OP || a->def->op == IR_STRUCT_OP)) {
            a = a->def->operands[0];
            if (a == b) return true;
            continue;
        }
        if (!a->def && a->block && a->block->preds.count == 1) {
            IrBlock *pr = a->block->preds.items[0];
            if (pr->last && pr->last->op == IR_BR_OP && pr->last->at.succ_count == 1 &&
                pr->last->at.succs[0].block == a->block &&
                a->index < pr->last->at.succs[0].count) {
                a = pr->last->operands[pr->last->at.succs[0].first + a->index];
                if (a == b) return true;
                continue;
            }
        }
        break;
    }
    return false;
}

static bool is_inv_branch_safe_inst(const IrInst *i) {
    if (!i) return false;
    if (i->op == IR_STRUCT_EXTRACT_OP && i->result_count == 1 &&
        (i->results[0]->own == IR_NONE || i->results[0]->own == IR_GUARANTEED))
        return true;
    if (i->op == IR_STORE_BORROW_OP && i->result_count == 1 &&
        i->results[0]->own == IR_NONE)
        return true;
    if (i->op == IR_LOAD_OP && i->result_count == 1 &&
        (i->at.flags & (IR_F_TAKE | IR_F_COPY)) &&
        (i->results[0]->own == IR_OWNED || i->results[0]->own == IR_NONE))
        return true;
    if (i->op != IR_APPLY_OP || i->operand_count < 1) return false;
    if (ir_may_suspend(i) || ir_may_yield(i)) return false;
    for (uint32_t r = 0; r < i->result_count; r++) {
        if (i->results[r]->own != IR_NONE) return false;
    }
    return true;
}

static bool try_hoist_inv_branch_loop(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    if (is_opt_size(m)) return false;
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    IrBlock *ph = L->preheader;
    if (!ph || !ph->last || ph->last->op != IR_BR_OP) return false;
    if (L->blocks.count < 2u || L->blocks.count > 48u || L->inst_count > 360u) return false;
    if (f->block_count + L->blocks.count + 4u >= LP_MAX_BLOCKS) return false;

    uint32_t bcap = f->block_count;
    uint32_t vcap = f->value_count;

    /* Try each loop-invariant cond_br where one successor is a cold/call block. */
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *cand = L->blocks.items[bi];
        if (!cand->last || cand->last->op != IR_COND_BR_OP || cand->last->at.succ_count != 2)
            continue;
        IrValue *cond = cand->last->operands[0];
        if (!is_val_invariant(L, cond) ||
            (cond->def && cond->def->op == IR_INTEGER_LITERAL_OP))
            continue;

        for (uint32_t dead_side = 0; dead_side < 2u; dead_side++) {
            uint32_t live_side = 1u - dead_side;
            IrBlock *dead_bb = cand->last->at.succs[dead_side].block;
            IrBlock *live_bb = cand->last->at.succs[live_side].block;
            if (!is_in_loop(L, dead_bb) || !is_in_loop(L, live_bb) ||
                dead_bb == live_bb || dead_bb == L->header || live_bb == L->header)
                continue;

            /* Collect all cond_br sites in L sharing (cond, dead_side). */
            IrBlock *sites[12];
            uint32_t nsites = 0;
            bool *is_dead = ONE_NEW_N(arena, bool, bcap);
            for (uint32_t bj = 0; bj < L->blocks.count; bj++) {
                IrBlock *sb = L->blocks.items[bj];
                if (!sb->last || sb->last->op != IR_COND_BR_OP || sb->last->at.succ_count != 2)
                    continue;
                if (sb->last->operands[0] != cond) continue;
                IrBlock *d = sb->last->at.succs[dead_side].block;
                IrBlock *lv = sb->last->at.succs[live_side].block;
                if (!is_in_loop(L, d) || !is_in_loop(L, lv) || d == lv || d == L->header)
                    continue;
                if (nsites < 12u) {
                    sites[nsites++] = sb;
                    is_dead[d->id] = true;
                }
            }
            if (!nsites) continue;

            /* Transitively mark in-loop blocks reachable only from dead blocks. */
            bool changed = true;
            while (changed) {
                changed = false;
                for (uint32_t bj = 0; bj < L->blocks.count; bj++) {
                    IrBlock *bb = L->blocks.items[bj];
                    if (bb == L->header || is_dead[bb->id]) continue;
                    if (!bb->preds.count) continue;
                    bool all_d = true;
                    for (uint32_t p = 0; p < bb->preds.count; p++) {
                        IrBlock *pb = bb->preds.items[p];
                        if (pb->id >= bcap || !is_dead[pb->id]) {
                            all_d = false;
                            break;
                        }
                    }
                    if (all_d) { is_dead[bb->id] = true; changed = true; }
                }
            }

            /* Require that at least one dead block actually holds a call or slow op
             * (otherwise ordinary try_unswitch_loop handles it better). */
            bool dead_has_cold = false;
            for (uint32_t bj = 0; bj < L->blocks.count && !dead_has_cold; bj++) {
                IrBlock *bb = L->blocks.items[bj];
                if (!is_dead[bb->id]) continue;
                for (const IrInst *i = bb->first; i; i = i->next) {
                    if (!is_cloneable_inst(i) || ir_may_call(i) ||
                        (i->op == IR_BUILTIN_OP &&
                         (sv_eq_lit(i->at.text, "srem_Int64") ||
                          sv_eq_lit(i->at.text, "sdiv_Int64")))) {
                        dead_has_cold = true;
                        break;
                    }
                }
            }
            if (!dead_has_cold) continue;

            /* Ensure no site block itself is marked dead, and check all exit params == 0. */
            bool ok = true;
            for (uint32_t s = 0; s < nsites && ok; s++) {
                if (is_dead[sites[s]->id]) ok = false;
            }
            if (!ok) continue;

            /* Mark dead-only values (alloc_stack/dealloc_stack, load_borrow/end_borrow,
             * function_ref, struct_extract) that only feed dead blocks or skipped ops. */
            uint32_t live_blocks = 0;
            for (uint32_t bj = 0; bj < L->blocks.count; bj++) {
                if (!is_dead[L->blocks.items[bj]->id]) live_blocks++;
            }
            if (live_blocks < 2u) continue;

            /* Check if cond proves a loop-invariant divisor > 0 (so div-by-zero /
             * INT64_MIN % -1 cond_fails are dead on the fast path). */
            const IrValue *pow2_div = NULL;
            bool is_p2_true = (live_side == 0 && is_pos_pow2_guard(cond, &pow2_div));

            /* Verify live blocks have only cloneable ops (plus harmless matched
             * alloc_stack/dealloc_stack, load_borrow/end_borrow, function_ref used
             * only by dead blocks). */
            bool *val_only_dead = ONE_NEW_N(arena, bool, vcap);
            /* Reverse fixed-point: mark values defined in live blocks whose uses are ALL
             * in dead blocks or in other val_only_dead / end_borrow / dealloc_stack ops. */
            bool vchanged = true;
            uint32_t viters = 0;
            while (vchanged && viters++ < 6u) {
                vchanged = false;
                for (uint32_t bj = 0; bj < L->blocks.count; bj++) {
                    IrBlock *bb = L->blocks.items[bj];
                    if (is_dead[bb->id]) continue;
                    for (const IrInst *i = bb->first; i; i = i->next) {
                        if (i->result_count != 1) continue;
                        IrValue *rv = i->results[0];
                        if (rv->id >= vcap || val_only_dead[rv->id]) continue;
                        if (i->op != IR_ALLOC_STACK_OP && i->op != IR_LOAD_BORROW_OP &&
                            i->op != IR_FUNCTION_REF_OP && i->op != IR_STRUCT_EXTRACT_OP &&
                            i->op != IR_STRUCT_OP && i->op != IR_BUILTIN_OP)
                            continue;
                        if (i->op == IR_BUILTIN_OP && !is_pure_nontrapping_builtin(i)) continue;
                        bool all_u_dead = true;
                        for (uint32_t ub = 0; ub < f->blocks.count && all_u_dead; ub++) {
                            IrBlock *ubb = f->blocks.items[ub];
                            if (ubb->id < bcap && is_dead[ubb->id]) continue;
                            for (const IrInst *ui = ubb->first; ui; ui = ui->next) {
                                bool uses_rv = false;
                                for (uint32_t k = 0; k < ui->operand_count; k++) {
                                    if (ui->operands[k] == rv) { uses_rv = true; break; }
                                }
                                if (!uses_rv) continue;
                                if (ui->op == IR_END_BORROW_OP || ui->op == IR_DEALLOC_STACK_OP)
                                    continue;
                                if (ui->result_count == 1 && ui->results[0]->id < vcap &&
                                    val_only_dead[ui->results[0]->id])
                                    continue;
                                /* Check if ui is a site terminator passing rv ONLY to dead branch. */
                                bool on_dead_edge = false;
                                for (uint32_t s = 0; s < nsites; s++) {
                                    if (ui == sites[s]->last) {
                                        IrSucc lsc = ui->at.succs[live_side];
                                        bool in_live = (ui->operands[0] == rv);
                                        for (uint32_t a = 0; a < lsc.count && !in_live; a++) {
                                            if (ui->operands[lsc.first + a] == rv) in_live = true;
                                        }
                                        if (!in_live) on_dead_edge = true;
                                    }
                                }
                                if (on_dead_edge) continue;
                                all_u_dead = false;
                                break;
                            }
                        }
                        if (all_u_dead) {
                            val_only_dead[rv->id] = true;
                            vchanged = true;
                        }
                    }
                }
            }

            /* Allow trivial store/load on dead-only alloc_stack inside val_only_dead. */
            bool vchanged2 = true;
            uint32_t viters2 = 0;
            while (vchanged2 && viters2++ < 6u) {
                vchanged2 = false;
                for (uint32_t bj = 0; bj < L->blocks.count; bj++) {
                    IrBlock *bb = L->blocks.items[bj];
                    if (is_dead[bb->id]) continue;
                    for (const IrInst *i = bb->first; i; i = i->next) {
                        if (i->result_count != 1) continue;
                        IrValue *rv = i->results[0];
                        if (rv->id >= vcap || val_only_dead[rv->id]) continue;
                        if (i->op != IR_ALLOC_STACK_OP && i->op != IR_LOAD_BORROW_OP &&
                            i->op != IR_STRUCT_ELEMENT_ADDR_OP && i->op != IR_STRUCT_EXTRACT_OP &&
                            i->op != IR_FUNCTION_REF_OP && i->op != IR_STRUCT_OP &&
                            i->op != IR_BUILTIN_OP &&
                            !(i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL)))
                            continue;
                        if (i->op == IR_BUILTIN_OP && !is_pure_nontrapping_builtin(i)) continue;
                        bool all_u_dead = true;
                        for (uint32_t ub = 0; ub < f->blocks.count && all_u_dead; ub++) {
                            IrBlock *ubb = f->blocks.items[ub];
                            if (ubb->id < bcap && is_dead[ubb->id]) continue;
                            for (const IrInst *ui = ubb->first; ui; ui = ui->next) {
                                bool uses_rv = false;
                                for (uint32_t k = 0; k < ui->operand_count; k++) {
                                    if (ui->operands[k] == rv) { uses_rv = true; break; }
                                }
                                if (!uses_rv) continue;
                                if (ui->op == IR_END_BORROW_OP || ui->op == IR_DEALLOC_STACK_OP)
                                    continue;
                                if (i->op == IR_ALLOC_STACK_OP && ui->op == IR_STORE_OP &&
                                    ui->operand_count == 2 && ui->operands[1] == rv &&
                                    (ui->at.flags & IR_F_TRIVIAL))
                                    continue;
                                if (i->op == IR_ALLOC_STACK_OP && ui->op == IR_COPY_ADDR_OP &&
                                    ui->operand_count == 2 && ui->operands[1] == rv) {
                                    TlClass cls = tl_class(m->cx, ui->operands[0]->ty, NULL);
                                    if (cls.known && cls.trivial) continue;
                                }
                                if (i->op == IR_ALLOC_STACK_OP && ui->op == IR_DESTROY_ADDR_OP &&
                                    ui->operand_count == 1 && ui->operands[0] == rv) {
                                    TlClass cls = tl_class(m->cx, rv->ty, NULL);
                                    if (cls.known && cls.trivial) continue;
                                }
                                if (ui->result_count == 1 && ui->results[0]->id < vcap &&
                                    val_only_dead[ui->results[0]->id])
                                    continue;
                                bool on_dead_edge = false;
                                for (uint32_t s = 0; s < nsites; s++) {
                                    if (ui == sites[s]->last) {
                                        IrSucc lsc = ui->at.succs[live_side];
                                        bool in_live = (ui->operands[0] == rv);
                                        for (uint32_t a = 0; a < lsc.count && !in_live; a++) {
                                            if (ui->operands[lsc.first + a] == rv) in_live = true;
                                        }
                                        if (!in_live) on_dead_edge = true;
                                    }
                                }
                                if (on_dead_edge) continue;
                                all_u_dead = false;
                                break;
                            }
                        }
                        if (all_u_dead) { val_only_dead[rv->id] = true; vchanged2 = true; }
                    }
                }
            }

            /* Validate every non-dead block's live instructions. */
            bool body_ok = true;
            for (uint32_t bj = 0; bj < L->blocks.count && body_ok; bj++) {
                IrBlock *bb = L->blocks.items[bj];
                if (is_dead[bb->id]) continue;
                for (const IrInst *i = bb->first; i; i = i->next) {
                    if (i->result_count == 1 && i->results[0]->id < vcap &&
                        val_only_dead[i->results[0]->id])
                        continue;
                    if ((i->op == IR_END_BORROW_OP || i->op == IR_DEALLOC_STACK_OP) &&
                        i->operand_count == 1 && i->operands[0]->id < vcap &&
                        val_only_dead[i->operands[0]->id])
                        continue;
                    if (i->op == IR_STORE_OP && i->operand_count == 2 &&
                        i->operands[1]->def && i->operands[1]->def->op == IR_ALLOC_STACK_OP &&
                        i->operands[1]->id < vcap && val_only_dead[i->operands[1]->id] &&
                        (i->at.flags & IR_F_TRIVIAL))
                        continue;
                    if (i->op == IR_COPY_ADDR_OP && i->operand_count == 2 &&
                        i->operands[1]->def && i->operands[1]->def->op == IR_ALLOC_STACK_OP &&
                        i->operands[1]->id < vcap && val_only_dead[i->operands[1]->id])
                        continue;
                    if (i->op == IR_DESTROY_ADDR_OP && i->operand_count == 1 &&
                        i->operands[0]->def && i->operands[0]->def->op == IR_ALLOC_STACK_OP &&
                        i->operands[0]->id < vcap && val_only_dead[i->operands[0]->id])
                        continue;
                    if (i->op == IR_ALLOC_STACK_OP || i->op == IR_DEALLOC_STACK_OP ||
                        i->op == IR_LOAD_BORROW_OP || i->op == IR_END_BORROW_OP) {
                        continue;
                    }
                    if (i->op == IR_COPY_ADDR_OP && i->operand_count == 2) {
                        TlClass cls = tl_class(m->cx, i->operands[0]->ty, NULL);
                        if (cls.known && cls.trivial) continue;
                    }
                    if (i->op == IR_DESTROY_ADDR_OP && i->operand_count == 1) {
                        TlClass cls = tl_class(m->cx, i->operands[0]->ty, NULL);
                        if (cls.known && cls.trivial) continue;
                    }
                    if (i->op == IR_BEGIN_ACCESS_OP || i->op == IR_END_ACCESS_OP) continue;
                    if (is_p2_true && pow2_div && i->op == IR_COND_FAIL_OP &&
                        i->operand_count == 1) {
                        const IrValue *cv = i->operands[0];
                        if (cv && cv->def && cv->def->op == IR_BUILTIN_OP) {
                            if (sv_eq_lit(cv->def->at.text, "cmp_eq_Int64") &&
                                cv->def->operand_count == 2) {
                                int64_t lv = -1;
                                if ((same_pow2_div_val(cv->def->operands[0], pow2_div) &&
                                     parse_i64_lit(cv->def->operands[1], &lv) && lv == 0) ||
                                    (same_pow2_div_val(cv->def->operands[1], pow2_div) &&
                                     parse_i64_lit(cv->def->operands[0], &lv) && lv == 0))
                                    continue;
                            } else if (sv_eq_lit(cv->def->at.text, "and_Int1") &&
                                       cv->def->operand_count == 2) {
                                bool safe = false;
                                for (uint32_t k = 0; k < 2 && !safe; k++) {
                                    const IrValue *ov = cv->def->operands[k];
                                    if (ov && ov->def && ov->def->op == IR_BUILTIN_OP &&
                                        sv_eq_lit(ov->def->at.text, "cmp_eq_Int64") &&
                                        ov->def->operand_count == 2) {
                                        int64_t lv = 0;
                                        if ((same_pow2_div_val(ov->def->operands[0], pow2_div) &&
                                             parse_i64_lit(ov->def->operands[1], &lv) && lv == -1) ||
                                            (same_pow2_div_val(ov->def->operands[1], pow2_div) &&
                                             parse_i64_lit(ov->def->operands[0], &lv) && lv == -1))
                                            safe = true;
                                    }
                                }
                                if (safe) continue;
                            }
                        }
                    }
                    bool is_safe_apply = is_inv_branch_safe_inst(i);
                    if (!is_safe_apply && !is_cloneable_inst(i)) { body_ok = false; break; }
                    bool is_safe_bi = (i->op == IR_BUILTIN_OP &&
                                       (is_pure_nontrapping_builtin(i) ||
                                        sv_eq_lit(i->at.text, "srem_Int64") ||
                                        sv_eq_lit(i->at.text, "sdiv_Int64") ||
                                        sv_eq_lit(i->at.text, "urem_Int64") ||
                                        sv_eq_lit(i->at.text, "udiv_Int64") ||
                                        sv_eq_lit(i->at.text, "inttoptr_RawPointer") ||
                                        sv_eq_lit(i->at.text, "inttoptr_Word") ||
                                        sv_eq_lit(i->at.text, "castBitPatternFromBridgeObject")));
                    if ((!is_safe_bi && !is_safe_apply && ir_may_call(i)) ||
                        ir_may_suspend(i) || ir_may_yield(i)) {
                        body_ok = false;
                        break;
                    }
                }
                /* Ensure no live block branches into a dead block except via a site. */
                IrInst *t = bb->last;
                for (uint32_t sc = 0; sc < t->at.succ_count && body_ok; sc++) {
                    IrBlock *dst = t->at.succs[sc].block;
                    if (dst->id < bcap && is_dead[dst->id]) {
                        bool is_site = false;
                        for (uint32_t s = 0; s < nsites; s++) {
                            if (bb == sites[s] && sc == dead_side) { is_site = true; break; }
                        }
                        if (!is_site) body_ok = false;
                    }
                }
            }
            if (!body_ok) continue;

            /* Support loop-header-defined trivial values flowing out through a sole exit. */
            IrBlock *sole_exit = NULL;
            bool exit_has_params = false;
            for (uint32_t bj = 0; bj < L->blocks.count && body_ok; bj++) {
                IrBlock *bb = L->blocks.items[bj];
                IrInst *t = bb->last;
                for (uint32_t sc = 0; sc < t->at.succ_count; sc++) {
                    IrBlock *dst = t->at.succs[sc].block;
                    if (is_in_loop(L, dst)) continue;
                    if (t->op != IR_BR_OP && t->op != IR_COND_BR_OP &&
                        !(t->op == IR_SWITCH_ENUM_OP && t->at.succs[sc].count == 0)) {
                        body_ok = false;
                        break;
                    }
                    if (dst->params.count != 0 || t->at.succs[sc].count != 0)
                        exit_has_params = true;
                    if (!sole_exit) sole_exit = dst;
                    else if (sole_exit != dst) { body_ok = false; break; }
                }
            }
            if (!body_ok) continue;
            IrDom *dom_inv = ir_dom(f, arena);
            IrValue *ext_vals[8];
            uint32_t next_vals = 0;
            for (uint32_t b = 0; b < f->blocks.count && body_ok; b++) {
                IrBlock *bb = f->blocks.items[b];
                if (is_in_loop(L, bb)) continue;
                for (const IrInst *i = bb->first; i; i = i->next) {
                    for (uint32_t k = 0; k < i->operand_count; k++) {
                        IrValue *ov = i->operands[k];
                        IrBlock *db = def_block(ov);
                        if (!db || !is_in_loop(L, db)) continue;
                        if (!sole_exit || exit_has_params || db != L->header ||
                            ov->own != IR_NONE || !ir_dominates(dom_inv, sole_exit, bb)) {
                            body_ok = false;
                            break;
                        }
                        bool dup = false;
                        for (uint32_t e = 0; e < next_vals; e++) {
                            if (ext_vals[e] == ov) { dup = true; break; }
                        }
                        if (!dup) {
                            if (next_vals >= 8u) { body_ok = false; break; }
                            ext_vals[next_vals++] = ov;
                        }
                    }
                }
            }
            if (next_vals > 0 && sole_exit) {
                for (uint32_t p = 0; p < sole_exit->preds.count && body_ok; p++) {
                    if (!is_in_loop(L, sole_exit->preds.items[p])) body_ok = false;
                }
            }
            /* Pre-check block param ownership before creating any blocks or mutating IR. */
            for (uint32_t bj = 0; bj < L->blocks.count && body_ok; bj++) {
                IrBlock *orig = L->blocks.items[bj];
                if (is_dead[orig->id]) continue;
                for (uint32_t p = 0; p < orig->params.count; p++) {
                    if (orig->params.items[p]->own != IR_NONE) { body_ok = false; break; }
                }
            }
            if (!body_ok) continue;

            IrBlock *orig_exit = sole_exit;
            IrBlock *exit_join = sole_exit;
            IrValue *exit_params[8] = {0};
            uint32_t topo_n = 0;
            IrBlock *const *topo = ir_order(f, arena, &topo_n);
            IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, bcap);
            IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap);
            IrB cb = {.m = m, .f = f, .loc = cand->last->loc};
            if (next_vals > 0) {
                exit_join = irb_block(&cb);
                for (uint32_t e = 0; e < next_vals; e++) {
                    exit_params[e] = irb_param(&cb, exit_join, ext_vals[e]->ty,
                                               ext_vals[e]->is_addr, ext_vals[e]->own);
                }
                irb_at(&cb, exit_join);
                irb_br(&cb, orig_exit, NULL, 0);
            }
            /* Clone fast loop omitting dead blocks & dead-only ops. */
            for (uint32_t bj = 0; bj < L->blocks.count; bj++) {
                IrBlock *orig = L->blocks.items[bj];
                if (is_dead[orig->id]) continue;
                IrBlock *nb = irb_block(&cb);
                bmap[orig->id] = nb;
                for (uint32_t p = 0; p < orig->params.count; p++) {
                    IrValue *op = orig->params.items[p];
                    vmap[op->id] = irb_param(&cb, nb, op->ty, op->is_addr, op->own);
                }
            }
            bool clone_ok = true;
            for (uint32_t k = 0; k < topo_n && clone_ok; k++) {
                IrBlock *orig = topo[k];
                if (!is_in_loop(L, orig) || is_dead[orig->id] ||
                    orig->id >= bcap || !bmap[orig->id])
                    continue;
                irb_at(&cb, bmap[orig->id]);
                for (const IrInst *i = orig->first; i; i = i->next) {
                    if (i->result_count == 1 && i->results[0]->id < vcap &&
                        val_only_dead[i->results[0]->id])
                        continue;
                    if ((i->op == IR_END_BORROW_OP || i->op == IR_DEALLOC_STACK_OP) &&
                        i->operand_count == 1 && i->operands[0]->id < vcap &&
                        val_only_dead[i->operands[0]->id])
                        continue;
                    if (i->op == IR_STORE_OP && i->operand_count == 2 &&
                        i->operands[1]->def && i->operands[1]->def->op == IR_ALLOC_STACK_OP &&
                        i->operands[1]->id < vcap && val_only_dead[i->operands[1]->id] &&
                        (i->at.flags & IR_F_TRIVIAL))
                        continue;
                    if (i->op == IR_COPY_ADDR_OP && i->operand_count == 2 &&
                        i->operands[1]->def && i->operands[1]->def->op == IR_ALLOC_STACK_OP &&
                        i->operands[1]->id < vcap && val_only_dead[i->operands[1]->id])
                        continue;
                    if (i->op == IR_DESTROY_ADDR_OP && i->operand_count == 1 &&
                        i->operands[0]->def && i->operands[0]->def->op == IR_ALLOC_STACK_OP &&
                        i->operands[0]->id < vcap && val_only_dead[i->operands[0]->id])
                        continue;
                    if (is_p2_true && pow2_div && i->op == IR_COND_FAIL_OP &&
                        i->operand_count == 1) {
                        const IrValue *cv = i->operands[0];
                        if (cv && cv->def && cv->def->op == IR_BUILTIN_OP) {
                            if (sv_eq_lit(cv->def->at.text, "cmp_eq_Int64") &&
                                cv->def->operand_count == 2) {
                                int64_t lv = -1;
                                if ((same_pow2_div_val(cv->def->operands[0], pow2_div) &&
                                     parse_i64_lit(cv->def->operands[1], &lv) && lv == 0) ||
                                    (same_pow2_div_val(cv->def->operands[1], pow2_div) &&
                                     parse_i64_lit(cv->def->operands[0], &lv) && lv == 0))
                                    continue;
                            } else if (sv_eq_lit(cv->def->at.text, "and_Int1") &&
                                       cv->def->operand_count == 2) {
                                bool safe = false;
                                for (uint32_t j = 0; j < 2 && !safe; j++) {
                                    const IrValue *ov = cv->def->operands[j];
                                    if (ov && ov->def && ov->def->op == IR_BUILTIN_OP &&
                                        sv_eq_lit(ov->def->at.text, "cmp_eq_Int64") &&
                                        ov->def->operand_count == 2) {
                                        int64_t lv = 0;
                                        if ((same_pow2_div_val(ov->def->operands[0], pow2_div) &&
                                             parse_i64_lit(ov->def->operands[1], &lv) && lv == -1) ||
                                            (same_pow2_div_val(ov->def->operands[1], pow2_div) &&
                                             parse_i64_lit(ov->def->operands[0], &lv) && lv == -1))
                                            safe = true;
                                    }
                                }
                                if (safe) continue;
                            }
                        }
                    }
                    bool is_site_term = false;
                    for (uint32_t s = 0; s < nsites; s++) {
                        if (orig == sites[s] && i == orig->last) {
                            IrSucc lsc = i->at.succs[live_side];
                            IrBlock *dst = (lsc.block->id < bcap && bmap[lsc.block->id])
                                ? bmap[lsc.block->id] : lsc.block;
                            IrValue **args = lsc.count ? ONE_NEW_N(arena, IrValue *, lsc.count) : NULL;
                            for (uint32_t a = 0; a < lsc.count; a++) {
                                IrValue *ov = i->operands[lsc.first + a];
                                args[a] = (ov->id < vcap && vmap[ov->id]) ? vmap[ov->id] : ov;
                            }
                            if (next_vals > 0 && dst == orig_exit) {
                                IrValue *e_args[8];
                                for (uint32_t e = 0; e < next_vals; e++) {
                                    IrValue *ev = ext_vals[e];
                                    e_args[e] = (ev->id < vcap && vmap[ev->id]) ? vmap[ev->id] : ev;
                                }
                                irb_br(&cb, exit_join, e_args, next_vals);
                            } else {
                                irb_br(&cb, dst, args, lsc.count);
                            }
                            is_site_term = true;
                            break;
                        }
                    }
                    if (is_site_term) continue;
                    if (next_vals > 0 && i == orig->last && i->op == IR_BR_OP &&
                        i->at.succ_count == 1 && i->at.succs[0].block == orig_exit) {
                        IrValue *e_args[8];
                        for (uint32_t e = 0; e < next_vals; e++) {
                            IrValue *ev = ext_vals[e];
                            e_args[e] = (ev->id < vcap && vmap[ev->id]) ? vmap[ev->id] : ev;
                        }
                        irb_br(&cb, exit_join, e_args, next_vals);
                        continue;
                    }
                    if (next_vals > 0 && i == orig->last && i->op == IR_COND_BR_OP &&
                        i->at.succ_count == 2 &&
                        (i->at.succs[0].block == orig_exit || i->at.succs[1].block == orig_exit)) {
                        IrValue *cc = (i->operands[0]->id < vcap && vmap[i->operands[0]->id])
                            ? vmap[i->operands[0]->id] : i->operands[0];
                        IrSucc s0 = i->at.succs[0], s1 = i->at.succs[1];
                        IrValue *e_args[8];
                        for (uint32_t e = 0; e < next_vals; e++) {
                            IrValue *ev = ext_vals[e];
                            e_args[e] = (ev->id < vcap && vmap[ev->id]) ? vmap[ev->id] : ev;
                        }
                        IrBlock *d0 = (s0.block == orig_exit) ? exit_join
                            : ((s0.block->id < bcap && bmap[s0.block->id]) ? bmap[s0.block->id] : s0.block);
                        IrBlock *d1 = (s1.block == orig_exit) ? exit_join
                            : ((s1.block->id < bcap && bmap[s1.block->id]) ? bmap[s1.block->id] : s1.block);
                        IrValue *a0[16], *a1[16];
                        uint32_t n0 = (s0.block == orig_exit) ? next_vals : s0.count;
                        uint32_t n1 = (s1.block == orig_exit) ? next_vals : s1.count;
                        for (uint32_t a = 0; a < n0; a++) {
                            if (s0.block == orig_exit) a0[a] = e_args[a];
                            else {
                                IrValue *ov = i->operands[s0.first + a];
                                a0[a] = (ov->id < vcap && vmap[ov->id]) ? vmap[ov->id] : ov;
                            }
                        }
                        for (uint32_t a = 0; a < n1; a++) {
                            if (s1.block == orig_exit) a1[a] = e_args[a];
                            else {
                                IrValue *ov = i->operands[s1.first + a];
                                a1[a] = (ov->id < vcap && vmap[ov->id]) ? vmap[ov->id] : ov;
                            }
                        }
                        IrValue **ops = ONE_NEW_N(arena, IrValue *, 1u + n0 + n1);
                        ops[0] = cc;
                        for (uint32_t a = 0; a < n0; a++) ops[1u + a] = a0[a];
                        for (uint32_t a = 0; a < n1; a++) ops[1u + n0 + a] = a1[a];
                        IrSucc scs[2] = {
                            {.block = d0, .first = 1u, .count = n0},
                            {.block = d1, .first = 1u + n0, .count = n1},
                        };
                        (void)irb_inst(&cb, IR_COND_BR_OP, ops, 1u + n0 + n1,
                                       &(IrAttrs){.succs = scs, .succ_count = 2, .number = IR_OPEN},
                                       NULL, 0);
                        continue;
                    }
                    if (next_vals > 0 && i == orig->last && i->op == IR_SWITCH_ENUM_OP) {
                        bool has_exit = false;
                        for (uint32_t sc = 0; sc < i->at.succ_count; sc++) {
                            if (i->at.succs[sc].block == orig_exit) { has_exit = true; break; }
                        }
                        if (has_exit) {
                            IrInst *sw = clone_inst(&cb, NULL, i, vmap, vcap, bmap, bcap, arena, vmap);
                            if (!sw) { clone_ok = false; break; }
                            for (uint32_t sc = 0; sc < sw->at.succ_count; sc++) {
                                if (sw->at.succs[sc].block != orig_exit) continue;
                                IrBlock *tramp = irb_block(&cb);
                                IrB tb = {.m = m, .f = f, .block = tramp, .loc = i->loc};
                                IrValue *e_args[8];
                                for (uint32_t e = 0; e < next_vals; e++) {
                                    IrValue *ev = ext_vals[e];
                                    e_args[e] = (ev->id < vcap && vmap[ev->id]) ? vmap[ev->id] : ev;
                                }
                                irb_br(&tb, exit_join, e_args, next_vals);
                                sw->at.succs[sc].block = tramp;
                            }
                            continue;
                        }
                    }
                    if (!clone_inst(&cb, NULL, i, vmap, vcap, bmap, bcap, arena, vmap)) {
                        clone_ok = false;
                        break;
                    }
                }
            }
            if (!clone_ok) {
                (void)remove_unreachable(m, f, arena);
                return false;
            }
            if (next_vals > 0) {
                for (uint32_t b = 0; b < f->blocks.count; b++) {
                    IrBlock *bb = f->blocks.items[b];
                    if (is_in_loop(L, bb) || bb == exit_join) continue;
                    bool is_clone = false;
                    for (uint32_t bj = 0; bj < L->blocks.count; bj++) {
                        if (bmap[L->blocks.items[bj]->id] == bb) { is_clone = true; break; }
                    }
                    if (is_clone) continue;
                    for (IrInst *i = bb->first; i; i = i->next) {
                        for (uint32_t k = 0; k < i->operand_count; k++) {
                            for (uint32_t e = 0; e < next_vals; e++) {
                                if (i->operands[k] == ext_vals[e]) {
                                    set_inst_operand(i, k, exit_params[e]);
                                    break;
                                }
                            }
                        }
                    }
                }
                for (uint32_t bj = 0; bj < L->blocks.count; bj++) {
                    IrBlock *orig = L->blocks.items[bj];
                    IrInst *t = orig->last;
                    if (!t) continue;
                    if (t->op == IR_BR_OP && t->at.succ_count == 1 &&
                        t->at.succs[0].block == orig_exit) {
                        rewrite_br_to(t, exit_join, ext_vals, next_vals);
                        continue;
                    }
                    if (t->op == IR_SWITCH_ENUM_OP) {
                        for (uint32_t sc = 0; sc < t->at.succ_count; sc++) {
                            if (t->at.succs[sc].block != orig_exit) continue;
                            IrBlock *tramp = irb_block(&cb);
                            IrB tb = {.m = m, .f = f, .block = tramp, .loc = t->loc};
                            irb_br(&tb, exit_join, ext_vals, next_vals);
                            t->at.succs[sc].block = tramp;
                        }
                        continue;
                    }
                    if (t->op != IR_COND_BR_OP || t->at.succ_count != 2) continue;
                    if (t->at.succs[0].block != orig_exit && t->at.succs[1].block != orig_exit)
                        continue;
                    IrSucc s0 = t->at.succs[0], s1 = t->at.succs[1];
                    IrBlock *d0 = (s0.block == orig_exit) ? exit_join : s0.block;
                    IrBlock *d1 = (s1.block == orig_exit) ? exit_join : s1.block;
                    IrValue *const *a0 = (s0.block == orig_exit) ? ext_vals
                        : (s0.count ? &t->operands[s0.first] : NULL);
                    uint32_t n0 = (s0.block == orig_exit) ? next_vals : s0.count;
                    IrValue *const *a1 = (s1.block == orig_exit) ? ext_vals
                        : (s1.count ? &t->operands[s1.first] : NULL);
                    uint32_t n1 = (s1.block == orig_exit) ? next_vals : s1.count;
                    rewrite_cond_br(t, t->operands[0], d0, a0, n0, d1, a1, n1, arena);
                }
            }

            uint32_t nph = ph->last->operand_count;
            IrValue **ph_args = nph ? ONE_NEW_N(arena, IrValue *, nph) : NULL;
            for (uint32_t k = 0; k < nph; k++) ph_args[k] = ph->last->operands[k];
            if (live_side == 0) {
                rewrite_cond_br(ph->last, cond, bmap[L->header->id], ph_args, nph,
                                L->header, ph_args, nph, arena);
            } else {
                rewrite_cond_br(ph->last, cond, L->header, ph_args, nph,
                                bmap[L->header->id], ph_args, nph, arena);
            }
            (void)remove_unreachable(m, f, arena);
            return true;
        }
    }
    return false;
}

/* ---- Hoist (idx >= lo && idx < hi && is_nat) out of +1-stepped bounded loops ---- */

static bool same_word_expr(const IrValue *a, const IrValue *b) {
    if (!a || !b) return false;
    if (a == b) return true;
    if (a->def && a->def->op == IR_BUILTIN_OP &&
        sv_eq_lit(a->def->at.text, "zextOrBitCast_Word_Int64") &&
        a->def->operand_count == 1)
        return same_word_expr(a->def->operands[0], b);
    if (b->def && b->def->op == IR_BUILTIN_OP &&
        sv_eq_lit(b->def->at.text, "zextOrBitCast_Word_Int64") &&
        b->def->operand_count == 1)
        return same_word_expr(a, b->def->operands[0]);
    if (a->def && b->def && a->def->op == IR_BUILTIN_OP && b->def->op == IR_BUILTIN_OP &&
        sv_eq_lit(a->def->at.text, "lshr_Word") && sv_eq_lit(b->def->at.text, "lshr_Word") &&
        a->def->operand_count == 2 && b->def->operand_count == 2) {
        int64_t ka = -1, kb = -2;
        if (parse_i64_lit(a->def->operands[1], &ka) &&
            parse_i64_lit(b->def->operands[1], &kb) && ka == kb) {
            return same_word_expr(a->def->operands[0], b->def->operands[0]);
        }
    }
    if (a->def && b->def && a->def->op == IR_LOAD_OP && b->def->op == IR_LOAD_OP &&
        (a->def->at.flags & IR_F_TRIVIAL) && (b->def->at.flags & IR_F_TRIVIAL) &&
        a->def->operand_count == 1 && b->def->operand_count == 1) {
        const IrValue *pa = a->def->operands[0], *pb = b->def->operands[0];
        if (pa == pb) return true;
        if (pa && pb && pa->def && pb->def &&
            pa->def->op == IR_POINTER_TO_ADDRESS_OP && pb->def->op == IR_POINTER_TO_ADDRESS_OP &&
            pa->def->operands[0] == pb->def->operands[0])
            return true;
    }
    return false;
}

static bool match_add_step(const IrValue *next_v, const IrValue *iv, uint32_t bits, int64_t *step_out);

static bool try_hoist_slice_guard_loop(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    if (is_opt_size(m)) return false;
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    IrBlock *ph = L->preheader;
    if (!ph || !ph->last || ph->last->op != IR_BR_OP) return false;
    if (L->blocks.count < 3u || L->blocks.count > 24u || L->inst_count > 160u) return false;
    if (L->latches.count != 1) return false;
    if (f->block_count + L->blocks.count + 4u >= LP_MAX_BLOCKS) return false;

    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i64_ty || !word_ty || !i1_ty) return false;

    uint32_t bcap = f->block_count;
    uint32_t vcap = f->value_count;

    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *chk_bb = L->blocks.items[bi];
        if (!chk_bb->last || chk_bb->last->op != IR_COND_BR_OP || chk_bb->last->at.succ_count != 2)
            continue;
        IrValue *fast_ok = chk_bb->last->operands[0];
        if (!fast_ok || !fast_ok->def || fast_ok->def->op != IR_BUILTIN_OP ||
            !sv_eq_lit(fast_ok->def->at.text, "and_Int1") || fast_ok->def->operand_count != 2)
            continue;
        IrBlock *fast_bb = chk_bb->last->at.succs[0].block;
        IrBlock *slow_bb = chk_bb->last->at.succs[1].block;
        if (!is_in_loop(L, fast_bb) || !is_in_loop(L, slow_bb) ||
            fast_bb == slow_bb || fast_bb == L->header || slow_bb == L->header)
            continue;
        if (chk_bb->last->at.succs[0].count != 0 || chk_bb->last->at.succs[1].count != 0)
            continue;

        /* Match and_Int1(and_Int1(cmp_sge_Word(idx_w, lo_w), cmp_slt_Word(idx_w, hi_w)), is_nat). */
        const IrValue *in_b = NULL, *is_nat = NULL;
        if (is_val_invariant(L, fast_ok->def->operands[1])) {
            in_b = fast_ok->def->operands[0];
            is_nat = fast_ok->def->operands[1];
        } else if (is_val_invariant(L, fast_ok->def->operands[0])) {
            in_b = fast_ok->def->operands[1];
            is_nat = fast_ok->def->operands[0];
        }
        if (!in_b || !is_nat || !in_b->def || in_b->def->op != IR_BUILTIN_OP ||
            !sv_eq_lit(in_b->def->at.text, "and_Int1") || in_b->def->operand_count != 2)
            continue;
        const IrValue *ge_v = in_b->def->operands[0], *lt_v = in_b->def->operands[1];
        if (!ge_v->def || !lt_v->def || ge_v->def->op != IR_BUILTIN_OP ||
            lt_v->def->op != IR_BUILTIN_OP)
            continue;
        if (sv_eq_lit(lt_v->def->at.text, "cmp_sge_Word") &&
            sv_eq_lit(ge_v->def->at.text, "cmp_slt_Word")) {
            const IrValue *tmp = ge_v; ge_v = lt_v; lt_v = tmp;
        }
        if (!sv_eq_lit(ge_v->def->at.text, "cmp_sge_Word") ||
            !sv_eq_lit(lt_v->def->at.text, "cmp_slt_Word") ||
            ge_v->def->operand_count != 2 || lt_v->def->operand_count != 2)
            continue;
        const IrValue *idx_w = ge_v->def->operands[0];
        IrValue *lo_w = ge_v->def->operands[1];
        IrValue *hi_w = lt_v->def->operands[1];
        if (lt_v->def->operands[0] != idx_w) continue;
        if (!is_val_invariant(L, lo_w) || !is_val_invariant(L, hi_w)) continue;

        /* Trace idx_w back to header param `idx` stepped by +1. */
        const IrValue *idx = idx_w;
        if (idx->def && idx->def->op == IR_BUILTIN_OP &&
            sv_eq_lit(idx->def->at.text, "zextOrBitCast_Int64_Word") &&
            idx->def->operand_count == 1)
            idx = idx->def->operands[0];
        if (!idx || idx->def || idx->block != L->header || idx->ty != i64_ty) continue;
        IrBlock *latch = L->latches.items[0];
        if (!latch->last || latch->last->op != IR_BR_OP || latch->last->at.succ_count != 1 ||
            latch->last->at.succs[0].block != L->header ||
            idx->index >= latch->last->at.succs[0].count ||
            idx->index >= ph->last->operand_count)
            continue;
        IrValue *idx_next = latch->last->operands[latch->last->at.succs[0].first + idx->index];
        int64_t step = 0;
        if (!match_add_step(idx_next, idx, 64, &step) || step != 1) continue;
        IrValue *idx_init = ph->last->operands[idx->index];

        /* Require an in-loop guard `cmp_ne_Int64(idx, hi_64)` (or `cmp_slt_Int64`)
         * dominating chk_bb where hi_64 matches hi_w. */
        IrDom *dom = ir_dom(f, arena);
        bool has_hi_guard = false;
        IrValue *hi_64_in_loop = NULL;
        for (uint32_t gi = 0; gi < L->blocks.count && !has_hi_guard; gi++) {
            IrBlock *gb = L->blocks.items[gi];
            if (!gb->last || gb->last->op != IR_COND_BR_OP || gb->last->at.succ_count != 2)
                continue;
            const IrValue *gc = gb->last->operands[0];
            if (!gc || !gc->def || gc->def->op != IR_BUILTIN_OP || gc->def->operand_count != 2)
                continue;
            if ((sv_eq_lit(gc->def->at.text, "cmp_ne_Int64") ||
                 sv_eq_lit(gc->def->at.text, "cmp_slt_Int64")) &&
                gc->def->operands[0] == idx &&
                same_word_expr(gc->def->operands[1], hi_w)) {
                IrBlock *tb = gb->last->at.succs[0].block;
                if (is_in_loop(L, tb) && ir_dominates(dom, tb, chk_bb)) {
                    has_hi_guard = true;
                    IrBlock *hdb = def_block(gc->def->operands[1]);
                    if (hdb && is_in_loop(L, hdb))
                        hi_64_in_loop = gc->def->operands[1];
                }
            }
        }
        if (!has_hi_guard) continue;

        /* Ensure slow_bb is only entered from chk_bb. */
        bool slow_only = (slow_bb->preds.count == 1 && slow_bb->preds.items[0] == chk_bb);
        if (!slow_only) continue;

        /* Mark values only used by slow_bb (e.g. witness_method, alloc_stack/dealloc_stack). */
        bool *val_only_dead = ONE_NEW_N(arena, bool, vcap);
        bool vc = true;
        uint32_t vi = 0;
        while (vc && vi++ < 4u) {
            vc = false;
            for (uint32_t bj = 0; bj < L->blocks.count; bj++) {
                IrBlock *bb = L->blocks.items[bj];
                if (bb == slow_bb) continue;
                for (const IrInst *i = bb->first; i; i = i->next) {
                    if (i->result_count != 1) continue;
                    IrValue *rv = i->results[0];
                    if (rv->id >= vcap || val_only_dead[rv->id]) continue;
                    if (i->op != IR_ALLOC_STACK_OP && i->op != IR_STRUCT_OP &&
                        i->op != IR_STRUCT_EXTRACT_OP && i->op != IR_BUILTIN_OP)
                        continue;
                    if (i->op == IR_BUILTIN_OP && !is_pure_nontrapping_builtin(i)) continue;
                    bool all_d = true;
                    for (uint32_t ub = 0; ub < f->blocks.count && all_d; ub++) {
                        IrBlock *ubb = f->blocks.items[ub];
                        if (ubb == slow_bb) continue;
                        for (const IrInst *ui = ubb->first; ui; ui = ui->next) {
                            bool uses_rv = false;
                            for (uint32_t k = 0; k < ui->operand_count; k++) {
                                if (ui->operands[k] == rv) { uses_rv = true; break; }
                            }
                            if (!uses_rv) continue;
                            if (ui->op == IR_DEALLOC_STACK_OP) continue;
                            if (i->op == IR_ALLOC_STACK_OP && ui->op == IR_STORE_OP &&
                                ui->operand_count == 2 && ui->operands[1] == rv &&
                                (ui->at.flags & IR_F_TRIVIAL))
                                continue;
                            if (ui->result_count == 1 && ui->results[0]->id < vcap &&
                                val_only_dead[ui->results[0]->id])
                                continue;
                            if (ui == chk_bb->last) continue;
                            all_d = false;
                            break;
                        }
                    }
                    if (all_d) { val_only_dead[rv->id] = true; vc = true; }
                }
            }
        }

        /* Verify all non-slow blocks are cloneable and have no external uses. */
        bool body_ok = true;
        for (uint32_t bj = 0; bj < L->blocks.count && body_ok; bj++) {
            IrBlock *bb = L->blocks.items[bj];
            if (bb == slow_bb) continue;
            for (const IrInst *i = bb->first; i; i = i->next) {
                if (i->result_count == 1 && i->results[0]->id < vcap &&
                    val_only_dead[i->results[0]->id])
                    continue;
                if (i->op == IR_DEALLOC_STACK_OP && i->operand_count == 1 &&
                    i->operands[0]->id < vcap && val_only_dead[i->operands[0]->id])
                    continue;
                if (i->op == IR_STORE_OP && i->operand_count == 2 &&
                    i->operands[1]->def && i->operands[1]->def->op == IR_ALLOC_STACK_OP &&
                    i->operands[1]->id < vcap && val_only_dead[i->operands[1]->id] &&
                    (i->at.flags & IR_F_TRIVIAL))
                    continue;
                if (!is_cloneable_inst(i) || ir_may_call(i) || ir_may_suspend(i) || ir_may_yield(i)) {
                    body_ok = false;
                    break;
                }
            }
        }
        /* Collect the sole exit block (if any) and loop-defined values used outside L
         * (e.g. `sum`, `k` carried out of an inner window loop into the outer loop). */
        IrBlock *sole_exit = NULL;
        bool exit_ok = true;
        for (uint32_t bj = 0; bj < L->blocks.count && exit_ok; bj++) {
            IrInst *t = L->blocks.items[bj]->last;
            for (uint32_t sc = 0; sc < t->at.succ_count; sc++) {
                IrBlock *dst = t->at.succs[sc].block;
                if (is_in_loop(L, dst)) continue;
                if ((t->op != IR_BR_OP && t->op != IR_COND_BR_OP) ||
                    dst->params.count != 0 || t->at.succs[sc].count != 0) {
                    exit_ok = false;
                    break;
                }
                if (!sole_exit) sole_exit = dst;
                else if (sole_exit != dst) { exit_ok = false; break; }
            }
        }
        if (!exit_ok) continue;

        IrValue *ext_vals[8];
        uint32_t next_vals = 0;
        for (uint32_t b = 0; b < f->blocks.count && body_ok; b++) {
            IrBlock *bb = f->blocks.items[b];
            if (is_in_loop(L, bb)) continue;
            for (const IrInst *i = bb->first; i; i = i->next) {
                for (uint32_t k = 0; k < i->operand_count; k++) {
                    IrValue *ov = i->operands[k];
                    IrBlock *db = def_block(ov);
                    if (!db || !is_in_loop(L, db)) continue;
                    /* Only allow header-defined trivial values flowing through sole_exit. */
                    if (!sole_exit || db != L->header || ov->own != IR_NONE ||
                        !ir_dominates(dom, sole_exit, bb)) {
                        body_ok = false;
                        break;
                    }
                    bool dup = false;
                    for (uint32_t e = 0; e < next_vals; e++) {
                        if (ext_vals[e] == ov) { dup = true; break; }
                    }
                    if (!dup) {
                        if (next_vals >= 8u) { body_ok = false; break; }
                        ext_vals[next_vals++] = ov;
                    }
                }
            }
        }
        if (next_vals > 0 && sole_exit) {
            for (uint32_t p = 0; p < sole_exit->preds.count && body_ok; p++) {
                if (!is_in_loop(L, sole_exit->preds.items[p])) body_ok = false;
            }
        }
        for (uint32_t bj = 0; bj < L->blocks.count && body_ok; bj++) {
            IrBlock *orig = L->blocks.items[bj];
            if (orig == slow_bb) continue;
            for (uint32_t p = 0; p < orig->params.count; p++) {
                if (orig->params.items[p]->own != IR_NONE) { body_ok = false; break; }
            }
        }
        if (!body_ok) continue;

        /* If loop values escape through sole_exit, interpose a shared join block
         * so both the original and cloned fast loops pass their own exit values. */
        IrBlock *orig_exit = sole_exit;
        IrBlock *exit_join = sole_exit;
        IrValue *exit_params[8] = {0};
        IrB cb = {.m = m, .f = f, .loc = chk_bb->last->loc};
        if (next_vals > 0) {
            exit_join = irb_block(&cb);
            for (uint32_t e = 0; e < next_vals; e++) {
                exit_params[e] = irb_param(&cb, exit_join, ext_vals[e]->ty,
                                           ext_vals[e]->is_addr, ext_vals[e]->own);
            }
            irb_at(&cb, exit_join);
            irb_br(&cb, orig_exit, NULL, 0);
        }

        /* Clone fast loop omitting slow_bb and chk_bb's bounds/native check. */
        IrValue *hi_i64_ph = NULL;
        if (hi_64_in_loop && hi_64_in_loop->ty == i64_ty) {
            if (hi_w->ty == i64_ty) {
                hi_i64_ph = hi_w;
            } else {
                hi_i64_ph = ir_insert_before(ph->last, IR_BUILTIN_OP, &hi_w, 1,
                                             &(IrAttrs){.text = sv_from_cstr("zextOrBitCast_Word_Int64")},
                                             &i64_ty, 1)->results[0];
            }
        }
        uint32_t topo_n = 0;
        IrBlock *const *topo = ir_order(f, arena, &topo_n);
        IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, bcap);
        IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap);
        if (hi_i64_ph && hi_64_in_loop && hi_64_in_loop->id < vcap)
            vmap[hi_64_in_loop->id] = hi_i64_ph;
        for (uint32_t bj = 0; bj < L->blocks.count; bj++) {
            IrBlock *orig = L->blocks.items[bj];
            if (orig == slow_bb) continue;
            IrBlock *nb = irb_block(&cb);
            bmap[orig->id] = nb;
            for (uint32_t p = 0; p < orig->params.count; p++) {
                IrValue *op = orig->params.items[p];
                vmap[op->id] = irb_param(&cb, nb, op->ty, op->is_addr, op->own);
            }
        }
        bool clone_ok = true;
        for (uint32_t k = 0; k < topo_n && clone_ok; k++) {
            IrBlock *orig = topo[k];
            if (!is_in_loop(L, orig) || orig == slow_bb ||
                orig->id >= bcap || !bmap[orig->id])
                continue;
            irb_at(&cb, bmap[orig->id]);
            for (const IrInst *i = orig->first; i; i = i->next) {
                if (i->result_count == 1 && i->results[0]->id < vcap &&
                    val_only_dead[i->results[0]->id])
                    continue;
                if (i->op == IR_DEALLOC_STACK_OP && i->operand_count == 1 &&
                    i->operands[0]->id < vcap && val_only_dead[i->operands[0]->id])
                    continue;
                if (i->op == IR_STORE_OP && i->operand_count == 2 &&
                    i->operands[1]->def && i->operands[1]->def->op == IR_ALLOC_STACK_OP &&
                    i->operands[1]->id < vcap && val_only_dead[i->operands[1]->id] &&
                    (i->at.flags & IR_F_TRIVIAL))
                    continue;
                if (orig == chk_bb && i == chk_bb->last) {
                    if (next_vals > 0 && fast_bb == orig_exit) {
                        IrValue *e_args[8];
                        for (uint32_t e = 0; e < next_vals; e++) {
                            IrValue *ev = ext_vals[e];
                            e_args[e] = (ev->id < vcap && vmap[ev->id]) ? vmap[ev->id] : ev;
                        }
                        irb_br(&cb, exit_join, e_args, next_vals);
                    } else {
                        irb_br(&cb, bmap[fast_bb->id], NULL, 0);
                    }
                    continue;
                }
                if (next_vals > 0 && i == orig->last && i->op == IR_BR_OP &&
                    i->at.succ_count == 1 && i->at.succs[0].block == orig_exit) {
                    IrValue *e_args[8];
                    for (uint32_t e = 0; e < next_vals; e++) {
                        IrValue *ev = ext_vals[e];
                        e_args[e] = (ev->id < vcap && vmap[ev->id]) ? vmap[ev->id] : ev;
                    }
                    irb_br(&cb, exit_join, e_args, next_vals);
                    continue;
                }
                if (next_vals > 0 && i == orig->last && i->op == IR_COND_BR_OP &&
                    i->at.succ_count == 2 &&
                    (i->at.succs[0].block == orig_exit || i->at.succs[1].block == orig_exit)) {
                    IrValue *cc = (i->operands[0]->id < vcap && vmap[i->operands[0]->id])
                        ? vmap[i->operands[0]->id] : i->operands[0];
                    IrSucc s0 = i->at.succs[0], s1 = i->at.succs[1];
                    IrValue *e_args[8];
                    for (uint32_t e = 0; e < next_vals; e++) {
                        IrValue *ev = ext_vals[e];
                        e_args[e] = (ev->id < vcap && vmap[ev->id]) ? vmap[ev->id] : ev;
                    }
                    IrBlock *d0 = (s0.block == orig_exit) ? exit_join
                        : ((s0.block->id < bcap && bmap[s0.block->id]) ? bmap[s0.block->id] : s0.block);
                    IrBlock *d1 = (s1.block == orig_exit) ? exit_join
                        : ((s1.block->id < bcap && bmap[s1.block->id]) ? bmap[s1.block->id] : s1.block);
                    IrValue *a0[16], *a1[16];
                    uint32_t n0 = (s0.block == orig_exit) ? next_vals : s0.count;
                    uint32_t n1 = (s1.block == orig_exit) ? next_vals : s1.count;
                    for (uint32_t a = 0; a < n0; a++) {
                        if (s0.block == orig_exit) a0[a] = e_args[a];
                        else {
                            IrValue *ov = i->operands[s0.first + a];
                            a0[a] = (ov->id < vcap && vmap[ov->id]) ? vmap[ov->id] : ov;
                        }
                    }
                    for (uint32_t a = 0; a < n1; a++) {
                        if (s1.block == orig_exit) a1[a] = e_args[a];
                        else {
                            IrValue *ov = i->operands[s1.first + a];
                            a1[a] = (ov->id < vcap && vmap[ov->id]) ? vmap[ov->id] : ov;
                        }
                    }
                    IrValue **ops = ONE_NEW_N(arena, IrValue *, 1u + n0 + n1);
                    ops[0] = cc;
                    for (uint32_t a = 0; a < n0; a++) ops[1u + a] = a0[a];
                    for (uint32_t a = 0; a < n1; a++) ops[1u + n0 + a] = a1[a];
                    IrSucc scs[2] = {
                        {.block = d0, .first = 1u, .count = n0},
                        {.block = d1, .first = 1u + n0, .count = n1},
                    };
                    (void)irb_inst(&cb, IR_COND_BR_OP, ops, 1u + n0 + n1,
                                   &(IrAttrs){.succs = scs, .succ_count = 2, .number = IR_OPEN},
                                   NULL, 0);
                    continue;
                }
                if (hi_i64_ph && hi_64_in_loop && i->result_count == 1 &&
                    i->results[0] == hi_64_in_loop &&
                    i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL)) {
                    continue;
                }
                if (!clone_inst(&cb, NULL, i, vmap, vcap, bmap, bcap, arena, vmap)) {
                    clone_ok = false;
                    break;
                }
                if (hi_i64_ph && hi_64_in_loop && i->result_count == 1 &&
                    i->results[0] == hi_64_in_loop && hi_64_in_loop->id < vcap) {
                    vmap[hi_64_in_loop->id] = hi_i64_ph;
                }
            }
        }
        if (!clone_ok) {
            (void)remove_unreachable(m, f, arena);
            return false;
        }
        /* Redirect original loop exits to exit_join carrying ext_vals. */
        if (next_vals > 0) {
            for (uint32_t b = 0; b < f->blocks.count; b++) {
                IrBlock *bb = f->blocks.items[b];
                if (is_in_loop(L, bb) || bb == exit_join) continue;
                bool is_clone = false;
                for (uint32_t bj = 0; bj < L->blocks.count; bj++) {
                    if (bmap[L->blocks.items[bj]->id] == bb) { is_clone = true; break; }
                }
                if (is_clone) continue;
                for (IrInst *i = bb->first; i; i = i->next) {
                    for (uint32_t k = 0; k < i->operand_count; k++) {
                        for (uint32_t e = 0; e < next_vals; e++) {
                            if (i->operands[k] == ext_vals[e]) {
                                set_inst_operand(i, k, exit_params[e]);
                                break;
                            }
                        }
                    }
                }
            }
            for (uint32_t bj = 0; bj < L->blocks.count; bj++) {
                IrBlock *orig = L->blocks.items[bj];
                IrInst *t = orig->last;
                if (!t) continue;
                if (t->op == IR_BR_OP && t->at.succ_count == 1 &&
                    t->at.succs[0].block == orig_exit) {
                    rewrite_br_to(t, exit_join, ext_vals, next_vals);
                    continue;
                }
                if (t->op != IR_COND_BR_OP || t->at.succ_count != 2) continue;
                if (t->at.succs[0].block != orig_exit && t->at.succs[1].block != orig_exit)
                    continue;
                IrSucc s0 = t->at.succs[0], s1 = t->at.succs[1];
                IrBlock *d0 = (s0.block == orig_exit) ? exit_join : s0.block;
                IrBlock *d1 = (s1.block == orig_exit) ? exit_join : s1.block;
                IrValue *const *a0 = (s0.block == orig_exit) ? ext_vals
                    : (s0.count ? &t->operands[s0.first] : NULL);
                uint32_t n0 = (s0.block == orig_exit) ? next_vals : s0.count;
                IrValue *const *a1 = (s1.block == orig_exit) ? ext_vals
                    : (s1.count ? &t->operands[s1.first] : NULL);
                uint32_t n1 = (s1.block == orig_exit) ? next_vals : s1.count;
                rewrite_cond_br(t, t->operands[0], d0, a0, n0, d1, a1, n1, arena);
            }
        }

        /* Emit preheader guard: is_nat && (idx_init >= lo_w) && (idx_init < hi_w). */
        IrInst *ph_end = ph->last;
        IrValue *iw = ir_insert_before(ph_end, IR_BUILTIN_OP, &idx_init, 1,
                                       &(IrAttrs){.text = sv_from_cstr("zextOrBitCast_Int64_Word")},
                                       &word_ty, 1)->results[0];
        IrValue *ge0 = ir_insert_before(ph_end, IR_BUILTIN_OP, (IrValue *[]){iw, lo_w}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("cmp_sge_Word")},
                                        &i1_ty, 1)->results[0];
        IrValue *lt0 = ir_insert_before(ph_end, IR_BUILTIN_OP, (IrValue *[]){iw, hi_w}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("cmp_slt_Word")},
                                        &i1_ty, 1)->results[0];
        IrValue *in0 = ir_insert_before(ph_end, IR_BUILTIN_OP, (IrValue *[]){ge0, lt0}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("and_Int1")},
                                        &i1_ty, 1)->results[0];
        IrValue *ok0 = ir_insert_before(ph_end, IR_BUILTIN_OP, (IrValue *[]){(IrValue *)is_nat, in0}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("and_Int1")},
                                        &i1_ty, 1)->results[0];
        uint32_t nph = ph->last->operand_count;
        IrValue **ph_args = nph ? ONE_NEW_N(arena, IrValue *, nph) : NULL;
        for (uint32_t k = 0; k < nph; k++) ph_args[k] = ph->last->operands[k];
        rewrite_cond_br(ph->last, ok0, bmap[L->header->id], ph_args, nph,
                        L->header, ph_args, nph, arena);
        (void)remove_unreachable(m, f, arena);
        return true;
    }
    return false;
}

/* ---- Hoist native + uniquely-referenced Array fast path out of mutating loops ---- */

static bool is_nonnative_or_cond(const IrValue *v, const IrValue **bits_out) {
    if (!v || !v->def || v->def->op != IR_BUILTIN_OP || v->def->operand_count != 2) return false;
    if (!sv_eq_lit(v->def->at.text, "or_Int1")) return false;
    const IrValue *a = v->def->operands[0];
    const IrValue *b = v->def->operands[1];
    const IrInst *ne = NULL, *eq = NULL;
    if (a->def && a->def->op == IR_BUILTIN_OP && sv_eq_lit(a->def->at.text, "cmp_ne_Int64")) ne = a->def;
    if (b->def && b->def->op == IR_BUILTIN_OP && sv_eq_lit(b->def->at.text, "cmp_eq_Int64")) eq = b->def;
    if (!ne || !eq) {
        if (b->def && b->def->op == IR_BUILTIN_OP && sv_eq_lit(b->def->at.text, "cmp_ne_Int64")) ne = b->def;
        if (a->def && a->def->op == IR_BUILTIN_OP && sv_eq_lit(a->def->at.text, "cmp_eq_Int64")) eq = a->def;
    }
    if (!ne || !eq || ne->operand_count != 2 || eq->operand_count != 2) return false;
    int64_t z0 = -1, z1 = -1;
    if (!parse_i64_lit(ne->operands[1], &z0) || z0 != 0) return false;
    if (!parse_i64_lit(eq->operands[1], &z1) || z1 != 0) return false;
    const IrInst *and_i = ne->operands[0]->def;
    if (!and_i || and_i->op != IR_BUILTIN_OP || !sv_eq_lit(and_i->at.text, "and_Int64") ||
        and_i->operand_count != 2)
        return false;
    int64_t mask = 0;
    if (!parse_i64_lit(and_i->operands[1], &mask) || mask != INT64_C(-4611686018427387903))
        return false;
    if (and_i->operands[0] != eq->operands[0]) return false;
    if (bits_out) *bits_out = eq->operands[0];
    return true;
}

static bool same_dcl_chain(const Dcl *const *a, uint32_t na, const Dcl *const *b, uint32_t nb);

static bool trace_rw_bridge_bits(const IrValue *bv, IrValue **root_out,
                                 const Dcl **flds_out, uint32_t *nflds_out,
                                 const IrValue **borrow_out, const IrValue **load_out) {
    if (!bv || !bv->def || bv->def->op != IR_BUILTIN_OP ||
        !sv_eq_lit(bv->def->at.text, "castBitPatternFromBridgeObject") ||
        bv->def->operand_count != 1)
        return false;
    const Dcl *fc[LP_MAX_PATH_DEPTH];
    uint32_t nf = 0;
    const IrValue *cur = bv->def->operands[0];
    while (cur && cur->def && cur->def->op == IR_STRUCT_EXTRACT_OP) {
        if (!cur->def->at.decl || nf >= LP_MAX_PATH_DEPTH) return false;
        fc[nf++] = cur->def->at.decl;
        cur = cur->def->operands[0];
    }
    const IrValue *brv = NULL, *ldv = NULL;
    if (cur && cur->def && cur->def->op == IR_LOAD_BORROW_OP && cur->def->operand_count == 1) {
        brv = cur;
        cur = cur->def->operands[0];
    } else if (cur && cur->def && cur->def->op == IR_LOAD_OP && cur->def->operand_count == 1) {
        ldv = cur;
        cur = cur->def->operands[0];
    } else {
        return false;
    }
    while (cur && cur->def) {
        if (cur->def->op == IR_STRUCT_ELEMENT_ADDR_OP && cur->def->at.decl) {
            if (nf >= LP_MAX_PATH_DEPTH) return false;
            fc[nf++] = cur->def->at.decl;
            cur = cur->def->operands[0];
        } else if (cur->def->op == IR_BEGIN_ACCESS_OP && cur->def->operand_count == 1) {
            cur = cur->def->operands[0];
        } else {
            break;
        }
    }
    if (!cur || !cur->is_addr) return false;
    *root_out = (IrValue *)cur;
    for (uint32_t k = 0; k < nf; k++) flds_out[k] = fc[k];
    *nflds_out = nf;
    if (borrow_out) *borrow_out = brv;
    if (load_out) *load_out = ldv;
    return true;
}

static bool is_known_nonescaping_array_callee(const IrInst *ci) {
    if (!ci || ci->operand_count < 1 || !ci->operands[0] || !ci->operands[0]->def ||
        ci->operands[0]->def->op != IR_FUNCTION_REF_OP || !ci->operands[0]->def->at.func ||
        !ci->operands[0]->def->at.func->symbol)
        return false;
    const char *sym = ci->operands[0]->def->at.func->symbol;
    return strcmp(sym, "$sSayxSicig") == 0 ||
           strcmp(sym, "$sSayxSiciM") == 0 ||
           strcmp(sym, "$sSayxSicis") == 0 ||
           strcmp(sym, "$sSa5countSivg") == 0 ||
           strcmp(sym, "$sSa7isEmptySbvg") == 0 ||
           strcmp(sym, "$sSa15reserveCapacityyySiF") == 0 ||
           strcmp(sym, "$sSa6appendyyxnF") == 0;
}

static bool is_non_escaping_copy_use(const IrFunc *f, const IrValue *v, uint32_t depth) {
    if (!v || depth > 8u) return false;
    for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
        for (const IrInst *u = f->blocks.items[b2]->first; u; u = u->next) {
            bool hu = false;
            for (uint32_t k = 0; k < u->operand_count; k++)
                if (u->operands[k] == v) { hu = true; break; }
            if (!hu) continue;
            if (u->op == IR_DESTROY_VALUE_OP || u->op == IR_END_BORROW_OP ||
                u->op == IR_RETURN_OP || u->op == IR_BR_OP)
                continue;
            if ((u->op == IR_BEGIN_BORROW_OP || u->op == IR_STRUCT_EXTRACT_OP) &&
                u->result_count == 1) {
                if (!is_non_escaping_copy_use(f, u->results[0], depth + 1u))
                    return false;
                continue;
            }
            if (u->op == IR_BUILTIN_OP &&
                sv_eq_lit(u->at.text, "castBitPatternFromBridgeObject"))
                continue;
            if (u->op == IR_APPLY_OP && is_known_nonescaping_array_callee(u))
                continue;
            return false;
        }
    }
    return true;
}

static bool match_is_unique_mid_bb(IrBlock *mb, IrBlock *t_bb, const IrValue *bv,
                                   IrValue **raw_addr_out, IrBlock **fb_out, uint32_t slow_args) {
    if (!mb || !mb->last || mb->last->op != IR_COND_BR_OP || mb->last->at.succ_count != 2)
        return false;
    if (mb->last->at.succs[0].count != 0 || mb->last->at.succs[1].count != slow_args)
        return false;
    if (mb->last->at.succs[1].block != t_bb)
        return false;
    IrBlock *fb = mb->last->at.succs[0].block;
    if (fb == t_bb || fb == mb) return false;

    /* Pattern A: single is_unique instruction + cond_br. */
    if (mb->first && mb->first->op == IR_IS_UNIQUE_OP &&
        mb->first->next == mb->last &&
        mb->last->operands[0] == mb->first->results[0]) {
        *raw_addr_out = mb->first->operands[0];
        *fb_out = fb;
        return true;
    }

    /* Pattern B: masked BridgeObject pointer passed to @swift_isUniquelyReferenced_nonNull_native. */
    const IrInst *app = NULL;
    const IrInst *itp = NULL;
    const IrInst *band = NULL;
    for (const IrInst *i = mb->first; i && i != mb->last; i = i->next) {
        if (i->op == IR_INTEGER_LITERAL_OP || i->op == IR_FUNCTION_REF_OP ||
            i->op == IR_DEBUG_VALUE_OP)
            continue;
        if (i->op == IR_BUILTIN_OP && i->operand_count == 2 &&
            sv_eq_lit(i->at.text, "and_Int64") && i->operands[0] == bv) {
            int64_t mk = 0;
            if (!parse_i64_lit(i->operands[1], &mk) || mk != INT64_C(0x0ffffffffffffff8))
                return false;
            band = i;
        } else if (i->op == IR_BUILTIN_OP && i->operand_count == 1 &&
                   sv_eq_lit(i->at.text, "inttoptr_RawPointer")) {
            itp = i;
        } else if (i->op == IR_APPLY_OP && i->result_count == 1 && i->operand_count == 2 &&
                   i->operands[0]->def && i->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                   i->operands[0]->def->at.func && i->operands[0]->def->at.func->symbol &&
                   strcmp(i->operands[0]->def->at.func->symbol,
                          "swift_isUniquelyReferenced_nonNull_native") == 0) {
            app = i;
        } else {
            return false;
        }
    }
    if (!app || !itp || mb->last->operands[0] != app->results[0]) return false;
    if (app->operands[1] != itp->results[0]) return false;
    const IrValue *masked = itp->operands[0];
    if (band) {
        if (masked != band->results[0]) return false;
    } else if (!masked || !masked->def || masked->def->op != IR_BUILTIN_OP ||
               masked->def->operand_count != 2 ||
               !sv_eq_lit(masked->def->at.text, "and_Int64") ||
               masked->def->operands[0] != bv) {
        return false;
    } else {
        int64_t mk = 0;
        if (!parse_i64_lit(masked->def->operands[1], &mk) || mk != INT64_C(0x0ffffffffffffff8))
            return false;
    }
    *raw_addr_out = NULL;
    *fb_out = fb;
    return true;
}

/* True when `slot` is a local alloc_stack whose address never escapes to any call
 * or stores its buffer pointer elsewhere, so non-referencing calls and stores to
 * disjoint local arrays cannot affect its BridgeObject uniqueness or header. */
static bool is_non_escaping_local_array(const IrFunc *f, const IrValue *slot) {
    if (!f || !slot || !slot->def || slot->def->op != IR_ALLOC_STACK_OP) return false;
    uint32_t vcap = f->value_count;
    const IrValue *work[32];
    bool seen_stack[256] = {0};
    uint32_t nw = 0;
    work[nw++] = slot;
    if (slot->id < 256u) seen_stack[slot->id] = true;
    while (nw > 0) {
        const IrValue *cur = work[--nw];
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            const IrBlock *bb = f->blocks.items[b];
            for (const IrInst *i = bb->first; i; i = i->next) {
                bool uses_cur = false;
                for (uint32_t k = 0; k < i->operand_count; k++) {
                    if (i->operands[k] == cur) { uses_cur = true; break; }
                }
                if (!uses_cur) continue;
                switch (i->op) {
                case IR_BEGIN_ACCESS_OP:
                case IR_STRUCT_ELEMENT_ADDR_OP:
                case IR_ADDRESS_TO_POINTER_OP:
                case IR_POINTER_TO_ADDRESS_OP:
                    if (i->result_count == 1 && i->results[0]->id < vcap) {
                        if (i->results[0]->id < 256u && seen_stack[i->results[0]->id]) break;
                        if (nw >= 32u) return false;
                        if (i->results[0]->id < 256u) seen_stack[i->results[0]->id] = true;
                        work[nw++] = i->results[0];
                    }
                    break;
                case IR_END_ACCESS_OP:
                case IR_DESTROY_ADDR_OP:
                case IR_DEALLOC_STACK_OP:
                case IR_IS_UNIQUE_OP:
                    break;
                case IR_LOAD_OP:
                    /* Allow trivial bit-pattern loads and [copy] loads only if result
                     * is never passed to any escaping op (checked via worklist). */
                    if (i->at.flags & IR_F_TRIVIAL) break;
                    if ((i->at.flags & IR_F_COPY) && i->result_count == 1) {
                        /* Only safe if result is only borrowed/extracted/destroyed/returned. */
                        if (!is_non_escaping_copy_use(f, i->results[0], 0))
                            return false;
                        break;
                    }
                    return false;
                case IR_LOAD_BORROW_OP:
                    if (i->result_count == 1) {
                        const IrValue *bv = i->results[0];
                        for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                            for (const IrInst *u = f->blocks.items[b2]->first; u; u = u->next) {
                                bool hu = false;
                                for (uint32_t k = 0; k < u->operand_count; k++)
                                    if (u->operands[k] == bv) { hu = true; break; }
                                if (!hu) continue;
                                if (u->op == IR_END_BORROW_OP || u->op == IR_STRUCT_EXTRACT_OP)
                                    continue;
                                if (u->op == IR_APPLY_OP && is_known_nonescaping_array_callee(u))
                                    continue;
                                return false;
                            }
                        }
                        break;
                    }
                    return false;
                case IR_STORE_OP:
                    /* Only allow storing into `slot` itself (init), never storing `slot` out. */
                    if (cur == slot && i->operand_count == 2 && i->operands[1] == slot &&
                        (i->at.flags & IR_F_INIT))
                        break;
                    return false;
                case IR_APPLY_OP:
                case IR_BEGIN_APPLY_OP:
                    if (is_known_nonescaping_array_callee(i)) break;
                    return false;
                default:
                    return false;
                }
            }
        }
    }
    return true;
}

static bool inst_refs_value_tree(const IrValue *v, const IrValue *root, uint32_t depth) {
    if (!v || !root || depth > 6u) return false;
    if (v == root) return true;
    if (!v->def) return false;
    if (v->def->op == IR_BEGIN_ACCESS_OP || v->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
        v->def->op == IR_ADDRESS_TO_POINTER_OP || v->def->op == IR_POINTER_TO_ADDRESS_OP ||
        v->def->op == IR_STRUCT_EXTRACT_OP || v->def->op == IR_LOAD_BORROW_OP ||
        v->def->op == IR_LOAD_OP || v->def->op == IR_INDEX_RAW_POINTER_OP ||
        v->def->op == IR_INDEX_ADDR_OP) {
        for (uint32_t k = 0; k < v->def->operand_count; k++) {
            if (inst_refs_value_tree(v->def->operands[k], root, depth + 1u))
                return true;
        }
    }
    return false;
}

static bool is_other_non_escaping_root_addr(const IrFunc *f, const IrValue *addr,
                                            const IrValue *self_root) {
    if (!addr || !addr->def) return false;
    const IrValue *ba = NULL;
    if (addr->def->op == IR_INDEX_ADDR_OP) {
        ba = addr->def->operands[0];
    } else if (addr->def->op == IR_POINTER_TO_ADDRESS_OP) {
        /* Direct header/element write: pointer_to_address(index_raw_pointer(bp, off)). */
        ba = addr;
    } else {
        return false;
    }
    if (!ba || !ba->def || ba->def->op != IR_POINTER_TO_ADDRESS_OP) return false;
    const IrValue *ep = ba->def->operands[0];
    if (!ep || !ep->def || ep->def->op != IR_INDEX_RAW_POINTER_OP) return false;
    const IrValue *bp = ep->def->operands[0];
    if (!bp || !bp->def || bp->def->op != IR_BUILTIN_OP ||
        (!sv_eq_lit(bp->def->at.text, "inttoptr_RawPointer") &&
         !sv_eq_lit(bp->def->at.text, "inttoptr_Word")))
        return false;
    const IrValue *band = bp->def->operands[0];
    if (!band || !band->def || band->def->op != IR_BUILTIN_OP ||
        (!sv_eq_lit(band->def->at.text, "and_Int64") &&
         !sv_eq_lit(band->def->at.text, "and_Word")))
        return false;
    const IrValue *bits = band->def->operands[0];
    const IrValue *cur = NULL;
    if (bits && bits->def && bits->def->op == IR_LOAD_OP && (bits->def->at.flags & IR_F_TRIVIAL)) {
        const IrValue *pa = bits->def->operands[0];
        if (!pa || !pa->def || pa->def->op != IR_POINTER_TO_ADDRESS_OP) return false;
        const IrValue *ap = pa->def->operands[0];
        if (!ap || !ap->def || ap->def->op != IR_ADDRESS_TO_POINTER_OP) return false;
        cur = ap->def->operands[0];
    } else if (bits && bits->def && bits->def->op == IR_BUILTIN_OP &&
               sv_eq_lit(bits->def->at.text, "castBitPatternFromBridgeObject") &&
               bits->def->operand_count == 1) {
        const IrValue *c = bits->def->operands[0];
        while (c && c->def && c->def->op == IR_STRUCT_EXTRACT_OP) c = c->def->operands[0];
        if (c && c->def && (c->def->op == IR_LOAD_BORROW_OP || c->def->op == IR_LOAD_OP))
            cur = c->def->operands[0];
    }
    while (cur && cur->def &&
           (cur->def->op == IR_STRUCT_ELEMENT_ADDR_OP || cur->def->op == IR_BEGIN_ACCESS_OP)) {
        cur = cur->def->operands[0];
    }
    return cur && cur != self_root && is_non_escaping_local_array(f, cur);
}

static bool try_hoist_array_unique_loop(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    if (is_opt_size(m)) return false;
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    IrBlock *ph = L->preheader;
    if (!ph || !ph->last || ph->last->op != IR_BR_OP) return false;
    if (L->blocks.count < 3u || L->blocks.count > 64u ||
        L->inst_count > 600u)
        return false;
    if (f->block_count + L->blocks.count + 6u >= LP_MAX_BLOCKS) return false;

    /* Collect ALL native+unique write checks AND native-only read checks inside L
     * targeting the same (root_slot, fld_chain). */
    typedef struct UniqSite {
        IrBlock *check_bb, *mid_bb, *fast_bb, *slow_bb;
        const IrValue *bits_v;
        const IrValue *borrow_v, *load_v;
        const IrInst *base_and, *base_ptr, *cnt_load, *el_ptr;
    } UniqSite;
    UniqSite sites[32];
    uint32_t nsites = 0;
    uint32_t nuniq = 0;
    IrValue *root_slot = NULL;
    const Dcl *fld_chain[LP_MAX_PATH_DEPTH];
    uint32_t nflds = 0;

    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        if (!bb->last || bb->last->op != IR_COND_BR_OP || bb->last->at.succ_count != 2) continue;
        const IrValue *bv = NULL;
        if (!is_nonnative_or_cond(bb->last->operands[0], &bv)) continue;
        IrBlock *t_bb = bb->last->at.succs[0].block;
        IrBlock *f_bb = bb->last->at.succs[1].block;
        if (bb->last->at.succs[0].count != 0 || bb->last->at.succs[1].count != 0) continue;
        if (!is_in_loop(L, t_bb) || !is_in_loop(L, f_bb) || t_bb == f_bb) continue;
        if (t_bb == L->header || f_bb == L->header) continue;

        /* Distinguish write check (f_bb is mid_bb with is_unique / runtime check) vs read check. */
        IrBlock *mb = NULL, *fb = f_bb, *sb = t_bb;
        IrValue *raw_addr = NULL;
        IrBlock *cand_fb = NULL;
        if (match_is_unique_mid_bb(f_bb, t_bb, bv, &raw_addr, &cand_fb, 0) &&
            is_in_loop(L, cand_fb) && cand_fb != t_bb && cand_fb != f_bb &&
            cand_fb != L->header) {
            mb = f_bb;
            fb = cand_fb;
        }
        /* Verify bv either loads bits via load [trivial] (ptr_to_addr(addr_to_ptr(raw_addr)))
         * OR reads bits via castBitPatternFromBridgeObject(struct_extract*(load_borrow/load)). */
        const Dcl *fc[LP_MAX_PATH_DEPTH];
        uint32_t nf = 0;
        IrValue *cur = NULL;
        const IrValue *brv = NULL, *ldv = NULL;
        if (bv && bv->def && bv->def->op == IR_LOAD_OP && (bv->def->at.flags & IR_F_TRIVIAL)) {
            const IrValue *pa = bv->def->operands[0];
            if (!pa || !pa->def || pa->def->op != IR_POINTER_TO_ADDRESS_OP) continue;
            const IrValue *ap = pa->def->operands[0];
            if (!ap || !ap->def || ap->def->op != IR_ADDRESS_TO_POINTER_OP) continue;
            IrValue *cand_raw = ap->def->operands[0];
            if (mb && raw_addr && cand_raw != raw_addr) continue;
            raw_addr = cand_raw;
            cur = raw_addr;
            while (cur && cur->def) {
                if (cur->def->op == IR_STRUCT_ELEMENT_ADDR_OP && cur->def->at.decl) {
                    if (nf >= LP_MAX_PATH_DEPTH) { nf = UINT32_MAX; break; }
                    fc[nf++] = cur->def->at.decl;
                    cur = cur->def->operands[0];
                } else if (cur->def->op == IR_BEGIN_ACCESS_OP && cur->def->operand_count == 1) {
                    cur = cur->def->operands[0];
                } else {
                    break;
                }
            }
            if (nf == UINT32_MAX) continue;
        } else if (!mb && trace_rw_bridge_bits(bv, &cur, fc, &nf, &brv, &ldv)) {
            /* Read-only check site on the same (root_slot, fld_chain). */
        } else {
            continue;
        }
        bool root_is_alloc = (cur && cur->def && cur->def->op == IR_ALLOC_STACK_OP);
        bool root_is_inout = (cur && !cur->def && cur->is_addr && f->blocks.count &&
                              cur->block == f->blocks.items[0] && f->sig &&
                              cur->index < f->sig->param_count &&
                              f->sig->params[cur->index].conv == IR_INDIRECT_INOUT);
        if ((!root_is_alloc && !root_is_inout) || !is_val_invariant(L, cur)) continue;

        /* Verify fb extracts header base using (bits & 0x0ffffffffffffff8) and loads count/base.
         * Also accept bp/ba already hoisted out of fb (e.g. by LICM) when traced from cl/ep. */
        IrInst *ba = NULL, *bp = NULL, *cl = NULL, *ep = NULL;
        for (IrInst *i = fb->first; i; i = i->next) {
            if (i->op == IR_BUILTIN_OP && i->operand_count == 2 &&
                sv_eq_lit(i->at.text, "and_Int64") && i->operands[0] == bv) {
                int64_t mk = 0;
                if (parse_i64_lit(i->operands[1], &mk) && mk == INT64_C(0x0ffffffffffffff8))
                    ba = i;
            } else if (ba && i->op == IR_BUILTIN_OP && i->operand_count == 1 &&
                       sv_eq_lit(i->at.text, "inttoptr_RawPointer") &&
                       i->operands[0] == ba->results[0]) {
                bp = i;
            } else if (bp && i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL) &&
                       i->operands[0]->def && i->operands[0]->def->op == IR_POINTER_TO_ADDRESS_OP &&
                       i->operands[0]->def->operands[0]->def &&
                       i->operands[0]->def->operands[0]->def->op == IR_INDEX_RAW_POINTER_OP &&
                       i->operands[0]->def->operands[0]->def->operands[0] == bp->results[0]) {
                int64_t off = -1;
                if (parse_i64_lit(i->operands[0]->def->operands[0]->def->operands[1], &off) && off == 16)
                    cl = i;
            } else if (bp && i->op == IR_INDEX_RAW_POINTER_OP &&
                       i->operands[0] == bp->results[0]) {
                int64_t off = -1;
                if (parse_i64_lit(i->operands[1], &off) && off == 32)
                    ep = i;
            }
        }
        if (!ba || !bp || !cl || !ep) {
            IrInst *c2 = NULL, *e2 = NULL;
            const IrValue *bpv = NULL;
            for (IrInst *i = fb->first; i; i = i->next) {
                if (!c2 && i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL) &&
                    i->operands[0]->def && i->operands[0]->def->op == IR_POINTER_TO_ADDRESS_OP &&
                    i->operands[0]->def->operands[0]->def &&
                    i->operands[0]->def->operands[0]->def->op == IR_INDEX_RAW_POINTER_OP) {
                    const IrInst *ir = i->operands[0]->def->operands[0]->def;
                    const IrValue *cand_bp = ir->operands[0];
                    int64_t off = -1;
                    if (parse_i64_lit(ir->operands[1], &off) && off == 16 &&
                        cand_bp && cand_bp->def && cand_bp->def->op == IR_BUILTIN_OP &&
                        sv_eq_lit(cand_bp->def->at.text, "inttoptr_RawPointer")) {
                        c2 = i;
                        bpv = cand_bp;
                    }
                } else if (bpv && !e2 && i->op == IR_INDEX_RAW_POINTER_OP &&
                           i->operands[0] == bpv) {
                    int64_t off = -1;
                    if (parse_i64_lit(i->operands[1], &off) && off == 32)
                        e2 = i;
                }
            }
            if (c2 && e2 && bpv && bpv->def && bpv->def->op == IR_BUILTIN_OP &&
                bpv->def->operand_count == 1 &&
                sv_eq_lit(bpv->def->at.text, "inttoptr_RawPointer") &&
                bpv->def->operands[0] && bpv->def->operands[0]->def &&
                bpv->def->operands[0]->def->op == IR_BUILTIN_OP &&
                bpv->def->operands[0]->def->operand_count == 2 &&
                sv_eq_lit(bpv->def->operands[0]->def->at.text, "and_Int64")) {
                IrInst *ba2 = bpv->def->operands[0]->def;
                int64_t mk = 0;
                if (parse_i64_lit(ba2->operands[1], &mk) && mk == INT64_C(0x0ffffffffffffff8)) {
                    const IrValue *bsrc = ba2->operands[0];
                    bool same_src = (bsrc == bv);
                    if (!same_src) {
                        IrValue *scur = NULL;
                        const Dcl *sfc[LP_MAX_PATH_DEPTH];
                        uint32_t snf = 0;
                        if (bsrc && bsrc->def && bsrc->def->op == IR_LOAD_OP &&
                            (bsrc->def->at.flags & IR_F_TRIVIAL) &&
                            bsrc->def->operands[0]->def &&
                            bsrc->def->operands[0]->def->op == IR_POINTER_TO_ADDRESS_OP &&
                            bsrc->def->operands[0]->def->operands[0]->def &&
                            bsrc->def->operands[0]->def->operands[0]->def->op == IR_ADDRESS_TO_POINTER_OP) {
                            scur = bsrc->def->operands[0]->def->operands[0]->def->operands[0];
                            while (scur && scur->def) {
                                if (scur->def->op == IR_STRUCT_ELEMENT_ADDR_OP && scur->def->at.decl) {
                                    if (snf >= LP_MAX_PATH_DEPTH) { snf = UINT32_MAX; break; }
                                    sfc[snf++] = scur->def->at.decl;
                                    scur = scur->def->operands[0];
                                } else if (scur->def->op == IR_BEGIN_ACCESS_OP &&
                                           scur->def->operand_count == 1) {
                                    scur = scur->def->operands[0];
                                } else break;
                            }
                            if (snf != UINT32_MAX && scur == cur && same_dcl_chain(fc, nf, sfc, snf))
                                same_src = true;
                        } else if (trace_rw_bridge_bits(bsrc, &scur, sfc, &snf, NULL, NULL) &&
                                   scur == cur && same_dcl_chain(fc, nf, sfc, snf)) {
                            same_src = true;
                        }
                    }
                    if (same_src) {
                        ba = ba2;
                        bp = bpv->def;
                        cl = c2;
                        ep = e2;
                    }
                }
            }
        }
        if (!ba || !bp || !cl || !ep) continue;

        if (!root_slot) {
            if (!mb && !is_non_escaping_local_array(f, cur)) continue;
            root_slot = cur;
            nflds = nf;
            for (uint32_t k = 0; k < nf; k++) fld_chain[k] = fc[k];
        } else if (cur != root_slot || !same_dcl_chain(fld_chain, nflds, fc, nf)) {
            continue;
        }
        if (nsites >= 32u) return false;
        sites[nsites++] = (UniqSite){
            .check_bb = bb, .mid_bb = mb, .fast_bb = fb, .slow_bb = sb,
            .bits_v = bv, .borrow_v = brv, .load_v = ldv,
            .base_and = ba, .base_ptr = bp, .cnt_load = cl, .el_ptr = ep,
        };
        if (mb) nuniq++;
    }
    if (!root_slot || !nsites) return false;
    if (!nuniq && !is_non_escaping_local_array(f, root_slot)) return false;

    uint32_t bcap = f->block_count;
    uint32_t vcap = f->value_count;
    bool *is_skip = ONE_NEW_N(arena, bool, bcap);
    bool *drop_val = ONE_NEW_N(arena, bool, vcap);
    /* Compute blocks reachable inside L from header along fast edges only so chained
     * fallback uniqueness/native checks (check -> mid -> check2 -> slow) are skipped. */
    {
        bool *fast_reach = ONE_NEW_N(arena, bool, bcap);
        IrBlock **q = ONE_NEW_N(arena, IrBlock *, L->blocks.count + 1u);
        uint32_t qh = 0, qt = 0;
        fast_reach[L->header->id] = true;
        q[qt++] = L->header;
        while (qh < qt) {
            IrBlock *bb = q[qh++];
            int32_t match_s = -1;
            for (uint32_t s = 0; s < nsites; s++) {
                if (sites[s].check_bb == bb) { match_s = (int32_t)s; break; }
            }
            if (match_s >= 0) {
                IrBlock *fb = sites[match_s].fast_bb;
                if (fb && fb->id < bcap && is_in_loop(L, fb) && !fast_reach[fb->id]) {
                    fast_reach[fb->id] = true;
                    q[qt++] = fb;
                }
                continue;
            }
            if (!bb->last) continue;
            for (uint32_t sc = 0; sc < bb->last->at.succ_count; sc++) {
                IrBlock *dst = bb->last->at.succs[sc].block;
                if (dst && dst->id < bcap && is_in_loop(L, dst) && !fast_reach[dst->id]) {
                    fast_reach[dst->id] = true;
                    q[qt++] = dst;
                }
            }
        }
        uint32_t kept = 0;
        nuniq = 0;
        for (uint32_t s = 0; s < nsites; s++) {
            if (sites[s].check_bb->id < bcap && fast_reach[sites[s].check_bb->id]) {
                if (sites[s].mid_bb) nuniq++;
                sites[kept++] = sites[s];
            }
        }
        nsites = kept;
        if (!nsites) return false;
        if (!nuniq && !is_non_escaping_local_array(f, root_slot)) return false;
        for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
            IrBlock *bb = L->blocks.items[bi];
            if (bb->id < bcap && !fast_reach[bb->id]) is_skip[bb->id] = true;
        }
    }
    for (uint32_t s = 0; s < nsites; s++) {
        if (sites[s].mid_bb) is_skip[sites[s].mid_bb->id] = true;
        is_skip[sites[s].slow_bb->id] = true;
        if (sites[s].borrow_v || sites[s].load_v) {
            const IrValue *bv_src = sites[s].bits_v->def->operands[0];
            while (bv_src && bv_src->def && bv_src->def->op == IR_STRUCT_EXTRACT_OP) {
                if (bv_src->id < vcap) drop_val[bv_src->id] = true;
                bv_src = bv_src->def->operands[0];
            }
            if (sites[s].borrow_v && sites[s].borrow_v->id < vcap)
                drop_val[sites[s].borrow_v->id] = true;
            if (sites[s].load_v && sites[s].load_v->id < vcap)
                drop_val[sites[s].load_v->id] = true;
            if (sites[s].bits_v->id < vcap)
                drop_val[sites[s].bits_v->id] = true;
        }
    }
    /* Verify no non-dropped instruction in non-skipped blocks consumes a dropped value. */
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        if (bb->id < bcap && is_skip[bb->id]) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (i->result_count == 1 && i->results[0]->id < vcap && drop_val[i->results[0]->id])
                continue;
            if ((i->op == IR_END_BORROW_OP || i->op == IR_DESTROY_VALUE_OP) &&
                i->operand_count == 1 && i->operands[0]->id < vcap && drop_val[i->operands[0]->id])
                continue;
            bool is_hoisted_use = false;
            for (uint32_t s = 0; s < nsites; s++) {
                if (i == sites[s].base_and) { is_hoisted_use = true; break; }
                if (bb == sites[s].check_bb &&
                    (i == bb->last || (bb->last->op == IR_COND_BR_OP &&
                                       i->result_count == 1 &&
                                       (i->results[0] == bb->last->operands[0] ||
                                        (bb->last->operands[0]->def &&
                                         (i->results[0] == bb->last->operands[0]->def->operands[0] ||
                                          i->results[0] == bb->last->operands[0]->def->operands[1])) ||
                                        (i->op == IR_BUILTIN_OP && sv_eq_lit(i->at.text, "and_Int64") &&
                                         i->operands[0] == sites[s].bits_v))))) {
                    is_hoisted_use = true;
                    break;
                }
            }
            if (is_hoisted_use) continue;
            for (uint32_t k = 0; k < i->operand_count; k++) {
                if (i->operands[k]->id < vcap && drop_val[i->operands[k]->id])
                    return false;
            }
        }
    }

    /* Verify no block in L other than skipped mid/slow blocks has calls/unsafe writes,
     * and no outside block uses any value defined in L. */
    bool root_non_esc = is_non_escaping_local_array(f, root_slot);
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        if (bb->id < bcap && is_skip[bb->id]) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (i->result_count == 1 && i->results[0]->id < vcap && drop_val[i->results[0]->id])
                continue;
            if ((i->op == IR_END_BORROW_OP || i->op == IR_DESTROY_VALUE_OP) &&
                i->operand_count == 1 && i->operands[0]->id < vcap && drop_val[i->operands[0]->id])
                continue;
            bool is_triv_da = false;
            if (i->op == IR_DESTROY_ADDR_OP && i->operand_count == 1 &&
                is_local_stack_addr(i->operands[0])) {
                TlClass cls = tl_class(m->cx, i->operands[0]->ty, NULL);
                is_triv_da = (cls.known && cls.trivial);
            }
            bool is_triv_borrow = false;
            if (i->op == IR_END_BORROW_OP && i->operand_count == 1) {
                is_triv_borrow = true;
            } else if ((i->op == IR_LOAD_BORROW_OP || i->op == IR_BEGIN_BORROW_OP) &&
                       i->operand_count == 1 && i->result_count == 1) {
                TlClass cls = tl_class(m->cx, i->results[0]->ty, NULL);
                is_triv_borrow = (cls.known && cls.trivial);
                if (!is_triv_borrow && i->op == IR_LOAD_BORROW_OP) {
                    /* Allow a borrow whose only live uses inside L are end_borrow
                     * or a pure read-only trivial Array getter (`$sSayxSicig`). */
                    bool only_end = true;
                    for (uint32_t b2 = 0; b2 < L->blocks.count && only_end; b2++) {
                        IrBlock *ub = L->blocks.items[b2];
                        if (ub->id < bcap && is_skip[ub->id]) continue;
                        for (const IrInst *u = ub->first; u; u = u->next) {
                            for (uint32_t uk = 0; uk < u->operand_count; uk++) {
                                if (u->operands[uk] == i->results[0] &&
                                    u->op != IR_END_BORROW_OP) {
                                    bool u_ro_get = (uk == 3u && u->op == IR_APPLY_OP &&
                                        u->operand_count == 4 && u->result_count == 0 &&
                                        u->operands[0] && u->operands[0]->def &&
                                        u->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                                        u->operands[0]->def->at.func &&
                                        u->operands[0]->def->at.func->symbol &&
                                        strcmp(u->operands[0]->def->at.func->symbol,
                                               "$sSayxSicig") == 0 &&
                                        u->operands[1] && is_local_stack_addr(u->operands[1]) &&
                                        tl_class(m->cx, u->operands[1]->ty, NULL).known &&
                                        tl_class(m->cx, u->operands[1]->ty, NULL).trivial);
                                    if (!u_ro_get) {
                                        only_end = false;
                                        break;
                                    }
                                }
                            }
                            if (!only_end) break;
                        }
                    }
                    if (only_end) is_triv_borrow = true;
                }
            } else if (i->op == IR_STORE_BORROW_OP && i->operand_count == 2 &&
                       is_local_stack_addr(i->operands[1])) {
                TlClass cls = tl_class(m->cx, i->operands[0]->ty, NULL);
                is_triv_borrow = (cls.known && cls.trivial);
            }
            /* When root_slot is a provably non-escaping local array, non-referencing
             * calls (e.g. mutating a separate heap) and ops on other disjoint local
             * arrays cannot alias or drop root_slot's uniqueness refcount. */
            bool is_safe_disjoint_call = false;
            if (root_non_esc &&
                (i->op == IR_APPLY_OP || i->op == IR_BEGIN_APPLY_OP ||
                 i->op == IR_END_APPLY_OP || i->op == IR_ABORT_APPLY_OP)) {
                bool refs_root = false;
                for (uint32_t k = 0; k < i->operand_count && !refs_root; k++) {
                    if (inst_refs_value_tree(i->operands[k], root_slot, 0))
                        refs_root = true;
                }
                if (!refs_root) is_safe_disjoint_call = true;
            }
            bool is_safe_disjoint_da = false;
            if (root_non_esc && i->op == IR_DESTROY_ADDR_OP && i->operand_count == 1 &&
                is_local_stack_addr(i->operands[0]) &&
                !inst_refs_value_tree(i->operands[0], root_slot, 0)) {
                is_safe_disjoint_da = true;
            }
            bool is_safe_disjoint_arc = false;
            if (root_non_esc &&
                ((i->op == IR_LOAD_OP && (i->at.flags & (IR_F_COPY | IR_F_TAKE)) &&
                  i->operand_count == 1 && !inst_refs_value_tree(i->operands[0], root_slot, 0)) ||
                 (i->op == IR_DESTROY_VALUE_OP && i->operand_count == 1 &&
                  !inst_refs_value_tree(i->operands[0], root_slot, 0)) ||
                 (i->op == IR_COPY_VALUE_OP && i->operand_count == 1 &&
                  !inst_refs_value_tree(i->operands[0], root_slot, 0)) ||
                 (i->op == IR_BEGIN_BORROW_OP && i->operand_count == 1 &&
                  !inst_refs_value_tree(i->operands[0], root_slot, 0)) ||
                 (i->op == IR_LOAD_BORROW_OP && i->operand_count == 1 &&
                  !inst_refs_value_tree(i->operands[0], root_slot, 0)) ||
                 (i->op == IR_STRUCT_EXTRACT_OP && i->operand_count == 1 &&
                  !inst_refs_value_tree(i->operands[0], root_slot, 0)))) {
                is_safe_disjoint_arc = true;
            }
            bool is_pure_witness = (i->op == IR_WITNESS_METHOD_OP);
            bool is_disjoint_uniq = false;
            if (root_non_esc && i->op == IR_IS_UNIQUE_OP && i->operand_count == 1) {
                const IrValue *u = i->operands[0];
                while (u && u->def && (u->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                                       u->def->op == IR_BEGIN_ACCESS_OP))
                    u = u->def->operands[0];
                if (u && u != root_slot && is_non_escaping_local_array(f, u))
                    is_disjoint_uniq = true;
            }
            bool is_safe_ro_get = false;
            if (i->op == IR_APPLY_OP && i->operand_count == 4 && i->result_count == 0 &&
                i->operands[0] && i->operands[0]->def &&
                i->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                i->operands[0]->def->at.func && i->operands[0]->def->at.func->symbol &&
                strcmp(i->operands[0]->def->at.func->symbol, "$sSayxSicig") == 0 &&
                i->operands[1] && is_local_stack_addr(i->operands[1])) {
                TlClass cls = tl_class(m->cx, i->operands[1]->ty, NULL);
                if (cls.known && cls.trivial) is_safe_ro_get = true;
            }
            if (!is_cloneable_inst(i) &&
                i->op != IR_BEGIN_ACCESS_OP && i->op != IR_END_ACCESS_OP &&
                i->op != IR_COPY_ADDR_OP && i->op != IR_ALLOC_STACK_OP &&
                i->op != IR_DEALLOC_STACK_OP && !is_triv_da && !is_safe_disjoint_da &&
                !is_triv_borrow && !is_safe_disjoint_call && !is_disjoint_uniq &&
                !is_safe_disjoint_arc && !is_pure_witness && !is_safe_ro_get)
                return false;
            bool is_safe_bi = false;
            if (i->op == IR_BUILTIN_OP) {
                StrView bt = i->at.text;
                is_safe_bi = is_pure_nontrapping_builtin(i) ||
                             sv_eq_lit(bt, "sdiv_Int64") || sv_eq_lit(bt, "srem_Int64") ||
                             sv_eq_lit(bt, "udiv_Int64") || sv_eq_lit(bt, "urem_Int64") ||
                             sv_eq_lit(bt, "inttoptr_RawPointer") ||
                             sv_eq_lit(bt, "inttoptr_Word") ||
                             sv_eq_lit(bt, "castBitPatternFromBridgeObject");
            }
            if ((!is_triv_da && !is_safe_disjoint_da && !is_safe_bi && !is_safe_disjoint_call &&
                 !is_disjoint_uniq && !is_safe_disjoint_arc && !is_pure_witness &&
                 !is_safe_ro_get && ir_may_call(i)) || ir_may_suspend(i) || ir_may_yield(i))
                return false;
            if (i->op == IR_ASSIGN_OP) return false;
            if (i->op == IR_COPY_ADDR_OP) {
                if (i->operand_count != 2) return false;
                TlClass cls = tl_class(m->cx, i->operands[0]->ty, NULL);
                if (!cls.known || !cls.trivial) return false;
                const IrValue *dst = i->operands[1];
                bool dst_ok = is_local_stack_addr(dst);
                if (!dst_ok && dst->def && dst->def->op == IR_INDEX_ADDR_OP) {
                    const IrValue *ba = dst->def->operands[0];
                    if (ba && ba->def && ba->def->op == IR_POINTER_TO_ADDRESS_OP) {
                        for (uint32_t s = 0; s < nsites; s++) {
                            if (ba->def->operands[0] == sites[s].el_ptr->results[0]) {
                                dst_ok = true;
                                break;
                            }
                        }
                    }
                }
                if (!dst_ok && root_non_esc && is_other_non_escaping_root_addr(f, dst, root_slot))
                    dst_ok = true;
                if (!dst_ok && root_non_esc && dst->def && dst->def->op == IR_BEGIN_APPLY_OP &&
                    is_known_nonescaping_array_callee(dst->def)) {
                    bool refs_root = false;
                    for (uint32_t k = 0; k < dst->def->operand_count && !refs_root; k++) {
                        if (inst_refs_value_tree(dst->def->operands[k], root_slot, 0))
                            refs_root = true;
                    }
                    if (!refs_root) dst_ok = true;
                }
                if (!dst_ok) return false;
            } else if (i->op == IR_DESTROY_ADDR_OP) {
                if (i->operand_count != 1 || !is_local_stack_addr(i->operands[0])) return false;
                if (!is_safe_disjoint_da) {
                    TlClass cls = tl_class(m->cx, i->operands[0]->ty, NULL);
                    if (!cls.known || !cls.trivial) return false;
                }
            } else if (i->op == IR_STORE_OP) {
                const IrValue *dst = i->operands[1];
                if (is_local_stack_addr(dst) && (i->at.flags & IR_F_TRIVIAL)) continue;
                const IrValue *dr = dst;
                if (dr && dr->def && dr->def->op == IR_POINTER_TO_ADDRESS_OP &&
                    dr->def->operand_count == 1) {
                    const IrValue *p1 = dr->def->operands[0];
                    if (p1 && p1->def && p1->def->op == IR_INDEX_RAW_POINTER_OP &&
                        p1->def->operand_count == 2) {
                        int64_t fo = -1;
                        if (parse_i64_lit(p1->def->operands[1], &fo) && fo >= 0)
                            p1 = p1->def->operands[0];
                    }
                    if (p1 && p1->def && p1->def->op == IR_ADDRESS_TO_POINTER_OP &&
                        p1->def->operand_count == 1)
                        dr = p1->def->operands[0];
                }
                const IrValue *ba = (dr && dr->def && dr->def->op == IR_INDEX_ADDR_OP)
                    ? dr->def->operands[0] : NULL;
                bool dst_ok = false;
                if (ba && ba->def && ba->def->op == IR_POINTER_TO_ADDRESS_OP) {
                    for (uint32_t s = 0; s < nsites; s++) {
                        if (ba->def->operands[0] == sites[s].el_ptr->results[0]) {
                            dst_ok = true;
                            break;
                        }
                    }
                }
                if (!dst_ok && root_non_esc && is_other_non_escaping_root_addr(f, dst, root_slot))
                    dst_ok = true;
                if (!dst_ok && root_non_esc && dst->def && dst->def->op == IR_BEGIN_APPLY_OP &&
                    is_known_nonescaping_array_callee(dst->def)) {
                    bool refs_root = false;
                    for (uint32_t k = 0; k < dst->def->operand_count && !refs_root; k++) {
                        if (inst_refs_value_tree(dst->def->operands[k], root_slot, 0))
                            refs_root = true;
                    }
                    if (!refs_root) dst_ok = true;
                }
                if (!dst_ok) return false;
            } else if (i->op == IR_IS_UNIQUE_OP) {
                if (!is_disjoint_uniq) return false;
            }
        }
        IrInst *t = bb->last;
        for (uint32_t sc = 0; sc < t->at.succ_count; sc++) {
            IrBlock *dst = t->at.succs[sc].block;
            if (dst->id < bcap && is_skip[dst->id]) {
                bool allowed = false;
                for (uint32_t s = 0; s < nsites; s++) {
                    if (bb == sites[s].check_bb &&
                        (dst == sites[s].slow_bb || dst == sites[s].mid_bb)) {
                        allowed = true;
                        break;
                    }
                }
                if (!allowed) return false;
            }
        }
    }
    /* Support header-defined trivial values (e.g. queue tail) flowing out through a sole exit. */
    IrBlock *sole_exit = NULL;
    bool exit_has_params = false;
    for (uint32_t bj = 0; bj < L->blocks.count; bj++) {
        IrInst *t = L->blocks.items[bj]->last;
        for (uint32_t sc = 0; sc < t->at.succ_count; sc++) {
            IrBlock *dst = t->at.succs[sc].block;
            if (is_in_loop(L, dst)) continue;
            if (t->op != IR_BR_OP && t->op != IR_COND_BR_OP &&
                !(t->op == IR_SWITCH_ENUM_OP && t->at.succs[sc].count == 0))
                return false;
            if (dst->params.count != 0 || t->at.succs[sc].count != 0)
                exit_has_params = true;
            if (!sole_exit) sole_exit = dst;
            else if (sole_exit != dst) return false;
        }
    }
    IrDom *dom_u = ir_dom(f, arena);
    IrValue *ext_vals[8];
    uint32_t next_vals = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (is_in_loop(L, bb)) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                IrValue *ov = i->operands[k];
                IrBlock *db = def_block(ov);
                if (!db || !is_in_loop(L, db)) continue;
                if (!sole_exit || exit_has_params || db != L->header ||
                    ov->own != IR_NONE || !ir_dominates(dom_u, sole_exit, bb))
                    return false;
                bool dup = false;
                for (uint32_t e = 0; e < next_vals; e++) {
                    if (ext_vals[e] == ov) { dup = true; break; }
                }
                if (!dup) {
                    if (next_vals >= 8u) return false;
                    ext_vals[next_vals++] = ov;
                }
            }
        }
    }
    if (next_vals > 0 && sole_exit) {
        for (uint32_t p = 0; p < sole_exit->preds.count; p++) {
            if (!is_in_loop(L, sole_exit->preds.items[p])) return false;
        }
    }
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *orig = L->blocks.items[bi];
        if (orig->id < bcap && is_skip[orig->id]) continue;
        for (uint32_t p = 0; p < orig->params.count; p++) {
            if (orig->params.items[p]->own != IR_NONE) return false;
        }
    }

    /* Check that no two sites alias the same check_bb / fast_bb. */
    for (uint32_t i = 0; i < nsites; i++) {
        for (uint32_t j = i + 1; j < nsites; j++) {
            if (sites[i].check_bb == sites[j].check_bb ||
                sites[i].fast_bb == sites[j].fast_bb)
                return false;
        }
    }

    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i64_ty || !raw_ty || !i1_ty) return false;

    uint32_t topo_n = 0;
    IrBlock *const *topo = ir_order(f, arena, &topo_n);
    IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, bcap);
    IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap);
    IrB cb = {.m = m, .f = f, .loc = sites[0].check_bb->last->loc};

    uint32_t orig_bcount = f->blocks.count;
    IrBlock *orig_exit = sole_exit;
    IrBlock *exit_join = sole_exit;
    IrValue *exit_params[8] = {0};
    if (next_vals > 0) {
        exit_join = irb_block(&cb);
        for (uint32_t e = 0; e < next_vals; e++) {
            exit_params[e] = irb_param(&cb, exit_join, ext_vals[e]->ty,
                                       ext_vals[e]->is_addr, ext_vals[e]->own);
        }
        irb_at(&cb, exit_join);
        irb_br(&cb, orig_exit, NULL, 0);
    }

    /* Create preheader guard blocks:
     *   if nuniq > 0: ph -> ph_uniq (if !nonnative) else orig_hdr
     *                 ph_uniq -> ph_fast (if is_unique) else orig_hdr
     *   else (non-escaping local array): ph -> ph_fast (if !nonnative) else orig_hdr
     *   ph_fast: hoist bits, base_ptr, count, el_ptr -> fast_hdr */
    IrBlock *ph_uniq = nuniq > 0 ? irb_block(&cb) : NULL;
    IrBlock *ph_fast = irb_block(&cb);
    uint32_t nph = ph->last->operand_count;
    IrValue **ph_args = nph ? ONE_NEW_N(arena, IrValue *, nph) : NULL;
    for (uint32_t k = 0; k < nph; k++) ph_args[k] = ph->last->operands[k];

    /* Emit native check in ph before rewriting ph->last. */
    IrInst *ph_end = ph->last;
    IrValue *ph_raw = root_slot;
    for (int32_t d = (int32_t)nflds - 1; d >= 0; d--) {
        IrInst *gep = ir_insert_before(ph_end, IR_STRUCT_ELEMENT_ADDR_OP, &ph_raw, 1,
                                       &(IrAttrs){.decl = fld_chain[d]}, NULL, 0);
        if (!gep || gep->result_count != 1) return false;
        ph_raw = gep->results[0];
    }
    IrValue *ph_ap = ir_insert_before(ph_end, IR_ADDRESS_TO_POINTER_OP, &ph_raw, 1,
                                      NULL, NULL, 0)->results[0];
    IrValue *ph_pa = ir_insert_before(ph_end, IR_POINTER_TO_ADDRESS_OP, &ph_ap, 1,
                                      &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
    IrValue *ph_bits = ir_insert_before(ph_end, IR_LOAD_OP, &ph_pa, 1,
                                        &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *z0 = emit_int_lit_at(&cb, ph_end, i64_ty, 0);
    IrValue *nn_mask = emit_int_lit_at(&cb, ph_end, i64_ty, INT64_C(-4611686018427387903));
    IrValue *ph_masked = emit_bi(&cb, ph_end, "and_Int64", i64_ty,
                                 (IrValue *const[]){ph_bits, nn_mask}, 2);
    IrValue *ph_ne = emit_bi(&cb, ph_end, "cmp_ne_Int64", i1_ty,
                             (IrValue *const[]){ph_masked, z0}, 2);
    IrValue *ph_eq = emit_bi(&cb, ph_end, "cmp_eq_Int64", i1_ty,
                             (IrValue *const[]){ph_bits, z0}, 2);
    IrValue *ph_nn = emit_bi(&cb, ph_end, "or_Int1", i1_ty,
                             (IrValue *const[]){ph_ne, ph_eq}, 2);

    /* Create cloned fast loop blocks (excluding skipped mid/slow blocks). */
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *orig = L->blocks.items[bi];
        if (orig->id < bcap && is_skip[orig->id]) continue;
        IrBlock *nb = irb_block(&cb);
        bmap[orig->id] = nb;
        for (uint32_t p = 0; p < orig->params.count; p++) {
            IrValue *op = orig->params.items[p];
            vmap[op->id] = irb_param(&cb, nb, op->ty, op->is_addr, op->own);
        }
    }

    /* ph_uniq: check is_unique(ph_raw) only when caller-visible or not proven unaliased.
     * When the loop header only reads before branching to exit (e.g. union-find path
     * compression when parent[x] == r), decode the read-only buffer header first and
     * test the entry condition before calling is_unique so 0-trip loops skip the atomic
     * refcount query completely. */
    IrBlock *ph_ro = NULL;
    int32_t hdr_ro_site = -1;
    IrBlock *hdr_ro_blks[2] = {NULL, NULL};
    uint32_t hdr_ro_cnt = 0;
    IrBlock *hdr_ro_exit = NULL, *hdr_ro_body = NULL;
    if (ph_uniq && next_vals == 0 && orig_exit && !exit_has_params) {
        for (uint32_t s = 0; s < nsites; s++) {
            if (sites[s].check_bb == L->header) { hdr_ro_site = (int32_t)s; break; }
        }
        if (hdr_ro_site >= 0) {
            bool ro_ok = true;
            /* Check L->header instructions before check_bb->last are pure/read-only. */
            for (const IrInst *i = L->header->first; i && i != L->header->last && ro_ok; i = i->next) {
                if (i == sites[hdr_ro_site].bits_v->def) continue;
                if (i->result_count == 1 && i->results[0]->id < vcap && drop_val[i->results[0]->id]) continue;
                if (i->op == IR_END_BORROW_OP && i->operand_count == 1 &&
                    i->operands[0]->id < vcap && drop_val[i->operands[0]->id]) continue;
                if (i->op == IR_DEBUG_VALUE_OP || is_licm_pure_inst(i)) continue;
                if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL) &&
                    i->result_count == 1 && i->results[0]->own == IR_NONE) continue;
                if (i->op == IR_COND_FAIL_OP) continue;
                if (i->op == IR_BUILTIN_OP) {
                    StrView bt = i->at.text;
                    if (sv_eq_lit(bt, "sadd_with_overflow_Int64") ||
                        sv_eq_lit(bt, "ssub_with_overflow_Int64") ||
                        sv_eq_lit(bt, "smul_with_overflow_Int64") ||
                        sv_eq_lit(bt, "inttoptr_RawPointer") ||
                        sv_eq_lit(bt, "inttoptr_Word") ||
                        sv_eq_lit(bt, "castBitPatternFromBridgeObject"))
                        continue;
                }
                ro_ok = false;
            }
            /* Walk up to 2 read-only blocks starting at fast_bb ending in cond_br to (orig_exit, body). */
            IrBlock *cur_ro = sites[hdr_ro_site].fast_bb;
            while (ro_ok && cur_ro && hdr_ro_cnt < 2u) {
                if (!is_in_loop(L, cur_ro) || (cur_ro->id < bcap && is_skip[cur_ro->id]) ||
                    cur_ro->params.count != 0 || !cur_ro->last) {
                    ro_ok = false;
                    break;
                }
                for (const IrInst *i = cur_ro->first; i && i != cur_ro->last && ro_ok; i = i->next) {
                    bool is_h = false;
                    for (uint32_t s = 0; s < nsites; s++) {
                        if (i == sites[s].bits_v->def || i == sites[s].base_and ||
                            i == sites[s].base_ptr || i == sites[s].cnt_load ||
                            i == sites[s].el_ptr ||
                            (cur_ro == sites[s].fast_bb &&
                             (i == sites[s].cnt_load->operands[0]->def ||
                              i == sites[s].cnt_load->operands[0]->def->operands[0]->def))) {
                            is_h = true;
                            break;
                        }
                    }
                    if (is_h) continue;
                    if (i->result_count == 1 && i->results[0]->id < vcap && drop_val[i->results[0]->id]) continue;
                    if (i->op == IR_END_BORROW_OP && i->operand_count == 1 &&
                        i->operands[0]->id < vcap && drop_val[i->operands[0]->id]) continue;
                    if (i->op == IR_DEBUG_VALUE_OP || is_licm_pure_inst(i)) continue;
                    if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL) &&
                        i->result_count == 1 && i->results[0]->own == IR_NONE) continue;
                    if (i->op == IR_COND_FAIL_OP) continue;
                    if (i->op == IR_BUILTIN_OP) {
                        StrView bt = i->at.text;
                        if (sv_eq_lit(bt, "sadd_with_overflow_Int64") ||
                            sv_eq_lit(bt, "ssub_with_overflow_Int64") ||
                            sv_eq_lit(bt, "smul_with_overflow_Int64") ||
                            sv_eq_lit(bt, "inttoptr_RawPointer") ||
                            sv_eq_lit(bt, "inttoptr_Word") ||
                            sv_eq_lit(bt, "castBitPatternFromBridgeObject"))
                            continue;
                    }
                    ro_ok = false;
                }
                if (!ro_ok) break;
                hdr_ro_blks[hdr_ro_cnt++] = cur_ro;
                if (cur_ro->last->op == IR_BR_OP && cur_ro->last->at.succ_count == 1 &&
                    cur_ro->last->at.succs[0].count == 0) {
                    cur_ro = cur_ro->last->at.succs[0].block;
                    continue;
                }
                if (cur_ro->last->op == IR_COND_BR_OP && cur_ro->last->at.succ_count == 2 &&
                    cur_ro->last->at.succs[0].count == 0 && cur_ro->last->at.succs[1].count == 0) {
                    IrBlock *d0 = cur_ro->last->at.succs[0].block;
                    IrBlock *d1 = cur_ro->last->at.succs[1].block;
                    if (d0 == orig_exit && is_in_loop(L, d1) && !(d1->id < bcap && is_skip[d1->id]) &&
                        d1 != L->header && d1 != hdr_ro_blks[0]) {
                        hdr_ro_exit = d0;
                        hdr_ro_body = d1;
                        break;
                    }
                    if (d1 == orig_exit && is_in_loop(L, d0) && !(d0->id < bcap && is_skip[d0->id]) &&
                        d0 != L->header && d0 != hdr_ro_blks[0]) {
                        hdr_ro_exit = d1;
                        hdr_ro_body = d0;
                        break;
                    }
                }
                ro_ok = false;
            }
            if (ro_ok && hdr_ro_exit && hdr_ro_body) {
                ph_ro = irb_block(&cb);
                irb_at(&cb, ph_fast);
                irb_inst(&cb, IR_UNREACHABLE_OP, NULL, 0, NULL, NULL, 0);
            }
        }
    }

    if (ph_uniq) {
        irb_at(&cb, ph_uniq);
        IrValue *ph_u = irb_inst(&cb, IR_IS_UNIQUE_OP, &ph_raw, 1, NULL, NULL, 0)->results[0];
        IrValue **ops = ONE_NEW_N(arena, IrValue *, 1u + nph);
        ops[0] = ph_u;
        for (uint32_t k = 0; k < nph; k++) ops[1u + k] = ph_args[k];
        IrBlock *u_yes = ph_ro ? bmap[L->header->id] : ph_fast;
        uint32_t n_yes = ph_ro ? nph : 0;
        IrSucc sc[2] = {
            {.block = u_yes,     .first = 1u, .count = n_yes},
            {.block = L->header, .first = 1u, .count = nph},
        };
        (void)irb_inst(&cb, IR_COND_BR_OP, ops, 1u + nph,
                       &(IrAttrs){.succs = sc, .succ_count = 2, .number = IR_OPEN}, NULL, 0);
    }

    /* Decode native buffer header once (in ph_ro if guarding uniqueness, else ph_fast). */
    irb_at(&cb, ph_ro ? ph_ro : ph_fast);
    IrValue *am = emit_int_lit_at(&cb, NULL, i64_ty, INT64_C(0x0ffffffffffffff8));
    IrValue *ph_bw = emit_bi(&cb, NULL, "and_Int64", i64_ty,
                             (IrValue *const[]){ph_bits, am}, 2);
    IrValue *ph_bp = irb_inst(&cb, IR_BUILTIN_OP, &ph_bw, 1,
                              &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                              &raw_ty, 1)->results[0];
    IrValue *off16 = emit_int_lit_at(&cb, NULL, i64_ty, 16);
    IrValue *ph_cnt_rp = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                                  (IrValue *[]){ph_bp, off16}, 2, NULL, NULL, 0)->results[0];
    IrValue *ph_cnt_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &ph_cnt_rp, 1,
                                  &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
    IrValue *ph_cnt = irb_inst(&cb, IR_LOAD_OP, &ph_cnt_pa, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *off32 = emit_int_lit_at(&cb, NULL, i64_ty, 32);
    IrValue *ph_el = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                              (IrValue *[]){ph_bp, off32}, 2, NULL, NULL, 0)->results[0];
    if (ph_ro) {
        IrValue **vmap_ro = ONE_NEW_N(arena, IrValue *, vcap);
        IrBlock **bmap_ro = ONE_NEW_N(arena, IrBlock *, bcap);
        for (uint32_t p = 0; p < L->header->params.count && p < nph; p++)
            vmap_ro[L->header->params.items[p]->id] = ph_args[p];
        for (uint32_t s = 0; s < nsites; s++) {
            vmap_ro[sites[s].bits_v->id] = ph_bits;
            vmap_ro[sites[s].base_and->results[0]->id] = ph_bw;
            vmap_ro[sites[s].base_ptr->results[0]->id] = ph_bp;
            vmap_ro[sites[s].cnt_load->results[0]->id] = ph_cnt;
            vmap_ro[sites[s].el_ptr->results[0]->id] = ph_el;
        }
        bmap_ro[hdr_ro_exit->id] = hdr_ro_exit;
        bmap_ro[hdr_ro_body->id] = ph_uniq;
        bool ro_cloned = true;
        for (const IrInst *i = L->header->first; i && i != L->header->last && ro_cloned; i = i->next) {
            bool skip_i = (i == sites[hdr_ro_site].bits_v->def);
            if (!skip_i && i->result_count == 1 && i->results[0]->id < vcap &&
                drop_val[i->results[0]->id])
                skip_i = true;
            if (!skip_i && i->op == IR_END_BORROW_OP && i->operand_count == 1 &&
                i->operands[0]->id < vcap && drop_val[i->operands[0]->id])
                skip_i = true;
            if (!skip_i && i->op == IR_BUILTIN_OP && i->result_count == 1) {
                if (i->results[0] == L->header->last->operands[0]) skip_i = true;
                else if (L->header->last->operands[0]->def &&
                         (i->results[0] == L->header->last->operands[0]->def->operands[0] ||
                          i->results[0] == L->header->last->operands[0]->def->operands[1]))
                    skip_i = true;
            }
            if (skip_i) continue;
            if (!clone_inst(&cb, NULL, i, vmap_ro, vcap, bmap_ro, bcap, arena, vmap_ro))
                ro_cloned = false;
        }
        for (uint32_t ri = 0; ri < hdr_ro_cnt && ro_cloned; ri++) {
            IrBlock *rb = hdr_ro_blks[ri];
            for (const IrInst *i = rb->first; i && ro_cloned; i = i->next) {
                if (i == rb->last && ri + 1u < hdr_ro_cnt) continue;
                bool skip_i = false;
                for (uint32_t s = 0; s < nsites; s++) {
                    if (i == sites[s].bits_v->def || i == sites[s].base_and ||
                        i == sites[s].base_ptr || i == sites[s].cnt_load ||
                        i == sites[s].el_ptr ||
                        (rb == sites[s].fast_bb &&
                         (i == sites[s].cnt_load->operands[0]->def ||
                          i == sites[s].cnt_load->operands[0]->def->operands[0]->def))) {
                        skip_i = true;
                        break;
                    }
                }
                if (!skip_i && i->result_count == 1 && i->results[0]->id < vcap &&
                    drop_val[i->results[0]->id])
                    skip_i = true;
                if (!skip_i && i->op == IR_END_BORROW_OP && i->operand_count == 1 &&
                    i->operands[0]->id < vcap && drop_val[i->operands[0]->id])
                    skip_i = true;
                if (skip_i) continue;
                if (!clone_inst(&cb, NULL, i, vmap_ro, vcap, bmap_ro, bcap, arena, vmap_ro))
                    ro_cloned = false;
            }
        }
        if (!ro_cloned) {
            (void)remove_unreachable(m, f, arena);
            return false;
        }
    } else {
        irb_br(&cb, bmap[L->header->id], ph_args, nph);
    }

    /* Seed vmap for hoisted header values of every matched site. */
    for (uint32_t s = 0; s < nsites; s++) {
        vmap[sites[s].bits_v->id] = ph_bits;
        vmap[sites[s].base_and->results[0]->id] = ph_bw;
        vmap[sites[s].base_ptr->results[0]->id] = ph_bp;
        vmap[sites[s].cnt_load->results[0]->id] = ph_cnt;
        vmap[sites[s].el_ptr->results[0]->id] = ph_el;
    }

    for (uint32_t k = 0; k < topo_n; k++) {
        IrBlock *orig = topo[k];
        if (!is_in_loop(L, orig) || (orig->id < bcap && is_skip[orig->id])) continue;
        if (orig->id >= bcap || !bmap[orig->id]) continue;
        irb_at(&cb, bmap[orig->id]);
        for (const IrInst *i = orig->first; i; i = i->next) {
            bool is_chk_term = false;
            bool skip_i = false;
            for (uint32_t s = 0; s < nsites; s++) {
                if (orig == sites[s].check_bb && i == sites[s].check_bb->last) {
                    irb_br(&cb, bmap[sites[s].fast_bb->id], NULL, 0);
                    is_chk_term = true;
                    break;
                }
                if (i == sites[s].bits_v->def || i == sites[s].base_and ||
                    i == sites[s].base_ptr || i == sites[s].cnt_load || i == sites[s].el_ptr) {
                    skip_i = true;
                    break;
                }
                if (orig == sites[s].fast_bb &&
                    (i == sites[s].cnt_load->operands[0]->def ||
                     i == sites[s].cnt_load->operands[0]->def->operands[0]->def)) {
                    skip_i = true;
                    break;
                }
            }
            if (is_chk_term || skip_i) continue;
            if (i->result_count == 1 && i->results[0]->id < vcap && drop_val[i->results[0]->id])
                continue;
            if ((i->op == IR_END_BORROW_OP || i->op == IR_DESTROY_VALUE_OP) &&
                i->operand_count == 1 && i->operands[0]->id < vcap && drop_val[i->operands[0]->id])
                continue;
            if (next_vals > 0 && i == orig->last && i->op == IR_BR_OP &&
                i->at.succ_count == 1 && i->at.succs[0].block == orig_exit) {
                IrValue *e_args[8];
                for (uint32_t e = 0; e < next_vals; e++) {
                    IrValue *ev = ext_vals[e];
                    e_args[e] = (ev->id < vcap && vmap[ev->id]) ? vmap[ev->id] : ev;
                }
                irb_br(&cb, exit_join, e_args, next_vals);
                continue;
            }
            if (next_vals > 0 && i == orig->last && i->op == IR_COND_BR_OP &&
                i->at.succ_count == 2 &&
                (i->at.succs[0].block == orig_exit || i->at.succs[1].block == orig_exit)) {
                IrValue *cc = (i->operands[0]->id < vcap && vmap[i->operands[0]->id])
                    ? vmap[i->operands[0]->id] : i->operands[0];
                IrSucc s0 = i->at.succs[0], s1 = i->at.succs[1];
                IrValue *e_args[8];
                for (uint32_t e = 0; e < next_vals; e++) {
                    IrValue *ev = ext_vals[e];
                    e_args[e] = (ev->id < vcap && vmap[ev->id]) ? vmap[ev->id] : ev;
                }
                IrBlock *d0 = (s0.block == orig_exit) ? exit_join
                    : ((s0.block->id < bcap && bmap[s0.block->id]) ? bmap[s0.block->id] : s0.block);
                IrBlock *d1 = (s1.block == orig_exit) ? exit_join
                    : ((s1.block->id < bcap && bmap[s1.block->id]) ? bmap[s1.block->id] : s1.block);
                IrValue *a0[16], *a1[16];
                uint32_t n0 = (s0.block == orig_exit) ? next_vals : s0.count;
                uint32_t n1 = (s1.block == orig_exit) ? next_vals : s1.count;
                for (uint32_t a = 0; a < n0; a++) {
                    if (s0.block == orig_exit) a0[a] = e_args[a];
                    else {
                        IrValue *ov = i->operands[s0.first + a];
                        a0[a] = (ov->id < vcap && vmap[ov->id]) ? vmap[ov->id] : ov;
                    }
                }
                for (uint32_t a = 0; a < n1; a++) {
                    if (s1.block == orig_exit) a1[a] = e_args[a];
                    else {
                        IrValue *ov = i->operands[s1.first + a];
                        a1[a] = (ov->id < vcap && vmap[ov->id]) ? vmap[ov->id] : ov;
                    }
                }
                IrValue **ops = ONE_NEW_N(arena, IrValue *, 1u + n0 + n1);
                ops[0] = cc;
                for (uint32_t a = 0; a < n0; a++) ops[1u + a] = a0[a];
                for (uint32_t a = 0; a < n1; a++) ops[1u + n0 + a] = a1[a];
                IrSucc scs[2] = {
                    {.block = d0, .first = 1u, .count = n0},
                    {.block = d1, .first = 1u + n0, .count = n1},
                };
                (void)irb_inst(&cb, IR_COND_BR_OP, ops, 1u + n0 + n1,
                               &(IrAttrs){.succs = scs, .succ_count = 2, .number = IR_OPEN},
                               NULL, 0);
                continue;
            }
            if (!clone_inst(&cb, NULL, i, vmap, vcap, bmap, bcap, arena, vmap)) {
                (void)remove_unreachable(m, f, arena);
                return false;
            }
            if (next_vals > 0 && i == orig->last && i->op == IR_SWITCH_ENUM_OP) {
                IrInst *ci = bmap[orig->id]->last;
                IrValue *e_args[8];
                for (uint32_t e = 0; e < next_vals; e++) {
                    IrValue *ev = ext_vals[e];
                    e_args[e] = (ev->id < vcap && vmap[ev->id]) ? vmap[ev->id] : ev;
                }
                for (uint32_t sc = 0; sc < ci->at.succ_count; sc++) {
                    if (ci->at.succs[sc].block == orig_exit) {
                        IrBlock *tr = irb_block(&cb);
                        irb_at(&cb, tr);
                        irb_br(&cb, exit_join, e_args, next_vals);
                        ci->at.succs[sc].block = tr;
                    }
                }
            }
        }
    }
    if (next_vals > 0) {
        for (uint32_t b = 0; b < orig_bcount; b++) {
            IrBlock *bb = f->blocks.items[b];
            if (is_in_loop(L, bb) || bb == exit_join || bb == ph_uniq || bb == ph_fast) continue;
            for (IrInst *i = bb->first; i; i = i->next) {
                for (uint32_t k = 0; k < i->operand_count; k++) {
                    for (uint32_t e = 0; e < next_vals; e++) {
                        if (i->operands[k] == ext_vals[e]) {
                            set_inst_operand(i, k, exit_params[e]);
                            break;
                        }
                    }
                }
            }
        }
        for (uint32_t bj = 0; bj < L->blocks.count; bj++) {
            IrBlock *orig = L->blocks.items[bj];
            IrInst *t = orig->last;
            if (!t) continue;
            if (t->op == IR_BR_OP && t->at.succ_count == 1 &&
                t->at.succs[0].block == orig_exit) {
                rewrite_br_to(t, exit_join, ext_vals, next_vals);
                continue;
            }
            if (t->op == IR_SWITCH_ENUM_OP) {
                for (uint32_t sc = 0; sc < t->at.succ_count; sc++) {
                    if (t->at.succs[sc].block == orig_exit) {
                        IrBlock *tr = irb_block(&cb);
                        irb_at(&cb, tr);
                        irb_br(&cb, exit_join, ext_vals, next_vals);
                        t->at.succs[sc].block = tr;
                    }
                }
                continue;
            }
            if (t->op != IR_COND_BR_OP || t->at.succ_count != 2) continue;
            if (t->at.succs[0].block != orig_exit && t->at.succs[1].block != orig_exit)
                continue;
            IrSucc s0 = t->at.succs[0], s1 = t->at.succs[1];
            IrBlock *d0 = (s0.block == orig_exit) ? exit_join : s0.block;
            IrBlock *d1 = (s1.block == orig_exit) ? exit_join : s1.block;
            IrValue *const *a0 = (s0.block == orig_exit) ? ext_vals
                : (s0.count ? &t->operands[s0.first] : NULL);
            uint32_t n0 = (s0.block == orig_exit) ? next_vals : s0.count;
            IrValue *const *a1 = (s1.block == orig_exit) ? ext_vals
                : (s1.count ? &t->operands[s1.first] : NULL);
            uint32_t n1 = (s1.block == orig_exit) ? next_vals : s1.count;
            rewrite_cond_br(t, t->operands[0], d0, a0, n0, d1, a1, n1, arena);
        }
    }

    rewrite_cond_br(ph->last, ph_nn, L->header, ph_args, nph,
                    ph_ro ? ph_ro : (ph_uniq ? ph_uniq : ph_fast), NULL, 0, arena);
    (void)remove_unreachable(m, f, arena);
    return true;
}

static bool try_hoist_array_read_loop(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    if (is_opt_size(m)) return false;
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    IrBlock *ph = L->preheader;
    if (!ph || !ph->last || ph->last->op != IR_BR_OP) return false;
    if (L->blocks.count < 3u || L->blocks.count > 48u ||
        L->inst_count > 420u)
        return false;
    if (f->block_count + L->blocks.count + 4u >= LP_MAX_BLOCKS) return false;

    /* Match read-only loop pattern:
     *   load_v = load [copy] (begin_access [read] root_slot | root_slot)
     *   borrow = begin_borrow load_v
     *   bits   = castBitPatternFromBridgeObject(struct_extract*(borrow))
     *   check_bb: cond_br is_nonnative(bits), slow_bb, fast_bb
     * where non-slow blocks have no calls and no writes, and fast_bb only
     * reads count and elements from bits's header pointer. */
    IrBlock *check_bb = NULL, *fast_bb = NULL, *slow_bb = NULL;
    const IrValue *bits_v = NULL;
    IrValue *root_slot = NULL, *load_v = NULL, *borrow_v = NULL;
    const Dcl *fld_chain[LP_MAX_PATH_DEPTH];
    uint32_t nflds = 0;

    for (uint32_t bi = 0; bi < L->blocks.count && !check_bb; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        if (!bb->last || bb->last->op != IR_COND_BR_OP || bb->last->at.succ_count != 2) continue;
        if (bb->last->at.succs[0].count != 0 || bb->last->at.succs[1].count != 0) continue;
        const IrValue *bv = NULL;
        if (!is_nonnative_or_cond(bb->last->operands[0], &bv)) continue;
        IrBlock *sb = bb->last->at.succs[0].block;
        IrBlock *fb = bb->last->at.succs[1].block;
        if (!is_in_loop(L, sb) || !is_in_loop(L, fb) || sb == fb) continue;
        if (sb == L->header || fb == L->header) continue;
        if (!bv || !bv->def || bv->def->op != IR_BUILTIN_OP ||
            !sv_eq_lit(bv->def->at.text, "castBitPatternFromBridgeObject") ||
            bv->def->operand_count != 1)
            continue;
        /* Trace struct_extract chain back to begin_borrow(load [copy] root). */
        const Dcl *tmp_f[LP_MAX_PATH_DEPTH];
        uint32_t nf = 0;
        IrValue *cur = bv->def->operands[0];
        bool chain_ok = true;
        while (cur && cur->def && cur->def->op == IR_STRUCT_EXTRACT_OP) {
            if (!cur->def->at.decl || nf >= LP_MAX_PATH_DEPTH) { chain_ok = false; break; }
            tmp_f[nf++] = cur->def->at.decl;
            cur = cur->def->operands[0];
        }
        if (!chain_ok || !nf || !cur || !cur->def || cur->def->op != IR_BEGIN_BORROW_OP)
            continue;
        IrValue *bor = cur;
        IrValue *lv = bor->def->operands[0];
        if (!lv || !lv->def || lv->def->op != IR_LOAD_OP || !(lv->def->at.flags & IR_F_COPY))
            continue;
        IrValue *src = lv->def->operands[0];
        if (src && src->def && src->def->op == IR_BEGIN_ACCESS_OP && src->def->operand_count == 1)
            src = src->def->operands[0];
        if (!src || !src->def || src->def->op != IR_ALLOC_STACK_OP || !is_val_invariant(L, src))
            continue;
        check_bb = bb;
        slow_bb = sb;
        fast_bb = fb;
        bits_v = bv;
        load_v = lv;
        borrow_v = bor;
        root_slot = src;
        nflds = nf;
        for (uint32_t k = 0; k < nf; k++) fld_chain[k] = tmp_f[k];
    }
    if (!check_bb || !fast_bb || !slow_bb || !bits_v || !root_slot) return false;

    /* Collect fast header ops inside fast_bb. */
    IrInst *base_and = NULL, *base_ptr = NULL, *cnt_load = NULL, *el_ptr = NULL;
    for (IrInst *i = fast_bb->first; i; i = i->next) {
        if (i->op == IR_BUILTIN_OP && i->operand_count == 2 &&
            sv_eq_lit(i->at.text, "and_Int64") && i->operands[0] == bits_v) {
            int64_t mk = 0;
            if (parse_i64_lit(i->operands[1], &mk) && mk == INT64_C(0x0ffffffffffffff8))
                base_and = i;
        } else if (base_and && i->op == IR_BUILTIN_OP && i->operand_count == 1 &&
                   sv_eq_lit(i->at.text, "inttoptr_RawPointer") &&
                   i->operands[0] == base_and->results[0]) {
            base_ptr = i;
        } else if (base_ptr && i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL) &&
                   i->operands[0]->def && i->operands[0]->def->op == IR_POINTER_TO_ADDRESS_OP &&
                   i->operands[0]->def->operands[0]->def &&
                   i->operands[0]->def->operands[0]->def->op == IR_INDEX_RAW_POINTER_OP &&
                   i->operands[0]->def->operands[0]->def->operands[0] == base_ptr->results[0]) {
            int64_t off = -1;
            if (parse_i64_lit(i->operands[0]->def->operands[0]->def->operands[1], &off) && off == 16)
                cnt_load = i;
        } else if (base_ptr && i->op == IR_INDEX_RAW_POINTER_OP &&
                   i->operands[0] == base_ptr->results[0]) {
            int64_t off = -1;
            if (parse_i64_lit(i->operands[1], &off) && off == 32)
                el_ptr = i;
        }
    }
    if (!base_and || !base_ptr || !cnt_load || !el_ptr) return false;

    /* Verify non-slow blocks are read-only, call-free, and load_v/borrow_v stay local. */
    uint32_t vcap = f->value_count;
    bool *drop_val = ONE_NEW_N(arena, bool, vcap);
    drop_val[load_v->id] = true;
    drop_val[borrow_v->id] = true;
    {
        IrValue *cur = bits_v->def->operands[0];
        while (cur && cur->def && cur->def->op == IR_STRUCT_EXTRACT_OP) {
            drop_val[cur->id] = true;
            cur = cur->def->operands[0];
        }
    }
    /* Compute blocks reachable inside L from header along fast edge only (skipping slow_bb
     * and any chained duplicate native checks reachable only through slow_bb). */
    uint32_t bcap = f->block_count;
    bool *fast_reach = ONE_NEW_N(arena, bool, bcap);
    {
        IrBlock **q = ONE_NEW_N(arena, IrBlock *, L->blocks.count + 1u);
        uint32_t qh = 0, qt = 0;
        fast_reach[L->header->id] = true;
        q[qt++] = L->header;
        while (qh < qt) {
            IrBlock *bb = q[qh++];
            if (bb == check_bb) {
                if (fast_bb && fast_bb->id < bcap && is_in_loop(L, fast_bb) && !fast_reach[fast_bb->id]) {
                    fast_reach[fast_bb->id] = true;
                    q[qt++] = fast_bb;
                }
                continue;
            }
            if (!bb->last) continue;
            for (uint32_t sc = 0; sc < bb->last->at.succ_count; sc++) {
                IrBlock *dst = bb->last->at.succs[sc].block;
                if (dst && dst->id < bcap && is_in_loop(L, dst) && !fast_reach[dst->id]) {
                    fast_reach[dst->id] = true;
                    q[qt++] = dst;
                }
            }
        }
        if (check_bb->id >= bcap || !fast_reach[check_bb->id]) return false;
    }

    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        if (bb == slow_bb || (bb->id < bcap && !fast_reach[bb->id])) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            bool is_dropped_op =
                i == load_v->def || i == borrow_v->def ||
                (i->op == IR_END_BORROW_OP && i->operands[0] == borrow_v) ||
                (i->op == IR_DESTROY_VALUE_OP && i->operands[0] == load_v) ||
                (i->result_count == 1 && i->results[0]->id < vcap && drop_val[i->results[0]->id]) ||
                i->op == IR_ALLOC_STACK_OP || i->op == IR_DEALLOC_STACK_OP;
            if (!is_dropped_op && !is_cloneable_inst(i) &&
                i->op != IR_BEGIN_ACCESS_OP && i->op != IR_END_ACCESS_OP)
                return false;
            if (!is_dropped_op && (ir_may_call(i) || ir_may_suspend(i) || ir_may_yield(i)))
                return false;
            if (i->op == IR_STORE_OP || i->op == IR_COPY_ADDR_OP ||
                i->op == IR_ASSIGN_OP || i->op == IR_DESTROY_ADDR_OP ||
                i->op == IR_IS_UNIQUE_OP || i->op == IR_ALLOC_STACK_OP ||
                i->op == IR_DEALLOC_STACK_OP) {
                /* Allow a dead local alloc_stack/dealloc_stack only used by slow_bb. */
                if (i->op == IR_ALLOC_STACK_OP && i->result_count == 1) {
                    const IrValue *sv = i->results[0];
                    bool only_slow_or_dealloc = true;
                    for (uint32_t b2 = 0; b2 < f->blocks.count && only_slow_or_dealloc; b2++) {
                        for (const IrInst *u = f->blocks.items[b2]->first; u; u = u->next) {
                            for (uint32_t n = 0; n < u->operand_count; n++) {
                                if (u->operands[n] != sv) continue;
                                if (u->block == slow_bb || u->op == IR_DEALLOC_STACK_OP ||
                                    (u->block && u->block->id < bcap && is_in_loop(L, u->block) &&
                                     !fast_reach[u->block->id]))
                                    continue;
                                only_slow_or_dealloc = false;
                            }
                        }
                    }
                    if (only_slow_or_dealloc) continue;
                } else if (i->op == IR_DEALLOC_STACK_OP && i->operands[0]->def &&
                           i->operands[0]->def->op == IR_ALLOC_STACK_OP &&
                           i->operands[0]->def->block &&
                           is_in_loop(L, i->operands[0]->def->block) &&
                           i->operands[0]->def->block != slow_bb &&
                           (i->operands[0]->def->block->id >= bcap ||
                            fast_reach[i->operands[0]->def->block->id])) {
                    continue;
                }
                return false;
            }
            /* Check borrow_v / load_v are only used by dropped ops (or end_borrow / destroy_value). */
            for (uint32_t n = 0; n < i->operand_count; n++) {
                const IrValue *op = i->operands[n];
                if (op == load_v) {
                    if (i->op != IR_BEGIN_BORROW_OP && i->op != IR_DESTROY_VALUE_OP)
                        return false;
                } else if (op == borrow_v) {
                    if (i->op != IR_STRUCT_EXTRACT_OP && i->op != IR_END_BORROW_OP)
                        return false;
                } else if (op->id < vcap && drop_val[op->id]) {
                    if (i->op != IR_STRUCT_EXTRACT_OP && i != bits_v->def)
                        return false;
                }
            }
        }
        IrInst *t = bb->last;
        for (uint32_t s = 0; s < t->at.succ_count; s++) {
            IrBlock *dst = t->at.succs[s].block;
            if (bb == check_bb && dst == slow_bb) continue;
            if (dst == slow_bb || (dst && dst->id < bcap && is_in_loop(L, dst) && !fast_reach[dst->id]))
                return false;
        }
    }
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (is_in_loop(L, bb)) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                IrBlock *db = def_block(i->operands[k]);
                if (db && is_in_loop(L, db)) return false;
            }
        }
    }

    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i64_ty || !raw_ty || !i1_ty) return false;

    uint32_t topo_n = 0;
    IrBlock *const *topo = ir_order(f, arena, &topo_n);
    IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, bcap);
    IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap);
    IrB cb = {.m = m, .f = f, .loc = check_bb->last->loc};

    IrBlock *ph_fast = irb_block(&cb);
    uint32_t nph = ph->last->operand_count;
    IrValue **ph_args = nph ? ONE_NEW_N(arena, IrValue *, nph) : NULL;
    for (uint32_t k = 0; k < nph; k++) ph_args[k] = ph->last->operands[k];

    /* Emit native check in ph. */
    IrInst *ph_end = ph->last;
    IrValue *ph_raw = root_slot;
    for (int32_t d = (int32_t)nflds - 1; d >= 0; d--) {
        IrInst *gep = ir_insert_before(ph_end, IR_STRUCT_ELEMENT_ADDR_OP, &ph_raw, 1,
                                       &(IrAttrs){.decl = fld_chain[d]}, NULL, 0);
        if (!gep || gep->result_count != 1) return false;
        ph_raw = gep->results[0];
    }
    IrValue *ph_ap = ir_insert_before(ph_end, IR_ADDRESS_TO_POINTER_OP, &ph_raw, 1,
                                      NULL, NULL, 0)->results[0];
    IrValue *ph_pa = ir_insert_before(ph_end, IR_POINTER_TO_ADDRESS_OP, &ph_ap, 1,
                                      &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
    IrValue *ph_bits = ir_insert_before(ph_end, IR_LOAD_OP, &ph_pa, 1,
                                        &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *z0 = emit_int_lit_at(&cb, ph_end, i64_ty, 0);
    IrValue *nn_mask = emit_int_lit_at(&cb, ph_end, i64_ty, INT64_C(-4611686018427387903));
    IrValue *ph_masked = emit_bi(&cb, ph_end, "and_Int64", i64_ty,
                                 (IrValue *const[]){ph_bits, nn_mask}, 2);
    IrValue *ph_ne = emit_bi(&cb, ph_end, "cmp_ne_Int64", i1_ty,
                             (IrValue *const[]){ph_masked, z0}, 2);
    IrValue *ph_eq = emit_bi(&cb, ph_end, "cmp_eq_Int64", i1_ty,
                             (IrValue *const[]){ph_bits, z0}, 2);
    IrValue *ph_nn = emit_bi(&cb, ph_end, "or_Int1", i1_ty,
                             (IrValue *const[]){ph_ne, ph_eq}, 2);

    /* Create cloned fast loop blocks. */
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *orig = L->blocks.items[bi];
        if (orig == slow_bb || (orig->id < bcap && !fast_reach[orig->id])) continue;
        IrBlock *nb = irb_block(&cb);
        bmap[orig->id] = nb;
        for (uint32_t p = 0; p < orig->params.count; p++) {
            IrValue *op = orig->params.items[p];
            if (op->own != IR_NONE) return false;
            vmap[op->id] = irb_param(&cb, nb, op->ty, op->is_addr, op->own);
        }
    }

    /* ph_fast: hoist base_ptr, count, el_ptr once outside the loop. */
    irb_at(&cb, ph_fast);
    IrValue *am = emit_int_lit_at(&cb, NULL, i64_ty, INT64_C(0x0ffffffffffffff8));
    IrValue *ph_bw = emit_bi(&cb, NULL, "and_Int64", i64_ty,
                             (IrValue *const[]){ph_bits, am}, 2);
    IrValue *ph_bp = irb_inst(&cb, IR_BUILTIN_OP, &ph_bw, 1,
                              &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                              &raw_ty, 1)->results[0];
    IrValue *off16 = emit_int_lit_at(&cb, NULL, i64_ty, 16);
    IrValue *ph_cnt_rp = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                                  (IrValue *[]){ph_bp, off16}, 2, NULL, NULL, 0)->results[0];
    IrValue *ph_cnt_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &ph_cnt_rp, 1,
                                  &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
    IrValue *ph_cnt = irb_inst(&cb, IR_LOAD_OP, &ph_cnt_pa, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *off32 = emit_int_lit_at(&cb, NULL, i64_ty, 32);
    IrValue *ph_el = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                              (IrValue *[]){ph_bp, off32}, 2, NULL, NULL, 0)->results[0];
    irb_br(&cb, bmap[L->header->id], ph_args, nph);

    vmap[bits_v->id] = ph_bits;
    vmap[base_and->results[0]->id] = ph_bw;
    vmap[base_ptr->results[0]->id] = ph_bp;
    vmap[cnt_load->results[0]->id] = ph_cnt;
    vmap[el_ptr->results[0]->id] = ph_el;

    for (uint32_t k = 0; k < topo_n; k++) {
        IrBlock *orig = topo[k];
        if (!is_in_loop(L, orig) || orig == slow_bb || (orig->id < bcap && !fast_reach[orig->id])) continue;
        if (orig->id >= bcap || !bmap[orig->id]) continue;
        irb_at(&cb, bmap[orig->id]);
        for (const IrInst *i = orig->first; i; i = i->next) {
            if (orig == check_bb && i == check_bb->last) {
                irb_br(&cb, bmap[fast_bb->id], NULL, 0);
                continue;
            }
            if (i == bits_v->def || i == base_and || i == base_ptr || i == cnt_load || i == el_ptr)
                continue;
            if (i->op == IR_END_BORROW_OP && i->operands[0] == borrow_v) continue;
            if (i->op == IR_DESTROY_VALUE_OP && i->operands[0] == load_v) continue;
            if (i->result_count == 1 && i->results[0]->id < vcap && drop_val[i->results[0]->id])
                continue;
            if (i->op == IR_ALLOC_STACK_OP || i->op == IR_DEALLOC_STACK_OP) continue;
            if (orig == fast_bb &&
                (i == cnt_load->operands[0]->def ||
                 i == cnt_load->operands[0]->def->operands[0]->def))
                continue;
            if (!clone_inst(&cb, NULL, i, vmap, vcap, bmap, bcap, arena, vmap))
                return false;
        }
    }

    rewrite_cond_br(ph->last, ph_nn, L->header, ph_args, nph, ph_fast, NULL, 0, arena);
    (void)remove_unreachable(m, f, arena);
    return true;
}

typedef struct IngChk {
    IrBlock *check_bb;
    IrBlock *slow_bb;
    IrBlock *fast_bb;
    const IrValue *bits_v;
    const IrInst *base_and;
    const IrInst *base_ptr;
    const IrInst *cnt_load;
    const IrInst *el_ptr;
} IngChk;

static bool trace_ing_bridge_bits(const IrValue *bv, const IrValue **param_out,
                                  const Dcl **flds_out, uint32_t *nflds_out) {
    if (!bv || !bv->def || bv->def->op != IR_BUILTIN_OP ||
        !sv_eq_lit(bv->def->at.text, "castBitPatternFromBridgeObject") ||
        bv->def->operand_count != 1)
        return false;
    const Dcl *tmp[LP_MAX_PATH_DEPTH];
    uint32_t nf = 0;
    const IrValue *cur = bv->def->operands[0];
    while (cur && cur->def && cur->def->op == IR_STRUCT_EXTRACT_OP) {
        if (!cur->def->at.decl || nf >= LP_MAX_PATH_DEPTH) return false;
        tmp[nf++] = cur->def->at.decl;
        cur = cur->def->operands[0];
    }
    if (!nf || !cur || !cur->def || cur->def->op != IR_LOAD_BORROW_OP ||
        cur->def->operand_count != 1)
        return false;
    const IrValue *p = cur->def->operands[0];
    if (!p || p->def || !p->is_addr) return false;
    *param_out = p;
    for (uint32_t k = 0; k < nf; k++) flds_out[k] = tmp[k];
    *nflds_out = nf;
    return true;
}

static bool same_dcl_chain(const Dcl *const *a, uint32_t na, const Dcl *const *b, uint32_t nb) {
    if (na != nb) return false;
    for (uint32_t k = 0; k < na; k++) if (a[k] != b[k]) return false;
    return true;
}

/* Hoists repeated native-storage checks (and header count/elems loads) for an
 * immutable @in_guaranteed parameter accessed via load_borrow inside a read-only
 * loop. Exposes loop-invariant array.count for BCE and pow2 srem reduction. */
static bool try_hoist_ing_array_reads_loop(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    if (is_opt_size(m)) return false;
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    IrBlock *ph = L->preheader;
    if (!ph || !ph->last || ph->last->op != IR_BR_OP) return false;
    if (!f->blocks.count || !f->sig) return false;
    if (L->blocks.count < 3u || L->blocks.count > 48u ||
        L->inst_count > 420u)
        return false;
    if (f->block_count + L->blocks.count + 4u >= LP_MAX_BLOCKS) return false;

    IrBlock *entry = f->blocks.items[0];
    const IrValue *root_param = NULL;
    const Dcl *fld_chain[LP_MAX_PATH_DEPTH];
    uint32_t nflds = 0;
    IngChk chks[8];
    uint32_t nchks = 0;

    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        if (!bb->last || bb->last->op != IR_COND_BR_OP || bb->last->at.succ_count != 2) continue;
        if (bb->last->at.succs[0].count != 0 || bb->last->at.succs[1].count != 0) continue;
        const IrValue *bv = NULL;
        if (!is_nonnative_or_cond(bb->last->operands[0], &bv)) continue;
        IrBlock *sb = bb->last->at.succs[0].block;
        IrBlock *fb = bb->last->at.succs[1].block;
        if (!is_in_loop(L, sb) || !is_in_loop(L, fb) || sb == fb) continue;
        if (sb == L->header || fb == L->header) continue;
        if (sb->preds.count != 1 || sb->preds.items[0] != bb) continue;

        const IrValue *rp = NULL;
        const Dcl *fc[LP_MAX_PATH_DEPTH];
        uint32_t nf = 0;
        if (!trace_ing_bridge_bits(bv, &rp, fc, &nf)) continue;
        if (rp->block != entry || rp->index >= f->sig->param_count ||
            f->sig->params[rp->index].conv != IR_INDIRECT_IN_GUARANTEED)
            continue;
        if (!root_param) {
            root_param = rp;
            nflds = nf;
            for (uint32_t k = 0; k < nf; k++) fld_chain[k] = fc[k];
        } else if (rp != root_param || !same_dcl_chain(fld_chain, nflds, fc, nf)) {
            continue;
        }
        /* Find header ops in fb. */
        const IrInst *base_and = NULL, *base_ptr = NULL, *cnt_load = NULL, *el_ptr = NULL;
        for (const IrInst *i = fb->first; i; i = i->next) {
            if (i->op == IR_BUILTIN_OP && i->operand_count == 2 &&
                sv_eq_lit(i->at.text, "and_Int64") && i->operands[0] == bv) {
                int64_t mk = 0;
                if (parse_i64_lit(i->operands[1], &mk) && mk == INT64_C(0x0ffffffffffffff8))
                    base_and = i;
            } else if (base_and && i->op == IR_BUILTIN_OP && i->operand_count == 1 &&
                       sv_eq_lit(i->at.text, "inttoptr_RawPointer") &&
                       i->operands[0] == base_and->results[0]) {
                base_ptr = i;
            } else if (base_ptr && i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL) &&
                       i->operands[0]->def && i->operands[0]->def->op == IR_POINTER_TO_ADDRESS_OP &&
                       i->operands[0]->def->operands[0]->def &&
                       i->operands[0]->def->operands[0]->def->op == IR_INDEX_RAW_POINTER_OP &&
                       i->operands[0]->def->operands[0]->def->operands[0] == base_ptr->results[0]) {
                int64_t off = -1;
                if (parse_i64_lit(i->operands[0]->def->operands[0]->def->operands[1], &off) && off == 16)
                    cnt_load = i;
            } else if (base_ptr && i->op == IR_INDEX_RAW_POINTER_OP &&
                       i->operands[0] == base_ptr->results[0]) {
                int64_t off = -1;
                if (parse_i64_lit(i->operands[1], &off) && off == 32)
                    el_ptr = i;
            }
        }
        if (!base_and || !base_ptr || (!cnt_load && !el_ptr)) continue;
        if (nchks >= 8u) break;
        chks[nchks++] = (IngChk){
            .check_bb = bb, .slow_bb = sb, .fast_bb = fb,
            .bits_v = bv, .base_and = base_and, .base_ptr = base_ptr,
            .cnt_load = cnt_load, .el_ptr = el_ptr,
        };
    }
    if (!nchks || !root_param) return false;

    /* Helper macro/check: is bb one of the matched slow blocks? */
    uint32_t bcap = f->block_count;
    bool *is_slow = ONE_NEW_N(arena, bool, bcap);
    for (uint32_t c = 0; c < nchks; c++) is_slow[chks[c].slow_bb->id] = true;

    /* Verify non-slow blocks are call-free and only write to local trivial stack slots. */
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        if (bb->id < bcap && is_slow[bb->id]) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            if ((ir_op_info[i->op].flags & (IR_OPF_CALL | IR_OPF_SUSPEND | IR_OPF_YIELD)))
                return false;
            switch (i->op) {
            case IR_BUILTIN_OP: {
                if (is_pure_nontrapping_builtin(i)) break;
                StrView bt = i->at.text;
                if (sv_eq_lit(bt, "castBitPatternFromBridgeObject") ||
                    sv_eq_lit(bt, "inttoptr_RawPointer") ||
                    sv_eq_lit(bt, "inttoptr_Word") ||
                    sv_eq_lit(bt, "srem_Int64") || sv_eq_lit(bt, "sdiv_Int64") ||
                    sv_eq_lit(bt, "urem_Int64") || sv_eq_lit(bt, "udiv_Int64"))
                    break;
                return false;
            }
            case IR_STORE_OP:
                if (i->operand_count != 2 || !(i->at.flags & IR_F_TRIVIAL) ||
                    !is_local_stack_addr(i->operands[1]))
                    return false;
                break;
            case IR_COPY_ADDR_OP:
                if (i->operand_count != 2 || !is_local_stack_addr(i->operands[0]) ||
                    !is_local_stack_addr(i->operands[1]))
                    return false;
                {
                    TlClass cls = tl_class(m->cx, i->operands[0]->ty, NULL);
                    if (!cls.known || !cls.trivial) return false;
                }
                break;
            case IR_DESTROY_ADDR_OP:
                if (i->operand_count != 1 || !is_local_stack_addr(i->operands[0])) return false;
                {
                    TlClass cls = tl_class(m->cx, i->operands[0]->ty, NULL);
                    if (!cls.known || !cls.trivial) return false;
                }
                break;
            case IR_ALLOC_STACK_OP:
            case IR_DEALLOC_STACK_OP:
            case IR_BEGIN_ACCESS_OP:
            case IR_END_ACCESS_OP:
                break;
            case IR_LOAD_BORROW_OP:
                if (i->operand_count != 1 || i->operands[0] != root_param) return false;
                break;
            case IR_STRUCT_EXTRACT_OP:
                if (i->result_count != 1) return false;
                if (i->results[0]->own != IR_NONE && i->results[0]->own != IR_GUARANTEED)
                    return false;
                break;
            case IR_END_BORROW_OP:
                if (i->operand_count != 1 || !i->operands[0]->def ||
                    i->operands[0]->def->op != IR_LOAD_BORROW_OP ||
                    i->operands[0]->def->operands[0] != root_param)
                    return false;
                break;
            case IR_IS_UNIQUE_OP:
            case IR_STORE_REF_OP:
            case IR_STORE_BORROW_OP:
            case IR_DEALLOC_REF_OP:
            case IR_DEALLOC_BOX_OP:
            case IR_ALLOC_REF_OP:
            case IR_ALLOC_BOX_OP:
            case IR_COPY_VALUE_OP:
            case IR_DESTROY_VALUE_OP:
                return false;
            default:
                if (!is_cloneable_inst(i)) return false;
                break;
            }
        }
        IrInst *t = bb->last;
        for (uint32_t s = 0; s < t->at.succ_count; s++) {
            IrBlock *dst = t->at.succs[s].block;
            if (!dst || dst->id >= bcap || !is_slow[dst->id]) continue;
            bool ok_edge = false;
            for (uint32_t c = 0; c < nchks; c++) {
                if (bb == chks[c].check_bb && dst == chks[c].slow_bb) { ok_edge = true; break; }
            }
            if (!ok_edge) return false;
        }
    }
    /* Collect values defined in L used outside L; allow when L has a single exit
     * block and every escaping value is trivial and dominates all exit edges. */
    uint32_t vcap = f->value_count;
    IrBlock *single_exit = NULL;
    uint32_t exit_count = 0;
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        if (bb->id < bcap && is_slow[bb->id]) continue;
        IrInst *t = bb->last;
        for (uint32_t s = 0; s < t->at.succ_count; s++) {
            IrBlock *dst = t->at.succs[s].block;
            if (!dst || is_in_loop(L, dst)) continue;
            if (!single_exit) { single_exit = dst; exit_count = 1; }
            else if (dst != single_exit) { exit_count = 2; }
        }
    }
    ValVec esc_vals = {0};
    bool *esc_seen = ONE_NEW_N(arena, bool, vcap ? vcap : 1);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (is_in_loop(L, bb)) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                IrValue *ov = i->operands[k];
                IrBlock *db = def_block(ov);
                if (!db || !is_in_loop(L, db)) continue;
                if (exit_count != 1 || !single_exit || ov->is_addr || ov->own != IR_NONE)
                    return false;
                if (ov->id < vcap && !esc_seen[ov->id]) {
                    /* Require escaping value defined in header (dominates every exit edge). */
                    if (db != L->header) return false;
                    esc_seen[ov->id] = true;
                    *ONE_PUSH(arena, &esc_vals) = ov;
                }
            }
        }
    }
    if (esc_vals.count > 4u) return false;
    if (esc_vals.count && single_exit) {
        for (uint32_t p = 0; p < single_exit->preds.count; p++) {
            if (!is_in_loop(L, single_exit->preds.items[p])) return false;
        }
    }

    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i64_ty || !raw_ty || !i1_ty) return false;

    uint32_t topo_n = 0;
    IrBlock *const *topo = ir_order(f, arena, &topo_n);
    IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, bcap);
    IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap);
    IrB cb = {.m = m, .f = f, .loc = chks[0].check_bb->last->loc};

    /* Form LCSSA exit block params before cloning so both loops pass them cleanly. */
    if (esc_vals.count && single_exit) {
        ValVec exit_params = {0};
        for (uint32_t e = 0; e < esc_vals.count; e++) {
            IrValue *ev = esc_vals.items[e];
            IrValue *ep = irb_param(&cb, single_exit, ev->ty, false, IR_NONE);
            *ONE_PUSH(arena, &exit_params) = ep;
        }
        /* Replace uses outside L. */
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            IrBlock *bb = f->blocks.items[b];
            if (is_in_loop(L, bb)) continue;
            for (IrInst *i = bb->first; i; i = i->next) {
                for (uint32_t k = 0; k < i->operand_count; k++) {
                    for (uint32_t e = 0; e < esc_vals.count; e++) {
                        if (i->operands[k] == esc_vals.items[e]) {
                            set_inst_operand(i, k, exit_params.items[e]);
                            break;
                        }
                    }
                }
            }
        }
        /* Append esc_vals to every original exit edge targeting single_exit. */
        for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
            IrBlock *bb = L->blocks.items[bi];
            IrInst *t = bb->last;
            if (!t || !t->at.succ_count) continue;
            bool has_exit = false;
            for (uint32_t s = 0; s < t->at.succ_count; s++) {
                if (t->at.succs[s].block == single_exit) { has_exit = true; break; }
            }
            if (!has_exit) continue;
            if (t->op == IR_BR_OP && t->at.succ_count == 1) {
                uint32_t nold = t->operand_count;
                IrValue **args = ONE_NEW_N(arena, IrValue *, nold + esc_vals.count);
                for (uint32_t k = 0; k < nold; k++) args[k] = t->operands[k];
                for (uint32_t e = 0; e < esc_vals.count; e++) args[nold + e] = esc_vals.items[e];
                rewrite_br_to(t, single_exit, args, nold + esc_vals.count);
            } else if (t->op == IR_COND_BR_OP && t->at.succ_count == 2) {
                IrSucc s0 = t->at.succs[0], s1 = t->at.succs[1];
                uint32_t n0 = s0.count + (s0.block == single_exit ? esc_vals.count : 0);
                uint32_t n1 = s1.count + (s1.block == single_exit ? esc_vals.count : 0);
                IrValue **a0 = n0 ? ONE_NEW_N(arena, IrValue *, n0) : NULL;
                IrValue **a1 = n1 ? ONE_NEW_N(arena, IrValue *, n1) : NULL;
                for (uint32_t k = 0; k < s0.count; k++) a0[k] = t->operands[s0.first + k];
                if (s0.block == single_exit) {
                    for (uint32_t e = 0; e < esc_vals.count; e++) a0[s0.count + e] = esc_vals.items[e];
                }
                for (uint32_t k = 0; k < s1.count; k++) a1[k] = t->operands[s1.first + k];
                if (s1.block == single_exit) {
                    for (uint32_t e = 0; e < esc_vals.count; e++) a1[s1.count + e] = esc_vals.items[e];
                }
                rewrite_cond_br(t, t->operands[0], s0.block, a0, n0, s1.block, a1, n1, arena);
            } else {
                return false;
            }
        }
    }

    IrBlock *ph_fast = irb_block(&cb);
    uint32_t nph = ph->last->operand_count;
    IrValue **ph_args = nph ? ONE_NEW_N(arena, IrValue *, nph) : NULL;
    for (uint32_t k = 0; k < nph; k++) ph_args[k] = ph->last->operands[k];

    /* Emit native check in ph using load_borrow -> struct_extract* -> castBitPattern. */
    IrInst *ph_end = ph->last;
    IrValue *rp_v = (IrValue *)root_param;
    IrInst *ph_lbi = ir_insert_before(ph_end, IR_LOAD_BORROW_OP, &rp_v, 1, NULL, NULL, 0);
    if (!ph_lbi || ph_lbi->result_count != 1) return false;
    IrValue *ph_cur = ph_lbi->results[0];
    for (int32_t d = (int32_t)nflds - 1; d >= 0; d--) {
        IrInst *ex = ir_insert_before(ph_end, IR_STRUCT_EXTRACT_OP, &ph_cur, 1,
                                      &(IrAttrs){.decl = fld_chain[d]}, NULL, 0);
        if (!ex || ex->result_count != 1) return false;
        ph_cur = ex->results[0];
    }
    IrInst *ph_bi = ir_insert_before(ph_end, IR_BUILTIN_OP, &ph_cur, 1,
                                     &(IrAttrs){.text = sv_from_cstr("castBitPatternFromBridgeObject")},
                                     &i64_ty, 1);
    if (!ph_bi || ph_bi->result_count != 1) return false;
    IrValue *ph_bits = ph_bi->results[0];
    (void)ir_insert_before(ph_end, IR_END_BORROW_OP, &ph_lbi->results[0], 1, NULL, NULL, 0);

    IrValue *z0 = emit_int_lit_at(&cb, ph_end, i64_ty, 0);
    IrValue *nn_mask = emit_int_lit_at(&cb, ph_end, i64_ty, INT64_C(-4611686018427387903));
    IrValue *ph_masked = emit_bi(&cb, ph_end, "and_Int64", i64_ty,
                                 (IrValue *const[]){ph_bits, nn_mask}, 2);
    IrValue *ph_ne = emit_bi(&cb, ph_end, "cmp_ne_Int64", i1_ty,
                             (IrValue *const[]){ph_masked, z0}, 2);
    IrValue *ph_eq = emit_bi(&cb, ph_end, "cmp_eq_Int64", i1_ty,
                             (IrValue *const[]){ph_bits, z0}, 2);
    IrValue *ph_nn = emit_bi(&cb, ph_end, "or_Int1", i1_ty,
                             (IrValue *const[]){ph_ne, ph_eq}, 2);

    /* Create cloned fast loop blocks (excluding slow blocks). */
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *orig = L->blocks.items[bi];
        if (orig->id < bcap && is_slow[orig->id]) continue;
        IrBlock *nb = irb_block(&cb);
        bmap[orig->id] = nb;
        for (uint32_t p = 0; p < orig->params.count; p++) {
            IrValue *op = orig->params.items[p];
            if (op->own != IR_NONE) return false;
            vmap[op->id] = irb_param(&cb, nb, op->ty, op->is_addr, op->own);
        }
    }

    /* ph_fast: hoist base_ptr, count, el_ptr once outside the loop. */
    irb_at(&cb, ph_fast);
    IrValue *am = emit_int_lit_at(&cb, NULL, i64_ty, INT64_C(0x0ffffffffffffff8));
    IrValue *ph_bw = emit_bi(&cb, NULL, "and_Int64", i64_ty,
                             (IrValue *const[]){ph_bits, am}, 2);
    IrValue *ph_bp = irb_inst(&cb, IR_BUILTIN_OP, &ph_bw, 1,
                              &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                              &raw_ty, 1)->results[0];
    IrValue *off16 = emit_int_lit_at(&cb, NULL, i64_ty, 16);
    IrValue *ph_cnt_rp = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                                  (IrValue *[]){ph_bp, off16}, 2, NULL, NULL, 0)->results[0];
    IrValue *ph_cnt_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &ph_cnt_rp, 1,
                                  &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
    IrValue *ph_cnt = irb_inst(&cb, IR_LOAD_OP, &ph_cnt_pa, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *off32 = emit_int_lit_at(&cb, NULL, i64_ty, 32);
    IrValue *ph_el = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                              (IrValue *[]){ph_bp, off32}, 2, NULL, NULL, 0)->results[0];
    irb_br(&cb, bmap[L->header->id], ph_args, nph);

    /* Seed vmap for all hoisted header values. */
    for (uint32_t c = 0; c < nchks; c++) {
        vmap[chks[c].bits_v->id] = ph_bits;
        vmap[chks[c].base_and->results[0]->id] = ph_bw;
        vmap[chks[c].base_ptr->results[0]->id] = ph_bp;
        if (chks[c].cnt_load) vmap[chks[c].cnt_load->results[0]->id] = ph_cnt;
        if (chks[c].el_ptr) vmap[chks[c].el_ptr->results[0]->id] = ph_el;
    }

    for (uint32_t k = 0; k < topo_n; k++) {
        IrBlock *orig = topo[k];
        if (!is_in_loop(L, orig) || (orig->id < bcap && is_slow[orig->id])) continue;
        if (orig->id >= bcap || !bmap[orig->id]) continue;
        irb_at(&cb, bmap[orig->id]);
        for (const IrInst *i = orig->first; i; i = i->next) {
            bool skip = false;
            if (i == orig->last) {
                for (uint32_t c = 0; c < nchks; c++) {
                    if (orig == chks[c].check_bb) {
                        irb_br(&cb, bmap[chks[c].fast_bb->id], NULL, 0);
                        skip = true;
                        break;
                    }
                }
                if (skip) continue;
            }
            for (uint32_t c = 0; c < nchks && !skip; c++) {
                if (i == chks[c].bits_v->def || i == chks[c].base_and ||
                    i == chks[c].base_ptr || i == chks[c].cnt_load || i == chks[c].el_ptr) {
                    skip = true;
                } else if (orig == chks[c].fast_bb && chks[c].cnt_load &&
                           (i == chks[c].cnt_load->operands[0]->def ||
                            i == chks[c].cnt_load->operands[0]->def->operands[0]->def)) {
                    skip = true;
                }
            }
            if (skip) continue;
            if (!clone_inst(&cb, NULL, i, vmap, vcap, bmap, bcap, arena, vmap))
                return false;
        }
    }

    rewrite_cond_br(ph->last, ph_nn, L->header, ph_args, nph, ph_fast, NULL, 0, arena);
    (void)remove_unreachable(m, f, arena);
    return true;
}

typedef struct IndVar {
    IrValue *iv;
    IrValue *init;
    IrValue *next_val;
    int64_t step;
    uint32_t bits;
    bool has_const_init;
    int64_t init_const;
} IndVar;

typedef struct LoopBound {
    IndVar iv;
    IrValue *limit;
    bool has_const_limit;
    int64_t limit_const;
    bool is_signed;
    bool is_inclusive; /* sle/ule vs slt/ult */
    bool is_up;        /* step > 0 and upper bound */
    IrBlock *exit_bb;
    IrBlock *body_bb;
} LoopBound;

static const IrValue *unwrap_single_field_struct(const IrValue *v) {
    for (uint32_t d = 0; d < 6 && v && v->def && v->def->operand_count == 1; d++) {
        IrOp op = v->def->op;
        if (op == IR_STRUCT_OP || op == IR_STRUCT_EXTRACT_OP) {
            v = v->def->operands[0];
            continue;
        }
        break;
    }
    return v;
}

static bool is_extract_of(const IrValue *v, const IrValue *base) {
    if (!v || !base) return false;
    if (v == base) return true;
    for (uint32_t d = 0; d < 6 && v && v->def && v->def->operand_count == 1; d++) {
        IrOp op = v->def->op;
        if (op != IR_STRUCT_EXTRACT_OP && op != IR_STRUCT_OP) break;
        v = v->def->operands[0];
        if (v == base) return true;
    }
    return false;
}

static bool match_add_step(const IrValue *next_v, const IrValue *iv, uint32_t bits, int64_t *step_out) {
    next_v = unwrap_single_field_struct(next_v);
    if (!next_v || !next_v->def) return false;
    const IrInst *di = next_v->def;
    /* Unwrap tuple_extract 0 of sadd_with_overflow / uadd_with_overflow. */
    if (di->op == IR_TUPLE_EXTRACT_OP && di->at.index == 0 && di->operands[0]->def) {
        const IrInst *ov = di->operands[0]->def;
        if (ov->op == IR_BUILTIN_OP && ov->operand_count == 3) {
            IrBuiltin id = ir_find_builtin(ov->at.text);
            int64_t c = 0;
            if ((id == IR_BI_SADD_O || id == IR_BI_UADD_O) &&
                is_extract_of(ov->operands[0], iv) && parse_i64_lit(ov->operands[1], &c) && c != 0) {
                *step_out = c;
                return true;
            }
            if ((id == IR_BI_SSUB_O || id == IR_BI_USUB_O) &&
                is_extract_of(ov->operands[0], iv) && parse_i64_lit(ov->operands[1], &c) && c != 0 &&
                c != INT64_MIN) {
                *step_out = -c;
                return true;
            }
        }
        return false;
    }
    if (di->op == IR_BUILTIN_OP && di->operand_count == 2) {
        IrBuiltin id = ir_find_builtin(di->at.text);
        int64_t c = 0;
        if (id == IR_BI_ADD) {
            if (is_extract_of(di->operands[0], iv) && parse_i64_lit(di->operands[1], &c) && c != 0) {
                *step_out = sign_extend_bits((uint64_t)c, bits);
                return *step_out != 0;
            }
            if (is_extract_of(di->operands[1], iv) && parse_i64_lit(di->operands[0], &c) && c != 0) {
                *step_out = sign_extend_bits((uint64_t)c, bits);
                return *step_out != 0;
            }
        } else if (id == IR_BI_SUB) {
            if (is_extract_of(di->operands[0], iv) && parse_i64_lit(di->operands[1], &c) && c != 0 &&
                c != INT64_MIN) {
                *step_out = sign_extend_bits((uint64_t)(-c), bits);
                return *step_out != 0;
            }
        }
    }
    return false;
}

static bool find_loop_bound(const NatLoop *L, LoopBound *out) {
    IrBlock *hdr = L->header;
    IrBlock *ph = L->preheader;
    if (!ph || !ph->last || ph->last->op != IR_BR_OP) return false;
    if (L->latches.count != 1) return false;
    IrBlock *latch = L->latches.items[0];
    if (!latch->last) return false;

    /* Find the exit cond_br: either at header (while) or at latch (do-while). */
    IrInst *cbr = NULL;
    bool body_on_true = true;
    IrBlock *body_bb = NULL, *exit_bb = NULL;

    if (latch->last->op == IR_COND_BR_OP) {
        IrBlock *s0 = latch->last->at.succs[0].block;
        IrBlock *s1 = latch->last->at.succs[1].block;
        if (s0 == hdr && !is_in_loop(L, s1)) {
            cbr = latch->last; body_on_true = true; body_bb = s0; exit_bb = s1;
        } else if (s1 == hdr && !is_in_loop(L, s0)) {
            cbr = latch->last; body_on_true = false; body_bb = s1; exit_bb = s0;
        }
    }
    if (!cbr && hdr->last && hdr->last->op == IR_COND_BR_OP) {
        IrBlock *s0 = hdr->last->at.succs[0].block;
        IrBlock *s1 = hdr->last->at.succs[1].block;
        if (is_in_loop(L, s0) && !is_in_loop(L, s1)) {
            cbr = hdr->last; body_on_true = true; body_bb = s0; exit_bb = s1;
        } else if (is_in_loop(L, s1) && !is_in_loop(L, s0)) {
            cbr = hdr->last; body_on_true = false; body_bb = s1; exit_bb = s0;
        }
    }
    if (!cbr || !cbr->operands[0]->def || cbr->operands[0]->def->op != IR_BUILTIN_OP) return false;
    const IrInst *cmp = cbr->operands[0]->def;
    if (cmp->operand_count != 2) return false;

    bool is_signed = false, is_inclusive = false, is_up = false;
    StrView ct = cmp->at.text;
    bool valid_cmp = false;
    if (bi_matches_prefix(ct, "cmp_slt_")) { is_signed = true; is_inclusive = false; is_up = true; valid_cmp = true; }
    else if (bi_matches_prefix(ct, "cmp_sle_")) { is_signed = true; is_inclusive = true; is_up = true; valid_cmp = true; }
    else if (bi_matches_prefix(ct, "cmp_ult_")) { is_signed = false; is_inclusive = false; is_up = true; valid_cmp = true; }
    else if (bi_matches_prefix(ct, "cmp_ule_")) { is_signed = false; is_inclusive = true; is_up = true; valid_cmp = true; }
    else if (bi_matches_prefix(ct, "cmp_sgt_")) { is_signed = true; is_inclusive = false; is_up = false; valid_cmp = true; }
    else if (bi_matches_prefix(ct, "cmp_sge_")) { is_signed = true; is_inclusive = true; is_up = false; valid_cmp = true; }
    if (!valid_cmp) return false;
    if (!body_on_true) {
        /* Negate predicate. */
        is_inclusive = !is_inclusive;
        is_up = !is_up;
    }

    uint32_t cmp_bits = 64;
    if (!builtin_int_bits(cmp->operands[0]->ty, &cmp_bits) || cmp_bits < 8) return false;

    /* Match header param (or latch next_val for rotated loop!). */
    for (uint32_t p = 0; p < hdr->params.count; p++) {
        IrValue *iv = hdr->params.items[p];
        uint32_t bits = 0;
        const Ty *ut = iv->ty;
        for (uint32_t d = 0; d < 2 && ut && !builtin_int_bits(ut, &bits); d++) {
            const Dcl *fd = NULL;
            if (is_single_field_trivial_struct(hdr->func->module->cx, ut, &fd) && fd)
                ut = ty_of_member(hdr->func->module->cx, ut, fd, NULL);
            else break;
        }
        if (bits == 0 || bits != cmp_bits) continue;
        if (p >= ph->last->at.succs[0].count) continue;
        uint32_t ph_idx = ph->last->at.succs[0].first + p;
        if (ph_idx >= ph->last->operand_count) continue;
        IrValue *init = ph->last->operands[ph_idx];
        uint32_t lsi = UINT32_MAX;
        for (uint32_t s = 0; s < latch->last->at.succ_count; s++) {
            if (latch->last->at.succs[s].block == hdr) { lsi = s; break; }
        }
        if (lsi == UINT32_MAX) continue;
        IrSucc lsc = latch->last->at.succs[lsi];
        if (p >= lsc.count || lsc.first + p >= latch->last->operand_count) continue;
        IrValue *next_v = latch->last->operands[lsc.first + p];
        int64_t step = 0;
        if (!match_add_step(next_v, iv, bits, &step)) continue;
        if (is_up && step <= 0) continue;
        if (!is_up && step >= 0) continue;

        /* Check cmp compares iv (or next_v if bottom-tested latch, incl. 1-block hdr==latch). */
        IrValue *lhs = cmp->operands[0];
        IrValue *rhs = cmp->operands[1];
        bool matched = false;
        IrValue *lim = NULL;
        if (cbr->block == hdr && is_extract_of(lhs, iv) && is_val_invariant_or_lit(L, rhs)) {
            lim = rhs; matched = true;
        }
        if (!matched && cbr->block == latch &&
            is_extract_of(lhs, unwrap_single_field_struct(next_v)) &&
            is_val_invariant_or_lit(L, rhs)) {
            lim = rhs; matched = true;
        }
        if (!matched) continue;

        int64_t ic = 0, lc = 0;
        const IrValue *ci = unwrap_single_field_struct(init);
        for (uint32_t pd = 0; pd < 6u && ci && !ci->def && ci->block &&
             ci->block->preds.count == 1u; pd++) {
            IrBlock *pb = ci->block->preds.items[0];
            if (!pb || !pb->last) break;
            const IrValue *cand = NULL;
            bool ok_e = true;
            for (uint32_t s = 0; s < pb->last->at.succ_count; s++) {
                if (pb->last->at.succs[s].block != ci->block) continue;
                if (ci->index >= pb->last->at.succs[s].count) { ok_e = false; break; }
                const IrValue *av = pb->last->operands[pb->last->at.succs[s].first + ci->index];
                if (!cand) cand = av;
                else if (cand != av) { ok_e = false; break; }
            }
            if (!ok_e || !cand || cand == ci) break;
            ci = unwrap_single_field_struct(cand);
        }
        *out = (LoopBound){
            .iv = {
                .iv = iv, .init = init, .next_val = next_v,
                .step = step, .bits = bits,
                .has_const_init = parse_i64_lit(ci, &ic),
                .init_const = ic,
            },
            .limit = lim,
            .has_const_limit = parse_i64_lit(lim, &lc),
            .limit_const = lc,
            .is_signed = is_signed,
            .is_inclusive = is_inclusive,
            .is_up = is_up,
            .exit_bb = exit_bb,
            .body_bb = body_bb,
        };
        return true;
    }
    return false;
}

static bool compute_const_trip_count(const LoopBound *lb, uint64_t *trips_out) {
    if (!lb->iv.has_const_init || !lb->has_const_limit) return false;
    if (lb->iv.bits != 64) return false;
    if (lb->is_up && lb->iv.step > 0) {
        if (lb->is_signed) {
            int64_t a = lb->iv.init_const, b = lb->limit_const;
            if (lb->is_inclusive ? (a > b) : (a >= b)) { *trips_out = 0; return true; }
            uint64_t span = (uint64_t)b - (uint64_t)a;
            if (lb->is_inclusive) {
                if (span == UINT64_MAX) return false;
                span += 1u;
            }
            uint64_t st = (uint64_t)lb->iv.step;
            /* Check no wrap: last iteration iv + step doesn't wrap past INT64_MAX. */
            uint64_t trips = (span + st - 1u) / st;
            if (trips > 1u && st > 1u) {
                uint64_t last_add = (trips - 1u) * st;
                if (last_add > (uint64_t)(INT64_MAX - a)) return false;
            }
            *trips_out = trips;
            return true;
        } else {
            uint64_t a = (uint64_t)lb->iv.init_const, b = (uint64_t)lb->limit_const;
            if (lb->is_inclusive ? (a > b) : (a >= b)) { *trips_out = 0; return true; }
            uint64_t span = b - a;
            if (lb->is_inclusive) {
                if (span == UINT64_MAX) return false;
                span += 1u;
            }
            uint64_t st = (uint64_t)lb->iv.step;
            if (st > 1u && (span % st) != 0) return false;
            *trips_out = span / st;
            return true;
        }
    }
    return false;
}

static bool same_scalar_expr(const IrValue *a, const IrValue *b) {
    if (!a || !b) return false;
    if (a == b) return true;
    if (a->def && a->def->op == IR_BUILTIN_OP && a->def->operand_count == 1) {
        StrView t = a->def->at.text;
        if (sv_eq_lit(t, "zextOrBitCast_Int64_Word") || sv_eq_lit(t, "zextOrBitCast_Word_Int64") ||
            sv_eq_lit(t, "bitcast"))
            return same_scalar_expr(a->def->operands[0], b);
    }
    if (b->def && b->def->op == IR_BUILTIN_OP && b->def->operand_count == 1) {
        StrView t = b->def->at.text;
        if (sv_eq_lit(t, "zextOrBitCast_Int64_Word") || sv_eq_lit(t, "zextOrBitCast_Word_Int64") ||
            sv_eq_lit(t, "bitcast"))
            return same_scalar_expr(a, b->def->operands[0]);
    }
    if (a->def && b->def && a->def->op == IR_STRUCT_EXTRACT_OP &&
        b->def->op == IR_STRUCT_EXTRACT_OP && a->def->at.decl == b->def->at.decl) {
        return same_scalar_expr(a->def->operands[0], b->def->operands[0]);
    }
    return false;
}

static bool match_array_count_load_root(const IrValue *v, const IrValue **root_out) {
    for (uint32_t d = 0; d < 4 && v && v->def; d++) {
        if (v->def->op == IR_BUILTIN_OP && v->def->operand_count == 1) {
            StrView t = v->def->at.text;
            if (sv_eq_lit(t, "zextOrBitCast_Int64_Word") ||
                sv_eq_lit(t, "zextOrBitCast_Word_Int64")) {
                v = v->def->operands[0];
                continue;
            }
        }
        break;
    }
    if (!v || !v->def || v->def->op != IR_LOAD_OP || !(v->def->at.flags & IR_F_TRIVIAL))
        return false;
    const IrValue *pa = v->def->operands[0];
    if (!pa || !pa->def || pa->def->op != IR_POINTER_TO_ADDRESS_OP) return false;
    const IrValue *irp = pa->def->operands[0];
    if (!irp || !irp->def || irp->def->op != IR_INDEX_RAW_POINTER_OP || irp->def->operand_count != 2)
        return false;
    int64_t off = -1;
    if (!parse_i64_lit(irp->def->operands[1], &off) || off != 16) return false;
    const IrValue *bp = irp->def->operands[0];
    if (!bp || !bp->def || bp->def->op != IR_BUILTIN_OP ||
        !sv_eq_lit(bp->def->at.text, "inttoptr_RawPointer"))
        return false;
    const IrValue *ba = bp->def->operands[0];
    if (!ba || !ba->def || ba->def->op != IR_BUILTIN_OP || !sv_eq_lit(ba->def->at.text, "and_Int64"))
        return false;
    int64_t mk = 0;
    if (!parse_i64_lit(ba->def->operands[1], &mk) || mk != INT64_C(0x0ffffffffffffff8)) return false;
    const IrValue *bits = ba->def->operands[0];
    if (!bits || !bits->def || bits->def->op != IR_BUILTIN_OP ||
        !sv_eq_lit(bits->def->at.text, "castBitPatternFromBridgeObject"))
        return false;
    const IrValue *cur = bits->def->operands[0];
    while (cur && cur->def && cur->def->op == IR_STRUCT_EXTRACT_OP) cur = cur->def->operands[0];
    if (!cur || cur->def || !cur->block) return false;
    if (root_out) *root_out = cur;
    return true;
}

static bool is_array_count_eq_lim(const IrFunc *f, const IrValue *arr_cnt, const IrValue *lim);
static const IrValue *lp_unwrap_int(const IrValue *v);
static bool same_iv_unwrap(const IrValue *v, const IrValue *iv);

static bool same_array_count_load(const IrModule *m, const IrFunc *f,
                                  const IrValue *a, const IrValue *b) {
    const IrValue *ra = NULL, *rb = NULL;
    if (!match_array_count_load_root(a, &ra) || !match_array_count_load_root(b, &rb))
        return false;
    if (ra != rb || !f || !f->blocks.count || ra->block != f->blocks.items[0]) return false;
    const IrFunc *visited[16];
    uint32_t vcount = 0;
    return is_func_readonly_pure(m, f, visited, &vcount, 0);
}

static bool proven_max_uint(const IrValue *v, uint64_t *max_out, int depth) {
    if (!v || depth > 8) return false;
    int64_t lit = 0;
    if (parse_i64_lit(v, &lit) && lit >= 0) {
        *max_out = (uint64_t)lit;
        return true;
    }
    if (!v->def) return false;
    const IrInst *d = v->def;
    if (d->op == IR_STRUCT_EXTRACT_OP && d->operand_count == 1)
        return proven_max_uint(d->operands[0], max_out, depth + 1);
    if (d->op == IR_STRUCT_OP && d->operand_count == 1)
        return proven_max_uint(d->operands[0], max_out, depth + 1);
    if (d->op != IR_BUILTIN_OP) return false;
    StrView t = d->at.text;
    if (d->operand_count == 1) {
        uint64_t width_max = UINT64_MAX;
        if (bi_matches_prefix(t, "zext_Int8_") || bi_matches_prefix(t, "zextOrBitCast_Int8_"))
            width_max = UINT64_C(0xFF);
        else if (bi_matches_prefix(t, "zext_Int16_") || bi_matches_prefix(t, "zextOrBitCast_Int16_"))
            width_max = UINT64_C(0xFFFF);
        else if (bi_matches_prefix(t, "zext_Int32_") || bi_matches_prefix(t, "zextOrBitCast_Int32_"))
            width_max = UINT64_C(0xFFFFFFFF);
        if (width_max != UINT64_MAX) {
            uint64_t inner = 0;
            if (proven_max_uint(d->operands[0], &inner, depth + 1) && inner < width_max)
                *max_out = inner;
            else
                *max_out = width_max;
            return true;
        }
        if (bi_matches_prefix(t, "zext_") || bi_matches_prefix(t, "zextOrBitCast_")) {
            return proven_max_uint(d->operands[0], max_out, depth + 1);
        }
        return false;
    }
    if (d->operand_count == 2) {
        if (bi_matches_prefix(t, "and_")) {
            uint64_t m0 = 0, m1 = 0;
            bool h0 = proven_max_uint(d->operands[0], &m0, depth + 1);
            bool h1 = proven_max_uint(d->operands[1], &m1, depth + 1);
            if (h0 && h1) { *max_out = m0 < m1 ? m0 : m1; return true; }
            if (h0) { *max_out = m0; return true; }
            if (h1) { *max_out = m1; return true; }
            return false;
        }
        if (bi_matches_prefix(t, "lshr_")) {
            int64_t sh = 0;
            if (parse_i64_lit(d->operands[1], &sh) && sh > 0 && sh < 64) {
                uint64_t m0 = 0;
                if (proven_max_uint(d->operands[0], &m0, depth + 1)) {
                    *max_out = m0 >> sh;
                    return true;
                }
            }
        }
    }
    return false;
}

static bool try_unswitch_masked_bce(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    if (is_opt_size(m)) return false;
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    IrBlock *ph = L->preheader;
    if (!ph || !ph->last || ph->last->op != IR_BR_OP) return false;
    if (L->blocks.count > LP_MAX_UNSWITCH_BLK || L->inst_count > LP_MAX_UNSWITCH_INS) return false;
    if (f->block_count + L->blocks.count + 4u >= LP_MAX_BLOCKS) return false;

    IrInst *target_cmp = NULL;
    uint64_t target_max = 0;
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (!is_cloneable_inst(i)) return false;
            if (target_cmp) continue;
            if (i->op == IR_BUILTIN_OP && i->operand_count == 2 && i->result_count == 1 &&
                bi_matches_prefix(i->at.text, "cmp_uge_") &&
                is_val_invariant(L, i->operands[1])) {
                uint64_t mx = 0;
                if (proven_max_uint(i->operands[0], &mx, 0) && mx > 0 && mx < UINT64_MAX &&
                    mx <= UINT64_C(0xFFFF)) {
                    /* Only worth unswitching when feeding a cond_fail or branch. */
                    bool used_by_fail = false;
                    for (uint32_t bj = 0; bj < L->blocks.count && !used_by_fail; bj++) {
                        for (const IrInst *u = L->blocks.items[bj]->first; u; u = u->next) {
                            if ((u->op == IR_COND_FAIL_OP || u->op == IR_COND_BR_OP) &&
                                u->operand_count >= 1 && u->operands[0] == i->results[0]) {
                                used_by_fail = true;
                            }
                        }
                    }
                    if (used_by_fail) {
                        target_cmp = (IrInst *)i;
                        target_max = mx;
                    }
                }
            }
        }
    }
    if (!target_cmp) return false;

    /* Allow exit blocks with block parameters when all outside uses go through
     * exit block params (both original and cloned loops pass matching args!). */
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (is_in_loop(L, bb)) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                IrBlock *db = def_block(i->operands[k]);
                if (db && is_in_loop(L, db)) return false;
            }
        }
    }

    const Ty *cnt_ty = target_cmp->operands[1]->ty;
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!cnt_ty || !i1_ty || cnt_ty->kind != TY_BUILTIN) return false;
    uint32_t bits = 0;
    if (!builtin_int_bits(cnt_ty, &bits)) return false;
    const char *gt_name = sv_eq_lit(cnt_ty->as.builtin, "Word")
        ? "cmp_ugt_Word" : bi_int_name(arena, "cmp_ugt_", bits);

    uint32_t bcap = f->block_count;
    uint32_t vcap = f->value_count;
    uint32_t topo_n = 0;
    IrBlock *const *topo = ir_order(f, arena, &topo_n);
    IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, bcap);
    IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap);
    IrB cb = {.m = m, .f = f, .loc = target_cmp->loc};

    /* Clone loop for FALSE branch (original bounds checks kept verbatim). */
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *orig = L->blocks.items[bi];
        IrBlock *nb = irb_block(&cb);
        bmap[orig->id] = nb;
        for (uint32_t p = 0; p < orig->params.count; p++) {
            IrValue *op = orig->params.items[p];
            if (op->own != IR_NONE) return false;
            vmap[op->id] = irb_param(&cb, nb, op->ty, op->is_addr, op->own);
        }
    }
    for (uint32_t k = 0; k < topo_n; k++) {
        IrBlock *orig = topo[k];
        if (!is_in_loop(L, orig) || orig->id >= bcap || !bmap[orig->id]) continue;
        irb_at(&cb, bmap[orig->id]);
        for (const IrInst *i = orig->first; i; i = i->next) {
            if (!clone_inst(&cb, NULL, i, vmap, vcap, bmap, bcap, arena, vmap))
                return false;
        }
    }

    /* In original (TRUE) loop: cnt > target_max is guaranteed, so idx >= cnt is ALWAYS 0! */
    IrValue *f0 = emit_int_lit_at(&cb, target_cmp, i1_ty, 0);
    replace_single_value(f, arena, target_cmp->results[0], f0);
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        for (IrInst *i = L->blocks.items[bi]->first; i; ) {
            IrInst *next = i->next;
            int64_t cf = 0;
            if (i->op == IR_COND_FAIL_OP && parse_i64_lit(i->operands[0], &cf) && cf == 0)
                detach_and_drop_inst(i);
            i = next;
        }
    }
    /* Also fold any identical masked cmp_uge with same cnt in the TRUE loop. */
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        for (IrInst *i = L->blocks.items[bi]->first; i; ) {
            IrInst *next = i->next;
            if (i != target_cmp && i->op == IR_BUILTIN_OP && i->operand_count == 2 &&
                i->result_count == 1 && bi_matches_prefix(i->at.text, "cmp_uge_") &&
                same_scalar_expr(i->operands[1], target_cmp->operands[1])) {
                uint64_t mx2 = 0;
                if (proven_max_uint(i->operands[0], &mx2, 0) && mx2 <= target_max) {
                    replace_single_value(f, arena, i->results[0], emit_int_lit_at(&cb, i, i1_ty, 0));
                }
            }
            i = next;
        }
    }

    IrValue *mx_v = emit_int_lit_at(&cb, ph->last, cnt_ty, (int64_t)target_max);
    IrValue *guard = emit_bi(&cb, ph->last, gt_name, i1_ty,
                             (IrValue *const[]){target_cmp->operands[1], mx_v}, 2);
    uint32_t nph = ph->last->operand_count;
    IrValue **ph_args = nph ? ONE_NEW_N(arena, IrValue *, nph) : NULL;
    for (uint32_t k = 0; k < nph; k++) ph_args[k] = ph->last->operands[k];
    rewrite_cond_br(ph->last, guard, L->header, ph_args, nph,
                    bmap[L->header->id], ph_args, nph, arena);

    (void)remove_unreachable(m, f, arena);
    return true;
}

/* Unswitch a single-latch `while k < lim` (0 <= k, step == 1) loop that indexes
 * arrays via `base + k` and/or `(base + k) + span` (where `base`, `span`, `lim`,
 * and array counts `cnt[0..3]` are loop-invariant). Emits one preheader check:
 *   base >= 0 && span >= 0 && lim >= 0 &&
 *   !ov(base + lim) && !ov((base + lim) + span) &&
 *   forall c: (base + lim) + span <= cnt[c]
 * and drops all covered bounds & overflow traps from the fast clone. */
static bool lp_parse_nonneg_entry_min(const IrValue *v, int64_t *min_out, int depth);

static bool lp_match_add_pair(const IrValue *v, IrValue **a_out, IrValue **b_out) {
    v = lp_unwrap_int(v);
    if (!v || !v->def) return false;
    if (v->def->op == IR_BUILTIN_OP && v->def->operand_count == 2 &&
        sv_eq_lit(v->def->at.text, "add_Int64")) {
        *a_out = v->def->operands[0];
        *b_out = v->def->operands[1];
        return true;
    }
    if (v->def->op == IR_TUPLE_EXTRACT_OP && v->def->at.index == 0 &&
        v->def->operand_count == 1 && v->def->operands[0] && v->def->operands[0]->def) {
        const IrInst *ov = v->def->operands[0]->def;
        if (ov->op == IR_BUILTIN_OP && ov->operand_count == 3 &&
            sv_eq_lit(ov->at.text, "sadd_with_overflow_Int64")) {
            int64_t cin = 1;
            if (parse_i64_lit(ov->operands[2], &cin) && cin == 0) {
                *a_out = ov->operands[0];
                *b_out = ov->operands[1];
                return true;
            }
        }
    }
    return false;
}

static bool try_unswitch_offset_bce(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    if (is_opt_size(m)) return false;
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    IrBlock *ph = L->preheader;
    if (!ph || !ph->last || ph->last->op != IR_BR_OP) return false;
    if (L->blocks.count < 1u || L->blocks.count > 2u || L->latches.count != 1u) return false;
    if (f->block_count + L->blocks.count + 4u >= LP_MAX_BLOCKS) return false;

    LoopBound lb;
    if (!find_loop_bound(L, &lb)) return false;
    int64_t obce_ic = -1;
    bool obce_nonneg_init = (lb.iv.has_const_init && lb.iv.init_const >= 0) ||
                            (lb.iv.init && lp_parse_nonneg_entry_min(lp_unwrap_int(lb.iv.init), &obce_ic, 0) &&
                             obce_ic >= 0);
    if (!lb.is_signed || !lb.is_up || lb.is_inclusive || lb.iv.step != 1 ||
        lb.iv.bits != 64u || !obce_nonneg_init)
        return false;
    if (!lb.limit || !is_val_invariant(L, lb.limit)) return false;

    IrValue *iv = lb.iv.iv;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i64_ty || !i1_ty) return false;
    IrValue *lim = (lb.limit->ty == i64_ty) ? lb.limit : (IrValue *)lp_unwrap_int(lb.limit);
    if (!lim || lim->ty != i64_ty) return false;

    /* Scan body for cloneability and collect (base, span, counts[]) patterns. */
    IrValue *base = NULL;
    IrValue *span = NULL;
    IrValue *cnts[4] = {0};
    uint32_t ncnts = 0;
    IrInst *drop_cfs[16] = {0};
    uint32_t ndrops = 0;

    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        for (IrInst *i = bb->first; i; i = i->next) {
            if (!is_cloneable_inst(i)) return false;
            if (ir_may_call(i) || ir_may_suspend(i) || ir_may_yield(i)) return false;
            if (i->op != IR_COND_FAIL_OP || i->operand_count != 1) continue;
            const IrValue *cv = i->operands[0];
            if (!cv || !cv->def) continue;
            const IrInst *cd = cv->def;
            if (cd->op == IR_BUILTIN_OP && cd->operand_count == 2 &&
                sv_eq_lit(cd->at.text, "cmp_uge_Int64") &&
                is_val_invariant(L, cd->operands[1])) {
                IrValue *a = NULL, *b = NULL;
                if (!lp_match_add_pair(cd->operands[0], &a, &b))
                    continue;
                /* Match `base + iv` or `(base + iv) + span`. */
                IrValue *m_base = NULL, *m_span = NULL;
                if (same_iv_unwrap(b, iv) && is_val_invariant(L, a)) {
                    m_base = (a->ty == i64_ty) ? a : (IrValue *)lp_unwrap_int(a);
                } else if (same_iv_unwrap(a, iv) && is_val_invariant(L, b)) {
                    m_base = (b->ty == i64_ty) ? b : (IrValue *)lp_unwrap_int(b);
                } else {
                    for (int sw = 0; sw < 2; sw++) {
                        IrValue *inner = sw ? b : a;
                        IrValue *sp = sw ? a : b;
                        if (!is_val_invariant(L, sp)) continue;
                        IrValue *ia = NULL, *ib = NULL;
                        if (!lp_match_add_pair(inner, &ia, &ib))
                            continue;
                        if (same_iv_unwrap(ib, iv) && is_val_invariant(L, ia)) {
                            m_base = (ia->ty == i64_ty) ? ia : (IrValue *)lp_unwrap_int(ia);
                            m_span = (sp->ty == i64_ty) ? sp : (IrValue *)lp_unwrap_int(sp);
                            break;
                        }
                        if (same_iv_unwrap(ia, iv) && is_val_invariant(L, ib)) {
                            m_base = (ib->ty == i64_ty) ? ib : (IrValue *)lp_unwrap_int(ib);
                            m_span = (sp->ty == i64_ty) ? sp : (IrValue *)lp_unwrap_int(sp);
                            break;
                        }
                    }
                }
                if (!m_base || m_base->ty != i64_ty) continue;
                if (m_span && m_span->ty != i64_ty) continue;
                if (!base) base = m_base;
                else if (base != m_base) continue;
                if (m_span) {
                    if (!span) span = m_span;
                    else if (span != m_span) continue;
                }
                bool dup = false;
                for (uint32_t c = 0; c < ncnts; c++) if (cnts[c] == cd->operands[1]) dup = true;
                if (!dup) {
                    if (ncnts >= 4u) return false;
                    cnts[ncnts++] = cd->operands[1];
                }
                if (ndrops < 16u) drop_cfs[ndrops++] = i;
            }
        }
    }
    if (!base || !ncnts || !ndrops) return false;

    /* Also collect matching sadd_with_overflow(base, iv, 0) and sadd_with_overflow(base+iv, span, 0). */
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        for (IrInst *i = bb->first; i; i = i->next) {
            if (i->op != IR_COND_FAIL_OP || i->operand_count != 1) continue;
            const IrValue *cv = i->operands[0];
            if (!cv || !cv->def || cv->def->op != IR_TUPLE_EXTRACT_OP || cv->def->at.index != 1)
                continue;
            const IrInst *ov = cv->def->operands[0]->def;
            if (!ov || ov->op != IR_BUILTIN_OP || ov->operand_count != 3 ||
                !sv_eq_lit(ov->at.text, "sadd_with_overflow_Int64"))
                continue;
            int64_t cin = 1;
            if (!parse_i64_lit(ov->operands[2], &cin) || cin != 0) continue;
            IrValue *oa = ov->operands[0], *ob = ov->operands[1];
            IrValue *uoa = (oa->ty == i64_ty) ? oa : (IrValue *)lp_unwrap_int(oa);
            IrValue *uob = (ob->ty == i64_ty) ? ob : (IrValue *)lp_unwrap_int(ob);
            bool ok_ov = ((uoa == base && same_iv_unwrap(ob, iv)) ||
                          (uob == base && same_iv_unwrap(oa, iv)));
            if (!ok_ov && span) {
                for (int sw = 0; sw < 2 && !ok_ov; sw++) {
                    IrValue *sp = sw ? oa : ob;
                    IrValue *in = sw ? ob : oa;
                    IrValue *usp = (sp->ty == i64_ty) ? sp : (IrValue *)lp_unwrap_int(sp);
                    if (usp != span) continue;
                    IrValue *ia = NULL, *ib = NULL;
                    if (!lp_match_add_pair(in, &ia, &ib)) continue;
                    IrValue *uia = (ia->ty == i64_ty) ? ia : (IrValue *)lp_unwrap_int(ia);
                    IrValue *uib = (ib->ty == i64_ty) ? ib : (IrValue *)lp_unwrap_int(ib);
                    if ((uia == base && same_iv_unwrap(ib, iv)) ||
                        (uib == base && same_iv_unwrap(ia, iv)))
                        ok_ov = true;
                }
            }
            if (ok_ov && ndrops < 16u) drop_cfs[ndrops++] = i;
        }
    }

    /* Require no value defined inside L is used outside L except through exit block params. */
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (is_in_loop(L, bb)) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                IrBlock *db = def_block(i->operands[k]);
                if (db && is_in_loop(L, db)) return false;
            }
        }
    }

    uint32_t bcap = f->block_count;
    uint32_t vcap = f->value_count;
    uint32_t topo_n = 0;
    IrBlock *const *topo = ir_order(f, arena, &topo_n);
    IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, bcap);
    IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap);
    IrB cb = {.m = m, .f = f, .loc = ph->last->loc};

    /* Clone loop for FALSE branch (all traps preserved verbatim). */
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *orig = L->blocks.items[bi];
        IrBlock *nb = irb_block(&cb);
        bmap[orig->id] = nb;
        for (uint32_t p = 0; p < orig->params.count; p++) {
            IrValue *op = orig->params.items[p];
            if (op->own != IR_NONE) return false;
            vmap[op->id] = irb_param(&cb, nb, op->ty, op->is_addr, op->own);
        }
    }
    for (uint32_t k = 0; k < topo_n; k++) {
        IrBlock *orig = topo[k];
        if (!is_in_loop(L, orig) || orig->id >= bcap || !bmap[orig->id]) continue;
        irb_at(&cb, bmap[orig->id]);
        for (const IrInst *i = orig->first; i; i = i->next) {
            if (!clone_inst(&cb, NULL, i, vmap, vcap, bmap, bcap, arena, vmap))
                return false;
        }
    }

    /* Drop covered cond_fails (and now-dead comparisons) in the original TRUE loop. */
    for (uint32_t d = 0; d < ndrops; d++) {
        IrInst *cf = drop_cfs[d];
        if (!cf || !cf->block) continue;
        IrInst *op_def = (cf->operand_count == 1 && cf->operands[0]->def)
            ? cf->operands[0]->def : NULL;
        detach_and_drop_inst(cf);
        if (op_def && op_def->block && op_def->result_count == 1 && op_def->results[0]->uses == 0)
            detach_and_drop_inst(op_def);
    }

    /* Build preheader guard:
     *   base >= 0 && lim >= 0 && !ov(base + lim) && [span >= 0 && !ov(end + span)] && end <= cnt[c] */
    TyElem ov_elems[2] = {{.type = i64_ty}, {.type = i1_ty}};
    const Ty *ov_tup_ty = ty_tuple(m->cx, ov_elems, 2);
    IrValue *zero = emit_int_lit_at(&cb, ph->last, i64_ty, 0);
    IrValue *z1 = emit_int_lit_at(&cb, ph->last, i1_ty, 0);
    IrValue *g = emit_bi(&cb, ph->last, "cmp_sge_Int64", i1_ty, (IrValue *const[]){base, zero}, 2);
    IrValue *lim_ok = emit_bi(&cb, ph->last, "cmp_sge_Int64", i1_ty, (IrValue *const[]){lim, zero}, 2);
    g = emit_bi(&cb, ph->last, "and_Int1", i1_ty, (IrValue *const[]){g, lim_ok}, 2);
    IrValue *s1 = emit_bi(&cb, ph->last, "sadd_with_overflow_Int64", ov_tup_ty,
                          (IrValue *const[]){base, lim, z1}, 3);
    IrValue *end = ir_insert_before(ph->last, IR_TUPLE_EXTRACT_OP, &s1, 1,
                                    &(IrAttrs){.index = 0}, NULL, 0)->results[0];
    IrValue *ov1 = ir_insert_before(ph->last, IR_TUPLE_EXTRACT_OP, &s1, 1,
                                    &(IrAttrs){.index = 1}, NULL, 0)->results[0];
    IrValue *no_ov1 = emit_bi(&cb, ph->last, "xor_Int1", i1_ty,
                              (IrValue *const[]){ov1, emit_int_lit_at(&cb, ph->last, i1_ty, 1)}, 2);
    g = emit_bi(&cb, ph->last, "and_Int1", i1_ty, (IrValue *const[]){g, no_ov1}, 2);
    if (span) {
        IrValue *sp_ok = emit_bi(&cb, ph->last, "cmp_sge_Int64", i1_ty, (IrValue *const[]){span, zero}, 2);
        g = emit_bi(&cb, ph->last, "and_Int1", i1_ty, (IrValue *const[]){g, sp_ok}, 2);
        IrValue *s2 = emit_bi(&cb, ph->last, "sadd_with_overflow_Int64", ov_tup_ty,
                              (IrValue *const[]){end, span, z1}, 3);
        end = ir_insert_before(ph->last, IR_TUPLE_EXTRACT_OP, &s2, 1,
                               &(IrAttrs){.index = 0}, NULL, 0)->results[0];
        IrValue *ov2 = ir_insert_before(ph->last, IR_TUPLE_EXTRACT_OP, &s2, 1,
                                        &(IrAttrs){.index = 1}, NULL, 0)->results[0];
        IrValue *no_ov2 = emit_bi(&cb, ph->last, "xor_Int1", i1_ty,
                                  (IrValue *const[]){ov2, emit_int_lit_at(&cb, ph->last, i1_ty, 1)}, 2);
        g = emit_bi(&cb, ph->last, "and_Int1", i1_ty, (IrValue *const[]){g, no_ov2}, 2);
    }
    for (uint32_t c = 0; c < ncnts; c++) {
        IrValue *le = emit_bi(&cb, ph->last, "cmp_sle_Int64", i1_ty, (IrValue *const[]){end, cnts[c]}, 2);
        g = emit_bi(&cb, ph->last, "and_Int1", i1_ty, (IrValue *const[]){g, le}, 2);
    }

    uint32_t nph = ph->last->operand_count;
    IrValue **ph_args = nph ? ONE_NEW_N(arena, IrValue *, nph) : NULL;
    for (uint32_t k = 0; k < nph; k++) ph_args[k] = ph->last->operands[k];
    rewrite_cond_br(ph->last, g, L->header, ph_args, nph,
                    bmap[L->header->id], ph_args, nph, arena);

    (void)remove_unreachable(m, f, arena);
    return true;
}

typedef struct LpAffineOff {
    bool has_const_stride;
    int64_t const_stride;
    IrValue *stride_val;
    bool has_bias;
    bool bias_neg;
    bool bias_is_scaled;
    bool has_const_bias;
    int64_t const_bias;
    IrValue *bias_val;
} LpAffineOff;

static bool lp_match_iv_plus_inv(const NatLoop *L, const IrValue *v, const IrValue *iv,
                                 bool *has_bias_out, bool *neg_out,
                                 bool *has_const_out, int64_t *cb_out, IrValue **bv_out) {
    if (is_extract_of(v, iv)) {
        *has_bias_out = false;
        *neg_out = false;
        *has_const_out = false;
        *cb_out = 0;
        *bv_out = NULL;
        return true;
    }
    if (!v || !v->def || v->def->op != IR_BUILTIN_OP || v->def->operand_count != 2) return false;
    IrBuiltin id = ir_find_builtin(v->def->at.text);
    if (id != IR_BI_ADD && id != IR_BI_SUB) return false;
    IrValue *op0 = v->def->operands[0], *op1 = v->def->operands[1];
    IrValue *b = NULL;
    bool neg = false;
    if (is_extract_of(op0, iv) && is_val_invariant_or_lit(L, op1) && op1->own == IR_NONE) {
        b = op1; neg = (id == IR_BI_SUB);
    } else if (id == IR_BI_ADD && is_extract_of(op1, iv) &&
               is_val_invariant_or_lit(L, op0) && op0->own == IR_NONE) {
        b = op0; neg = false;
    } else {
        return false;
    }
    int64_t cb = 0;
    *has_bias_out = true;
    *neg_out = neg;
    *has_const_out = parse_i64_lit(b, &cb);
    *cb_out = cb;
    *bv_out = b;
    return true;
}

static bool lp_match_scaled_iv(const NatLoop *L, const IrValue *v, const IrValue *iv,
                               LpAffineOff *out) {
    memset(out, 0, sizeof *out);
    if (!v || !v->def || v->def->op != IR_BUILTIN_OP || v->def->operand_count != 2) return false;
    IrBuiltin id = ir_find_builtin(v->def->at.text);
    IrValue *op0 = v->def->operands[0], *op1 = v->def->operands[1];
    if (id == IR_BI_MUL) {
        for (int side = 0; side < 2; side++) {
            IrValue *x = side ? op1 : op0;
            IrValue *s = side ? op0 : op1;
            if (!is_val_invariant_or_lit(L, s) || s->own != IR_NONE) continue;
            bool hb = false, hn = false, hc = false;
            int64_t cb = 0;
            IrValue *bv = NULL;
            if (!lp_match_iv_plus_inv(L, x, iv, &hb, &hn, &hc, &cb, &bv)) continue;
            int64_t cs = 0;
            out->has_const_stride = parse_i64_lit(s, &cs);
            out->const_stride = cs;
            out->stride_val = s;
            out->has_bias = hb;
            out->bias_neg = hn;
            out->bias_is_scaled = hb;
            out->has_const_bias = hc;
            out->const_bias = cb;
            out->bias_val = bv;
            return true;
        }
        return false;
    }
    if (id == IR_BI_SHL) {
        int64_t sh = 0;
        if (!parse_i64_lit(op1, &sh) || sh < 0 || sh >= 62) return false;
        bool hb = false, hn = false, hc = false;
        int64_t cb = 0;
        IrValue *bv = NULL;
        if (!lp_match_iv_plus_inv(L, op0, iv, &hb, &hn, &hc, &cb, &bv)) return false;
        out->has_const_stride = true;
        out->const_stride = INT64_C(1) << sh;
        out->stride_val = NULL;
        out->has_bias = hb;
        out->bias_neg = hn;
        out->bias_is_scaled = hb;
        out->has_const_bias = hc;
        out->const_bias = cb;
        out->bias_val = bv;
        return true;
    }
    return false;
}

static bool lp_match_affine_off(const NatLoop *L, const IrValue *off, const IrValue *iv,
                                LpAffineOff *out) {
    if (lp_match_scaled_iv(L, off, iv, out)) return true;
    if (!off || !off->def || off->def->op != IR_BUILTIN_OP || off->def->operand_count != 2)
        return false;
    IrBuiltin id = ir_find_builtin(off->def->at.text);
    if (id != IR_BI_ADD && id != IR_BI_SUB) return false;
    IrValue *op0 = off->def->operands[0], *op1 = off->def->operands[1];
    LpAffineOff inner;
    IrValue *b = NULL;
    bool neg = false;
    if (lp_match_scaled_iv(L, op0, iv, &inner) && !inner.has_bias &&
        is_val_invariant_or_lit(L, op1) && op1->own == IR_NONE) {
        b = op1; neg = (id == IR_BI_SUB);
    } else if (id == IR_BI_ADD && lp_match_scaled_iv(L, op1, iv, &inner) && !inner.has_bias &&
               is_val_invariant_or_lit(L, op0) && op0->own == IR_NONE) {
        b = op0; neg = false;
    } else {
        return false;
    }
    int64_t cb = 0;
    inner.has_bias = true;
    inner.bias_neg = neg;
    inner.bias_is_scaled = false;
    inner.has_const_bias = parse_i64_lit(b, &cb);
    inner.const_bias = cb;
    inner.bias_val = b;
    *out = inner;
    return true;
}

static IrValue *lp_materialize_inv(IrB *b, const NatLoop *L, IrInst *before,
                                   const Ty *ty, IrValue *v, bool is_const, int64_t cval) {
    if (is_const) return emit_int_lit_at(b, before, ty, cval);
    if (v && v->def && is_in_loop(L, v->def->block) && v->def->op == IR_INTEGER_LITERAL_OP) {
        int64_t lit = 0;
        if (parse_i64_lit(v, &lit)) return emit_int_lit_at(b, before, ty, lit);
    }
    return v;
}

static bool lp_ov_elim_proven_safe(const NatLoop *L, const LoopBound *lb,
                                   IrBuiltin id, const IrInst *ov_inst, int64_t k) {
    if (k <= 0) return false;
    int64_t smax = (lb->iv.bits >= 64) ? INT64_MAX : ((INT64_C(1) << (lb->iv.bits - 1u)) - 1);
    int64_t smin = (lb->iv.bits >= 64) ? INT64_MIN : -(INT64_C(1) << (lb->iv.bits - 1u));
    uint64_t umax = bit_mask_for_width(lb->iv.bits);

    if (id == IR_BI_SADD_O && lb->is_signed && lb->is_up && lb->iv.step > 0) {
        if (k > smax) return false;
        if (!lb->is_inclusive) {
            if (k == 1) return true;
            int64_t max_lim = smax - (k - 1);
            if (lb->has_const_limit && lb->limit_const <= max_lim) return true;
            uint64_t mx = 0;
            if (k <= lb->iv.step && proven_max_uint(lb->limit, &mx, 0) &&
                mx <= (uint64_t)max_lim)
                return true;
            /* If the loop already guards sadd_o(iv, step) earlier in the same block,
             * any 0 < k <= step cannot overflow either. */
            if (k <= lb->iv.step && ov_inst && ov_inst->block) {
                for (const IrInst *p = ov_inst->block->first; p && p != ov_inst; p = p->next) {
                    if (p->op == IR_BUILTIN_OP && p->operand_count == 3 &&
                        ir_find_builtin(p->at.text) == IR_BI_SADD_O &&
                        is_extract_of(p->operands[0], lb->iv.iv)) {
                        int64_t pk = 0;
                        if (parse_i64_lit(p->operands[1], &pk) && pk >= k) {
                            /* Confirm its overflow flag is checked by a cond_fail before ov_inst. */
                            for (const IrInst *cf = p->next; cf && cf != ov_inst; cf = cf->next) {
                                if (cf->op == IR_COND_FAIL_OP && cf->operand_count == 1 &&
                                    cf->operands[0]->def &&
                                    cf->operands[0]->def->op == IR_TUPLE_EXTRACT_OP &&
                                    cf->operands[0]->def->at.index == 1 &&
                                    cf->operands[0]->def->operands[0] == p->results[0]) {
                                    return true;
                                }
                            }
                        }
                    }
                }
            }
            return false;
        } else {
            if (k > smax) return false;
            int64_t max_lim = smax - k;
            if (lb->has_const_limit && lb->limit_const < smax && lb->limit_const <= max_lim)
                return true;
            uint64_t mx = 0;
            if (proven_max_uint(lb->limit, &mx, 0) && mx < (uint64_t)smax &&
                mx <= (uint64_t)max_lim)
                return true;
            return false;
        }
    }
    if (id == IR_BI_SSUB_O && lb->is_signed && !lb->is_up && lb->iv.step < 0) {
        if (k > smax) return false;
        if (!lb->is_inclusive) {
            if (k == 1) return true;
            if (lb->has_const_limit && lb->limit_const >= smin + (k - 1)) return true;
            return false;
        } else {
            if (lb->has_const_limit && lb->limit_const > smin && lb->limit_const >= smin + k)
                return true;
            return false;
        }
    }
    if (id == IR_BI_UADD_O && !lb->is_signed && lb->is_up && lb->iv.step > 0) {
        uint64_t uk = (uint64_t)k;
        if (uk > umax) return false;
        if (!lb->is_inclusive) {
            if (uk == 1u) return true;
            if (lb->has_const_limit && (uint64_t)lb->limit_const <= umax - (uk - 1u)) return true;
            return false;
        } else {
            if (lb->has_const_limit && (uint64_t)lb->limit_const <= umax - uk) return true;
            return false;
        }
    }
    (void)L;
    return false;
}

static bool lp_preheader_proves_entry(const IrFunc *f, const NatLoop *L,
                                      const LoopBound *lb, bool strict) {
    if (lb->iv.has_const_init && lb->has_const_limit) {
        if (lb->is_signed) {
            if (lb->is_up) return strict ? (lb->iv.init_const < lb->limit_const) : (lb->iv.init_const <= lb->limit_const);
            else return strict ? (lb->iv.init_const > lb->limit_const) : (lb->iv.init_const >= lb->limit_const);
        } else {
            uint64_t a = (uint64_t)lb->iv.init_const, b = (uint64_t)lb->limit_const;
            if (lb->is_up) return strict ? (a < b) : (a <= b);
            else return strict ? (a > b) : (a >= b);
        }
    }
    IrBlock *ph = L->preheader;
    if (!ph || !ph->preds.count) return false;
    (void)f;
    for (uint32_t p = 0; p < ph->preds.count; p++) {
        IrBlock *pb = ph->preds.items[p];
        if (!pb || !pb->last || pb->last->op != IR_COND_BR_OP) return false;
        IrInst *pt = pb->last;
        if (pt->at.succs[0].block != ph || pt->at.succs[1].block == ph) return false;
        const IrValue *cond = pt->operands[0];
        if (!cond || !cond->def || cond->def->op != IR_BUILTIN_OP || cond->def->operand_count != 2)
            return false;
        StrView ct = cond->def->at.text;
        const IrValue *c0 = cond->def->operands[0], *c1 = cond->def->operands[1];
        bool ok_pred = false;
        if (lb->is_signed && lb->is_up &&
            (bi_matches_prefix(ct, "cmp_slt_") || (!strict && bi_matches_prefix(ct, "cmp_sle_"))))
            ok_pred = true;
        else if (lb->is_signed && !lb->is_up &&
                 (bi_matches_prefix(ct, "cmp_sgt_") || (!strict && bi_matches_prefix(ct, "cmp_sge_"))))
            ok_pred = true;
        else if (!lb->is_signed && lb->is_up &&
                 (bi_matches_prefix(ct, "cmp_ult_") || (!strict && bi_matches_prefix(ct, "cmp_ule_"))))
            ok_pred = true;
        if (!ok_pred) return false;
        if (!same_scalar_expr(c0, lb->iv.init) || !same_scalar_expr(c1, lb->limit)) return false;
    }
    return true;
}

static bool lp_ptr_eq_nowrap(const LoopBound *lb, int64_t stride) {
    if (stride == 0) return false;
    uint64_t ustr = stride < 0 ? (0u - (uint64_t)stride) : (uint64_t)stride;
    uint32_t ctz = (uint32_t)__builtin_ctzll(ustr);
    if (ctz == 0) return true; /* odd stride is bijective mod 2^64 */
    uint64_t max_span = (UINT64_C(1) << (64u - ctz));
    if (lb->iv.has_const_init && lb->has_const_limit) {
        if (lb->is_signed) {
            if (lb->is_up && lb->iv.init_const <= lb->limit_const) {
                uint64_t span = (uint64_t)lb->limit_const - (uint64_t)lb->iv.init_const;
                return span < max_span;
            }
            if (!lb->is_up && lb->iv.init_const >= lb->limit_const) {
                uint64_t span = (uint64_t)lb->iv.init_const - (uint64_t)lb->limit_const;
                return span < max_span;
            }
        } else if (lb->is_up && (uint64_t)lb->iv.init_const <= (uint64_t)lb->limit_const) {
            uint64_t span = (uint64_t)lb->limit_const - (uint64_t)lb->iv.init_const;
            return span < max_span;
        }
    }
    uint64_t mx = 0;
    if (lb->is_up && lb->iv.has_const_init && lb->iv.init_const >= 0 &&
        proven_max_uint(lb->limit, &mx, 0) && mx < max_span) {
        return true;
    }
    return false;
}

static bool lp_val_only_used_by_inst(const IrFunc *f, const IrValue *v, const IrInst *only) {
    if (!v || !only) return false;
    uint32_t total = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                if (i->operands[k] == v) {
                    if (i != only) return false;
                    total++;
                }
            }
        }
    }
    return total == 1u;
}

static bool reduce_pointer_iv(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena,
                              LoopBound lb, IrValue *step);

/* A loop-invariant increment need not have a known direction or trip
 * count to reduce its affine addresses. Keep the integer recurrence,
 * including its overflow checks, and advance the pointers modulo a word.
 * Do not use a pointer comparison as an exit test for a dynamic stride. */
static bool reduce_dynamic_step(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    IrBlock *h = L->header, *pre = L->preheader;
    if (!pre || !pre->last || pre->last->op != IR_BR_OP || !h->params.count ||
        pre->last->at.succs[0].block != h || L->blocks.count != 1 ||
        is_opt_size(m) || keep_debug_scopes(m)) return false;
    IrInst *t = h->last;
    if (!t || t->op != IR_COND_BR_OP) return false;
    unsigned back = t->at.succs[0].block == h ? 0 : 1;
    if (t->at.succs[back].block != h || t->at.succs[1 - back].block == h) return false;
    IrInst *addr = h->first;
    while (addr != t && addr->op != IR_INDEX_RAW_POINTER_OP) addr = addr->next;
    if (addr == t) return false;

    for (uint32_t k = 0; k < h->params.count; ++k) {
        IrValue *iv = h->params.items[k], *next = t->operands[t->at.succs[back].first + k];
        IrValue *x, *y;
        if (iv->is_addr || !is_builtin_ty(iv->ty, "Int64") || !lp_match_add_pair(next, &x, &y))
            continue;
        IrValue *step = x == iv ? y : y == iv ? x : NULL;
        int64_t amount;
        if (!step || step->ty != iv->ty || !is_val_invariant(L, step) || parse_i64_lit(step, &amount))
            continue;
        LoopBound lb = {.iv = {.iv = iv, .init = pre->last->operands[k], .next_val = next, .bits = 64}};
        if (reduce_pointer_iv(m, f, L, arena, lb, step)) return true;
    }
    return false;
}

static bool indvar_simplify_loop(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    LoopBound lb;
    if (!find_loop_bound(L, &lb)) return reduce_dynamic_step(m, f, L, arena);
    bool any = false;
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    IrB b = {.m = m, .f = f, .loc = L->header->first->loc};

    /* 1. Theorem-backed overflow check removal:
     *    - Signed up-count under `<`: k == 1, or k <= step with safe limit / guard, or const limit
     *    - Signed up-count under `<=`: limit < SMAX and limit <= SMAX - k
     *    - Signed down-count under `>` / `>=`: ssub_o(iv, k) within [SMIN, ...]
     *    - Unsigned up-count under `<` / `<=`: uadd_o(iv, k) within [0, UMAX] */
    /* Check if this is a 1-block bottom-tested (rotated) do-while loop whose
     * preheader is strictly guarded by `cmp_slt(init, limit)`. */
    bool rot_1blk_guarded = false;
    if (L->blocks.count == 1u && L->latches.count == 1u &&
        L->latches.items[0] == L->header &&
        L->header->last && L->header->last->op == IR_COND_BR_OP &&
        L->preheader && L->preheader->preds.count == 1u) {
        IrBlock *ph = L->preheader;
        IrBlock *gp = ph->preds.items[0];
        if (gp && gp->last && gp->last->op == IR_COND_BR_OP &&
            gp->last->at.succ_count == 2u) {
            bool on_t = (gp->last->at.succs[0].block == ph);
            bool on_f = (gp->last->at.succs[1].block == ph);
            const IrValue *gc = gp->last->operands[0];
            if (on_t != on_f && gc && gc->def && gc->def->op == IR_BUILTIN_OP &&
                gc->def->operand_count == 2u) {
                bool is_slt_g = on_t && bi_matches_prefix(gc->def->at.text, "cmp_slt_");
                bool is_sge_g = on_f && bi_matches_prefix(gc->def->at.text, "cmp_sge_");
                int64_t gl = 0;
                if ((is_slt_g || is_sge_g) &&
                    same_scalar_expr(gc->def->operands[1], lb.limit) &&
                    (same_scalar_expr(gc->def->operands[0], lb.iv.init) ||
                     (lb.iv.has_const_init &&
                      parse_i64_lit(unwrap_single_field_struct(gc->def->operands[0]), &gl) &&
                      gl == lb.iv.init_const))) {
                    rot_1blk_guarded = true;
                }
            }
        }
    }

    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        if (bb == L->header && L->header->last->op == IR_COND_BR_OP && !rot_1blk_guarded) continue;
        for (IrInst *i = bb->first; i; i = i->next) {
            if (i->op == IR_BUILTIN_OP && i->operand_count == 3) {
                IrBuiltin id = ir_find_builtin(i->at.text);
                int64_t k = 0;
                if ((id == IR_BI_SADD_O || id == IR_BI_UADD_O || id == IR_BI_SSUB_O) &&
                    is_extract_of(i->operands[0], lb.iv.iv) &&
                    parse_i64_lit(i->operands[1], &k) &&
                    lp_ov_elim_proven_safe(L, &lb, id, i, k)) {
                    const Ty *ov_elem_ty = i->operands[0]->ty;
                    const char *wrap_stem = (id == IR_BI_SSUB_O) ? "sub_" : "add_";
                    IrValue *ov = i->results[0];
                    IrValue *wrapv = NULL, *zero1 = NULL;
                    for (uint32_t bj = 0; bj < L->blocks.count; bj++) {
                        for (IrInst *u = L->blocks.items[bj]->first; u; u = u->next) {
                            if (u->op == IR_TUPLE_EXTRACT_OP && u->operands[0] == ov) {
                                if (u->at.index == 0) {
                                    if (!wrapv) {
                                        IrValue *ops[2] = {i->operands[0], i->operands[1]};
                                        wrapv = emit_bi(&b, i, bi_int_name(arena, wrap_stem, lb.iv.bits), ov_elem_ty, ops, 2);
                                    }
                                    replace_single_value(f, arena, u->results[0], wrapv);
                                    any = true;
                                } else if (u->at.index == 1) {
                                    if (!zero1) zero1 = emit_int_lit_at(&b, i, i1_ty, 0);
                                    replace_single_value(f, arena, u->results[0], zero1);
                                    any = true;
                                }
                            }
                        }
                    }
                }
            }
            /* 2. Range-proven bounds check removal:
             *    If init >= 0 (const) and signed iv < limit, then cmp_ult(iv, limit) is 1
             *    and cmp_uge(iv, limit) is 0 and cmp_slt(iv, 0) is 0! */
            if (lb.is_signed && lb.is_up && !lb.is_inclusive && lb.iv.step == 1 &&
                i->op == IR_BUILTIN_OP && i->operand_count == 2 &&
                lb.iv.has_const_init && lb.iv.init_const >= 0) {
                StrView ct = i->at.text;
                int64_t zero_c = 0;
                if (bi_matches_prefix(ct, "cmp_slt_") && same_iv_unwrap(i->operands[0], lb.iv.iv) &&
                    parse_i64_lit(i->operands[1], &zero_c) && zero_c == 0) {
                    IrValue *f0 = emit_int_lit_at(&b, i, i1_ty, 0);
                    replace_single_value(f, arena, i->results[0], f0);
                    any = true;
                } else if (bi_matches_prefix(ct, "cmp_uge_") && same_iv_unwrap(i->operands[0], lb.iv.iv) &&
                           (same_scalar_expr(i->operands[1], lb.limit) ||
                            (is_guaranteed_readonly_loop(L) &&
                             same_array_count_load(m, f, i->operands[1], lb.limit)) ||
                            is_array_count_eq_lim(f, i->operands[1], lb.limit))) {
                    IrValue *f0 = emit_int_lit_at(&b, i, i1_ty, 0);
                    replace_single_value(f, arena, i->results[0], f0);
                    any = true;
                } else if (bi_matches_prefix(ct, "cmp_ult_") && same_iv_unwrap(i->operands[0], lb.iv.iv) &&
                           (same_scalar_expr(i->operands[1], lb.limit) ||
                            (is_guaranteed_readonly_loop(L) &&
                             same_array_count_load(m, f, i->operands[1], lb.limit)) ||
                            is_array_count_eq_lim(f, i->operands[1], lb.limit))) {
                    IrValue *t1 = emit_int_lit_at(&b, i, i1_ty, 1);
                    replace_single_value(f, arena, i->results[0], t1);
                    any = true;
                } else if ((bi_matches_prefix(ct, "cmp_uge_") || bi_matches_prefix(ct, "cmp_ult_")) &&
                           same_iv_unwrap(i->operands[0], lb.iv.iv) &&
                           is_guaranteed_readonly_loop(L)) {
                    const IrValue *lim_u = lp_unwrap_int(lb.limit);
                    const IrValue *cnt_u = lp_unwrap_int(i->operands[1]);
                    if (lim_u && !lim_u->def && lim_u->block && !is_in_loop(L, lim_u->block) &&
                        lim_u->block->preds.count > 0 && lim_u->block->preds.count <= 4u &&
                        lim_u->block->last && lim_u->block->last->op == IR_COND_BR_OP &&
                        lim_u->block->last->at.succ_count == 2u) {
                        IrDom *dom = ir_dom(f, arena);
                        IrBlock *jb = lim_u->block;
                        IrValue *jc = jb->last->operands[0];
                        IrBlock *jt = jb->last->at.succs[0].block;
                        IrBlock *jf = jb->last->at.succs[1].block;
                        int want_t = -1;
                        if (dom && ir_dominates(dom, jb, bb) && jt != jf && jt != jb && jf != jb) {
                            if (ir_dominates(dom, jt, bb)) want_t = 1;
                            else if (ir_dominates(dom, jf, bb)) want_t = 0;
                        }
                        if (want_t >= 0) {
                            bool all_ok = true;
                            for (uint32_t pi = 0; pi < jb->preds.count && all_ok; pi++) {
                                IrBlock *pb = jb->preds.items[pi];
                                if (!pb || !pb->last) { all_ok = false; break; }
                                for (uint32_t s = 0; s < pb->last->at.succ_count && all_ok; s++) {
                                    if (pb->last->at.succs[s].block != jb) continue;
                                    if (lim_u->index >= pb->last->at.succs[s].count) { all_ok = false; break; }
                                    const IrValue *ag = lp_unwrap_int(
                                        pb->last->operands[pb->last->at.succs[s].first + lim_u->index]);
                                    if (ag == cnt_u || same_scalar_expr(ag, cnt_u) ||
                                        same_array_count_load(m, f, ag, cnt_u))
                                        continue;
                                    /* Check if pb->jb is only reachable under the opposite jc polarity. */
                                    bool dead_edge = false;
                                    const IrBlock *cur_b = jb, *prev_b = pb;
                                    for (uint32_t d = 0; d < 4u && prev_b && !dead_edge; d++) {
                                        const IrInst *pt = prev_b->last;
                                        if (pt && pt->op == IR_COND_BR_OP && pt->at.succ_count == 2u &&
                                            pt->operands[0] == jc) {
                                            bool on_t = (pt->at.succs[0].block == cur_b);
                                            bool on_f = (pt->at.succs[1].block == cur_b);
                                            if (on_t != on_f && (on_t ? 1 : 0) != want_t)
                                                dead_edge = true;
                                        }
                                        if (prev_b->preds.count != 1u) break;
                                        cur_b = prev_b;
                                        prev_b = prev_b->preds.items[0];
                                    }
                                    if (!dead_edge) all_ok = false;
                                }
                            }
                            if (all_ok) {
                                bool is_ult = bi_matches_prefix(ct, "cmp_ult_");
                                IrValue *lv = emit_int_lit_at(&b, i, i1_ty, is_ult ? 1 : 0);
                                replace_single_value(f, arena, i->results[0], lv);
                                any = true;
                            }
                        }
                    }
                }
            }
            /* 2b. Monotonic-lag subtraction `ssub_with_overflow(iv, last, 0)` where
             *     0 <= init <= last <= iv < limit: result is in [0, iv] so cannot overflow. */
            if (lb.is_signed && lb.is_up && !lb.is_inclusive && lb.iv.step == 1 &&
                lb.iv.has_const_init && lb.iv.init_const >= 0 &&
                i->op == IR_BUILTIN_OP && i->operand_count == 3 &&
                sv_eq_lit(i->at.text, "ssub_with_overflow_Int64") &&
                same_iv_unwrap(i->operands[0], lb.iv.iv)) {
                int64_t cin = 1;
                const IrValue *lag = lp_unwrap_int(i->operands[1]);
                if (parse_i64_lit(i->operands[2], &cin) && cin == 0 &&
                    lag && !lag->def && lag->block == L->header &&
                    lag->index < L->header->params.count) {
                    bool lag_ok = true;
                    bool saw_e = false, saw_b = false;
                    uint32_t lidx = lag->index;
                    for (uint32_t e = 0; e < L->header->preds.count && lag_ok; e++) {
                        IrBlock *pr = L->header->preds.items[e];
                        if (!pr || !pr->last) { lag_ok = false; break; }
                        for (uint32_t s = 0; s < pr->last->at.succ_count && lag_ok; s++) {
                            if (pr->last->at.succs[s].block != L->header ||
                                lidx >= pr->last->at.succs[s].count)
                                continue;
                            const IrValue *ag = lp_unwrap_int(
                                pr->last->operands[pr->last->at.succs[s].first + lidx]);
                            if (!is_in_loop(L, pr)) {
                                int64_t lv = 0;
                                if (!parse_i64_lit(ag, &lv) || lv < 0 || lv > lb.iv.init_const) lag_ok = false;
                                saw_e = true;
                            } else {
                                if (ag == lag || same_iv_unwrap(ag, lb.iv.iv)) {
                                    saw_b = true;
                                } else {
                                    lag_ok = false;
                                }
                            }
                        }
                    }
                    if (lag_ok && saw_e && saw_b) {
                        IrValue *ov = i->results[0];
                        IrValue *zero1 = NULL;
                        for (uint32_t bj = 0; bj < L->blocks.count; bj++) {
                            for (IrInst *u = L->blocks.items[bj]->first; u; u = u->next) {
                                if (u->op == IR_TUPLE_EXTRACT_OP && u->operands[0] == ov &&
                                    u->at.index == 1) {
                                    if (!zero1) zero1 = emit_int_lit_at(&b, i, i1_ty, 0);
                                    replace_single_value(f, arena, u->results[0], zero1);
                                    any = true;
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    /* 3. Drop any cond_fail(0) exposed inside the loop. */
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        for (IrInst *i = L->blocks.items[bi]->first; i; ) {
            IrInst *next = i->next;
            int64_t cf = 0;
            if (i->op == IR_COND_FAIL_OP && parse_i64_lit(i->operands[0], &cf) && cf == 0) {
                detach_and_drop_inst(i);
                any = true;
            }
            i = next;
        }
    }

    /* 4. Closed-form exit value replacement for pure linear accumulators in
     *    single-body-block loops with zero side effects and known trip count. */
    if (L->blocks.count == 1 && L->preheader && lb.is_up && lb.iv.step == 1 &&
        lb.is_signed && !lb.is_inclusive && lb.iv.bits == 64 &&
        lb.iv.has_const_init && lb.has_const_limit) {
        uint64_t trips = 0;
        if (compute_const_trip_count(&lb, &trips) && trips > 0) {
            IrBlock *bb = L->blocks.items[0];
            IrInst *latch_t = bb->last;
            IrSucc lsc = latch_t->at.succs[latch_t->at.succs[0].block == bb ? 0 : 1];
            IrSucc esc = latch_t->at.succs[latch_t->at.succs[0].block == bb ? 1 : 0];
            bool all_pure = true;
            for (const IrInst *i = bb->first; i && i != latch_t; i = i->next) {
                if (!is_no_side_effect_inst(i)) { all_pure = false; break; }
            }
            if (all_pure && esc.count == 0) {
                /* Look for any linear accumulator acc_next = add_Int64(acc, inv_k). */
                for (uint32_t p = 0; p < bb->params.count; p++) {
                    IrValue *acc = bb->params.items[p];
                    if (acc == lb.iv.iv || !builtin_int_bits(acc->ty, NULL)) continue;
                    IrValue *next_acc = latch_t->operands[lsc.first + p];
                    if (!next_acc->def || next_acc->def->op != IR_BUILTIN_OP) continue;
                    if (!sv_eq_lit(next_acc->def->at.text, "add_Int64")) continue;
                    IrValue *delta = NULL;
                    if (next_acc->def->operands[0] == acc && is_val_invariant(L, next_acc->def->operands[1]))
                        delta = next_acc->def->operands[1];
                    else if (next_acc->def->operands[1] == acc && is_val_invariant(L, next_acc->def->operands[0]))
                        delta = next_acc->def->operands[0];
                    if (!delta) continue;
                    /* Only if `next_acc` is used outside the loop (via exit edge or dominance). */
                    bool used_out = false;
                    for (uint32_t b2 = 0; b2 < f->blocks.count && !used_out; b2++) {
                        if (is_in_loop(L, f->blocks.items[b2])) continue;
                        for (const IrInst *u = f->blocks.items[b2]->first; u; u = u->next) {
                            for (uint32_t k = 0; k < u->operand_count; k++) {
                                if (u->operands[k] == next_acc || u->operands[k] == acc) {
                                    used_out = true; break;
                                }
                            }
                        }
                    }
                    if (!used_out) continue;
                    IrValue *init_acc = L->preheader->last->operands[p];
                    IrValue *tc_v = emit_int_lit_at(&b, L->preheader->last, acc->ty, (int64_t)trips);
                    IrValue *mops[2] = {tc_v, delta};
                    IrValue *prod = emit_bi(&b, L->preheader->last, "mul_Int64", acc->ty, mops, 2);
                    IrValue *aops[2] = {init_acc, prod};
                    IrValue *final_acc = emit_bi(&b, L->preheader->last, "add_Int64", acc->ty, aops, 2);
                    for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                        if (is_in_loop(L, f->blocks.items[b2])) continue;
                        for (IrInst *u = f->blocks.items[b2]->first; u; u = u->next) {
                            for (uint32_t k = 0; k < u->operand_count; k++) {
                                if (u->operands[k] == next_acc) set_inst_operand(u, k, final_acc);
                            }
                        }
                    }
                    any = true;
                }
            }
        }
    }

    return reduce_pointer_iv(m, f, L, arena, lb, NULL) || any;
}

static bool reduce_pointer_iv(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena,
                              LoopBound lb, IrValue *step) {
    bool any = false;
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    IrB b = {.m = m, .f = f, .loc = L->header->first->loc};
    /* 5. General Pointer Strength Reduction (LSR) + LFTR:
     *    Supports multi-block loops (<= 16 blocks, unique preheader & latch where
     *    IV update dominates latch), affine `base + (iv * stride +/- bias)` and
     *    `(iv +/- c) * stride`, loop-invariant symbolic strides (2D arrays),
     *    negative strides, and LFTR exit replacement dropping dead integer IV. */
    if (L->blocks.count <= 16u && L->preheader && L->preheader->last &&
        L->preheader->last->op == IR_BR_OP &&
        L->preheader->last->at.succs[0].block == L->header &&
        L->latches.count == 1u &&
        lb.iv.bits == 64 && (step || lb.iv.step != 0) && f->block_count < LP_MAX_BLOCKS) {
        IrBlock *hdr = L->header;
        IrBlock *latch = L->latches.items[0];
        ir_preds(f);
        IrDom *dom = ir_dom(f, arena);
        bool hdr_ok = (hdr->preds.count == 2u) &&
                      ((hdr->preds.items[0] == L->preheader && hdr->preds.items[1] == latch) ||
                       (hdr->preds.items[1] == L->preheader && hdr->preds.items[0] == latch)) &&
                      (L->preheader != latch);
        IrInst *lt = latch->last;
        uint32_t b_hits = 0, b_idx = 0;
        if (lt && (lt->op == IR_BR_OP || lt->op == IR_COND_BR_OP)) {
            for (uint32_t s = 0; s < lt->at.succ_count; s++) {
                if (lt->at.succs[s].block == hdr) { b_hits++; b_idx = s; }
            }
        }
        bool iv_dom_latch = true;
        if (lb.iv.next_val && lb.iv.next_val->def && is_in_loop(L, lb.iv.next_val->def->block)) {
            iv_dom_latch = ir_dominates(dom, lb.iv.next_val->def->block, latch);
        } else {
            iv_dom_latch = false;
        }
        if (hdr_ok && b_hits == 1u && iv_dom_latch && ir_dominates(dom, hdr, latch)) {
            bool did_lsr = false;
            for (uint32_t bi = 0; bi < L->blocks.count && !did_lsr; bi++) {
                IrBlock *bb = L->blocks.items[bi];
                for (IrInst *i = bb->first; i; i = i->next) {
                    if (i == bb->last || i->op != IR_INDEX_RAW_POINTER_OP || i->result_count != 1)
                        continue;
                    IrValue *base = i->operands[0];
                    IrValue *off = i->operands[1];
                    if (!is_val_invariant(L, base) || base->own != IR_NONE) continue;
                    LpAffineOff ao;
                    if (!lp_match_affine_off(L, off, lb.iv.iv, &ao)) continue;
                    if (ao.has_const_stride && ao.const_stride == 0) continue;
                    if (ao.has_const_stride && ao.const_stride == 1 && !ao.has_bias) continue;
                    int64_t inc_bytes = 0;
                    if (ao.has_const_stride) {
                        if (__builtin_mul_overflow(lb.iv.step, ao.const_stride, &inc_bytes)) continue;
                    }
                    /* Ensure result isn't used outside the loop. */
                    bool used_out = false;
                    for (uint32_t b2 = 0; b2 < f->blocks.count && !used_out; b2++) {
                        if (is_in_loop(L, f->blocks.items[b2])) continue;
                        for (const IrInst *u = f->blocks.items[b2]->first; u; u = u->next) {
                            for (uint32_t k = 0; k < u->operand_count; k++) {
                                if (u->operands[k] == i->results[0]) used_out = true;
                            }
                        }
                    }
                    if (used_out) continue;

                    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
                    const Ty *rp_ty = base->ty;
                    IrInst *ph_end = L->preheader->last;
                    IrValue *s_ph = lp_materialize_inv(&b, L, ph_end, i64_ty,
                                                       ao.stride_val, ao.has_const_stride, ao.const_stride);
                    IrValue *b_ph = ao.has_bias
                        ? lp_materialize_inv(&b, L, ph_end, i64_ty,
                                             ao.bias_val, ao.has_const_bias, ao.const_bias)
                        : NULL;
                    IrValue *init_i64 = lb.iv.init;
                    if (init_i64->ty != i64_ty) init_i64 = (IrValue *)unwrap_single_field_struct(init_i64);
                    if (!init_i64 || init_i64->ty != i64_ty) continue;
                    if (init_i64->def && is_in_loop(L, init_i64->def->block)) continue;

                    IrValue *init_off = NULL;
                    if (ao.bias_is_scaled) {
                        IrValue *shifted = emit_bi(&b, ph_end, ao.bias_neg ? "sub_Int64" : "add_Int64",
                                                   i64_ty, (IrValue *const[]){init_i64, b_ph}, 2);
                        init_off = emit_bi(&b, ph_end, "mul_Int64", i64_ty,
                                           (IrValue *const[]){shifted, s_ph}, 2);
                    } else {
                        IrValue *mul_v = emit_bi(&b, ph_end, "mul_Int64", i64_ty,
                                                 (IrValue *const[]){init_i64, s_ph}, 2);
                        init_off = ao.has_bias
                            ? emit_bi(&b, ph_end, ao.bias_neg ? "sub_Int64" : "add_Int64",
                                      i64_ty, (IrValue *const[]){mul_v, b_ph}, 2)
                            : mul_v;
                    }
                    IrInst *p0i = ir_insert_before(ph_end, IR_INDEX_RAW_POINTER_OP,
                                                   (IrValue *const[]){base, init_off}, 2, NULL, NULL, 0);
                    if (!p0i || p0i->result_count != 1) continue;

                    IrValue *inc_val = NULL;
                    if (step) {
                        inc_val = emit_bi(&b, ph_end, "mul_Int64", i64_ty, (IrValue *[]){step, s_ph}, 2);
                    } else if (ao.has_const_stride) {
                        inc_val = emit_int_lit_at(&b, lt, i64_ty, inc_bytes);
                    } else if (lb.iv.step == 1) {
                        inc_val = s_ph;
                    } else if (lb.iv.step == -1) {
                        IrValue *z0 = emit_int_lit_at(&b, ph_end, i64_ty, 0);
                        inc_val = emit_bi(&b, ph_end, "sub_Int64", i64_ty,
                                          (IrValue *const[]){z0, s_ph}, 2);
                    } else {
                        IrValue *st_v = emit_int_lit_at(&b, ph_end, i64_ty, lb.iv.step);
                        inc_val = emit_bi(&b, ph_end, "mul_Int64", i64_ty,
                                          (IrValue *const[]){st_v, s_ph}, 2);
                    }
                    IrValue *ptr_param = irb_param(&b, hdr, rp_ty, false, IR_NONE);
                    IrInst *pnexti = ir_insert_before(lt, IR_INDEX_RAW_POINTER_OP,
                                                      (IrValue *const[]){ptr_param, inc_val}, 2, NULL, NULL, 0);
                    if (!pnexti || pnexti->result_count != 1) continue;

                    /* Update preheader br edge. */
                    uint32_t nph = L->preheader->last->operand_count;
                    IrValue **ph_ops = ONE_NEW_N(arena, IrValue *, nph + 1u);
                    for (uint32_t k = 0; k < nph; k++) ph_ops[k] = L->preheader->last->operands[k];
                    ph_ops[nph] = p0i->results[0];
                    rewrite_br_to(L->preheader->last, hdr, ph_ops, nph + 1u);

                    /* Update latch backedge. */
                    if (lt->op == IR_BR_OP) {
                        uint32_t nla = lt->operand_count;
                        IrValue **bargs = ONE_NEW_N(arena, IrValue *, nla + 1u);
                        for (uint32_t k = 0; k < nla; k++) bargs[k] = lt->operands[k];
                        bargs[nla] = pnexti->results[0];
                        rewrite_br_to(lt, hdr, bargs, nla + 1u);
                    } else {
                        uint32_t e_idx = 1u - b_idx;
                        IrSucc bsc = lt->at.succs[b_idx];
                        IrSucc esc = lt->at.succs[e_idx];
                        IrValue **bargs = ONE_NEW_N(arena, IrValue *, bsc.count + 1u);
                        for (uint32_t k = 0; k < bsc.count; k++) bargs[k] = lt->operands[bsc.first + k];
                        bargs[bsc.count] = pnexti->results[0];
                        IrValue **eargs = esc.count ? ONE_NEW_N(arena, IrValue *, esc.count) : NULL;
                        for (uint32_t k = 0; k < esc.count; k++) eargs[k] = lt->operands[esc.first + k];
                        IrValue *cond = lt->operands[0];
                        if (b_idx == 0)
                            rewrite_cond_br(lt, cond, hdr, bargs, bsc.count + 1u, esc.block, eargs, esc.count, arena);
                        else
                            rewrite_cond_br(lt, cond, esc.block, eargs, esc.count, hdr, bargs, bsc.count + 1u, arena);
                    }
                    replace_single_value(f, arena, i->results[0], ptr_param);
                    if (i->results[0]->uses == 0) {
                        IrValue *dead_off = i->operands[1];
                        detach_and_drop_inst(i);
                        while (dead_off && dead_off->uses == 0 && dead_off->def &&
                               is_in_loop(L, dead_off->def->block) &&
                               is_licm_pure_inst(dead_off->def)) {
                            IrInst *di = dead_off->def;
                            IrValue *next_dead = (di->operand_count >= 1) ? di->operands[0] : NULL;
                            detach_and_drop_inst(di);
                            dead_off = next_dead;
                        }
                    }
                    any = true;
                    did_lsr = true;

                    /* LFTR: replace exit compare on integer IV with ptr_ne(ptr, end_ptr),
                     * and drop the dead integer IV when no other uses remain. */
                    if (ao.has_const_stride && ao.const_stride != 0 &&
                        (lb.iv.step == 1 || lb.iv.step == -1) &&
                        !lb.is_inclusive &&
                        lp_ptr_eq_nowrap(&lb, ao.const_stride) &&
                        (lb.has_const_limit ||
                         !(lb.limit->def && is_in_loop(L, lb.limit->def->block)))) {
                        IrInst *cbr = NULL;
                        if (latch->last && latch->last->op == IR_COND_BR_OP) {
                            IrBlock *s0 = latch->last->at.succs[0].block;
                            IrBlock *s1 = latch->last->at.succs[1].block;
                            if ((s0 == hdr && !is_in_loop(L, s1)) || (s1 == hdr && !is_in_loop(L, s0)))
                                cbr = latch->last;
                        }
                        if (!cbr && hdr->last && hdr->last->op == IR_COND_BR_OP) {
                            IrBlock *s0 = hdr->last->at.succs[0].block;
                            IrBlock *s1 = hdr->last->at.succs[1].block;
                            if ((is_in_loop(L, s0) && !is_in_loop(L, s1)) || (is_in_loop(L, s1) && !is_in_loop(L, s0)))
                                cbr = hdr->last;
                        }
                        bool is_bottom = (cbr && cbr->block == latch);
                        if (cbr && cbr->operands[0]->def &&
                            lp_preheader_proves_entry(f, L, &lb, is_bottom)) {
                            IrValue *lim_i64 = lb.limit;
                            if (lim_i64->ty != i64_ty) lim_i64 = (IrValue *)unwrap_single_field_struct(lim_i64);
                            if (lim_i64 && lim_i64->ty == i64_ty) {
                                IrValue *lim_m = lp_materialize_inv(&b, L, L->preheader->last, i64_ty,
                                                                    lim_i64, lb.has_const_limit, lb.limit_const);
                                IrValue *end_off = NULL;
                                if (ao.bias_is_scaled) {
                                    IrValue *shl = emit_bi(&b, L->preheader->last, ao.bias_neg ? "sub_Int64" : "add_Int64",
                                                           i64_ty, (IrValue *const[]){lim_m, b_ph}, 2);
                                    end_off = emit_bi(&b, L->preheader->last, "mul_Int64", i64_ty,
                                                      (IrValue *const[]){shl, s_ph}, 2);
                                } else {
                                    IrValue *mv = emit_bi(&b, L->preheader->last, "mul_Int64", i64_ty,
                                                          (IrValue *const[]){lim_m, s_ph}, 2);
                                    end_off = ao.has_bias
                                        ? emit_bi(&b, L->preheader->last, ao.bias_neg ? "sub_Int64" : "add_Int64",
                                                  i64_ty, (IrValue *const[]){mv, b_ph}, 2)
                                        : mv;
                                }
                                IrInst *end_pi = ir_insert_before(L->preheader->last, IR_INDEX_RAW_POINTER_OP,
                                                                  (IrValue *const[]){base, end_off}, 2, NULL, NULL, 0);
                                if (end_pi && end_pi->result_count == 1) {
                                    IrValue *end_i64 = emit_bi(&b, L->preheader->last, "ptrtoint_Int64", i64_ty,
                                                               &end_pi->results[0], 1);
                                    IrValue *cmp_p = is_bottom ? pnexti->results[0] : ptr_param;
                                    IrValue *cur_i64 = emit_bi(&b, cbr, "ptrtoint_Int64", i64_ty, &cmp_p, 1);
                                    bool stay_on_true = (cbr->at.succs[0].block == hdr ||
                                                         (cbr->block == hdr && is_in_loop(L, cbr->at.succs[0].block)));
                                    IrValue *nc = emit_bi(&b, cbr, stay_on_true ? "cmp_ne_Int64" : "cmp_eq_Int64",
                                                          i1_ty, (IrValue *const[]){cur_i64, end_i64}, 2);
                                    IrValue *old_cond = cbr->operands[0];
                                    set_inst_operand(cbr, 0, nc);
                                    if (old_cond && old_cond->uses == 0 && old_cond->def &&
                                        is_in_loop(L, old_cond->def->block) &&
                                        is_licm_pure_inst(old_cond->def)) {
                                        detach_and_drop_inst(old_cond->def);
                                    }

                                    /* If the old integer IV is now dead (only feeds next_val, which
                                     * only feeds the latch backedge arg), drop the IV param & step. */
                                    uint32_t iv_idx = UINT32_MAX;
                                    for (uint32_t p = 0; p < hdr->params.count; p++) {
                                        if (hdr->params.items[p] == lb.iv.iv) { iv_idx = p; break; }
                                    }
                                    IrInst *nv_def = lb.iv.next_val->def;
                                    IrInst *lterm = latch->last;
                                    if (iv_idx != UINT32_MAX && nv_def &&
                                        nv_def->op == IR_BUILTIN_OP &&
                                        (ir_find_builtin(nv_def->at.text) == IR_BI_ADD ||
                                         ir_find_builtin(nv_def->at.text) == IR_BI_SUB) &&
                                        lp_val_only_used_by_inst(f, lb.iv.iv, nv_def) &&
                                        lp_val_only_used_by_inst(f, lb.iv.next_val, lterm)) {
                                        uint32_t np_old = hdr->params.count;
                                        for (uint32_t p = iv_idx; p + 1u < np_old; p++) {
                                            hdr->params.items[p] = hdr->params.items[p + 1u];
                                            hdr->params.items[p]->index = p;
                                        }
                                        hdr->params.count = np_old - 1u;

                                        uint32_t ph_n = L->preheader->last->operand_count;
                                        IrValue **nph_ops = (ph_n > 1u) ? ONE_NEW_N(arena, IrValue *, ph_n - 1u) : NULL;
                                        for (uint32_t k = 0, w = 0; k < ph_n; k++) {
                                            if (k == iv_idx) continue;
                                            nph_ops[w++] = L->preheader->last->operands[k];
                                        }
                                        rewrite_br_to(L->preheader->last, hdr, nph_ops, ph_n - 1u);

                                        if (lterm->op == IR_BR_OP) {
                                            uint32_t ln = lterm->operand_count;
                                            IrValue **nla = (ln > 1u) ? ONE_NEW_N(arena, IrValue *, ln - 1u) : NULL;
                                            for (uint32_t k = 0, w = 0; k < ln; k++) {
                                                if (k == iv_idx) continue;
                                                nla[w++] = lterm->operands[k];
                                            }
                                            rewrite_br_to(lterm, hdr, nla, ln - 1u);
                                        } else if (lterm->op == IR_COND_BR_OP) {
                                            uint32_t bi2 = (lterm->at.succs[0].block == hdr) ? 0u : 1u;
                                            uint32_t ei2 = 1u - bi2;
                                            IrSucc bs2 = lterm->at.succs[bi2];
                                            IrSucc es2 = lterm->at.succs[ei2];
                                            IrValue **nba = (bs2.count > 1u) ? ONE_NEW_N(arena, IrValue *, bs2.count - 1u) : NULL;
                                            for (uint32_t k = 0, w = 0; k < bs2.count; k++) {
                                                if (k == iv_idx) continue;
                                                nba[w++] = lterm->operands[bs2.first + k];
                                            }
                                            IrValue **nea = es2.count ? ONE_NEW_N(arena, IrValue *, es2.count) : NULL;
                                            for (uint32_t k = 0; k < es2.count; k++) nea[k] = lterm->operands[es2.first + k];
                                            IrValue *cc = lterm->operands[0];
                                            if (bi2 == 0)
                                                rewrite_cond_br(lterm, cc, hdr, nba, bs2.count - 1u, es2.block, nea, es2.count, arena);
                                            else
                                                rewrite_cond_br(lterm, cc, es2.block, nea, es2.count, hdr, nba, bs2.count - 1u, arena);
                                        }
                                        detach_and_drop_inst(nv_def);
                                    }
                                }
                            }
                        }
                    }
                    break;
                }
            }
        }
    }
    return any;
}

/* ---- Pass 6: LoopDeletion (dead provably-terminating pure loops) ---- */

static bool try_delete_loop(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    IrBlock *ph = L->preheader;
    if (!ph || !ph->last || ph->last->op != IR_BR_OP) return false;

    /* Must be guaranteed to terminate: require known constant trip count! */
    LoopBound lb;
    if (!find_loop_bound(L, &lb)) return false;
    uint64_t trips = 0;
    if (!compute_const_trip_count(&lb, &trips)) return false;

    /* Single exit block with 0 params. */
    IrBlock *exit_bb = lb.exit_bb;
    if (!exit_bb || exit_bb->params.count != 0) return false;
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrInst *t = L->blocks.items[bi]->last;
        for (uint32_t s = 0; s < t->at.succ_count; s++) {
            IrBlock *dst = t->at.succs[s].block;
            if (!is_in_loop(L, dst) && (dst != exit_bb || t->at.succs[s].count != 0))
                return false;
        }
        for (const IrInst *i = L->blocks.items[bi]->first; i; i = i->next) {
            if (!is_no_side_effect_inst(i)) return false;
        }
    }

    /* No value defined inside the loop may be used outside the loop. */
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (is_in_loop(L, bb)) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                IrBlock *db = def_block(i->operands[k]);
                if (db && is_in_loop(L, db)) return false;
            }
        }
    }

    rewrite_br_to(ph->last, exit_bb, NULL, 0);
    return remove_unreachable(m, f, arena);
}

/* ---- Pass 7: LoopIdiomRecognize (contiguous trivial copy -> int_memcpy_*) ---- */

static bool try_loop_idiom_memcpy(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    /* Only match single-block bottom-tested (rotated) loop with canonical iv (step == 1),
     * loading one trivial element from src_base + iv * stride and storing to
     * dst_base + iv * stride, with provably disjoint src/dst (e.g. distinct alloc_stacks). */
    if (L->blocks.count != 1 || !L->preheader || L->preheader->last->op != IR_BR_OP) return false;
    IrBlock *bb = L->blocks.items[0];
    if (!bb->last || bb->last->op != IR_COND_BR_OP) return false;
    LoopBound lb;
    if (!find_loop_bound(L, &lb)) return false;
    if (!lb.is_up || !lb.is_signed || lb.is_inclusive || lb.iv.step != 1 || lb.iv.bits != 64)
        return false;
    if (!lb.iv.has_const_init || lb.iv.init_const != 0) return false;

    IrInst *ld = NULL, *st = NULL;
    uint32_t eff_count = 0;
    for (IrInst *i = bb->first; i && i != bb->last; i = i->next) {
        if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL)) {
            if (ld) return false;
            ld = i; eff_count++;
        } else if (i->op == IR_STORE_OP && (i->at.flags & IR_F_TRIVIAL)) {
            if (st) return false;
            st = i; eff_count++;
        } else if (!is_licm_pure_inst(i)) {
            return false;
        }
    }
    if (!ld || !st || eff_count != 2 || st->operands[0] != ld->results[0]) return false;
    /* Only when both addresses are raw pointers computed as base + iv * stride (stride 1/2/4/8)
     * and base roots are provably disjoint alloc_stack slots. */
    IrValue *la = ld->operands[0], *sa = st->operands[1];
    if (!la->def || la->def->op != IR_POINTER_TO_ADDRESS_OP) return false;
    if (!sa->def || sa->def->op != IR_POINTER_TO_ADDRESS_OP) return false;
    IrValue *lrp = la->def->operands[0], *srp = sa->def->operands[0];
    if (!lrp->def || lrp->def->op != IR_INDEX_RAW_POINTER_OP) return false;
    if (!srp->def || srp->def->op != IR_INDEX_RAW_POINTER_OP) return false;
    IrValue *sbase = lrp->def->operands[0], *dbase = srp->def->operands[0];
    if (!is_val_invariant(L, sbase) || !is_val_invariant(L, dbase)) return false;
    /* Prove disjoint: distinct non-escaping alloc_stack roots. */
    if (!sbase->def || sbase->def->op != IR_ADDRESS_TO_POINTER_OP) return false;
    if (!dbase->def || dbase->def->op != IR_ADDRESS_TO_POINTER_OP) return false;
    IrValue *sroot = sbase->def->operands[0], *droot = dbase->def->operands[0];
    if (sroot == droot || !is_non_escaping_stack_slot(f, sroot, NULL, NULL, NULL, arena) ||
        !is_non_escaping_stack_slot(f, droot, NULL, NULL, NULL, arena))
        return false;

    /* Match stride * iv. */
    uint32_t elem_bytes = 0;
    const Ty *ety = ld->results[0]->ty;
    if (is_builtin_ty(ety, "Int64") || is_builtin_ty(ety, "FPIEEE64")) elem_bytes = 8;
    else if (is_builtin_ty(ety, "Int32") || is_builtin_ty(ety, "FPIEEE32")) elem_bytes = 4;
    else if (is_builtin_ty(ety, "Int16")) elem_bytes = 2;
    else if (is_builtin_ty(ety, "Int8")) elem_bytes = 1;
    else return false;

    IrValue *loff = lrp->def->operands[1], *doff = srp->def->operands[1];
    int64_t ls = 0, ds = 0;
    if (loff == lb.iv.iv && elem_bytes == 1) ls = 1;
    else if (loff->def && loff->def->op == IR_BUILTIN_OP && sv_eq_lit(loff->def->at.text, "mul_Int64") &&
             loff->def->operands[0] == lb.iv.iv && parse_i64_lit(loff->def->operands[1], &ls)) {}
    else return false;
    if (doff == lb.iv.iv && elem_bytes == 1) ds = 1;
    else if (doff->def && doff->def->op == IR_BUILTIN_OP && sv_eq_lit(doff->def->at.text, "mul_Int64") &&
             doff->def->operands[0] == lb.iv.iv && parse_i64_lit(doff->def->operands[1], &ds)) {}
    else return false;
    if (ls != (int64_t)elem_bytes || ds != (int64_t)elem_bytes) return false;

    /* Check nothing defined inside loop escapes to outside. */
    for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
        if (f->blocks.items[b2] == bb) continue;
        for (const IrInst *i = f->blocks.items[b2]->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                if (def_block(i->operands[k]) == bb) return false;
            }
        }
    }
    if (lb.exit_bb->params.count != 0) return false;

    IrB b = {.m = m, .f = f, .loc = bb->first->loc};
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    IrValue *eb_lit = emit_int_lit_at(&b, L->preheader->last, i64_ty, (int64_t)elem_bytes);
    IrValue *nbytes = emit_bi(&b, L->preheader->last, "mul_Int64", i64_ty,
                              (IrValue *const[]){lb.limit, eb_lit}, 2);
    IrValue *vol0 = emit_int_lit_at(&b, L->preheader->last, i1_ty, 0);
    IrValue *mc_ops[4] = {dbase, sbase, nbytes, vol0};
    (void)ir_insert_before(L->preheader->last, IR_BUILTIN_OP, mc_ops, 4,
                           &(IrAttrs){.text = sv_from_cstr("int_memcpy_RawPointer_RawPointer_Int64")},
                           NULL, 0);
    rewrite_br_to(L->preheader->last, lb.exit_bb, NULL, 0);
    return remove_unreachable(m, f, arena);
}

/* ---- Pass 8: LoopUnroll (full small constant-trip + 2x/4x partial unroll) ---- */

static bool try_full_unroll(IrModule *m, IrFunc *f, NatLoop *L, const LoopBound *lb,
                            uint64_t trips, Arena *arena) {
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    if (L->blocks.count != 1 || !L->preheader || L->preheader->last->op != IR_BR_OP) return false;
    IrBlock *bb = L->blocks.items[0];
    if (!bb->last || bb->last->op != IR_COND_BR_OP) return false;
    uint32_t max_trips = is_opt_size(m) ? 4u : LP_MAX_UNROLL_FULL;
    if (trips == 0 || trips > max_trips) return false;
    if (bb->params.count > 16 || lb->exit_bb->params.count != 0) return false;

    uint32_t body_insts = 0;
    for (const IrInst *i = bb->first; i && i != bb->last; i = i->next) {
        if (!is_cloneable_inst(i)) return false;
        body_insts++;
    }
    if (body_insts * trips > LP_MAX_UNROLL_COST) return false;

    uint32_t b_idx = (bb->last->at.succs[0].block == bb) ? 0u : 1u;
    uint32_t e_idx = 1u - b_idx;
    if (bb->last->at.succs[e_idx].count != 0) return false;
    IrSucc bsc = bb->last->at.succs[b_idx];

    /* Require no loop-defined value used outside the loop (exit uses are ok only
     * if 0 exit params; guard directly). */
    for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
        if (f->blocks.items[b2] == bb) continue;
        for (const IrInst *i = f->blocks.items[b2]->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                if (def_block(i->operands[k]) == bb) return false;
            }
        }
    }

    IrB cb = {.m = m, .f = f, .loc = bb->first->loc};
    uint32_t vcap = f->value_count;
    uint32_t np = bb->params.count;
    IrValue **cur_params = np ? ONE_NEW_N(arena, IrValue *, np) : NULL;
    for (uint32_t p = 0; p < np; p++) cur_params[p] = L->preheader->last->operands[p];

    for (uint64_t t = 0; t < trips; t++) {
        IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap);
        for (uint32_t p = 0; p < np; p++) vmap[bb->params.items[p]->id] = cur_params[p];
        for (const IrInst *i = bb->first; i && i != bb->last; i = i->next) {
            /* Drop the loop exit cmp instruction itself if unused; cloning pure cmp is harmless. */
            if (!clone_inst(&cb, L->preheader->last, i, vmap, vcap, NULL, 0, arena, vmap))
                return false;
        }
        for (uint32_t p = 0; p < np; p++) {
            IrValue *nv = bb->last->operands[bsc.first + p];
            cur_params[p] = (nv->id < vcap && vmap[nv->id]) ? vmap[nv->id] : nv;
        }
    }
    rewrite_br_to(L->preheader->last, lb->exit_bb, NULL, 0);
    return remove_unreachable(m, f, arena);
}

static bool try_partial_unroll(IrModule *m, IrFunc *f, NatLoop *L, const LoopBound *lb,
                               Arena *arena) {
    if (is_opt_size(m)) return false;
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    if (L->blocks.count != 1 || !L->preheader || L->preheader->last->op != IR_BR_OP) return false;
    IrBlock *bb = L->blocks.items[0];
    if (!bb->last || bb->last->op != IR_COND_BR_OP) return false;
    if (!lb->is_up || !lb->is_signed || lb->is_inclusive || lb->iv.step != 1 || lb->iv.bits != 64)
        return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i64_ty || !i1_ty) return false;
    const Dcl *iv_field = NULL;
    if (!builtin_int_bits(lb->iv.iv->ty, NULL)) {
        if (!is_single_field_trivial_struct(m->cx, lb->iv.iv->ty, &iv_field) || !iv_field)
            return false;
        if (ty_of_member(m->cx, lb->iv.iv->ty, iv_field, f->generics) != i64_ty)
            return false;
    }
    if (!is_val_invariant(L, lb->limit)) return false;
    if (f->block_count + 4u >= LP_MAX_BLOCKS) return false;
    if (bb->params.count > 12 || lb->exit_bb->params.count > 4u) return false;

    uint32_t body_insts = 0;
    bool has_mem = false;
    for (const IrInst *i = bb->first; i && i != bb->last; i = i->next) {
        if (!is_cloneable_inst(i)) return false;
        if (i->op == IR_LOAD_OP || i->op == IR_STORE_OP) has_mem = true;
        body_insts++;
    }
    if (body_insts == 0 || body_insts > LP_MAX_PARTIAL_INS) return false;
    if (lb->exit_bb->params.count > 0 && !has_mem) return false;
    uint32_t uf = (body_insts <= LP_MAX_PARTIAL_4X) ? 4u : 2u;

    uint32_t b_idx = (bb->last->at.succs[0].block == bb) ? 0u : 1u;
    uint32_t e_idx = 1u - b_idx;
    IrSucc bsc = bb->last->at.succs[b_idx];
    IrSucc esc = bb->last->at.succs[e_idx];
    if (esc.count != lb->exit_bb->params.count) return false;
    uint32_t *exit_param_map = esc.count ? ONE_NEW_N(arena, uint32_t, esc.count) : NULL;
    for (uint32_t k = 0; k < esc.count; k++) {
        IrValue *ev = bb->last->operands[esc.first + k];
        if (!ev || ev->own != IR_NONE || ev->is_addr) return false;
        uint32_t match = UINT32_MAX;
        for (uint32_t p = 0; p < bb->params.count; p++) {
            if (bb->last->operands[bsc.first + p] == ev) { match = p; break; }
        }
        if (match == UINT32_MAX && !is_val_invariant(L, ev)) return false;
        exit_param_map[k] = match;
    }

    /* No loop-defined value used outside loop. */
    for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
        if (f->blocks.items[b2] == bb) continue;
        for (const IrInst *i = f->blocks.items[b2]->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                if (def_block(i->operands[k]) == bb) return false;
            }
        }
    }

    /* Overflow-proof unroll count in preheader:
     *   For signed iv < limit with step == 1 (already inside >=1-trip bottom-tested loop!):
     *   span_u64 = (uint64_t)limit - (uint64_t)init   (exact in [1, UINT64_MAX])
     *   chunks   = span_u64 / uf                      (exact via lshr)
     *   rem      = span_u64 & (uf - 1)                (exact)
     *   If chunks > 0: run `unroll_bb` exactly `chunks` times, decrementing chunk counter!
     *   If rem > 0:    run original `bb` epilogue loop for the remaining 1..uf-1 trips!
     * Every single original op (incl. IEEE-754 FP and traps) executes in EXACT original order! */
    IrBlock *ph = L->preheader;
    uint32_t np = bb->params.count;
    uint32_t iv_param_idx = UINT32_MAX;
    for (uint32_t p = 0; p < np; p++) {
        if (bb->params.items[p] == lb->iv.iv) { iv_param_idx = p; break; }
    }
    if (iv_param_idx == UINT32_MAX) return false;

    IrB cb = {.m = m, .f = f, .loc = bb->first->loc};
    uint32_t vcap = f->value_count;
    IrValue **init_args = ONE_NEW_N(arena, IrValue *, np);
    for (uint32_t p = 0; p < np; p++) init_args[p] = ph->last->operands[p];

    IrValue *init_iv = init_args[iv_param_idx];
    if (iv_field) {
        if (init_iv->def && init_iv->def->op == IR_STRUCT_OP && init_iv->def->operand_count == 1 &&
            init_iv->def->operands[0]->ty == i64_ty) {
            init_iv = init_iv->def->operands[0];
        } else {
            IrInst *ex = ir_insert_before(ph->last, IR_STRUCT_EXTRACT_OP, &init_iv, 1,
                                          &(IrAttrs){.decl = iv_field}, NULL, 0);
            if (!ex || ex->result_count != 1) return false;
            init_iv = ex->results[0];
        }
    }
    IrValue *guard_cnt = NULL;
    if (lb->iv.has_const_init && lb->iv.init_const >= 0) {
        const IrValue *iv_base = unwrap_single_field_struct(lb->iv.iv);
        for (const IrInst *i = bb->first; i && i != bb->last; i = i->next) {
            if (i->op == IR_BUILTIN_OP && i->operand_count == 2 && i->result_count == 1 &&
                bi_matches_prefix(i->at.text, "cmp_uge_") &&
                same_scalar_expr(unwrap_single_field_struct(i->operands[0]), iv_base) &&
                i->operands[1]->ty == i64_ty &&
                is_val_invariant(L, i->operands[1]) &&
                !same_scalar_expr(i->operands[1], lb->limit)) {
                guard_cnt = i->operands[1];
                break;
            }
        }
    }

    IrValue *span = emit_bi(&cb, ph->last, "sub_Int64", i64_ty,
                            (IrValue *const[]){lb->limit, init_iv}, 2);
    IrValue *sh = emit_int_lit_at(&cb, ph->last, i64_ty, uf == 4u ? 2 : 1);
    IrValue *chunks = emit_bi(&cb, ph->last, "lshr_Int64", i64_ty,
                              (IrValue *const[]){span, sh}, 2);
    IrValue *zero = emit_int_lit_at(&cb, ph->last, i64_ty, 0);
    IrValue *has_chunks = emit_bi(&cb, ph->last, "cmp_ne_Int64", i1_ty,
                                  (IrValue *const[]){chunks, zero}, 2);
    if (guard_cnt) {
        /* If init >= 0 and limit <= guard_cnt (signed/unsigned since limit >= 1),
         * then for every u in [0, uf) inside unroll_bb: 0 <= iv_u < limit <= guard_cnt. */
        IrValue *lim_ok = emit_bi(&cb, ph->last, "cmp_ule_Int64", i1_ty,
                                  (IrValue *const[]){lb->limit, guard_cnt}, 2);
        IrValue *cnt_nn = emit_bi(&cb, ph->last, "cmp_sge_Int64", i1_ty,
                                  (IrValue *const[]){guard_cnt, zero}, 2);
        IrValue *g_ok = emit_bi(&cb, ph->last, "and_Int1", i1_ty,
                                (IrValue *const[]){lim_ok, cnt_nn}, 2);
        has_chunks = emit_bi(&cb, ph->last, "and_Int1", i1_ty,
                             (IrValue *const[]){has_chunks, g_ok}, 2);
    }

    /* Create unroll_bb and post_unroll check block. */
    IrBlock *unroll_bb = irb_block(&cb);
    IrBlock *post_bb = irb_block(&cb);
    IrValue **u_params = ONE_NEW_N(arena, IrValue *, np + 1u);
    for (uint32_t p = 0; p < np; p++) {
        u_params[p] = irb_param(&cb, unroll_bb, bb->params.items[p]->ty, false, IR_NONE);
    }
    IrValue *u_cnt = irb_param(&cb, unroll_bb, i64_ty, false, IR_NONE);
    u_params[np] = u_cnt;

    IrValue **p_params = ONE_NEW_N(arena, IrValue *, np);
    for (uint32_t p = 0; p < np; p++) {
        p_params[p] = irb_param(&cb, post_bb, bb->params.items[p]->ty, false, IR_NONE);
    }

    /* Emit `uf` sequential copies of body inside `unroll_bb`.
     * Since chunks >= 1, on every unrolled iteration u in [0, uf):
     *   iv_u < lb->limit  (and >= 0 when init_const >= 0) is mathematically guaranteed! */
    irb_at(&cb, unroll_bb);
    IrValue **cur = ONE_NEW_N(arena, IrValue *, np);
    for (uint32_t p = 0; p < np; p++) cur[p] = u_params[p];
    for (uint32_t u = 0; u < uf; u++) {
        IrValue *iv_u = cur[iv_param_idx];
        IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap);
        for (uint32_t p = 0; p < np; p++) vmap[bb->params.items[p]->id] = cur[p];
        for (const IrInst *i = bb->first; i && i != bb->last; i = i->next) {
            if (!clone_inst(&cb, NULL, i, vmap, vcap, NULL, 0, arena, vmap))
                return false;
            IrInst *cloned = unroll_bb->last;
            if (cloned && cloned->op == IR_BUILTIN_OP && cloned->operand_count == 2 &&
                cloned->result_count == 1 && lb->iv.has_const_init && lb->iv.init_const >= 0) {
                StrView ct = cloned->at.text;
                if (bi_matches_prefix(ct, "cmp_uge_") &&
                    same_scalar_expr(unwrap_single_field_struct(cloned->operands[0]),
                                     unwrap_single_field_struct(iv_u)) &&
                    (same_scalar_expr(cloned->operands[1], lb->limit) ||
                     (guard_cnt && same_scalar_expr(cloned->operands[1], guard_cnt)))) {
                    IrValue *f0 = emit_int_lit_at(&cb, cloned, i1_ty, 0);
                    vmap[i->results[0]->id] = f0;
                    detach_and_drop_inst(cloned);
                } else if (bi_matches_prefix(ct, "cmp_ult_") &&
                           same_scalar_expr(unwrap_single_field_struct(cloned->operands[0]),
                                            unwrap_single_field_struct(iv_u)) &&
                           (same_scalar_expr(cloned->operands[1], lb->limit) ||
                            (guard_cnt && same_scalar_expr(cloned->operands[1], guard_cnt)))) {
                    IrValue *t1 = emit_int_lit_at(&cb, cloned, i1_ty, 1);
                    vmap[i->results[0]->id] = t1;
                    detach_and_drop_inst(cloned);
                }
            } else if (cloned && cloned->op == IR_COND_FAIL_OP && cloned->operand_count >= 1) {
                int64_t cf = 0;
                if (parse_i64_lit(cloned->operands[0], &cf) && cf == 0) {
                    detach_and_drop_inst(cloned);
                }
            }
        }
        for (uint32_t p = 0; p < np; p++) {
            IrValue *nv = bb->last->operands[bsc.first + p];
            cur[p] = (nv->id < vcap && vmap[nv->id]) ? vmap[nv->id] : nv;
        }
    }
    IrValue *one = emit_int_lit_at(&cb, NULL, i64_ty, 1);
    IrValue *next_cnt = emit_bi(&cb, NULL, "sub_Int64", i64_ty,
                                (IrValue *const[]){u_cnt, one}, 2);
    IrValue *zero_u = emit_int_lit_at(&cb, NULL, i64_ty, 0);
    IrValue *more = emit_bi(&cb, NULL, "cmp_ne_Int64", i1_ty,
                            (IrValue *const[]){next_cnt, zero_u}, 2);
    IrValue **ub_args = ONE_NEW_N(arena, IrValue *, np + 1u);
    for (uint32_t p = 0; p < np; p++) ub_args[p] = cur[p];
    ub_args[np] = next_cnt;
    {
        IrValue **ops = ONE_NEW_N(arena, IrValue *, 1u + (np + 1u) + np);
        ops[0] = more;
        memcpy(ops + 1u, ub_args, (np + 1u) * sizeof(IrValue *));
        memcpy(ops + 1u + np + 1u, cur, np * sizeof(IrValue *));
        IrSucc sc[2] = {
            {.block = unroll_bb, .first = 1u, .count = np + 1u},
            {.block = post_bb,   .first = 1u + np + 1u, .count = np},
        };
        (void)irb_inst(&cb, IR_COND_BR_OP, ops, 1u + np + 1u + np,
                       &(IrAttrs){.succs = sc, .succ_count = 2, .number = IR_OPEN}, NULL, 0);
    }

    /* post_bb: if iv < limit, run epilogue loop `bb`, else exit_bb. */
    irb_at(&cb, post_bb);
    IrValue *post_iv = p_params[iv_param_idx];
    if (iv_field) {
        IrInst *ex = irb_inst(&cb, IR_STRUCT_EXTRACT_OP, &post_iv, 1,
                              &(IrAttrs){.decl = iv_field}, NULL, 0);
        if (!ex || ex->result_count != 1) return false;
        post_iv = ex->results[0];
    }
    IrValue *has_rem = emit_bi(&cb, NULL, "cmp_slt_Int64", i1_ty,
                               (IrValue *const[]){post_iv, lb->limit}, 2);
    {
        uint32_t ec = esc.count;
        IrValue **ops = ONE_NEW_N(arena, IrValue *, 1u + np + ec);
        ops[0] = has_rem;
        memcpy(ops + 1u, p_params, np * sizeof(IrValue *));
        for (uint32_t k = 0; k < ec; k++) {
            uint32_t mp = exit_param_map[k];
            ops[1u + np + k] = (mp != UINT32_MAX) ? p_params[mp] : bb->last->operands[esc.first + k];
        }
        IrSucc sc[2] = {
            {.block = bb,          .first = 1u, .count = np},
            {.block = lb->exit_bb, .first = 1u + np, .count = ec},
        };
        (void)irb_inst(&cb, IR_COND_BR_OP, ops, 1u + np + ec,
                       &(IrAttrs){.succs = sc, .succ_count = 2, .number = IR_OPEN}, NULL, 0);
    }

    /* Dispatch from preheader: if chunks != 0 -> unroll_bb else epilogue bb. */
    IrValue **ph_uargs = ONE_NEW_N(arena, IrValue *, np + 1u);
    for (uint32_t p = 0; p < np; p++) ph_uargs[p] = init_args[p];
    ph_uargs[np] = chunks;
    rewrite_cond_br(ph->last, has_chunks, unroll_bb, ph_uargs, np + 1u, bb, init_args, np, arena);

    ir_preds(f);
    return true;
}

static void lp_split_block_after(IrFunc *f, IrInst *at, IrBlock *cont) {
    (void)f;
    IrBlock *bb = at->block;
    IrInst *first_move = at->next;
    IrInst *last_move = bb->last;
    bb->last = at->prev;
    if (at->prev) at->prev->next = NULL;
    else bb->first = NULL;
    at->prev = at->next = NULL;
    at->block = NULL;

    cont->first = first_move;
    cont->last = last_move;
    if (first_move) first_move->prev = NULL;
    for (IrInst *p = first_move; p; p = p->next) p->block = cont;
}

/* Strength-reduces srem_Int64(x, d) inside a loop when d is a positive power of 2
 * (or loop-invariant and dynamically a positive power of 2 via a preheader check).
 * Uses the exact branchless formula for all x in [INT64_MIN, INT64_MAX]:
 *   mask = x >>s 63; m = d - 1; q = (x + (mask & m)) & ~m; rem = x - q. */
static IrValue *peel_trivial_div(IrValue *v) {
    for (uint32_t k = 0; k < 6 && v; k++) {
        if (v->def && v->def->operand_count == 1 &&
            (v->def->op == IR_STRUCT_OP || v->def->op == IR_STRUCT_EXTRACT_OP)) {
            v = v->def->operands[0];
            continue;
        }
        if (!v->def && v->block && v->block->preds.count == 1) {
            IrBlock *pr = v->block->preds.items[0];
            if (pr->last && (pr->last->op == IR_BR_OP || pr->last->op == IR_COND_BR_OP)) {
                IrValue *match = NULL;
                bool unique = true;
                for (uint32_t s = 0; s < pr->last->at.succ_count; s++) {
                    if (pr->last->at.succs[s].block == v->block &&
                        v->index < pr->last->at.succs[s].count) {
                        IrValue *cand = pr->last->operands[pr->last->at.succs[s].first + v->index];
                        if (!match) match = cand;
                        else if (match != cand) { unique = false; break; }
                    }
                }
                if (match && unique) {
                    v = match;
                    continue;
                }
            }
        }
        break;
    }
    return v;
}

static bool is_diamond_invariant_fast_val(const NatLoop *L, const IrValue *d,
                                          const IrValue **inv_d_out,
                                          const IrValue **nn_cond_out);

static const IrValue *peel_load_slot(const IrValue *v) {
    if (!v || !v->def || v->def->op != IR_LOAD_OP || !(v->def->at.flags & IR_F_TRIVIAL) ||
        v->def->operand_count != 1)
        return NULL;
    const IrValue *p = v->def->operands[0];
    while (p && p->def && p->def->op == IR_BEGIN_ACCESS_OP && p->def->operand_count == 1)
        p = p->def->operands[0];
    return (p && p->def && p->def->op == IR_ALLOC_STACK_OP) ? p : NULL;
}

static bool parse_nonneg_int_init(const IrValue *val, int64_t *out) {
    if (!val) return false;
    if (parse_i64_lit(val, out)) return *out >= 0;
    if (val->def && val->def->op == IR_APPLY_OP && val->def->operand_count == 3 &&
        val->def->operands[0]->def && val->def->operands[0]->def->op == IR_FUNCTION_REF_OP &&
        val->def->operands[0]->def->at.func && val->def->operands[0]->def->at.func->symbol &&
        strcmp(val->def->operands[0]->def->at.func->symbol,
               "$sSi22_builtinIntegerLiteralSiBI_tcfC") == 0) {
        return parse_i64_lit(val->def->operands[1], out) && *out >= 0;
    }
    return false;
}

static bool is_proven_nonneg_in_loop(const IrFunc *f, const NatLoop *L, const IrValue *x) {
    if (!L || !x || !L->preheader) return false;
    const IrValue *xp = x;
    if (xp->def && xp->def->op == IR_STRUCT_EXTRACT_OP && xp->def->operand_count == 1)
        xp = xp->def->operands[0];

    /* Case A: trivial local alloc_stack IV (e.g. loop with try_apply where
     * scalar promotion kept `i` in memory). */
    const IrValue *slot = peel_load_slot(xp);
    if (slot && f && f->blocks.count) {
        int64_t init_v = -1;
        bool has_init = false;
        bool all_stores_ok = true;
        bool has_loop_store = false;
        for (uint32_t b = 0; b < f->blocks.count && all_stores_ok; b++) {
            const IrBlock *bb = f->blocks.items[b];
            for (const IrInst *i = bb->first; i; i = i->next) {
                bool uses_slot = false;
                for (uint32_t k = 0; k < i->operand_count; k++) {
                    const IrValue *op = i->operands[k];
                    while (op && op->def && op->def->op == IR_BEGIN_ACCESS_OP &&
                           op->def->operand_count == 1)
                        op = op->def->operands[0];
                    if (op == slot) { uses_slot = true; break; }
                }
                if (!uses_slot) continue;
                if (i->op == IR_LOAD_OP || i->op == IR_BEGIN_ACCESS_OP ||
                    i->op == IR_END_ACCESS_OP || i->op == IR_DEALLOC_STACK_OP ||
                    i->op == IR_DESTROY_ADDR_OP)
                    continue;
                if (i->op == IR_STORE_OP && i->operand_count == 2) {
                    const IrValue *dst = i->operands[1];
                    while (dst && dst->def && dst->def->op == IR_BEGIN_ACCESS_OP &&
                           dst->def->operand_count == 1)
                        dst = dst->def->operands[0];
                    if (dst != slot || !(i->at.flags & IR_F_TRIVIAL)) {
                        all_stores_ok = false;
                        break;
                    }
                    const IrValue *val = peel_trivial_div(i->operands[0]);
                    if (!is_in_loop(L, bb)) {
                        int64_t lv = -1;
                        if ((bb == f->blocks.items[0] || bb == L->preheader) &&
                            val && parse_nonneg_int_init(val, &lv)) {
                            init_v = lv;
                            has_init = true;
                        } else {
                            all_stores_ok = false;
                        }
                        continue;
                    }
                    has_loop_store = true;
                    if (val && val->def && val->def->op == IR_BUILTIN_OP &&
                        sv_eq_lit(val->def->at.text, "add_Int64") &&
                        val->def->operand_count == 2) {
                        const IrValue *lhs = val->def->operands[0];
                        int64_t step = 0;
                        if (lhs && lhs->def && lhs->def->op == IR_STRUCT_EXTRACT_OP &&
                            lhs->def->operand_count == 1)
                            lhs = lhs->def->operands[0];
                        if (peel_load_slot(lhs) == slot &&
                            parse_i64_lit(val->def->operands[1], &step) && step > 0)
                            continue;
                    }
                    all_stores_ok = false;
                    break;
                }
                all_stores_ok = false;
            }
        }
        if (all_stores_ok && has_init && init_v >= 0 && has_loop_store &&
            L->header->last && L->header->last->op == IR_COND_BR_OP) {
            const IrValue *gc = L->header->last->operands[0];
            if (gc && gc->def && gc->def->op == IR_BUILTIN_OP &&
                sv_eq_lit(gc->def->at.text, "cmp_slt_Int64") &&
                gc->def->operand_count == 2) {
                const IrValue *lhs = gc->def->operands[0];
                if (lhs && lhs->def && lhs->def->op == IR_STRUCT_EXTRACT_OP &&
                    lhs->def->operand_count == 1)
                    lhs = lhs->def->operands[0];
                if (peel_load_slot(lhs) == slot) return true;
            }
        }
        return false;
    }

    /* Case B: SSA header block param IV. */
    if (L->latches.count != 1) return false;
    if (!xp || xp->def || !xp->block || xp->block != L->header) return false;
    IrBlock *ph = L->preheader;
    IrBlock *latch = L->latches.items[0];
    if (!ph->last || ph->last->op != IR_BR_OP || xp->index >= ph->last->operand_count)
        return false;
    if (!latch->last || latch->last->at.succ_count < 1) return false;
    IrSucc lsc = {0};
    bool found_lsc = false;
    for (uint32_t s = 0; s < latch->last->at.succ_count; s++) {
        if (latch->last->at.succs[s].block == L->header) {
            lsc = latch->last->at.succs[s];
            found_lsc = true;
            break;
        }
    }
    if (!found_lsc || xp->index >= lsc.count) return false;
    const IrValue *iv = peel_trivial_div(ph->last->operands[xp->index]);
    int64_t init_v = -1;
    if (!iv || !parse_nonneg_int_init(iv, &init_v) || init_v < 0) return false;
    IrValue *next_v = peel_trivial_div(latch->last->operands[lsc.first + xp->index]);
    int64_t step = 0;
    bool step_ok = (next_v && (match_add_step(next_v, x, 64, &step) ||
                               match_add_step(next_v, xp, 64, &step)) && step > 0);
    if (!step_ok && next_v && next_v->def && next_v->def->op == IR_BUILTIN_OP &&
        sv_eq_lit(next_v->def->at.text, "add_Int64") && next_v->def->operand_count == 2) {
        const IrValue *lhs = next_v->def->operands[0];
        const IrValue *rhs = next_v->def->operands[1];
        int64_t k = 0;
        if (lhs && lhs->def && lhs->def->op == IR_STRUCT_EXTRACT_OP &&
            lhs->def->operand_count == 1 && lhs->def->operands[0] == xp &&
            parse_i64_lit(rhs, &k) && k > 0) {
            step = k;
            step_ok = true;
        }
    }
    if (!step_ok && next_v && next_v->def && next_v->def->op == IR_STRUCT_OP &&
        next_v->def->operand_count == 1) {
        const IrValue *inner = next_v->def->operands[0];
        if (inner && inner->def && inner->def->op == IR_BUILTIN_OP &&
            sv_eq_lit(inner->def->at.text, "add_Int64") && inner->def->operand_count == 2) {
            const IrValue *lhs = inner->def->operands[0];
            const IrValue *rhs = inner->def->operands[1];
            int64_t k = 0;
            if (lhs && lhs->def && lhs->def->op == IR_STRUCT_EXTRACT_OP &&
                lhs->def->operand_count == 1 && lhs->def->operands[0] == xp &&
                parse_i64_lit(rhs, &k) && k > 0) {
                step = k;
                step_ok = true;
            }
        }
    }
    if (!step_ok) return false;
    const IrValue *gc = NULL;
    if (L->header->last && L->header->last->op == IR_COND_BR_OP)
        gc = L->header->last->operands[0];
    else if (latch->last->op == IR_COND_BR_OP && latch->last->at.succs[0].block == L->header)
        gc = latch->last->operands[0];
    if (gc && gc->def && gc->def->op == IR_BUILTIN_OP &&
        sv_eq_lit(gc->def->at.text, "cmp_slt_Int64") && gc->def->operand_count == 2) {
        const IrValue *lhs = gc->def->operands[0];
        if (lhs == x || lhs == xp || lhs == next_v) return true;
        if (lhs && lhs->def && lhs->def->op == IR_STRUCT_EXTRACT_OP &&
            lhs->def->operand_count == 1 && lhs->def->operands[0] == xp)
            return true;
    }
    return false;
}

static void append_inst_to_block(IrInst *inst, IrBlock *dst) {
    unlink_inst(inst);
    inst->block = dst;
    inst->prev = dst->last;
    inst->next = NULL;
    if (dst->last) dst->last->next = inst;
    else dst->first = inst;
    dst->last = inst;
}

static const IrValue *lp_unwrap_int(const IrValue *v) {
    for (int d = 0; d < 4 && v && v->def; d++) {
        if (v->def->op == IR_STRUCT_EXTRACT_OP && v->def->operand_count == 1)
            v = v->def->operands[0];
        else if (v->def->op == IR_STRUCT_OP && v->def->operand_count == 1)
            v = v->def->operands[0];
        else
            break;
    }
    return v;
}

static const IrValue *lp_array_count_raw(const IrValue *v) {
    v = lp_unwrap_int(v);
    if (!v || !v->def || v->def->op != IR_LOAD_OP || !(v->def->at.flags & IR_F_TRIVIAL) ||
        v->def->operand_count != 1)
        return NULL;
    const IrValue *pa = v->def->operands[0];
    if (!pa || !pa->def || pa->def->op != IR_POINTER_TO_ADDRESS_OP ||
        pa->def->operand_count != 1)
        return NULL;
    const IrValue *ir = pa->def->operands[0];
    if (!ir || !ir->def || ir->def->op != IR_INDEX_RAW_POINTER_OP ||
        ir->def->operand_count != 2)
        return NULL;
    int64_t off = 0;
    if (!parse_i64_lit(ir->def->operands[1], &off) || off != 16) return NULL;
    const IrValue *ip = ir->def->operands[0];
    if (!ip || !ip->def || ip->def->op != IR_BUILTIN_OP ||
        (!sv_eq_lit(ip->def->at.text, "inttoptr_RawPointer") &&
         !sv_eq_lit(ip->def->at.text, "inttoptr_Word")) ||
        ip->def->operand_count != 1)
        return NULL;
    const IrValue *an = ip->def->operands[0];
    if (!an || !an->def || an->def->op != IR_BUILTIN_OP ||
        (!sv_eq_lit(an->def->at.text, "and_Int64") &&
         !sv_eq_lit(an->def->at.text, "and_Word")) ||
        an->def->operand_count != 2)
        return NULL;
    return an->def->operands[0];
}

static const IrValue *lp_unwrap_bridge_load(const IrValue *r) {
    for (int d = 0; d < 6 && r && r->def; d++) {
        if ((r->def->op == IR_LOAD_OP || r->def->op == IR_LOAD_BORROW_OP) &&
            r->def->operand_count == 1)
            return r;
        if (r->def->op == IR_BUILTIN_OP && r->def->operand_count == 1 &&
            sv_eq_lit(r->def->at.text, "castBitPatternFromBridgeObject")) {
            r = r->def->operands[0];
            continue;
        }
        if (r->def->op == IR_STRUCT_EXTRACT_OP && r->def->operand_count == 1) {
            r = r->def->operands[0];
            continue;
        }
        if (r->def->op == IR_BEGIN_BORROW_OP && r->def->operand_count == 1) {
            r = r->def->operands[0];
            continue;
        }
        break;
    }
    return NULL;
}

static const IrValue *lp_single_stored_slot_val(const IrFunc *f, const IrValue *slot) {
    if (!f || !slot || !slot->def || slot->def->op != IR_ALLOC_STACK_OP || !slot->is_addr ||
        !f->blocks.count)
        return NULL;
    const IrValue *stored = NULL;
    const IrBlock *st_bb = NULL;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        const IrBlock *bb = f->blocks.items[bi];
        for (const IrInst *ins = bb->first; ins; ins = ins->next) {
            for (uint32_t k = 0; k < ins->operand_count; k++) {
                if (ins->operands[k] != slot) continue;
                if (ins->op == IR_STORE_OP && k == 1 &&
                    (ins->at.flags & (IR_F_TRIVIAL | IR_F_INIT))) {
                    if (stored) return NULL;
                    stored = ins->operands[0];
                    st_bb = bb;
                } else if (ins->op == IR_LOAD_OP && k == 0 && (ins->at.flags & IR_F_TRIVIAL)) {
                    /* ok */
                } else if (ins->op == IR_DEALLOC_STACK_OP || ins->op == IR_DEBUG_VALUE_OP) {
                    /* ok */
                } else {
                    return NULL;
                }
            }
        }
    }
    if (!stored || st_bb != f->blocks.items[0]) return NULL;
    return stored;
}

static bool lp_peel_addr_key(const IrFunc *f, const IrValue *p,
                             const Dcl *flds[6], uint32_t *nf_out,
                             const IrValue **base_out) {
    uint32_t nf = 0;
    for (int d = 0; d < 24 && p && p->def; d++) {
        IrOp op = p->def->op;
        if ((op == IR_POINTER_TO_ADDRESS_OP || op == IR_ADDRESS_TO_POINTER_OP ||
             op == IR_BEGIN_ACCESS_OP || op == IR_LOAD_BORROW_OP ||
             op == IR_BEGIN_BORROW_OP || op == IR_STRUCT_EXTRACT_OP) &&
            p->def->operand_count == 1) {
            p = p->def->operands[0];
        } else if (op == IR_BUILTIN_OP && p->def->operand_count == 1 &&
                   sv_eq_lit(p->def->at.text, "castBitPatternFromBridgeObject")) {
            p = p->def->operands[0];
        } else if (op == IR_LOAD_OP && p->def->operand_count == 1 &&
                   (p->def->at.flags & IR_F_TRIVIAL)) {
            const IrValue *sv = lp_single_stored_slot_val(f, p->def->operands[0]);
            if (!sv) break;
            p = sv;
        } else if (op == IR_STRUCT_ELEMENT_ADDR_OP && p->def->operand_count == 1 &&
                   p->def->at.decl && nf < 6) {
            flds[nf++] = p->def->at.decl;
            p = p->def->operands[0];
        } else {
            break;
        }
    }
    *nf_out = nf;
    *base_out = p;
    return p != NULL;
}

static bool lp_addr_key_eq(const IrValue *pa, const IrValue *pb) {
    const IrFunc *f = (pa && pa->def && pa->def->block) ? pa->def->block->func :
                      ((pb && pb->def && pb->def->block) ? pb->def->block->func : NULL);
    const Dcl *fa[6], *fb[6];
    uint32_t na = 0, nb = 0;
    const IrValue *ba = NULL, *bb = NULL;
    if (!lp_peel_addr_key(f, pa, fa, &na, &ba) || !lp_peel_addr_key(f, pb, fb, &nb, &bb))
        return false;
    if (ba != bb) return false;
    /* Allow pb to omit the [rawValue, _storage, _buffer] prefix when matching Array.count apply. */
    if (na == nb) {
        for (uint32_t k = 0; k < na; k++) if (fa[k] != fb[k]) return false;
        return true;
    }
    if (na == nb + 3u) {
        for (uint32_t k = 0; k < nb; k++) if (fa[3u + k] != fb[k]) return false;
        return true;
    }
    if (nb == na + 3u) {
        for (uint32_t k = 0; k < na; k++) if (fb[3u + k] != fa[k]) return false;
        return true;
    }
    return false;
}

static bool lp_is_count_of_raw_addr(const IrValue *v, const IrValue *raw_addr, int depth) {
    if (!v || !raw_addr || depth > 4) return false;
    v = lp_unwrap_int(v);
    if (!v) return false;
    const IrValue *rv = lp_array_count_raw(v);
    if (rv && rv->def && rv->def->op == IR_LOAD_OP && rv->def->operand_count == 1) {
        if (lp_addr_key_eq(raw_addr, rv->def->operands[0])) return true;
    }
    /* Match Array.count apply on the same array address. */
    if (v->def && v->def->op == IR_APPLY_OP && v->def->operand_count == 2 &&
        v->def->operands[0] && v->def->operands[0]->def &&
        v->def->operands[0]->def->op == IR_FUNCTION_REF_OP &&
        v->def->operands[0]->def->at.func && v->def->operands[0]->def->at.func->symbol &&
        strcmp(v->def->operands[0]->def->at.func->symbol, "$sSa5countSivg") == 0) {
        const IrValue *arr = v->def->operands[1];
        if (arr && arr->def && (arr->def->op == IR_LOAD_OP || arr->def->op == IR_LOAD_BORROW_OP) &&
            arr->def->operand_count == 1) {
            if (lp_addr_key_eq(raw_addr, arr->def->operands[0])) return true;
        }
    }
    /* Match block param whose every incoming arg is a count of raw_addr. */
    if (!v->def && v->block && v->block->preds.count > 0 && v->block->preds.count <= 4) {
        for (uint32_t e = 0; e < v->block->preds.count; e++) {
            IrBlock *pr = v->block->preds.items[e];
            if (!pr->last) return false;
            bool found = false;
            for (uint32_t s = 0; s < pr->last->at.succ_count; s++) {
                if (pr->last->at.succs[s].block == v->block &&
                    v->index < pr->last->at.succs[s].count) {
                    const IrValue *arg = pr->last->operands[pr->last->at.succs[s].first + v->index];
                    if (!lp_is_count_of_raw_addr(arg, raw_addr, depth + 1)) return false;
                    found = true;
                }
            }
            if (!found) return false;
        }
        return true;
    }
    return false;
}

static bool lp_same_array_count(const IrValue *a, const IrValue *b) {
    a = lp_unwrap_int(a);
    b = lp_unwrap_int(b);
    if (!a || !b) return false;
    if (a == b || same_scalar_expr(a, b)) return true;
    const IrValue *ra = lp_array_count_raw(a);
    const IrValue *rb = lp_array_count_raw(b);
    if (ra && rb) {
        if (ra == rb) return true;
        const IrValue *la = lp_unwrap_bridge_load(ra);
        const IrValue *lb = lp_unwrap_bridge_load(rb);
        if (la && lb && la->def->operand_count == 1 && lb->def->operand_count == 1 &&
            lp_addr_key_eq(la->def->operands[0], lb->def->operands[0]))
            return true;
    }
    if (rb) {
        const IrValue *lb = lp_unwrap_bridge_load(rb);
        if (lb && lp_is_count_of_raw_addr(a, lb->def->operands[0], 0))
            return true;
    }
    if (ra) {
        const IrValue *la = lp_unwrap_bridge_load(ra);
        if (la && lp_is_count_of_raw_addr(b, la->def->operands[0], 0))
            return true;
    }
    return false;
}

static bool lp_no_clobber_between(const IrBlock *from, const IrInst *after_inst,
                                  const IrBlock *to, const IrFunc *f, Arena *arena) {
    if (from == to) return true;
    uint32_t bc = f->block_count ? f->block_count : 1;
    if (from->id >= bc || to->id >= bc) return false;
    /* Reverse-reach from `to` stopping at `from`, so side branches that cannot reach `to`
     * (such as slow-path exits) do not cause false clobbers. */
    bool *rev = ONE_NEW_N(arena, bool, bc);
    const IrBlock *rwl[64];
    uint32_t rt = 0, rh = 0;
    rwl[rt++] = to;
    rev[to->id] = true;
    while (rh < rt) {
        const IrBlock *cur = rwl[rh++];
        if (cur == from) continue;
        for (uint32_t e = 0; e < cur->preds.count; e++) {
            const IrBlock *pr = cur->preds.items[e];
            if (!pr || pr->id >= bc || rev[pr->id]) continue;
            if (rt >= 64) return false;
            rev[pr->id] = true;
            rwl[rt++] = pr;
        }
    }
    if (!rev[from->id]) return false;
    bool *vis = ONE_NEW_N(arena, bool, bc);
    const IrBlock *wl[64];
    uint32_t t = 0, h = 0;
    wl[t++] = from;
    vis[from->id] = true;
    while (h < t) {
        const IrBlock *cur = wl[h++];
        if (cur == to) continue;
        const IrInst *start = (cur == from && after_inst) ? after_inst->next : cur->first;
        for (const IrInst *ins = start; ins; ins = ins->next) {
            if (ir_may_call(ins)) return false;
            if (ins->op == IR_STORE_OP && ins->operand_count == 2) {
                const IrValue *dst = ins->operands[1];
                if (dst && dst->def && dst->def->op == IR_POINTER_TO_ADDRESS_OP &&
                    dst->def->operand_count == 1) {
                    const IrValue *ir = dst->def->operands[0];
                    if (ir && ir->def && ir->def->op == IR_INDEX_RAW_POINTER_OP &&
                        ir->def->operand_count == 2) {
                        int64_t off = 0;
                        if (parse_i64_lit(ir->def->operands[1], &off) && off == 16)
                            return false;
                    }
                }
            }
        }
        if (!cur->last || cur->last->at.succ_count == 0) return false;
        for (uint32_t s = 0; s < cur->last->at.succ_count; s++) {
            const IrBlock *nx = cur->last->at.succs[s].block;
            if (!nx || nx->id >= bc || !rev[nx->id]) continue;
            if (nx == to) continue;
            if (!vis[nx->id]) {
                if (t >= 64) return false;
                vis[nx->id] = true;
                wl[t++] = nx;
            }
        }
    }
    return true;
}

static bool lp_same_array_count_safe(const IrDom *dom, const IrFunc *f, Arena *arena,
                                     const IrValue *a, const IrValue *b) {
    if (!lp_same_array_count(a, b)) return false;
    const IrValue *ua = lp_unwrap_int(a), *ub = lp_unwrap_int(b);
    if (ua == ub || same_scalar_expr(ua, ub)) return true;
    const IrBlock *ba = ua->def ? ua->def->block : ua->block;
    const IrBlock *bb = ub->def ? ub->def->block : ub->block;
    if (!ba || !bb) return false;
    if (ba == bb) return true;
    if (ir_dominates(dom, (IrBlock *)ba, (IrBlock *)bb))
        return lp_no_clobber_between(ba, ua->def, bb, f, arena);
    if (ir_dominates(dom, (IrBlock *)bb, (IrBlock *)ba))
        return lp_no_clobber_between(bb, ub->def, ba, f, arena);
    return false;
}

static bool lp_match_2i_plus_k(const IrValue *v, const IrValue **i_out, int64_t *k_out) {
    v = lp_unwrap_int(v);
    if (!v || !v->def || v->def->op != IR_BUILTIN_OP || v->def->operand_count != 2 ||
        !sv_eq_lit(v->def->at.text, "add_Int64"))
        return false;
    int64_t c = 0;
    if (!parse_i64_lit(v->def->operands[1], &c)) return false;
    const IrValue *lhs = v->def->operands[0];
    if (lhs && lhs->def && lhs->def->op == IR_BUILTIN_OP && lhs->def->operand_count == 2) {
        if (sv_eq_lit(lhs->def->at.text, "mul_Int64")) {
            int64_t two = 0;
            if (parse_i64_lit(lhs->def->operands[1], &two) && two == 2 && (c == 1 || c == 2)) {
                *i_out = lp_unwrap_int(lhs->def->operands[0]);
                *k_out = c;
                return true;
            }
        } else if (sv_eq_lit(lhs->def->at.text, "shl_Int64")) {
            int64_t one = 0;
            if (parse_i64_lit(lhs->def->operands[1], &one) && one == 1 && (c == 1 || c == 2)) {
                *i_out = lp_unwrap_int(lhs->def->operands[0]);
                *k_out = c;
                return true;
            }
        } else if (sv_eq_lit(lhs->def->at.text, "add_Int64") && c == 1) {
            /* (2*i + 1) + 1 == 2*i + 2 */
            int64_t k0 = 0;
            if (lp_match_2i_plus_k(lhs, i_out, &k0) && k0 == 1) {
                *k_out = 2;
                return true;
            }
        }
    }
    return false;
}

static bool lp_match_parent_idx(const IrValue *v, const IrValue **i_out) {
    v = lp_unwrap_int(v);
    if (!v || !v->def || v->def->op != IR_BUILTIN_OP || v->def->operand_count != 2 ||
        !sv_eq_lit(v->def->at.text, "lshr_Int64"))
        return false;
    int64_t sh = 0;
    if (!parse_i64_lit(v->def->operands[1], &sh) || sh != 1) return false;
    const IrValue *sub = v->def->operands[0];
    if (!sub || !sub->def || sub->def->op != IR_BUILTIN_OP || sub->def->operand_count != 2 ||
        !sv_eq_lit(sub->def->at.text, "sub_Int64"))
        return false;
    int64_t one = 0;
    if (!parse_i64_lit(sub->def->operands[1], &one) || one != 1) return false;
    *i_out = lp_unwrap_int(sub->def->operands[0]);
    return true;
}

static bool lp_is_array_payload_store(const IrInst *ins);

static bool lp_is_array_type(const Ty *ty) {
    if (!ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    return d && d->kind == DCL_STRUCT && d->parent &&
           sv_eq_cstr(d->parent->name, "Swift") && sv_eq_cstr(d->name, "Array");
}

static bool lp_is_count_preserving_call(const IrInst *ins) {
    if (!ins || ins->op != IR_APPLY_OP || !ins->operand_count ||
        !ins->operands[0] || !ins->operands[0]->def ||
        ins->operands[0]->def->op != IR_FUNCTION_REF_OP ||
        !ins->operands[0]->def->at.func || !ins->operands[0]->def->at.func->symbol)
        return false;
    const char *sym = ins->operands[0]->def->at.func->symbol;
    if (strcmp(sym, "swift_isUniquelyReferenced_nonNull_native") == 0 ||
        strcmp(sym, "$sSayxSicig") == 0)
        return true;
    if (strcmp(sym, "$sSMsE6swapAtyy5IndexQz_ACtF") == 0 && ins->operand_count >= 2) {
        if (ins->at.sig) {
            uint32_t inout_cnt = 0;
            bool arr_ok = false;
            for (uint32_t k = 0; k < ins->at.sig->param_count && 1u + k < ins->operand_count; k++) {
                if (ins->at.sig->params[k].conv == IR_INDIRECT_INOUT) {
                    inout_cnt++;
                    arr_ok = lp_is_array_type(ins->operands[1u + k]->ty);
                }
            }
            return inout_cnt == 1u && arr_ok;
        }
        const IrValue *recv = ins->operands[ins->operand_count - 1];
        return recv && recv->is_addr && lp_is_array_type(recv->ty);
    }
    return false;
}

static bool lp_ptr_matches_count_storage(const IrValue *p, const IrValue *cnt_raw,
                                         const IrValue *cnt_load) {
    if (!p || !cnt_raw) return false;
    for (int d = 0; d < 12 && p && p->def; d++) {
        if (p == cnt_raw) return true;
        IrOp op = p->def->op;
        if ((op == IR_INDEX_RAW_POINTER_OP || op == IR_POINTER_TO_ADDRESS_OP ||
             op == IR_ADDRESS_TO_POINTER_OP || op == IR_BEGIN_ACCESS_OP ||
             op == IR_BEGIN_BORROW_OP || op == IR_STRUCT_EXTRACT_OP) &&
            p->def->operand_count >= 1) {
            p = p->def->operands[0];
            continue;
        }
        if (op == IR_BUILTIN_OP && p->def->operand_count >= 1 &&
            (sv_eq_lit(p->def->at.text, "inttoptr_RawPointer") ||
             sv_eq_lit(p->def->at.text, "inttoptr_Word") ||
             sv_eq_lit(p->def->at.text, "and_Int64") ||
             sv_eq_lit(p->def->at.text, "and_Word") ||
             sv_eq_lit(p->def->at.text, "castBitPatternFromBridgeObject"))) {
            p = p->def->operands[0];
            continue;
        }
        if ((op == IR_LOAD_OP || op == IR_LOAD_BORROW_OP) &&
            p->def->operand_count == 1 && cnt_load && cnt_load->def &&
            cnt_load->def->operand_count == 1 &&
            lp_addr_key_eq(p->def->operands[0], cnt_load->def->operands[0])) {
            return true;
        }
        break;
    }
    return p && p == cnt_raw;
}

static uint32_t lp_loop_elem_shift_ge3(IrModule *m, const IrFunc *f, const NatLoop *L, const IrValue *cnt) {
    /* Confirm loop contains no unsafe calls or stores to array header offset +16.
     * Tie stride >= 8 strictly to the exact storage whose `cnt` bounds the IV.
     * Returns 0 if unsafe, 1 if safe for direct 0 <= iv < cnt bounds checks (stride >= 1),
     * 2 if `cnt`'s exact storage has element stride >= 8 (cnt < 2^60 so 2*i+2 cannot overflow). */
    const IrValue *cnt_raw = lp_array_count_raw(cnt);
    if (!cnt_raw) return 0u;
    const IrValue *cnt_load = lp_unwrap_bridge_load(cnt_raw);
    bool saw_any = false;
    bool saw_ge3 = false;
    if (cnt_load && cnt_load->ty && lp_is_array_type(cnt_load->ty) &&
        cnt_load->ty->as.nominal.arg_count == 1 && m && m->cx) {
        const TlInfo *eti = tl_info(m->cx, cnt_load->ty->as.nominal.args[0],
                                    f ? f->generics : NULL);
        if (eti && eti->is.known && eti->fixed && eti->stride >= 1u) {
            saw_any = true;
            if (eti->stride >= 8u) saw_ge3 = true;
        }
    }
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        for (const IrInst *ins = L->blocks.items[bi]->first; ins; ins = ins->next) {
            if (ir_may_call(ins) && !lp_is_count_preserving_call(ins))
                return 0u;
            if (ins->op == IR_STORE_OP && ins->operand_count == 2 &&
                !lp_is_array_payload_store(ins)) {
                const IrValue *dst = ins->operands[1];
                if (dst && dst->def && dst->def->op == IR_POINTER_TO_ADDRESS_OP &&
                    dst->def->operand_count == 1) {
                    const IrValue *ir = dst->def->operands[0];
                    if (ir && ir->def && ir->def->op == IR_INDEX_RAW_POINTER_OP &&
                        ir->def->operand_count == 2) {
                        int64_t off = 0;
                        if (parse_i64_lit(ir->def->operands[1], &off) && off == 16)
                            return 0u;
                    }
                }
            }
            if (ins->op == IR_INDEX_RAW_POINTER_OP && ins->operand_count == 2 &&
                lp_ptr_matches_count_storage(ins->operands[0], cnt_raw, cnt_load)) {
                saw_any = true;
                const IrValue *off = lp_unwrap_int(ins->operands[1]);
                if (off && off->def && off->def->op == IR_BUILTIN_OP &&
                    off->def->operand_count == 2 &&
                    (sv_eq_lit(off->def->at.text, "add_Int64") ||
                     sv_eq_lit(off->def->at.text, "add_Word"))) {
                    int64_t hdr = 0;
                    if (parse_i64_lit(off->def->operands[0], &hdr) && hdr == 32)
                        off = lp_unwrap_int(off->def->operands[1]);
                    else if (parse_i64_lit(off->def->operands[1], &hdr) && hdr == 32)
                        off = lp_unwrap_int(off->def->operands[0]);
                }
                if (off && off->def && off->def->op == IR_BUILTIN_OP &&
                    off->def->operand_count == 2) {
                    if (sv_eq_lit(off->def->at.text, "shl_Int64")) {
                        int64_t sh = 0;
                        if (parse_i64_lit(off->def->operands[1], &sh) && sh >= 3 && sh <= 8)
                            saw_ge3 = true;
                    } else if (sv_eq_lit(off->def->at.text, "mul_Int64")) {
                        int64_t stride = 0;
                        if ((parse_i64_lit(off->def->operands[1], &stride) && stride >= 8 && stride <= 256) ||
                            (parse_i64_lit(off->def->operands[0], &stride) && stride >= 8 && stride <= 256))
                            saw_ge3 = true;
                    }
                }
            } else if (ins->op == IR_INDEX_ADDR_OP && ins->operand_count >= 1 &&
                       ins->operands[0] && ins->operands[0]->ty && m && m->cx &&
                       lp_ptr_matches_count_storage(ins->operands[0], cnt_raw, cnt_load)) {
                const TlInfo *ti = tl_info(m->cx, ins->operands[0]->ty, f ? f->generics : NULL);
                if (ti && ti->is.known && ti->fixed && ti->stride >= 1u) {
                    saw_any = true;
                    if (ti->stride >= 8u) saw_ge3 = true;
                }
            }
        }
    }
    return saw_ge3 ? 2u : (saw_any ? 1u : 0u);
}

static bool lp_is_dom_slt_cnt(const IrDom *dom, const NatLoop *L, const IrBlock *bb,
                              const IrValue *v, const IrValue *cnt) {
    v = lp_unwrap_int(v);
    if (!v) return false;
    for (uint32_t gj = 0; gj < L->blocks.count; gj++) {
        IrBlock *gb = L->blocks.items[gj];
        if (!gb->last || gb->last->op != IR_COND_BR_OP || gb->last->at.succ_count != 2) continue;
        IrBlock *tb = gb->last->at.succs[0].block;
        if (!tb || tb == gb || tb->preds.count != 1 || tb->preds.items[0] != gb ||
            !ir_dominates(dom, tb, (IrBlock *)bb))
            continue;
        const IrValue *c = gb->last->operands[0];
        if (c && c->def && c->def->op == IR_BUILTIN_OP && c->def->operand_count == 2 &&
            sv_eq_lit(c->def->at.text, "cmp_slt_Int64") &&
            lp_unwrap_int(c->def->operands[0]) == v &&
            lp_same_array_count(c->def->operands[1], cnt))
            return true;
    }
    return false;
}

static bool lp_is_dom_sgt_zero(const IrDom *dom, const NatLoop *L, const IrBlock *bb,
                               const IrValue *v) {
    v = lp_unwrap_int(v);
    if (!v) return false;
    for (uint32_t gj = 0; gj < L->blocks.count; gj++) {
        IrBlock *gb = L->blocks.items[gj];
        if (!gb->last || gb->last->op != IR_COND_BR_OP || gb->last->at.succ_count != 2) continue;
        IrBlock *tb = gb->last->at.succs[0].block;
        if (!tb || tb == gb || tb->preds.count != 1 || tb->preds.items[0] != gb ||
            !ir_dominates(dom, tb, (IrBlock *)bb))
            continue;
        const IrValue *c = gb->last->operands[0];
        if (c && c->def && c->def->op == IR_BUILTIN_OP && c->def->operand_count == 2 &&
            sv_eq_lit(c->def->at.text, "cmp_sgt_Int64") &&
            lp_unwrap_int(c->def->operands[0]) == v) {
            int64_t z = 0;
            if (parse_i64_lit(c->def->operands[1], &z) && z == 0) return true;
        }
    }
    return false;
}

/* Note: unused helper removed. */

static bool same_iv_unwrap(const IrValue *v, const IrValue *iv) {
    for (uint32_t d = 0; d < 4u && v; d++) {
        if (v == iv) return true;
        if (v->def && v->def->op == IR_STRUCT_EXTRACT_OP && v->def->operand_count == 1) {
            v = v->def->operands[0];
        } else if (v->def && v->def->op == IR_STRUCT_OP && v->def->operand_count == 1) {
            v = v->def->operands[0];
        } else if (!v->def && v->block && v->block->preds.count == 1u) {
            IrBlock *pb = v->block->preds.items[0];
            if (!pb || !pb->last || pb->last->at.succ_count != 1u ||
                pb->last->at.succs[0].block != v->block ||
                v->index >= pb->last->at.succs[0].count)
                break;
            v = pb->last->operands[pb->last->at.succs[0].first + v->index];
        } else {
            break;
        }
    }
    return false;
}

static bool is_loop_inv_param_passthrough(const NatLoop *L, const IrValue *v,
                                          const IrValue *p, const IrBlock *hdr,
                                          const IrValue **vis, uint32_t *nvis,
                                          uint32_t depth);

static bool lp_parse_nonneg_entry_min(const IrValue *v, int64_t *min_out, int depth) {
    v = lp_unwrap_int(v);
    if (!v || depth > 3) return false;
    int64_t ic = -1;
    if (parse_i64_lit(v, &ic)) {
        if (ic < 0) return false;
        *min_out = ic;
        return true;
    }
    if (!v->def && v->block && v->block->preds.count > 0 && v->block->preds.count <= 4u) {
        int64_t lo = INT64_MAX;
        for (uint32_t e = 0; e < v->block->preds.count; e++) {
            const IrBlock *pb = v->block->preds.items[e];
            if (!pb || !pb->last) return false;
            bool got = false;
            for (uint32_t s = 0; s < pb->last->at.succ_count; s++) {
                if (pb->last->at.succs[s].block == v->block &&
                    v->index < pb->last->at.succs[s].count) {
                    int64_t sub = -1;
                    if (!lp_parse_nonneg_entry_min(
                            pb->last->operands[pb->last->at.succs[s].first + v->index],
                            &sub, depth + 1))
                        return false;
                    if (sub < lo) lo = sub;
                    got = true;
                }
            }
            if (!got) return false;
        }
        *min_out = lo;
        return lo != INT64_MAX;
    }
    return false;
}

static bool elim_multi_latch_iv_bounds(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i1_ty || !L || !L->header || !L->header->params.count) return false;
    IrBlock *hdr = L->header;
    if (!hdr->last || hdr->last->op != IR_COND_BR_OP || hdr->last->at.succ_count != 2u)
        return false;
    const IrValue *cond = hdr->last->operands[0];
    if (!cond || !cond->def || cond->def->op != IR_BUILTIN_OP ||
        cond->def->operand_count != 2u || !sv_eq_lit(cond->def->at.text, "cmp_slt_Int64"))
        return false;
    IrBlock *body = hdr->last->at.succs[0].block;
    IrBlock *exit_bb = hdr->last->at.succs[1].block;
    if (!is_in_loop(L, body) || is_in_loop(L, exit_bb)) return false;
    ir_preds(f);
    if (body->preds.count != 1u || body->preds.items[0] != hdr) return false;

    IrValue *iv = cond->def->operands[0];
    IrValue *lim = cond->def->operands[1];
    if (!is_val_invariant(L, lim)) return false;
    int32_t iv_pi = -1;
    for (uint32_t pi = 0; pi < hdr->params.count; pi++) {
        if (hdr->params.items[pi] == iv) { iv_pi = (int32_t)pi; break; }
    }
    if (iv_pi < 0) return false;

    bool saw_entry = false, saw_back = false;
    int64_t iv_init_min = INT64_MAX;
    const IrValue *iv_next = NULL;
    /* Pre-scan backedges so `iv_next` is known regardless of predecessor order. */
    for (uint32_t k = 0; k < hdr->preds.count && !iv_next; k++) {
        IrBlock *pb = hdr->preds.items[k];
        IrInst *t = pb->last;
        if (!t || !is_in_loop(L, pb)) continue;
        for (uint32_t s = 0; s < t->at.succ_count; s++) {
            if (t->at.succs[s].block != hdr || (uint32_t)iv_pi >= t->at.succs[s].count)
                continue;
            const IrValue *sc = t->operands[t->at.succs[s].first + (uint32_t)iv_pi];
            if (sc->def && sc->def->op == IR_BUILTIN_OP && sc->def->operand_count == 2u &&
                sv_eq_lit(sc->def->at.text, "add_Int64")) {
                int64_t step = 0;
                if ((sc->def->operands[0] == iv && parse_i64_lit(sc->def->operands[1], &step) && step == 1) ||
                    (sc->def->operands[1] == iv && parse_i64_lit(sc->def->operands[0], &step) && step == 1)) {
                    iv_next = sc;
                    break;
                }
            }
        }
    }
    if (!iv_next) return false;
    for (uint32_t k = 0; k < hdr->preds.count; k++) {
        IrBlock *pb = hdr->preds.items[k];
        IrInst *t = pb->last;
        if (!t) return false;
        bool in_l = is_in_loop(L, pb);
        for (uint32_t s = 0; s < t->at.succ_count; s++) {
            if (t->at.succs[s].block != hdr) continue;
            if ((uint32_t)iv_pi >= t->at.succs[s].count) return false;
            IrValue *arg = t->operands[t->at.succs[s].first + (uint32_t)iv_pi];
            if (!in_l) {
                int64_t ic = -1;
                if (!lp_parse_nonneg_entry_min(arg, &ic, 0)) return false;
                if (ic < iv_init_min) iv_init_min = ic;
                saw_entry = true;
            } else {
                const IrValue *vis[32];
                uint32_t nvis = 0;
                if (!is_loop_inv_param_passthrough(L, arg, iv_next, hdr, vis, &nvis, 0))
                    return false;
                saw_back = true;
            }
        }
    }
    if (!saw_entry || !saw_back) return false;

    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;
    bool any = false;
    IrB cb = {.m = m, .f = f};
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        if (!ir_dominates(dom, body, bb)) continue;
        for (IrInst *i = bb->first; i; ) {
            IrInst *next = i->next;
            if (i->op == IR_COND_FAIL_OP && i->operand_count == 1 &&
                i->operands[0]->def && i->operands[0]->def->op == IR_BUILTIN_OP &&
                i->operands[0]->def->operand_count == 2u &&
                sv_eq_lit(i->operands[0]->def->at.text, "cmp_uge_Int64") &&
                same_iv_unwrap(i->operands[0]->def->operands[0], iv) &&
                is_array_count_eq_lim(f, i->operands[0]->def->operands[1], lim)) {
                IrInst *cmp_i = i->operands[0]->def;
                detach_and_drop_inst(i);
                if (cmp_i->block && cmp_i->result_count == 1 && cmp_i->results[0]->uses == 0)
                    detach_and_drop_inst(cmp_i);
                any = true;
            } else if (i->op == IR_COND_FAIL_OP && i->operand_count == 1 &&
                       i->operands[0]->def && i->operands[0]->def->op == IR_TUPLE_EXTRACT_OP &&
                       i->operands[0]->def->at.index == 1 &&
                       i->operands[0]->def->operands[0]->def &&
                       i->operands[0]->def->operands[0]->def->op == IR_BUILTIN_OP &&
                       i->operands[0]->def->operands[0]->def->operand_count == 3 &&
                       sv_eq_lit(i->operands[0]->def->operands[0]->def->at.text,
                                 "ssub_with_overflow_Int64")) {
                const IrInst *ov = i->operands[0]->def->operands[0]->def;
                int64_t cin = 1;
                const IrValue *lag = lp_unwrap_int(ov->operands[1]);
                if (parse_i64_lit(ov->operands[2], &cin) && cin == 0 &&
                    same_iv_unwrap(ov->operands[0], iv) &&
                    lag && !lag->def && lag->block == hdr && lag->index < hdr->params.count) {
                    bool lag_ok = true, le = false, lb = false;
                    uint32_t li = lag->index;
                    for (uint32_t e = 0; e < hdr->preds.count && lag_ok; e++) {
                        IrBlock *pr = hdr->preds.items[e];
                        if (!pr || !pr->last) { lag_ok = false; break; }
                        for (uint32_t s = 0; s < pr->last->at.succ_count && lag_ok; s++) {
                            if (pr->last->at.succs[s].block != hdr || li >= pr->last->at.succs[s].count)
                                continue;
                            const IrValue *ag = lp_unwrap_int(
                                pr->last->operands[pr->last->at.succs[s].first + li]);
                            if (!is_in_loop(L, pr)) {
                                int64_t lv = 0;
                                if (!lp_parse_nonneg_entry_min(ag, &lv, 0) || lv < 0 || lv > iv_init_min)
                                    lag_ok = false;
                                le = true;
                            } else {
                                const IrValue *vis[32];
                                uint32_t nvis = 0;
                                if (is_loop_inv_param_passthrough(L, ag, lag, hdr, vis, &nvis, 0) ||
                                    same_iv_unwrap(ag, iv)) {
                                    lb = true;
                                } else {
                                    lag_ok = false;
                                }
                            }
                        }
                    }
                    if (lag_ok && le && lb) {
                        cb.loc = i->loc;
                        cb.scope = i->scope;
                        detach_and_drop_inst(i);
                        any = true;
                    }
                }
            }
            i = next;
        }
    }
    return any;
}

/* Forward declarations for helpers defined below. */
static const IrValue *lp_bridge_bits_slot(const IrValue *addr);
static bool lp_slot_may_alias_bridge_store(const IrFunc *f, const IrValue *slot, const IrValue *dst);

/* Check whether `v` is the nonnative-or-null check on `bits`. */
static bool lp_is_nonnative_null_of(const IrValue *cond, const IrValue *bits) {
    if (!cond || !cond->def || cond->def->op != IR_BUILTIN_OP ||
        cond->def->operand_count != 2 || !sv_eq_lit(cond->def->at.text, "or_Int1"))
        return false;
    bool has_eq0 = false, has_tag = false;
    for (int side = 0; side < 2; side++) {
        const IrValue *op = cond->def->operands[side];
        if (!op || !op->def || op->def->op != IR_BUILTIN_OP || op->def->operand_count != 2)
            return false;
        int64_t lit = 0;
        if (sv_eq_lit(op->def->at.text, "cmp_eq_Int64") && op->def->operands[0] == bits &&
            parse_i64_lit(op->def->operands[1], &lit) && lit == 0) {
            has_eq0 = true;
        } else if (sv_eq_lit(op->def->at.text, "cmp_ne_Int64") &&
                   parse_i64_lit(op->def->operands[1], &lit) && lit == 0) {
            const IrValue *an = op->def->operands[0];
            int64_t mk = 0;
            if (an && an->def && an->def->op == IR_BUILTIN_OP && an->def->operand_count == 2 &&
                sv_eq_lit(an->def->at.text, "and_Int64") && an->def->operands[0] == bits &&
                parse_i64_lit(an->def->operands[1], &mk) &&
                mk == INT64_C(-4611686018427387903)) {
                has_tag = true;
            }
        }
    }
    return has_eq0 && has_tag;
}

/* Check whether an instruction inside a loop/region preserves uniqueness and
 * rawValue header bits of `raw_addr` (an array's BridgeStorage.rawValue field). */
static bool lp_is_dom_uniq_safe_call(const IrInst *ins, bool allow_getter) {
    if (!ins || ins->op != IR_APPLY_OP || !ins->operand_count ||
        !ins->operands[0] || !ins->operands[0]->def ||
        ins->operands[0]->def->op != IR_FUNCTION_REF_OP ||
        !ins->operands[0]->def->at.func || !ins->operands[0]->def->at.func->symbol)
        return false;
    const char *sym = ins->operands[0]->def->at.func->symbol;
    return strcmp(sym, "swift_isUniquelyReferenced_nonNull_native") == 0 ||
           (allow_getter && strcmp(sym, "$sSayxSicig") == 0);
}

static bool lp_inst_safe_for_dom_unique(const IrFunc *f, const IrInst *ins,
                                        const IrValue *raw_addr) {
    if (!ins) return true;
    if (lp_is_dom_uniq_safe_call(ins, true)) return true;
    if (ins->op == IR_BUILTIN_OP) {
        StrView bt = ins->at.text;
        if (is_pure_nontrapping_builtin(ins) ||
            sv_eq_lit(bt, "castBitPatternFromBridgeObject") ||
            sv_eq_lit(bt, "inttoptr_RawPointer") ||
            sv_eq_lit(bt, "inttoptr_Word") ||
            sv_eq_lit(bt, "ptrtoint_Int64") ||
            sv_eq_lit(bt, "sadd_with_overflow_Int64") ||
            sv_eq_lit(bt, "ssub_with_overflow_Int64") ||
            sv_eq_lit(bt, "smul_with_overflow_Int64"))
            return true;
    }
    if (ir_may_call(ins) || ir_may_suspend(ins) || ir_may_yield(ins)) return false;
    if (ins->op == IR_COPY_ADDR_OP || ins->op == IR_DESTROY_ADDR_OP ||
        ins->op == IR_COPY_VALUE_OP || ins->op == IR_DESTROY_VALUE_OP ||
        ins->op == IR_ASSIGN_OP)
        return false;
    if (ins->op == IR_STORE_OP) {
        if (lp_is_array_payload_store(ins)) return true;
        if (ins->operand_count == 2 && (ins->at.flags & IR_F_TRIVIAL)) {
            const IrValue *dst = ins->operands[1];
            while (dst && dst->def &&
                   (dst->def->op == IR_BEGIN_ACCESS_OP ||
                    dst->def->op == IR_STRUCT_ELEMENT_ADDR_OP) &&
                   dst->def->operand_count == 1)
                dst = dst->def->operands[0];
            if (dst && dst->def && dst->def->op == IR_ALLOC_STACK_OP &&
                !lp_slot_may_alias_bridge_store(f, raw_addr, ins->operands[1]))
                return true;
        }
        return false;
    }
    return true;
}

/* Eliminate loop-internal native+uniqueness checks on an Array rawValue address
 * when a dominating `is_unique(raw_addr)` check outside L guarantees uniqueness
 * and nothing on the path to L or inside L (ignoring slow-path exits) can copy
 * or replace the Array buffer. */
static bool elim_dom_unique_and_raw_in_loop(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    if (!m || !f || !L || !L->header || !f->blocks.count) return false;
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i1_ty) return false;

    /* Find a candidate load [trivial] of a BridgeStorage.rawValue field inside L
     * that feeds a swift_isUniquelyReferenced_nonNull_native call inside L. */
    const IrValue *cand_raw = NULL;
    bool has_uniq_call = false;
    for (uint32_t bi = 0; bi < L->blocks.count && !has_uniq_call; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (i->op == IR_APPLY_OP && i->operand_count == 2 &&
                i->operands[0] && i->operands[0]->def &&
                i->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                i->operands[0]->def->at.func && i->operands[0]->def->at.func->symbol &&
                strcmp(i->operands[0]->def->at.func->symbol,
                       "swift_isUniquelyReferenced_nonNull_native") == 0) {
                const IrValue *ip = i->operands[1];
                if (!ip || !ip->def || ip->def->op != IR_BUILTIN_OP ||
                    !sv_eq_lit(ip->def->at.text, "inttoptr_RawPointer") ||
                    ip->def->operand_count != 1)
                    continue;
                const IrValue *an = ip->def->operands[0];
                if (!an || !an->def || an->def->op != IR_BUILTIN_OP ||
                    !sv_eq_lit(an->def->at.text, "and_Int64") ||
                    an->def->operand_count != 2)
                    continue;
                const IrValue *bv = an->def->operands[0];
                if (bv && bv->def && bv->def->op == IR_LOAD_OP &&
                    (bv->def->at.flags & IR_F_TRIVIAL) && bv->def->operand_count == 1) {
                    const IrValue *sl = lp_bridge_bits_slot(bv->def->operands[0]);
                    if (sl) { cand_raw = sl; has_uniq_call = true; break; }
                }
            }
        }
    }
    if (!has_uniq_call || !cand_raw) return false;

    /* Compute blocks reachable inside L from header along fast edges only
     * (skipping the slow targets of nonnative-or-null and isUniquelyReferenced
     * checks on cand_raw). By induction, if cand_raw is native+unique on entry,
     * those slow edges are unreachable on every iteration. */
    uint32_t lbcap = f->block_count ? f->block_count : 1;
    bool *fast_in_l = ONE_NEW_N(arena, bool, lbcap);
    {
        IrBlock **q = ONE_NEW_N(arena, IrBlock *, L->blocks.count + 1u);
        uint32_t qh = 0, qt = 0;
        if (L->header->id < lbcap) { fast_in_l[L->header->id] = true; q[qt++] = L->header; }
        while (qh < qt) {
            IrBlock *bb = q[qh++];
            IrBlock *only_succ = NULL;
            if (bb->last && bb->last->op == IR_COND_BR_OP && bb->last->at.succ_count == 2) {
                const IrValue *c = bb->last->operands[0];
                if (c && c->def && c->def->op == IR_BUILTIN_OP && c->def->result_count == 1 &&
                    sv_eq_lit(c->def->at.text, "or_Int1")) {
                    for (int side = 0; side < 2; side++) {
                        const IrValue *op = c->def->operands[side];
                        if (op && op->def && op->def->op == IR_BUILTIN_OP &&
                            op->def->operand_count == 2 &&
                            sv_eq_lit(op->def->at.text, "cmp_eq_Int64")) {
                            const IrValue *bv = op->def->operands[0];
                            if (bv && bv->def && bv->def->op == IR_LOAD_OP &&
                                (bv->def->at.flags & IR_F_TRIVIAL) && bv->def->operand_count == 1) {
                                const IrValue *sl = lp_bridge_bits_slot(bv->def->operands[0]);
                                if (sl && lp_addr_key_eq(sl, cand_raw) &&
                                    lp_is_nonnative_null_of(c, bv)) {
                                    only_succ = bb->last->at.succs[1].block;
                                    break;
                                }
                            }
                        }
                    }
                } else if (c && c->def && c->def->op == IR_APPLY_OP &&
                           c->def->operand_count == 2 &&
                           c->def->operands[0] && c->def->operands[0]->def &&
                           c->def->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                           c->def->operands[0]->def->at.func &&
                           c->def->operands[0]->def->at.func->symbol &&
                           strcmp(c->def->operands[0]->def->at.func->symbol,
                                  "swift_isUniquelyReferenced_nonNull_native") == 0) {
                    const IrValue *ip = c->def->operands[1];
                    const IrValue *an = (ip && ip->def && ip->def->operand_count == 1)
                        ? ip->def->operands[0] : NULL;
                    const IrValue *bv = (an && an->def && an->def->operand_count == 2)
                        ? an->def->operands[0] : NULL;
                    if (bv && bv->def && bv->def->op == IR_LOAD_OP &&
                        (bv->def->at.flags & IR_F_TRIVIAL) && bv->def->operand_count == 1) {
                        const IrValue *sl = lp_bridge_bits_slot(bv->def->operands[0]);
                        if (sl && lp_addr_key_eq(sl, cand_raw))
                            only_succ = bb->last->at.succs[0].block;
                    }
                }
            }
            if (only_succ) {
                if (only_succ->id < lbcap && is_in_loop(L, only_succ) && !fast_in_l[only_succ->id]) {
                    fast_in_l[only_succ->id] = true;
                    q[qt++] = only_succ;
                }
                continue;
            }
            if (!bb->last) continue;
            for (uint32_t sc = 0; sc < bb->last->at.succ_count; sc++) {
                IrBlock *nx = bb->last->at.succs[sc].block;
                if (nx && nx->id < lbcap && is_in_loop(L, nx) && !fast_in_l[nx->id]) {
                    fast_in_l[nx->id] = true;
                    q[qt++] = nx;
                }
            }
        }
    }
    /* Check that every instruction in fast_in_l is safe. */
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        if (bb->id >= lbcap || !fast_in_l[bb->id]) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (!lp_inst_safe_for_dom_unique(f, i, cand_raw)) return false;
        }
    }

    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;

    /* Search for a dominating is_unique(raw_addr') outside L whose true edge
     * strictly dominates L->header, plus a dominating load [trivial] of raw_addr'. */
    IrBlock *dom_true_bb = NULL;
    IrValue *dom_bits = NULL;
    for (uint32_t bi = 0; bi < f->blocks.count && !dom_true_bb; bi++) {
        IrBlock *db = f->blocks.items[bi];
        if (is_in_loop(L, db) || !db->last || db->last->op != IR_COND_BR_OP ||
            db->last->at.succ_count != 2)
            continue;
        IrBlock *tb = db->last->at.succs[0].block;
        if (!tb || tb == db || tb->preds.count != 1 || tb->preds.items[0] != db ||
            !ir_dominates(dom, tb, L->header))
            continue;
        const IrValue *cond = db->last->operands[0];
        if (!cond || !cond->def || cond->def->op != IR_IS_UNIQUE_OP ||
            cond->def->operand_count != 1)
            continue;
        const IrValue *u_raw = cond->def->operands[0];
        if (!lp_addr_key_eq(u_raw, cand_raw)) continue;

        /* Find dominating load [trivial] of u_raw in db (or dominating block). */
        IrValue *bits = NULL;
        for (const IrInst *it = db->first; it; it = it->next) {
            if (it->op == IR_LOAD_OP && (it->at.flags & IR_F_TRIVIAL) &&
                it->operand_count == 1 && it->result_count == 1) {
                const IrValue *sl = lp_bridge_bits_slot(it->operands[0]);
                if (sl && lp_addr_key_eq(sl, cand_raw)) bits = it->results[0];
            }
        }
        if (!bits) continue;

        /* Verify every block strictly between tb (inclusive) and L->header (exclusive) is safe. */
        uint32_t bc = f->block_count ? f->block_count : 1;
        bool *rev = ONE_NEW_N(arena, bool, bc);
        const IrBlock *rwl[64];
        uint32_t rt = 0, rh = 0;
        if (L->header->id >= bc || tb->id >= bc) continue;
        rwl[rt++] = L->header;
        rev[L->header->id] = true;
        bool reach_ok = true;
        while (rh < rt && reach_ok) {
            const IrBlock *cur = rwl[rh++];
            if (cur == tb) continue;
            for (uint32_t e = 0; e < cur->preds.count; e++) {
                const IrBlock *pr = cur->preds.items[e];
                if (!pr || pr->id >= bc || rev[pr->id]) continue;
                if (rt >= 64) { reach_ok = false; break; }
                rev[pr->id] = true;
                rwl[rt++] = pr;
            }
        }
        if (!reach_ok || !rev[tb->id]) continue;
        bool path_ok = true;
        for (uint32_t b2 = 0; b2 < f->blocks.count && path_ok; b2++) {
            const IrBlock *cb = f->blocks.items[b2];
            if (!cb || cb->id >= bc || !rev[cb->id] || cb == L->header) continue;
            for (const IrInst *it = cb->first; it; it = it->next) {
                if (!lp_inst_safe_for_dom_unique(f, it, cand_raw)) { path_ok = false; break; }
            }
        }
        if (!path_ok) continue;
        dom_true_bb = tb;
        dom_bits = bits;
    }
    if (!dom_true_bb || !dom_bits) return false;

    bool changed = false;
    IrB cb = {.m = m, .f = f};
    /* Replace redundant rawValue loads, nonnative-or-null checks, and uniqueness calls
     * inside fast_in_l blocks. */
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        if (bb->id >= lbcap || !fast_in_l[bb->id]) continue;
        for (IrInst *i = bb->first; i; ) {
            IrInst *nx = i->next;
            if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL) &&
                i->operand_count == 1 && i->result_count == 1 &&
                i->results[0]->ty == dom_bits->ty) {
                const IrValue *sl = lp_bridge_bits_slot(i->operands[0]);
                if (sl && lp_addr_key_eq(sl, cand_raw)) {
                    replace_single_value(f, arena, i->results[0], dom_bits);
                    detach_and_drop_inst(i);
                    changed = true;
                }
            }
            i = nx;
        }
    }
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        if (bb->id >= lbcap || !fast_in_l[bb->id]) continue;
        for (IrInst *i = bb->first; i; ) {
            IrInst *nx = i->next;
            if (i->op == IR_BUILTIN_OP && i->result_count == 1 &&
                lp_is_nonnative_null_of(i->results[0], dom_bits)) {
                cb.loc = i->loc;
                cb.scope = i->scope;
                IrValue *z = emit_int_lit_at(&cb, i, i1_ty, 0);
                replace_single_value(f, arena, i->results[0], z);
                detach_and_drop_inst(i);
                changed = true;
            } else if (i->op == IR_APPLY_OP && i->operand_count == 2 && i->result_count == 1 &&
                       i->operands[0] && i->operands[0]->def &&
                       i->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                       i->operands[0]->def->at.func && i->operands[0]->def->at.func->symbol &&
                       strcmp(i->operands[0]->def->at.func->symbol,
                              "swift_isUniquelyReferenced_nonNull_native") == 0) {
                const IrValue *ip = i->operands[1];
                if (ip && ip->def && ip->def->op == IR_BUILTIN_OP &&
                    sv_eq_lit(ip->def->at.text, "inttoptr_RawPointer") &&
                    ip->def->operand_count == 1) {
                    const IrValue *an = ip->def->operands[0];
                    if (an && an->def && an->def->op == IR_BUILTIN_OP &&
                        sv_eq_lit(an->def->at.text, "and_Int64") &&
                        an->def->operand_count == 2 && an->def->operands[0] == dom_bits) {
                        cb.loc = i->loc;
                        cb.scope = i->scope;
                        IrValue *one = emit_int_lit_at(&cb, i, i1_ty, 1);
                        replace_single_value(f, arena, i->results[0], one);
                        detach_and_drop_inst(i);
                        changed = true;
                    }
                }
            }
            i = nx;
        }
    }
    return changed;
}

/* Eliminate checks in loops guarded by `p * p < lim` (overflow-checked) where `p`
 * starts at a constant >= 2 and increments by +1:
 *   - p >= 2 => cmp_eq(p, 0) == 0, cmp_sle(p, 0) == 0, cmp_sgt(p, 0) == 1
 *   - p < p*p < lim => cmp_uge(p, cnt) == 0 when cnt == lim */
static bool elim_square_bound_checks_in_loop(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    if (!m || !f || !L || !L->header || !L->header->last ||
        L->header->last->op != IR_COND_BR_OP || L->header->last->at.succ_count != 2)
        return false;
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i1_ty) return false;
    const IrValue *cond = L->header->last->operands[0];
    if (!cond || !cond->def || cond->def->op != IR_BUILTIN_OP ||
        cond->def->operand_count != 2 || !sv_eq_lit(cond->def->at.text, "cmp_slt_Int64"))
        return false;
    const IrValue *sq = cond->def->operands[0];
    const IrValue *lim = cond->def->operands[1];
    if (!sq || !sq->def || sq->def->op != IR_BUILTIN_OP ||
        sq->def->operand_count != 2 || !sv_eq_lit(sq->def->at.text, "mul_Int64") ||
        sq->def->operands[0] != sq->def->operands[1])
        return false;
    const IrValue *p_raw = lp_unwrap_int(sq->def->operands[0]);
    if (!p_raw || p_raw->def || p_raw->block != L->header) return false;
    uint32_t pi = p_raw->index;
    /* Confirm header confirms smul_with_overflow(p, p, 0) via cond_fail. */
    bool has_smul_cf = false;
    for (const IrInst *i = L->header->first; i; i = i->next) {
        if (i->op == IR_COND_FAIL_OP && i->operand_count == 1 &&
            i->operands[0]->def && i->operands[0]->def->op == IR_TUPLE_EXTRACT_OP &&
            i->operands[0]->def->at.index == 1 &&
            i->operands[0]->def->operands[0]->def &&
            i->operands[0]->def->operands[0]->def->op == IR_BUILTIN_OP &&
            sv_eq_lit(i->operands[0]->def->operands[0]->def->at.text,
                      "smul_with_overflow_Int64") &&
            i->operands[0]->def->operands[0]->def->operand_count == 3 &&
            lp_unwrap_int(i->operands[0]->def->operands[0]->def->operands[0]) == p_raw &&
            lp_unwrap_int(i->operands[0]->def->operands[0]->def->operands[1]) == p_raw) {
            int64_t cin = 1;
            if (parse_i64_lit(i->operands[0]->def->operands[0]->def->operands[2], &cin) && cin == 0)
                has_smul_cf = true;
        }
    }
    if (!has_smul_cf) return false;
    /* Confirm all entry edges pass literal >= 2 and all backedges pass p + 1. */
    bool saw_entry = false, saw_back = false;
    for (uint32_t e = 0; e < L->header->preds.count; e++) {
        IrBlock *pr = L->header->preds.items[e];
        if (!pr || !pr->last) return false;
        for (uint32_t s = 0; s < pr->last->at.succ_count; s++) {
            if (pr->last->at.succs[s].block != L->header || pi >= pr->last->at.succs[s].count)
                continue;
            const IrValue *arg = lp_unwrap_int(pr->last->operands[pr->last->at.succs[s].first + pi]);
            if (!is_in_loop(L, pr)) {
                int64_t init_v = 0;
                if (!parse_i64_lit(arg, &init_v) || init_v < 2) return false;
                saw_entry = true;
            } else {
                if (!arg || !arg->def || arg->def->op != IR_BUILTIN_OP ||
                    arg->def->operand_count != 2 || !sv_eq_lit(arg->def->at.text, "add_Int64"))
                    return false;
                int64_t step = 0;
                if (!((lp_unwrap_int(arg->def->operands[0]) == p_raw &&
                       parse_i64_lit(arg->def->operands[1], &step) && step == 1) ||
                      (lp_unwrap_int(arg->def->operands[1]) == p_raw &&
                       parse_i64_lit(arg->def->operands[0], &step) && step == 1)))
                    return false;
                saw_back = true;
            }
        }
    }
    if (!saw_entry || !saw_back) return false;
    /* Rewrite checks strictly inside the true-branch body blocks (not header). */
    bool changed = false;
    IrB cb = {.m = m, .f = f};
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        if (bb == L->header) continue;
        for (IrInst *i = bb->first; i; ) {
            IrInst *nx = i->next;
            if (i->op == IR_BUILTIN_OP && i->operand_count == 2 && i->result_count == 1 &&
                lp_unwrap_int(i->operands[0]) == p_raw) {
                int64_t z = 1;
                int repl = -1;
                if (sv_eq_lit(i->at.text, "cmp_uge_Int64") &&
                    is_array_count_eq_lim(f, i->operands[1], lim)) {
                    repl = 0;
                } else if ((sv_eq_lit(i->at.text, "cmp_eq_Int64") ||
                            sv_eq_lit(i->at.text, "cmp_sle_Int64")) &&
                           parse_i64_lit(i->operands[1], &z) && z == 0) {
                    repl = 0;
                } else if (sv_eq_lit(i->at.text, "cmp_sgt_Int64") &&
                           parse_i64_lit(i->operands[1], &z) && z == 0) {
                    repl = 1;
                }
                if (repl >= 0) {
                    cb.loc = i->loc;
                    cb.scope = i->scope;
                    IrValue *lv = emit_int_lit_at(&cb, i, i1_ty, repl);
                    replace_single_value(f, arena, i->results[0], lv);
                    detach_and_drop_inst(i);
                    changed = true;
                }
            }
            i = nx;
        }
    }
    if (changed) {
        for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
            for (IrInst *i = L->blocks.items[bi]->first; i; ) {
                IrInst *nx = i->next;
                int64_t cf = 1;
                if (i->op == IR_COND_FAIL_OP && parse_i64_lit(i->operands[0], &cf) && cf == 0)
                    detach_and_drop_inst(i);
                i = nx;
            }
        }
    }
    return changed;
}

static bool fold_inv_header_params(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena);

static bool elim_dom_bounds_checks_in_loop(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    bool pre_any = fold_inv_header_params(m, f, L, arena);
    pre_any |= elim_dom_unique_and_raw_in_loop(m, f, L, arena);
    pre_any |= elim_multi_latch_iv_bounds(m, f, L, arena);
    pre_any |= elim_square_bound_checks_in_loop(m, f, L, arena);
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i1_ty) return pre_any;
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return pre_any;

    /* Collect invariant cmp_uge_Int64 counts used by cond_fail in L. */
    const IrValue *cnt = NULL;
    bool has_uge = false;
    for (uint32_t bi = 0; bi < L->blocks.count && !cnt; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (i->op == IR_BUILTIN_OP && i->operand_count == 2 && i->result_count == 1 &&
                sv_eq_lit(i->at.text, "cmp_uge_Int64") && is_val_invariant(L, i->operands[1]) &&
                lp_array_count_raw(i->operands[1]) != NULL) {
                cnt = i->operands[1];
                has_uge = true;
                break;
            }
        }
    }
    if (!has_uge || !cnt) return pre_any;
    uint32_t shift_safety = lp_loop_elem_shift_ge3(m, f, L, cnt);
    if (!shift_safety) return pre_any;

    /* Track local alloc_stack Int64/Int slots stored inside L (for unpromoted loops). */
    const IrValue *slots[8];
    uint32_t nslots = 0;
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        for (const IrInst *i = L->blocks.items[bi]->first; i; i = i->next) {
            if (i->op == IR_STORE_OP && i->operand_count == 2 && (i->at.flags & IR_F_TRIVIAL)) {
                const IrValue *ad = i->operands[1];
                if (ad && ad->def && ad->def->op == IR_BEGIN_ACCESS_OP && ad->def->operand_count == 1)
                    ad = ad->def->operands[0];
                if (ad && ad->def && ad->def->op == IR_ALLOC_STACK_OP && nslots < 8) {
                    bool dup = false;
                    for (uint32_t s = 0; s < nslots; s++) if (slots[s] == ad) dup = true;
                    if (!dup) slots[nslots++] = ad;
                }
            }
        }
    }

    uint32_t vcap = f->value_count ? f->value_count : 1;
    uint8_t *val_ok = ONE_NEW_N(arena, uint8_t, vcap);
    uint8_t slot_ok[8];
    memset(slot_ok, 0, sizeof(slot_ok));

    /* Collect loop-header params initialized to 0 or (cnt - 1).
     * For slot-based loops: check dominating store before loop is 0 or (cnt - 1). */
    uint8_t slot_init[8];
    memset(slot_init, 0, sizeof(slot_init));
    for (uint32_t s = 0; s < nslots; s++) {
        const IrValue *sl = slots[s];
        const IrInst *best_init = NULL;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            IrBlock *bb = f->blocks.items[b];
            if (is_in_loop(L, bb)) continue;
            if (!ir_dominates(dom, bb, L->header)) continue;
            for (const IrInst *i = bb->first; i; i = i->next) {
                if (i->op == IR_STORE_OP && i->operand_count == 2) {
                    const IrValue *ad = i->operands[1];
                    if (ad && ad->def && ad->def->op == IR_BEGIN_ACCESS_OP &&
                        ad->def->operand_count == 1)
                        ad = ad->def->operands[0];
                    if (ad == sl) best_init = i;
                }
            }
        }
        if (best_init) {
            const IrValue *iv = lp_unwrap_int(best_init->operands[0]);
            int64_t lit = 0;
            if (parse_i64_lit(iv, &lit) && lit == 0) {
                slot_init[s] = 1; /* starts at 0 */
            } else if (iv && iv->def && iv->def->op == IR_BUILTIN_OP &&
                       iv->def->operand_count == 2 && sv_eq_lit(iv->def->at.text, "sub_Int64")) {
                int64_t one = 0;
                if (parse_i64_lit(iv->def->operands[1], &one) && one == 1 &&
                    lp_same_array_count(iv->def->operands[0], cnt))
                    slot_init[s] = 2; /* starts at cnt - 1 */
            }
        }
    }

    /* Optimistic candidate set for header block params initialized to 0 or (cnt-1). */
    bool *cand_param = ONE_NEW_N(arena, bool, vcap);
    uint8_t *cand_slot = ONE_NEW_N(arena, uint8_t, nslots ? nslots : 1);
    for (uint32_t p = 0; p < L->header->params.count; p++) {
        IrValue *hp = L->header->params.items[p];
        if (hp->id >= vcap) continue;
        bool ok_in = false;
        for (uint32_t e = 0; e < L->header->preds.count; e++) {
            IrBlock *pr = L->header->preds.items[e];
            if (is_in_loop(L, pr) || !pr->last) continue;
            for (uint32_t s = 0; s < pr->last->at.succ_count; s++) {
                if (pr->last->at.succs[s].block == L->header &&
                    p < pr->last->at.succs[s].count) {
                    const IrValue *arg = pr->last->operands[pr->last->at.succs[s].first + p];
                    const IrValue *ua = lp_unwrap_int(arg);
                    int64_t lit = 0;
                    if (parse_i64_lit(ua, &lit) && lit == 0) ok_in = true;
                    else if (ua && ua->def && ua->def->op == IR_BUILTIN_OP &&
                             ua->def->operand_count == 2 &&
                             sv_eq_lit(ua->def->at.text, "sub_Int64")) {
                        int64_t one = 0;
                        if (parse_i64_lit(ua->def->operands[1], &one) && one == 1 &&
                            lp_same_array_count(ua->def->operands[0], cnt))
                            ok_in = true;
                    }
                }
            }
        }
        if (ok_in) cand_param[hp->id] = true;
    }
    for (uint32_t s = 0; s < nslots; s++) if (slot_init[s]) cand_slot[s] = 1;

    /* Optimistic fixed-point shrink: keep only params/slots whose ALL incoming/stored
     * values are provably bounded under the current hypothesis. */
    for (int iter = 0; iter < 6; iter++) {
        bool shrunk = false;
        /* Mark all currently assumed header params & slots as ok for checking bodies. */
        memset(val_ok, 0, vcap);
        for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
            IrBlock *bb = L->blocks.items[bi];
            for (uint32_t p = 0; p < bb->params.count; p++) {
                IrValue *bp = bb->params.items[p];
                if (bp->id < vcap && cand_param[bp->id]) val_ok[bp->id] = 1;
            }
        }
        for (uint32_t s = 0; s < nslots; s++) slot_ok[s] = cand_slot[s];

        /* Propagate inside L: loads of ok slots, parent(ok_and_sgt0), 2*ok+k guarded by slt(cnt). */
        for (int piter = 0; piter < 6; piter++) {
            bool pchg = false;
            for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
                IrBlock *bb = L->blocks.items[bi];
                /* Check non-header block params: ok if ALL incoming args are ok! */
                if (bb != L->header) {
                    for (uint32_t p = 0; p < bb->params.count; p++) {
                        IrValue *bp = bb->params.items[p];
                        if (bp->id >= vcap || val_ok[bp->id]) continue;
                        bool all_ok = (bb->preds.count > 0);
                        for (uint32_t e = 0; e < bb->preds.count && all_ok; e++) {
                            IrBlock *pr = bb->preds.items[e];
                            if (!pr->last) { all_ok = false; break; }
                            bool found = false;
                            for (uint32_t sc = 0; sc < pr->last->at.succ_count; sc++) {
                                if (pr->last->at.succs[sc].block == bb &&
                                    p < pr->last->at.succs[sc].count) {
                                    const IrValue *arg = lp_unwrap_int(
                                        pr->last->operands[pr->last->at.succs[sc].first + p]);
                                    const IrValue *u = NULL;
                                    int64_t k = 0;
                                    bool aok = (arg && arg->id < vcap && val_ok[arg->id]);
                                    if (shift_safety >= 2u && !aok && lp_match_2i_plus_k(arg, &u, &k) && u &&
                                        u->id < vcap && val_ok[u->id]) {
                                        if (lp_is_dom_slt_cnt(dom, L, pr, arg, cnt)) {
                                            aok = true;
                                        } else if (sc == 0 && pr->last->op == IR_COND_BR_OP &&
                                                   pr->last->at.succ_count == 2) {
                                            /* If pr is a cond_br on a block param (e.g. short-circuit
                                             * && / || merge), arg is bounded on the true edge if
                                             * every predecessor supplying truthy (1) is dominated
                                             * by cmp_slt(arg, cnt). */
                                            const IrValue *cnd = lp_unwrap_int(pr->last->operands[0]);
                                            if (cnd && !cnd->def && cnd->block == pr &&
                                                pr->preds.count > 0) {
                                                bool edge_ok = true;
                                                for (uint32_t pe = 0; pe < pr->preds.count && edge_ok; pe++) {
                                                    IrBlock *gp = pr->preds.items[pe];
                                                    if (!gp || !gp->last) { edge_ok = false; break; }
                                                    for (uint32_t gs = 0; gs < gp->last->at.succ_count; gs++) {
                                                        if (gp->last->at.succs[gs].block != pr ||
                                                            cnd->index >= gp->last->at.succs[gs].count)
                                                            continue;
                                                        const IrValue *cv = lp_unwrap_int(
                                                            gp->last->operands[gp->last->at.succs[gs].first + cnd->index]);
                                                        int64_t cvl = -1;
                                                        if (parse_i64_lit(cv, &cvl) && cvl == 0) continue;
                                                        /* False edge of `cond_br cv, ..., pr` guarantees cv == 0. */
                                                        if (gp->last->op == IR_COND_BR_OP &&
                                                            gp->last->at.succ_count == 2 &&
                                                            gp->last->at.succs[1].block == pr &&
                                                            lp_unwrap_int(gp->last->operands[0]) == cv)
                                                            continue;
                                                        if (!lp_is_dom_slt_cnt(dom, L, gp, arg, cnt)) {
                                                            edge_ok = false;
                                                            break;
                                                        }
                                                    }
                                                }
                                                if (edge_ok) aok = true;
                                            }
                                        }
                                    }
                                    if (!aok) all_ok = false;
                                    found = true;
                                }
                            }
                            if (!found) all_ok = false;
                        }
                        if (all_ok) { val_ok[bp->id] = 1; pchg = true; }
                    }
                }
                for (const IrInst *i = bb->first; i; i = i->next) {
                    if (i->result_count != 1 || !i->results[0] || i->results[0]->id >= vcap)
                        continue;
                    IrValue *r = i->results[0];
                    if (val_ok[r->id]) continue;
                    const IrValue *u = NULL;
                    int64_t k = 0;
                    if (i->op == IR_LOAD_OP && i->operand_count == 1) {
                        const IrValue *ad = i->operands[0];
                        if (ad && ad->def && ad->def->op == IR_BEGIN_ACCESS_OP &&
                            ad->def->operand_count == 1)
                            ad = ad->def->operands[0];
                        for (uint32_t s = 0; s < nslots; s++) {
                            if (slots[s] == ad && slot_ok[s]) { val_ok[r->id] = 1; pchg = true; }
                        }
                    } else if ((i->op == IR_STRUCT_EXTRACT_OP || i->op == IR_STRUCT_OP) &&
                               i->operand_count == 1) {
                        const IrValue *op = i->operands[0];
                        if (op && op->id < vcap && val_ok[op->id]) {
                            val_ok[r->id] = 1; pchg = true;
                        }
                    } else if (lp_match_2i_plus_k(r, &u, &k) && u && u->id < vcap && val_ok[u->id]) {
                        /* Proven in-bounds wherever guarded by cmp_slt(r, cnt) — mark only at use site. */
                    } else if (lp_match_parent_idx(r, &u) && u && u->id < vcap && val_ok[u->id] &&
                               lp_is_dom_sgt_zero(dom, L, bb, u)) {
                        val_ok[r->id] = 1; pchg = true;
                    }
                }
            }
            if (!pchg) break;
        }

        /* Verify every candidate slot's stores inside L. */
        for (uint32_t s = 0; s < nslots; s++) {
            if (!cand_slot[s]) continue;
            bool ok = true;
            for (uint32_t bi = 0; bi < L->blocks.count && ok; bi++) {
                IrBlock *bb = L->blocks.items[bi];
                for (const IrInst *i = bb->first; i; i = i->next) {
                    if (i->op == IR_STORE_OP && i->operand_count == 2) {
                        const IrValue *ad = i->operands[1];
                        if (ad && ad->def && ad->def->op == IR_BEGIN_ACCESS_OP &&
                            ad->def->operand_count == 1)
                            ad = ad->def->operands[0];
                        if (ad != slots[s]) continue;
                        const IrValue *sv = lp_unwrap_int(i->operands[0]);
                        const IrValue *u = NULL;
                        int64_t k = 0;
                        bool vok = (sv && sv->id < vcap && val_ok[sv->id]);
                        if (shift_safety >= 2u && !vok && lp_match_2i_plus_k(sv, &u, &k) && u && u->id < vcap &&
                            val_ok[u->id] && lp_is_dom_slt_cnt(dom, L, bb, sv, cnt))
                            vok = true;
                        if (!vok) { ok = false; break; }
                    }
                }
            }
            if (!ok) { cand_slot[s] = 0; shrunk = true; }
        }

        /* Verify every candidate header param's backedges (and entry args). */
        for (uint32_t p = 0; p < L->header->params.count; p++) {
            IrValue *hp = L->header->params.items[p];
            if (hp->id >= vcap || !cand_param[hp->id]) continue;
            bool ok = true;
            for (uint32_t e = 0; e < L->header->preds.count && ok; e++) {
                IrBlock *pr = L->header->preds.items[e];
                if (!pr->last) { ok = false; break; }
                for (uint32_t sc = 0; sc < pr->last->at.succ_count && ok; sc++) {
                    if (pr->last->at.succs[sc].block != L->header ||
                        p >= pr->last->at.succs[sc].count)
                        continue;
                    const IrValue *arg = lp_unwrap_int(
                        pr->last->operands[pr->last->at.succs[sc].first + p]);
                    if (!is_in_loop(L, pr)) {
                        int64_t lit = 0;
                        bool init_ok = (parse_i64_lit(arg, &lit) && lit == 0);
                        if (!init_ok && arg && arg->def && arg->def->op == IR_BUILTIN_OP &&
                            arg->def->operand_count == 2 &&
                            sv_eq_lit(arg->def->at.text, "sub_Int64")) {
                            int64_t one = 0;
                            if (parse_i64_lit(arg->def->operands[1], &one) && one == 1 &&
                                lp_same_array_count(arg->def->operands[0], cnt))
                                init_ok = true;
                        }
                        if (!init_ok) ok = false;
                    } else {
                        const IrValue *u = NULL;
                        int64_t k = 0;
                        bool bok = (arg && arg->id < vcap && val_ok[arg->id]);
                        if (shift_safety >= 2u && !bok && lp_match_2i_plus_k(arg, &u, &k) && u && u->id < vcap &&
                            val_ok[u->id] && lp_is_dom_slt_cnt(dom, L, pr, arg, cnt))
                            bok = true;
                        if (!bok) ok = false;
                    }
                }
            }
            if (!ok) { cand_param[hp->id] = false; shrunk = true; }
        }
        if (!shrunk) break;
    }

    /* Rewrite proven cmp_uge_Int64(idx, cnt) -> 0, cmp_ult_Int64(idx, cnt) -> 1,
     * and drop proven-safe 2*i / 2*i+1 / 2*i+2 overflow checks inside L.
     * For safety when header param/slot starts at 0, require the cmp_uge/cmp_ult block to be
     * dominated by cmp_slt(2*base+k, cnt) or cmp_sgt(idx, 0) OR a block where cnt > 0 holds. */
    bool changed = false;
    IrB cb = {.m = m, .f = f};
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        for (IrInst *i = bb->first; i; ) {
            IrInst *next = i->next;
            if (shift_safety >= 2u && i->op == IR_TUPLE_EXTRACT_OP && i->operand_count == 1 && i->at.index == 1 &&
                i->result_count == 1) {
                const IrInst *ov = i->operands[0]->def;
                if (ov && ov->op == IR_BUILTIN_OP && ov->operand_count == 3) {
                    int64_t cin = 1, rhs = 0;
                    bool ov_safe = false;
                    if (parse_i64_lit(ov->operands[2], &cin) && cin == 0) {
                        const IrValue *lhs = lp_unwrap_int(ov->operands[0]);
                        const IrValue *u = NULL;
                        int64_t k = 0;
                        if (sv_eq_lit(ov->at.text, "smul_with_overflow_Int64") &&
                            parse_i64_lit(ov->operands[1], &rhs) && rhs == 2 &&
                            lhs && lhs->id < vcap && val_ok[lhs->id]) {
                            /* 0 <= lhs <= max(0, cnt-1) and cnt <= INT64_MAX/8 => 2*lhs <= INT64_MAX/4 */
                            ov_safe = true;
                        } else if (sv_eq_lit(ov->at.text, "sadd_with_overflow_Int64") &&
                                   parse_i64_lit(ov->operands[1], &rhs) && rhs == 1) {
                            if (lhs && lhs->def && lhs->def->op == IR_BUILTIN_OP &&
                                lhs->def->operand_count == 2 &&
                                (sv_eq_lit(lhs->def->at.text, "shl_Int64") ||
                                 sv_eq_lit(lhs->def->at.text, "mul_Int64"))) {
                                int64_t m2 = 0;
                                const IrValue *base = lp_unwrap_int(lhs->def->operands[0]);
                                if (parse_i64_lit(lhs->def->operands[1], &m2) &&
                                    ((sv_eq_lit(lhs->def->at.text, "shl_Int64") && m2 == 1) ||
                                     (sv_eq_lit(lhs->def->at.text, "mul_Int64") && m2 == 2)) &&
                                    base && base->id < vcap && val_ok[base->id]) {
                                    ov_safe = true;
                                }
                            } else if (lp_match_2i_plus_k(lhs, &u, &k) && k == 1 &&
                                       u && u->id < vcap && val_ok[u->id]) {
                                ov_safe = true;
                            }
                        }
                    }
                    if (ov_safe) {
                        cb.loc = i->loc;
                        cb.scope = i->scope;
                        IrValue *zero = emit_int_lit_at(&cb, i, i1_ty, 0);
                        replace_single_value(f, arena, i->results[0], zero);
                        detach_and_drop_inst(i);
                        changed = true;
                        i = next;
                        continue;
                    }
                }
            }
            bool is_uge = (i->op == IR_BUILTIN_OP && i->operand_count == 2 && i->result_count == 1 &&
                           sv_eq_lit(i->at.text, "cmp_uge_Int64"));
            bool is_ult = (i->op == IR_BUILTIN_OP && i->operand_count == 2 && i->result_count == 1 &&
                           sv_eq_lit(i->at.text, "cmp_ult_Int64"));
            if ((is_uge || is_ult) &&
                lp_same_array_count_safe(dom, f, arena, i->operands[1], cnt)) {
                const IrValue *idx = lp_unwrap_int(i->operands[0]);
                const IrValue *u = NULL;
                int64_t k = 0;
                bool safe = false;
                if (idx && idx->id < vcap && val_ok[idx->id]) {
                    /* Soundness for init=0: if idx is 0 at entry and we entered via
                     * cmp_slt(2*idx+1, cnt) or cmp_sgt(idx, 0), cnt > 0 is guaranteed. */
                    if (lp_is_dom_sgt_zero(dom, L, bb, idx) ||
                        lp_is_dom_slt_cnt(dom, L, bb, idx, cnt)) {
                        safe = true;
                    } else {
                        /* Check if bb is dominated by cmp_slt(2*base+k, cnt) or false edge of
                         * cmp_eq(a, b) between two proven values (since if cnt == 0, all
                         * 0-seeded values stay 0 and a != b is impossible). */
                        for (uint32_t gj = 0; gj < L->blocks.count && !safe; gj++) {
                            IrBlock *gb = L->blocks.items[gj];
                            if (!gb->last || gb->last->op != IR_COND_BR_OP ||
                                gb->last->at.succ_count != 2)
                                continue;
                            const IrValue *c = gb->last->operands[0];
                            if (!c || !c->def || c->def->op != IR_BUILTIN_OP ||
                                c->def->operand_count != 2)
                                continue;
                            IrBlock *tb = gb->last->at.succs[0].block;
                            IrBlock *fb = gb->last->at.succs[1].block;
                            if (shift_safety >= 2u && tb && tb != gb && tb->preds.count == 1 &&
                                tb->preds.items[0] == gb && ir_dominates(dom, tb, bb) &&
                                sv_eq_lit(c->def->at.text, "cmp_slt_Int64") &&
                                lp_same_array_count_safe(dom, f, arena, c->def->operands[1], cnt) &&
                                lp_match_2i_plus_k(c->def->operands[0], &u, &k) &&
                                u && u->id < vcap && val_ok[u->id]) {
                                safe = true;
                            } else if (fb && fb != gb && fb->preds.count == 1 &&
                                       fb->preds.items[0] == gb && ir_dominates(dom, fb, bb) &&
                                       sv_eq_lit(c->def->at.text, "cmp_eq_Int64")) {
                                const IrValue *eq0 = lp_unwrap_int(c->def->operands[0]);
                                const IrValue *eq1 = lp_unwrap_int(c->def->operands[1]);
                                if (eq0 && eq1 && eq0->id < vcap && eq1->id < vcap &&
                                    val_ok[eq0->id] && val_ok[eq1->id]) {
                                    /* Sound when all loop header entries are 0 (no cnt-1). */
                                    bool all_zero_init = true;
                                    for (uint32_t hp_i = 0; hp_i < L->header->params.count; hp_i++) {
                                        IrValue *hp = L->header->params.items[hp_i];
                                        if (hp->id >= vcap || !cand_param[hp->id]) continue;
                                        for (uint32_t e = 0; e < L->header->preds.count; e++) {
                                            IrBlock *pr = L->header->preds.items[e];
                                            if (is_in_loop(L, pr) || !pr->last) continue;
                                            for (uint32_t sc = 0; sc < pr->last->at.succ_count; sc++) {
                                                if (pr->last->at.succs[sc].block == L->header &&
                                                    hp_i < pr->last->at.succs[sc].count) {
                                                    const IrValue *ag = lp_unwrap_int(
                                                        pr->last->operands[pr->last->at.succs[sc].first + hp_i]);
                                                    int64_t z = 1;
                                                    if (!parse_i64_lit(ag, &z) || z != 0)
                                                        all_zero_init = false;
                                                }
                                            }
                                        }
                                    }
                                    if (all_zero_init) safe = true;
                                }
                            }
                        }
                    }
                } else if (shift_safety >= 2u && lp_match_2i_plus_k(idx, &u, &k) && u && u->id < vcap && val_ok[u->id] &&
                           lp_is_dom_slt_cnt(dom, L, bb, idx, cnt)) {
                    safe = true;
                }
                if (safe) {
                    cb.loc = i->loc;
                    cb.scope = i->scope;
                    IrValue *lit = emit_int_lit_at(&cb, i, i1_ty, is_ult ? 1 : 0);
                    replace_single_value(f, arena, i->results[0], lit);
                    detach_and_drop_inst(i);
                    changed = true;
                }
            }
            i = next;
        }
    }
    if (changed) {
        for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
            for (IrInst *i = L->blocks.items[bi]->first; i; ) {
                IrInst *next = i->next;
                int64_t cf = 0;
                if (i->op == IR_COND_FAIL_OP && parse_i64_lit(i->operands[0], &cf) && cf == 0)
                    detach_and_drop_inst(i);
                i = next;
            }
        }
    }
    return changed || pre_any;
}

static bool fold_nonneg_sdiv_pow2_in_loop(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    (void)m;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    if (!i64_ty) return false;
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;
    bool changed = false;
    IrB cb = {.m = m, .f = f};
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        for (IrInst *i = bb->first; i; ) {
            IrInst *next = i->next;
            if (i->op == IR_BUILTIN_OP && i->operand_count == 2 && i->result_count == 1 &&
                sv_eq_lit(i->at.text, "sdiv_Int64") && i->results[0]->ty == i64_ty) {
                int64_t d = 0;
                if (parse_i64_lit(i->operands[1], &d) && d > 1 && (d & (d - 1)) == 0) {
                    IrValue *sub = i->operands[0];
                    if (sub && sub->def && sub->def->op == IR_BUILTIN_OP &&
                        sub->def->operand_count == 2 && sv_eq_lit(sub->def->at.text, "sub_Int64")) {
                        int64_t one = 0;
                        if (parse_i64_lit(sub->def->operands[1], &one) && one == 1) {
                            IrValue *x = sub->def->operands[0];
                            /* Require a dominating cond_br on cmp_sgt_Int64(x, 0) true edge. */
                            bool nonneg = false;
                            for (uint32_t gj = 0; gj < L->blocks.count && !nonneg; gj++) {
                                IrBlock *gb = L->blocks.items[gj];
                                if (!gb->last || gb->last->op != IR_COND_BR_OP ||
                                    gb->last->at.succ_count != 2)
                                    continue;
                                IrBlock *tb = gb->last->at.succs[0].block;
                                if (!tb || tb == gb || tb->preds.count != 1 ||
                                    tb->preds.items[0] != gb || !ir_dominates(dom, tb, bb))
                                    continue;
                                const IrValue *c = gb->last->operands[0];
                                if (c && c->def && c->def->op == IR_BUILTIN_OP &&
                                    c->def->operand_count == 2 &&
                                    sv_eq_lit(c->def->at.text, "cmp_sgt_Int64") &&
                                    c->def->operands[0] == x) {
                                    int64_t z = 0;
                                    if (parse_i64_lit(c->def->operands[1], &z) && z == 0)
                                        nonneg = true;
                                }
                            }
                            if (nonneg) {
                                int64_t sh = 0;
                                for (int64_t t = d; t > 1; t >>= 1) sh++;
                                cb.loc = i->loc;
                                cb.scope = i->scope;
                                IrValue *shv = emit_int_lit_at(&cb, i, i64_ty, sh);
                                IrValue *nv = emit_bi(&cb, i, "lshr_Int64", i64_ty,
                                                      (IrValue *const[]){sub, shv}, 2);
                                replace_single_value(f, arena, i->results[0], nv);
                                detach_and_drop_inst(i);
                                changed = true;
                            }
                        }
                    }
                }
            }
            i = next;
        }
    }
    return changed;
}

static bool lp_match_add_inv_nonneg_iv(const IrFunc *f, const NatLoop *L, const IrValue *x,
                                       IrValue **inv_out, IrValue **iv_out,
                                       IrValue **init_out, IrValue **lim_out) {
    if (!L || !x || !x->def || x->def->op != IR_BUILTIN_OP ||
        x->def->operand_count != 2 || !sv_eq_lit(x->def->at.text, "add_Int64"))
        return false;
    IrValue *a = x->def->operands[0], *b = x->def->operands[1];
    IrValue *inv = NULL, *iv = NULL;
    if (is_val_invariant(L, a) && !is_val_invariant(L, b)) {
        inv = a; iv = b;
    } else if (is_val_invariant(L, b) && !is_val_invariant(L, a)) {
        inv = b; iv = a;
    } else {
        return false;
    }
    IrValue *init_v = NULL;
    IrValue *lim = NULL;
    if (!is_proven_nonneg_in_loop(f, L, iv)) {
        /* General case: iv is a header block param (or struct_extract) initialized to
         * loop-invariant `init_v` in preheader and stepped by +1 on the single latch. */
        if (!L->preheader || !L->preheader->last || L->preheader->last->op != IR_BR_OP ||
            L->latches.count != 1)
            return false;
        IrValue *hp = iv;
        const Dcl *fld = NULL;
        if (hp->def && hp->def->op == IR_STRUCT_EXTRACT_OP && hp->def->operand_count == 1 &&
            hp->def->at.decl) {
            fld = hp->def->at.decl;
            hp = hp->def->operands[0];
        }
        if (!hp || hp->def || hp->block != L->header) return false;
        if (hp->index >= L->preheader->last->operand_count) return false;
        IrBlock *lb = L->latches.items[0];
        if (!lb->last) return false;
        int32_t hsc = -1;
        for (uint32_t s = 0; s < lb->last->at.succ_count; s++) {
            if (lb->last->at.succs[s].block == L->header) { hsc = (int32_t)s; break; }
        }
        if (hsc < 0 || hp->index >= lb->last->at.succs[hsc].count) return false;
        IrValue *nx = lb->last->operands[lb->last->at.succs[hsc].first + hp->index];
        if (fld && nx->def && nx->def->op == IR_STRUCT_OP && nx->def->operand_count == 1)
            nx = nx->def->operands[0];
        int64_t step = 0;
        if ((!match_add_step(nx, hp, 64, &step) && !match_add_step(nx, iv, 64, &step)) ||
            step != 1)
            return false;
        IrValue *raw_init = L->preheader->last->operands[hp->index];
        if (fld && raw_init->def && raw_init->def->op == IR_STRUCT_OP &&
            raw_init->def->operand_count == 1)
            raw_init = raw_init->def->operands[0];
        if (!raw_init || !is_val_invariant(L, raw_init)) return false;
        init_v = raw_init;
    }
    /* Find a loop-invariant signed upper bound `iv < lim` or exit `iv == lim`. */
    for (uint32_t bi = 0; bi < L->blocks.count && !lim; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        if (!bb->last || bb->last->op != IR_COND_BR_OP || bb->last->at.succ_count != 2)
            continue;
        const IrValue *c = bb->last->operands[0];
        if (!c || !c->def || c->def->op != IR_BUILTIN_OP || c->def->operand_count != 2)
            continue;
        const IrValue *c0 = lp_unwrap_int(c->def->operands[0]);
        const IrValue *c1 = lp_unwrap_int(c->def->operands[1]);
        const IrValue *ivu = lp_unwrap_int(iv);
        IrBlock *tbb = bb->last->at.succs[0].block;
        IrBlock *fbb = bb->last->at.succs[1].block;
        bool t_in = is_in_loop(L, tbb), f_in = is_in_loop(L, fbb);
        if ((sv_eq_lit(c->def->at.text, "cmp_slt_Int64") && c0 == ivu &&
             is_val_invariant(L, c->def->operands[1]) && t_in && !f_in) ||
            (sv_eq_lit(c->def->at.text, "cmp_sgt_Int64") && c1 == ivu &&
             is_val_invariant(L, c->def->operands[0]) && t_in && !f_in)) {
            lim = (c0 == ivu) ? c->def->operands[1] : c->def->operands[0];
        } else if ((sv_eq_lit(c->def->at.text, "cmp_eq_Int64") && !t_in && f_in) ||
                   (sv_eq_lit(c->def->at.text, "cmp_ne_Int64") && t_in && !f_in)) {
            if (c0 == ivu && is_val_invariant(L, c->def->operands[1]))
                lim = c->def->operands[1];
            else if (c1 == ivu && is_val_invariant(L, c->def->operands[0]))
                lim = c->def->operands[0];
        }
        /* Also check cmp_eq(iv, lim) whose true successor is a direct exit trampoline (in L). */
        if (!lim && sv_eq_lit(c->def->at.text, "cmp_eq_Int64") && f_in &&
            tbb && tbb->last && tbb->last->op == IR_BR_OP &&
            tbb->last->at.succ_count == 1 && !is_in_loop(L, tbb->last->at.succs[0].block)) {
            if (c0 == ivu && is_val_invariant(L, c->def->operands[1]))
                lim = c->def->operands[1];
            else if (c1 == ivu && is_val_invariant(L, c->def->operands[0]))
                lim = c->def->operands[0];
        }
    }
    /* Also allow header-backedge bound `iv + 1 < limit` or `iv + 1 == limit` on latch. */
    if (!lim) {
        for (uint32_t li = 0; li < L->latches.count && !lim; li++) {
            IrBlock *lb = L->latches.items[li];
            if (!lb->last || lb->last->op != IR_COND_BR_OP || lb->last->at.succ_count != 2)
                continue;
            const IrValue *c = lb->last->operands[0];
            if (!c || !c->def || c->def->op != IR_BUILTIN_OP || c->def->operand_count != 2)
                continue;
            const IrValue *ivu = lp_unwrap_int(iv);
            const IrValue *c0 = lp_unwrap_int(c->def->operands[0]);
            if (sv_eq_lit(c->def->at.text, "cmp_slt_Int64") &&
                c0 && c0->def && c0->def->op == IR_BUILTIN_OP &&
                c0->def->operand_count == 2 && sv_eq_lit(c0->def->at.text, "add_Int64")) {
                int64_t one = 0;
                if (lp_unwrap_int(c0->def->operands[0]) == ivu &&
                    parse_i64_lit(c0->def->operands[1], &one) && one > 0 &&
                    is_val_invariant(L, c->def->operands[1])) {
                    lim = c->def->operands[1];
                }
            }
        }
    }
    if (!lim) return false;
    *inv_out = inv;
    *iv_out = iv;
    *init_out = init_v;
    *lim_out = lim;
    return true;
}

static bool lp_is_sub_one_of(const IrValue *m, const IrValue *d) {
    if (!m || !d || !m->def || m->def->op != IR_BUILTIN_OP ||
        m->def->operand_count != 2 || !sv_eq_lit(m->def->at.text, "sub_Int64"))
        return false;
    int64_t one = 0;
    return parse_i64_lit(m->def->operands[1], &one) && one == 1 &&
           same_scalar_expr(m->def->operands[0], d);
}

static bool fold_masked_cmp_uge_in_loop(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i1_ty) return false;
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;
    bool changed = false;
    IrB cb = {.m = m, .f = f};
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        for (IrInst *i = bb->first; i; ) {
            IrInst *next = i->next;
            if (i->op == IR_BUILTIN_OP && i->operand_count == 2 && i->result_count == 1 &&
                sv_eq_lit(i->at.text, "cmp_uge_Int64")) {
                const IrValue *lhs = i->operands[0];
                const IrValue *d = i->operands[1];
                if (lhs && lhs->def && lhs->def->op == IR_BUILTIN_OP &&
                    lhs->def->operand_count == 2 && sv_eq_lit(lhs->def->at.text, "and_Int64")) {
                    const IrValue *m_v = lp_is_sub_one_of(lhs->def->operands[1], d)
                        ? lhs->def->operands[1]
                        : (lp_is_sub_one_of(lhs->def->operands[0], d)
                           ? lhs->def->operands[0] : NULL);
                    if (m_v) {
                        bool d_pos = false;
                        for (uint32_t b = 0; b < f->blocks.count && !d_pos; b++) {
                            IrBlock *gb = f->blocks.items[b];
                            if (!gb->last || gb->last->op != IR_COND_BR_OP ||
                                gb->last->at.succ_count != 2)
                                continue;
                            IrBlock *tb = gb->last->at.succs[0].block;
                            if (!tb || tb == gb || tb->preds.count != 1 ||
                                tb->preds.items[0] != gb || !ir_dominates(dom, tb, bb))
                                continue;
                            const IrValue *c = gb->last->operands[0];
                            const IrValue *stack[8];
                            uint32_t sp = 0;
                            if (c) stack[sp++] = c;
                            while (sp && !d_pos) {
                                const IrValue *cur = stack[--sp];
                                if (!cur || !cur->def || cur->def->op != IR_BUILTIN_OP ||
                                    cur->def->operand_count != 2)
                                    continue;
                                if (sv_eq_lit(cur->def->at.text, "and_Int1")) {
                                    if (sp + 2 <= 8) {
                                        stack[sp++] = cur->def->operands[0];
                                        stack[sp++] = cur->def->operands[1];
                                    }
                                } else if (sv_eq_lit(cur->def->at.text, "cmp_sgt_Int64") &&
                                           same_scalar_expr(cur->def->operands[0], d)) {
                                    int64_t z = -1;
                                    if (parse_i64_lit(cur->def->operands[1], &z) && z == 0)
                                        d_pos = true;
                                }
                            }
                        }
                        if (d_pos) {
                            cb.loc = i->loc;
                            cb.scope = i->scope;
                            IrValue *z = emit_int_lit_at(&cb, i, i1_ty, 0);
                            replace_single_value(f, arena, i->results[0], z);
                            detach_and_drop_inst(i);
                            changed = true;
                        }
                    }
                }
            }
            i = next;
        }
    }
    if (changed) {
        for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
            for (IrInst *i = L->blocks.items[bi]->first; i; ) {
                IrInst *next = i->next;
                int64_t cf = 0;
                if (i->op == IR_COND_FAIL_OP && parse_i64_lit(i->operands[0], &cf) && cf == 0)
                    detach_and_drop_inst(i);
                i = next;
            }
        }
    }
    return changed;
}

static bool lp_inst_may_clobber_array_count(const IrInst *ins) {
    if (!ins) return false;
    if (ir_may_call(ins)) return true;
    if (ins->op == IR_STORE_OP && ins->operand_count == 2) {
        const IrValue *dst = ins->operands[1];
        if (dst && dst->def && dst->def->op == IR_POINTER_TO_ADDRESS_OP &&
            dst->def->operand_count == 1) {
            const IrValue *ir = dst->def->operands[0];
            if (ir && ir->def && ir->def->op == IR_INDEX_RAW_POINTER_OP &&
                ir->def->operand_count == 2) {
                int64_t off = 0;
                if (parse_i64_lit(ir->def->operands[1], &off) && off == 16)
                    return true;
            }
        }
    }
    return false;
}

static bool lp_range_has_no_clobber(const IrBlock *bb, const IrInst *after,
                                    const IrInst *before) {
    const IrInst *cur = after ? after->next : bb->first;
    while (cur && cur != before) {
        if (lp_inst_may_clobber_array_count(cur)) return false;
        cur = cur->next;
    }
    return cur == before;
}

/* Eliminate redundant cmp_uge_Int64(idx, cnt) dominated by an earlier
 * cond_fail(cmp_uge_Int64(idx, cnt')) on the same array count (with no
 * intervening call or header-count write), or by the true edge of a
 * cmp_slt_Int64(idx, cnt') guard when idx is proven non-negative. */
static bool elim_dup_cmp_uge_dom(IrModule *m, IrFunc *f, Arena *arena) {
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i1_ty || !f->blocks.count) return false;
    NatLoop loops_tmp[16];
    uint32_t nloops_dom = find_loops(f, arena, loops_tmp, 16);
    for (uint32_t li = 0; li < nloops_dom; li++)
        (void)ensure_preheader(f, &loops_tmp[li], arena);
    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;

    bool changed = false;
    IrB cb = {.m = m, .f = f};
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        for (IrInst *i = bb->first; i; ) {
            IrInst *next = i->next;
            if (i->op == IR_BUILTIN_OP && i->operand_count == 2 && i->result_count == 1 &&
                sv_eq_lit(i->at.text, "cmp_uge_Int64")) {
                const IrValue *idx = lp_unwrap_int(i->operands[0]);
                const IrValue *cnt = i->operands[1];
                bool safe = false;

                /* Case A: earlier dominating cond_fail(cmp_uge_Int64(idx, cnt')). */
                for (uint32_t bj = 0; bj < f->blocks.count && !safe; bj++) {
                    IrBlock *db = f->blocks.items[bj];
                    if (!ir_dominates(dom, db, bb)) continue;
                    for (const IrInst *cf = db->first; cf; cf = cf->next) {
                        if (db == bb && cf == i) break;
                        if (cf->op != IR_COND_FAIL_OP || cf->operand_count < 1) continue;
                        const IrValue *cv = cf->operands[0];
                        if (!cv || !cv->def || cv->def->op != IR_BUILTIN_OP ||
                            cv->def->operand_count != 2 ||
                            !sv_eq_lit(cv->def->at.text, "cmp_uge_Int64"))
                            continue;
                        if (lp_unwrap_int(cv->def->operands[0]) != idx) continue;
                        const IrValue *cnt2 = cv->def->operands[1];
                        if (!lp_same_array_count_safe(dom, f, arena, cnt, cnt2)) continue;
                        bool noclob = (db == bb)
                            ? lp_range_has_no_clobber(bb, cf, i)
                            : (lp_no_clobber_between(db, cf, bb, f, arena) &&
                               lp_range_has_no_clobber(bb, NULL, i));
                        if (noclob) {
                            safe = true;
                            break;
                        }
                    }
                }

                /* Case B: true edge of cmp_slt_Int64(idx, cnt') or false edge of
                 * cmp_sge_Int64(idx, cnt') where idx >= 0 is proven. */
                if (!safe) {
                    for (uint32_t li = 0; li < nloops_dom && !safe; li++) {
                        NatLoop *L = &loops_tmp[li];
                        if (!is_in_loop(L, bb)) continue;
                        if (!is_proven_nonneg_in_loop(f, L, idx)) continue;
                        for (uint32_t gi = 0; gi < L->blocks.count && !safe; gi++) {
                            IrBlock *gb = L->blocks.items[gi];
                            if (!gb->last || gb->last->op != IR_COND_BR_OP ||
                                gb->last->at.succ_count != 2)
                                continue;
                            const IrValue *gc = gb->last->operands[0];
                            if (!gc || !gc->def || gc->def->op != IR_BUILTIN_OP ||
                                gc->def->operand_count != 2)
                                continue;
                            IrBlock *in_b = NULL;
                            if (sv_eq_lit(gc->def->at.text, "cmp_slt_Int64"))
                                in_b = gb->last->at.succs[0].block;
                            else if (sv_eq_lit(gc->def->at.text, "cmp_sge_Int64"))
                                in_b = gb->last->at.succs[1].block;
                            else
                                continue;
                            if (!in_b || in_b == gb || in_b->preds.count != 1 ||
                                in_b->preds.items[0] != gb || !ir_dominates(dom, in_b, bb))
                                continue;
                            if (lp_unwrap_int(gc->def->operands[0]) != idx) continue;
                            const IrValue *cnt2 = gc->def->operands[1];
                            if (!lp_same_array_count_safe(dom, f, arena, cnt, cnt2)) continue;
                            if (lp_no_clobber_between(gb, gb->last, bb, f, arena) &&
                                lp_range_has_no_clobber(bb, NULL, i))
                                safe = true;
                        }
                    }
                }

                if (safe) {
                    cb.loc = i->loc;
                    cb.scope = i->scope;
                    IrValue *zero = emit_int_lit_at(&cb, i, i1_ty, 0);
                    replace_single_value(f, arena, i->results[0], zero);
                    detach_and_drop_inst(i);
                    changed = true;
                }
            }
            i = next;
        }
    }
    if (changed) {
        for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
            for (IrInst *i = f->blocks.items[bi]->first; i; ) {
                IrInst *next = i->next;
                int64_t cf = 0;
                if (i->op == IR_COND_FAIL_OP && parse_i64_lit(i->operands[0], &cf) && cf == 0)
                    detach_and_drop_inst(i);
                i = next;
            }
        }
    }
    return changed;
}

/* Match a trivial store into a heap Array element payload at offset >= 32. */
static bool lp_is_array_payload_store(const IrInst *ins) {
    if (!ins || ins->op != IR_STORE_OP || ins->operand_count != 2 ||
        !(ins->at.flags & IR_F_TRIVIAL))
        return false;
    const IrValue *p = ins->operands[1];
    while (p && p->def && p->def->operand_count == 1 &&
           (p->def->op == IR_STRUCT_ELEMENT_ADDR_OP || p->def->op == IR_POINTER_TO_ADDRESS_OP))
        p = p->def->operands[0];
    /* Peel field-offset writes inside a multi-word array element:
     * index_raw_pointer(address_to_pointer(index_addr(...)), field_off >= 0). */
    if (p && p->def && p->def->op == IR_INDEX_RAW_POINTER_OP && p->def->operand_count == 2) {
        int64_t foff = -1;
        const IrValue *abase = p->def->operands[0];
        if (parse_i64_lit(p->def->operands[1], &foff) && foff >= 0 &&
            abase && abase->def && abase->def->op == IR_ADDRESS_TO_POINTER_OP &&
            abase->def->operand_count == 1) {
            p = abase->def->operands[0];
        }
    }
    if (p && p->def && p->def->op == IR_ADDRESS_TO_POINTER_OP && p->def->operand_count == 1)
        p = p->def->operands[0];
    if (p && p->def && p->def->op == IR_INDEX_ADDR_OP && p->def->operand_count >= 1)
        p = p->def->operands[0];
    if (p && p->def && p->def->op == IR_POINTER_TO_ADDRESS_OP && p->def->operand_count == 1)
        p = p->def->operands[0];
    if (!p || !p->def || p->def->op != IR_INDEX_RAW_POINTER_OP || p->def->operand_count != 2)
        return false;
    const IrValue *off = p->def->operands[1];
    const IrValue *bp = p->def->operands[0];
    bool ok_off = false;
    int64_t lit = 0;
    if (parse_i64_lit(off, &lit) && lit >= 32) {
        ok_off = true;
    } else if (off && off->def && off->def->op == IR_BUILTIN_OP &&
               off->def->operand_count == 2 &&
               (sv_eq_lit(off->def->at.text, "add_Word") ||
                sv_eq_lit(off->def->at.text, "add_Int64"))) {
        int64_t l0 = 0, l1 = 0;
        if ((parse_i64_lit(off->def->operands[0], &l0) && l0 == 32) ||
            (parse_i64_lit(off->def->operands[1], &l1) && l1 == 32))
            ok_off = true;
    }
    return ok_off && bp && bp->def && bp->def->op == IR_BUILTIN_OP &&
           (sv_eq_lit(bp->def->at.text, "inttoptr_RawPointer") ||
            sv_eq_lit(bp->def->at.text, "inttoptr_Word"));
}

/* Match a trivial header count address `inttoptr(and(bits, ~7)) + 16`. */
static const IrValue *lp_hdr_count_addr_raw(const IrValue *addr) {
    if (!addr || !addr->def || addr->def->op != IR_POINTER_TO_ADDRESS_OP ||
        addr->def->operand_count != 1)
        return NULL;
    const IrValue *ir = addr->def->operands[0];
    if (!ir || !ir->def || ir->def->op != IR_INDEX_RAW_POINTER_OP ||
        ir->def->operand_count != 2)
        return NULL;
    int64_t off = 0;
    if (!parse_i64_lit(ir->def->operands[1], &off) || off != 16) return NULL;
    const IrValue *ip = ir->def->operands[0];
    if (!ip || !ip->def || ip->def->op != IR_BUILTIN_OP ||
        (!sv_eq_lit(ip->def->at.text, "inttoptr_RawPointer") &&
         !sv_eq_lit(ip->def->at.text, "inttoptr_Word")) ||
        ip->def->operand_count != 1)
        return NULL;
    const IrValue *an = ip->def->operands[0];
    if (!an || !an->def || an->def->op != IR_BUILTIN_OP ||
        (!sv_eq_lit(an->def->at.text, "and_Int64") &&
         !sv_eq_lit(an->def->at.text, "and_Word")) ||
        an->def->operand_count != 2)
        return NULL;
    return an->def->operands[0];
}

/* Match a trivial bridge-bits load address `pointer_to_address(address_to_pointer(slot))`. */
static const IrValue *lp_bridge_bits_slot(const IrValue *addr) {
    if (!addr || !addr->def || addr->def->op != IR_POINTER_TO_ADDRESS_OP ||
        addr->def->operand_count != 1)
        return NULL;
    const IrValue *ap = addr->def->operands[0];
    if (!ap || !ap->def || ap->def->op != IR_ADDRESS_TO_POINTER_OP ||
        ap->def->operand_count != 1)
        return NULL;
    const IrValue *s = ap->def->operands[0];
    return (s && s->is_addr) ? s : NULL;
}

static bool lp_slot_may_alias_bridge_store(const IrFunc *f, const IrValue *slot, const IrValue *dst) {
    if (!slot || !dst) return true;
    /* Distinct local alloc_stack slots cannot alias each other or @inout params. */
    const IrValue *sr = slot;
    for (int d = 0; d < 12 && sr && sr->def; d++) {
        if ((sr->def->op == IR_STRUCT_ELEMENT_ADDR_OP || sr->def->op == IR_BEGIN_ACCESS_OP) &&
            sr->def->operand_count == 1) {
            sr = sr->def->operands[0];
        } else if (sr->def->op == IR_LOAD_OP && sr->def->operand_count == 1 &&
                   (sr->def->at.flags & IR_F_TRIVIAL)) {
            const IrValue *sv = lp_single_stored_slot_val(f, sr->def->operands[0]);
            if (!sv) break;
            sr = sv;
        } else break;
    }
    const IrValue *dr = dst;
    for (int d = 0; d < 12 && dr && dr->def; d++) {
        if ((dr->def->op == IR_STRUCT_ELEMENT_ADDR_OP || dr->def->op == IR_BEGIN_ACCESS_OP) &&
            dr->def->operand_count == 1) {
            dr = dr->def->operands[0];
        } else if (dr->def->op == IR_LOAD_OP && dr->def->operand_count == 1 &&
                   (dr->def->at.flags & IR_F_TRIVIAL)) {
            const IrValue *sv = lp_single_stored_slot_val(f, dr->def->operands[0]);
            if (!sv) break;
            dr = sv;
        } else break;
    }
    if (sr && sr->def && sr->def->op == IR_ALLOC_STACK_OP &&
        dr && dr->def && dr->def->op == IR_ALLOC_STACK_OP && sr != dr)
        return false;
    /* An @inout param slot cannot alias a distinct local alloc_stack slot. */
    if (sr && !sr->def && sr->is_addr &&
        dr && dr->def && dr->def->op == IR_ALLOC_STACK_OP)
        return false;
    return true;
}

static bool lp_inst_clobbers_hdr_kind(const IrFunc *f, const IrInst *ins, bool is_count,
                                      const IrValue *key_slot_or_raw) {
    if (!ins) return false;
    /* is_unique is a pure refcount read; it never mutates heap or stack slots. */
    if (ins->op == IR_IS_UNIQUE_OP) return false;
    if (ir_may_call(ins)) return true;
    if (ins->op != IR_STORE_OP || ins->operand_count != 2) return false;
    const IrValue *dst = ins->operands[1];
    /* Heap element payload stores (>= +32) cannot overwrite +16 header counts
     * or local/inout BridgeObject storage slots. */
    if (lp_is_array_payload_store(ins)) return false;
    if (is_count) {
        /* Stores to local alloc_stack (trivial/init) cannot alias heap header +16. */
        if (ins->at.flags & (IR_F_TRIVIAL | IR_F_INIT)) {
            const IrValue *dr = dst;
            while (dr && dr->def &&
                   (dr->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                    dr->def->op == IR_BEGIN_ACCESS_OP) &&
                   dr->def->operand_count == 1)
                dr = dr->def->operands[0];
            if (dr && dr->def && dr->def->op == IR_ALLOC_STACK_OP) return false;
        }
        return true;
    }
    /* Bridge-bits slot load: safe across heap +16 count stores and non-aliasing stores. */
    if (lp_hdr_count_addr_raw(dst) != NULL) return false;
    return lp_slot_may_alias_bridge_store(f, key_slot_or_raw, dst);
}

static bool lp_no_hdr_clobber_between(const IrBlock *from, const IrInst *after_inst,
                                      const IrBlock *to, const IrFunc *f, Arena *arena,
                                      bool is_count, const IrValue *key) {
    if (from == to) {
        const IrInst *cur = after_inst ? after_inst->next : from->first;
        while (cur) {
            if (lp_inst_clobbers_hdr_kind(f, cur, is_count, key)) return false;
            cur = cur->next;
        }
        return true;
    }
    uint32_t bc = f->block_count ? f->block_count : 1;
    if (from->id >= bc || to->id >= bc) return false;
    bool *rev = ONE_NEW_N(arena, bool, bc);
    const IrBlock *rwl[64];
    uint32_t rhead = 0, rtail = 0;
    rev[to->id] = true;
    rwl[rtail++] = to;
    while (rhead < rtail) {
        const IrBlock *cur = rwl[rhead++];
        if (cur == from) continue;
        for (uint32_t p = 0; p < cur->preds.count; p++) {
            const IrBlock *pb = cur->preds.items[p];
            if (!pb || pb->id >= bc || rev[pb->id]) continue;
            rev[pb->id] = true;
            if (rtail >= 64) return false;
            rwl[rtail++] = pb;
        }
    }
    /* Also verify `from` itself from after_inst to end of block. */
    for (const IrInst *ins = after_inst ? after_inst->next : from->first; ins; ins = ins->next) {
        if (lp_inst_clobbers_hdr_kind(f, ins, is_count, key)) return false;
    }
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        const IrBlock *bb = f->blocks.items[b];
        if (bb == from || bb == to || bb->id >= bc || !rev[bb->id]) continue;
        for (const IrInst *ins = bb->first; ins; ins = ins->next) {
            if (lp_inst_clobbers_hdr_kind(f, ins, is_count, key)) return false;
        }
    }
    return true;
}

static bool lp_range_no_hdr_clobber(const IrFunc *f, const IrBlock *bb, const IrInst *after,
                                    const IrInst *before, bool is_count, const IrValue *key) {
    const IrInst *cur = after ? after->next : bb->first;
    while (cur && cur != before) {
        if (lp_inst_clobbers_hdr_kind(f, cur, is_count, key)) return false;
        cur = cur->next;
    }
    return cur == before;
}

static bool lp_same_hdr_count_base(const IrValue *ra, const IrValue *rb) {
    if (!ra || !rb) return false;
    if (ra == rb) return true;
    const IrValue *la = lp_unwrap_bridge_load(ra);
    const IrValue *lb = lp_unwrap_bridge_load(rb);
    return la && lb && la->def->operand_count == 1 && lb->def->operand_count == 1 &&
           lp_addr_key_eq(la->def->operands[0], lb->def->operands[0]);
}

static bool lp_is_non_escaping_bridge_root(const IrFunc *f, const IrValue *slot) {
    const IrValue *r = slot;
    for (int d = 0; d < 12 && r; d++) {
        if (r->def &&
            (r->def->op == IR_STRUCT_ELEMENT_ADDR_OP || r->def->op == IR_BEGIN_ACCESS_OP) &&
            r->def->operand_count == 1) {
            r = r->def->operands[0];
        } else if (r->def && r->def->op == IR_LOAD_OP && r->def->operand_count == 1 &&
                   (r->def->at.flags & IR_F_TRIVIAL)) {
            const IrValue *sv = lp_single_stored_slot_val(f, r->def->operands[0]);
            if (!sv) break;
            r = sv;
        } else {
            break;
        }
    }
    if (!r) return false;
    if (r->def && r->def->op == IR_ALLOC_STACK_OP) return is_non_escaping_local_array(f, r);
    /* Allow @inout / indirect parameter slots for trivial bit-pattern loads only. */
    if (!r->def && r->is_addr) return true;
    return false;
}

/* Forward dominating trivial Array header (+16 count) and BridgeObject-bits
 * loads/stores across element payload stores (>= +32) and non-aliasing stack stores. */
static bool fwd_array_header_loads(IrModule *m, IrFunc *f, Arena *arena) {
    (void)m;
    if (!f || !f->blocks.count) return false;
    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;

    bool changed = false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        for (IrInst *ld = bb->first; ld; ) {
            IrInst *next = ld->next;
            if (ld->op == IR_LOAD_OP && ld->operand_count == 1 && ld->result_count == 1 &&
                (ld->at.flags & IR_F_TRIVIAL)) {
                const IrValue *addr = ld->operands[0];
                const IrValue *cnt_raw = lp_hdr_count_addr_raw(addr);
                const IrValue *br_slot = cnt_raw ? NULL : lp_bridge_bits_slot(addr);
                bool is_count = (cnt_raw != NULL);
                const IrValue *key = is_count ? cnt_raw : br_slot;
                if (!key) { ld = next; continue; }
                if (!is_count && !lp_is_non_escaping_bridge_root(f, br_slot)) {
                    ld = next;
                    continue;
                }
                const Ty *lty = ld->results[0]->ty;
                IrValue *fwd = NULL;

                /* Search dominating blocks (including bb itself before ld). */
                for (uint32_t bj = 0; bj < f->blocks.count && !fwd; bj++) {
                    IrBlock *db = f->blocks.items[bj];
                    if (!ir_dominates(dom, db, bb)) continue;
                    /* Walk backwards from end (or ld) to pick the closest dominating def. */
                    IrInst *start = (db == bb) ? ld->prev : db->last;
                    for (IrInst *cur = start; cur; cur = cur->prev) {
                        IrValue *cand = NULL;
                        if (cur->op == IR_LOAD_OP && cur->operand_count == 1 &&
                            cur->result_count == 1 && (cur->at.flags & IR_F_TRIVIAL) &&
                            cur->results[0]->ty == lty) {
                            if (is_count) {
                                const IrValue *cr = lp_hdr_count_addr_raw(cur->operands[0]);
                                if (cr && lp_same_hdr_count_base(cnt_raw, cr))
                                    cand = cur->results[0];
                            } else {
                                const IrValue *bs = lp_bridge_bits_slot(cur->operands[0]);
                                if (bs && lp_addr_key_eq(br_slot, bs))
                                    cand = cur->results[0];
                            }
                        } else if (is_count && cur->op == IR_STORE_OP &&
                                   cur->operand_count == 2 && (cur->at.flags & IR_F_TRIVIAL) &&
                                   cur->operands[0]->ty == lty) {
                            const IrValue *cr = lp_hdr_count_addr_raw(cur->operands[1]);
                            if (cr && lp_same_hdr_count_base(cnt_raw, cr))
                                cand = cur->operands[0];
                        }
                        if (cand) {
                            bool noclob = (db == bb)
                                ? lp_range_no_hdr_clobber(f, bb, cur, ld, is_count, key)
                                : (lp_no_hdr_clobber_between(db, cur, bb, f, arena, is_count, key) &&
                                   lp_range_no_hdr_clobber(f, bb, NULL, ld, is_count, key));
                            if (noclob) {
                                fwd = cand;
                                break;
                            }
                        }
                        /* Early stop within this block if cur itself clobbers key. */
                        if (lp_inst_clobbers_hdr_kind(f, cur, is_count, key)) break;
                    }
                }
                if (fwd && fwd != ld->results[0]) {
                    replace_single_value(f, arena, ld->results[0], fwd);
                    detach_and_drop_inst(ld);
                    changed = true;
                }
            }
            ld = next;
        }
    }
    return changed;
}

static bool try_strength_reduce_srem_loop(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    if (is_opt_size(m)) return false;
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    IrBlock *ph = L->preheader;
    if (!ph || !ph->last || ph->last->op != IR_BR_OP) return false;
    if (f->block_count + 4u >= LP_MAX_BLOCKS) return false;

    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i64_ty || !i1_ty) return false;

    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        for (IrInst *si = bb->first; si && si != bb->last; si = si->next) {
            if (si->op != IR_BUILTIN_OP || si->operand_count != 2 || si->result_count != 1)
                continue;
            /* Simplify previously emitted signed pow2 rem:
             *   sub(x, and(add(x, and(ashr(x, 63), m)), ~m))  ->  and(x, m)
             * once scalar passes have exposed that x >= 0 across the loop. */
            if (sv_eq_lit(si->at.text, "sub_Int64")) {
                IrValue *x = si->operands[0];
                IrValue *q = si->operands[1];
                if (x && q && q->def && q->def->op == IR_BUILTIN_OP &&
                    sv_eq_lit(q->def->at.text, "and_Int64") && q->def->operand_count == 2) {
                    IrValue *t = q->def->operands[0];
                    if (t && t->def && t->def->op == IR_BUILTIN_OP &&
                        sv_eq_lit(t->def->at.text, "add_Int64") && t->def->operand_count == 2 &&
                        t->def->operands[0] == x) {
                        IrValue *adj = t->def->operands[1];
                        if (adj && adj->def && adj->def->op == IR_BUILTIN_OP &&
                            sv_eq_lit(adj->def->at.text, "and_Int64") &&
                            adj->def->operand_count == 2) {
                            IrValue *mask = adj->def->operands[0];
                            IrValue *m_v = adj->def->operands[1];
                            if (mask && mask->def && mask->def->op == IR_BUILTIN_OP &&
                                sv_eq_lit(mask->def->at.text, "ashr_Int64") &&
                                mask->def->operand_count == 2 &&
                                mask->def->operands[0] == x) {
                                int64_t sh = 0;
                                if (parse_i64_lit(mask->def->operands[1], &sh) && sh == 63 &&
                                    is_proven_nonneg_in_loop(f, L, x)) {
                                    IrB cb = {.m = m, .f = f, .loc = si->loc, .scope = si->scope};
                                    IrValue *fast_rem = emit_bi(&cb, si, "and_Int64", i64_ty,
                                                                (IrValue *const[]){x, m_v}, 2);
                                    replace_single_value(f, arena, si->results[0], fast_rem);
                                    detach_and_drop_inst(si);
                                    return true;
                                }
                            }
                        }
                    }
                }
                continue;
            }
            if (!sv_eq_lit(si->at.text, "srem_Int64")) continue;
            /* Avoid re-splitting our own bb_slow block (even when cond_fails were moved in). */
            if (si->next == bb->last && bb->last->op == IR_BR_OP &&
                bb->preds.count == 1 && bb->preds.items[0]->last &&
                bb->preds.items[0]->last->op == IR_COND_BR_OP &&
                bb->preds.items[0]->last->at.succ_count == 2 &&
                bb->preds.items[0]->last->at.succs[1].block == bb) {
                continue;
            }
            IrValue *x = si->operands[0];
            IrValue *d_orig = si->operands[1];
            if (!x || !d_orig || x->ty != i64_ty || d_orig->ty != i64_ty) continue;
            IrValue *d_peeled = peel_trivial_div(d_orig);
            const IrValue *inv_d = NULL, *nn_cond = NULL;
            int64_t d_lit = 0;
            bool is_const = (d_peeled && parse_i64_lit(d_peeled, &d_lit));
            if (!is_const && !is_val_invariant(L, d_orig)) {
                if (d_peeled && is_val_invariant(L, d_peeled) && d_peeled->ty == i64_ty) {
                    inv_d = d_peeled;
                } else if (!is_diamond_invariant_fast_val(L, d_peeled ? d_peeled : d_orig,
                                                          &inv_d, &nn_cond)) {
                    continue;
                }
            }

            if (is_const) {
                if (d_lit <= 0 || (d_lit & (d_lit - 1)) != 0) continue;
                IrB cb = {.m = m, .f = f, .loc = si->loc, .scope = si->scope};
                IrValue *sh63 = emit_int_lit_at(&cb, si, i64_ty, 63);
                IrValue *m_v = emit_int_lit_at(&cb, si, i64_ty, d_lit - 1);
                IrValue *nm_v = emit_int_lit_at(&cb, si, i64_ty, ~(d_lit - 1));
                IrValue *mask = emit_bi(&cb, si, "ashr_Int64", i64_ty,
                                        (IrValue *const[]){x, sh63}, 2);
                IrValue *adj = emit_bi(&cb, si, "and_Int64", i64_ty,
                                       (IrValue *const[]){mask, m_v}, 2);
                IrValue *t = emit_bi(&cb, si, "add_Int64", i64_ty,
                                     (IrValue *const[]){x, adj}, 2);
                IrValue *q = emit_bi(&cb, si, "and_Int64", i64_ty,
                                     (IrValue *const[]){t, nm_v}, 2);
                IrValue *rem = emit_bi(&cb, si, "sub_Int64", i64_ty,
                                       (IrValue *const[]){x, q}, 2);
                replace_single_value(f, arena, si->results[0], rem);
                detach_and_drop_inst(si);
                return true;
            }

            /* Runtime loop-invariant divisor: hoist pow2 check + masks to preheader. */
            IrValue *d_check = inv_d ? (IrValue *)inv_d : d_orig;
            if (!is_val_invariant(L, d_check) || d_check->ty != i64_ty) continue;
            /* Collect preceding same-block div-by-zero / INT64_MIN%-1 cond_fails
             * that are mathematically impossible when d_check > 0 (bb_fast). */
            IrInst *move_cfs[4];
            uint32_t nmove_cf = 0;
            for (IrInst *p = bb->first; p && p != si && nmove_cf < 4u; p = p->next) {
                if (p->op != IR_COND_FAIL_OP || p->operand_count != 1) continue;
                const IrValue *cv = p->operands[0];
                if (!cv || !cv->def || cv->def->op != IR_BUILTIN_OP) continue;
                bool is_safe_when_pos = false;
                if (sv_eq_lit(cv->def->at.text, "cmp_eq_Int64") && cv->def->operand_count == 2) {
                    int64_t lv = -1;
                    if ((cv->def->operands[0] == d_check && parse_i64_lit(cv->def->operands[1], &lv) && lv == 0) ||
                        (cv->def->operands[1] == d_check && parse_i64_lit(cv->def->operands[0], &lv) && lv == 0))
                        is_safe_when_pos = true;
                } else if (sv_eq_lit(cv->def->at.text, "and_Int1") && cv->def->operand_count == 2) {
                    for (uint32_t k = 0; k < 2 && !is_safe_when_pos; k++) {
                        const IrValue *ov = cv->def->operands[k];
                        if (ov && ov->def && ov->def->op == IR_BUILTIN_OP &&
                            sv_eq_lit(ov->def->at.text, "cmp_eq_Int64") &&
                            ov->def->operand_count == 2) {
                            int64_t lv = 0;
                            if ((ov->def->operands[0] == d_check && parse_i64_lit(ov->def->operands[1], &lv) && lv == -1) ||
                                (ov->def->operands[1] == d_check && parse_i64_lit(ov->def->operands[0], &lv) && lv == -1))
                                is_safe_when_pos = true;
                        }
                    }
                }
                if (is_safe_when_pos) move_cfs[nmove_cf++] = p;
            }
            /* Only safe to relocate cond_fails into bb_slow if no intervening op
             * between the cond_fail and si can trap or have observable side effects. */
            bool can_move_cf = (nmove_cf > 0);
            if (can_move_cf) {
                for (IrInst *p = move_cfs[0]; p && p != si; p = p->next) {
                    bool is_moved = false;
                    for (uint32_t k = 0; k < nmove_cf; k++) {
                        if (p == move_cfs[k]) { is_moved = true; break; }
                    }
                    if (is_moved) continue;
                    if (p->op == IR_COND_FAIL_OP || p->op == IR_STORE_OP ||
                        ir_may_call(p) || ir_may_suspend(p) || ir_may_yield(p)) {
                        can_move_cf = false;
                        break;
                    }
                }
            }
            IrB cb = {.m = m, .f = f, .loc = si->loc, .scope = si->scope};
            IrInst *ph_end = ph->last;
            IrValue *zero = emit_int_lit_at(&cb, ph_end, i64_ty, 0);
            IrValue *one = emit_int_lit_at(&cb, ph_end, i64_ty, 1);
            IrValue *neg1 = emit_int_lit_at(&cb, ph_end, i64_ty, -1);
            IrValue *d_pos = emit_bi(&cb, ph_end, "cmp_sgt_Int64", i1_ty,
                                     (IrValue *const[]){d_check, zero}, 2);
            IrValue *m_v = emit_bi(&cb, ph_end, "sub_Int64", i64_ty,
                                   (IrValue *const[]){d_check, one}, 2);
            IrValue *dm = emit_bi(&cb, ph_end, "and_Int64", i64_ty,
                                  (IrValue *const[]){d_check, m_v}, 2);
            IrValue *is_z = emit_bi(&cb, ph_end, "cmp_eq_Int64", i1_ty,
                                    (IrValue *const[]){dm, zero}, 2);
            IrValue *is_pow2 = emit_bi(&cb, ph_end, "and_Int1", i1_ty,
                                       (IrValue *const[]){d_pos, is_z}, 2);
            if (nn_cond) {
                IrValue *i1_one = emit_int_lit_at(&cb, ph_end, i1_ty, 1);
                IrValue *is_nat = emit_bi(&cb, ph_end, "xor_Int1", i1_ty,
                                          (IrValue *const[]){(IrValue *)nn_cond, i1_one}, 2);
                is_pow2 = emit_bi(&cb, ph_end, "and_Int1", i1_ty,
                                  (IrValue *const[]){is_pow2, is_nat}, 2);
            }
            IrValue *nn_inv = NULL, *nn_iv = NULL, *nn_init = NULL, *nn_lim = NULL;
            bool x_nonneg = is_proven_nonneg_in_loop(f, L, x);
            bool has_nn_guard = (!x_nonneg &&
                                 lp_match_add_inv_nonneg_iv(f, L, x, &nn_inv, &nn_iv,
                                                            &nn_init, &nn_lim) &&
                                 nn_inv && nn_inv->ty == i64_ty &&
                                 nn_lim && nn_lim->ty == i64_ty &&
                                 (!nn_init || nn_init->ty == i64_ty));
            if (has_nn_guard) {
                IrValue *i64_max = emit_int_lit_at(&cb, ph_end, i64_ty, INT64_MAX);
                IrValue *inv_nn = emit_bi(&cb, ph_end, "cmp_sge_Int64", i1_ty,
                                          (IrValue *const[]){nn_inv, zero}, 2);
                IrValue *lim_np = emit_bi(&cb, ph_end, "cmp_sle_Int64", i1_ty,
                                          (IrValue *const[]){nn_lim, zero}, 2);
                IrValue *max_inv = emit_bi(&cb, ph_end, "sub_Int64", i64_ty,
                                           (IrValue *const[]){i64_max, nn_lim}, 2);
                IrValue *inv_le = emit_bi(&cb, ph_end, "cmp_sle_Int64", i1_ty,
                                          (IrValue *const[]){nn_inv, max_inv}, 2);
                IrValue *no_ovf = emit_bi(&cb, ph_end, "or_Int1", i1_ty,
                                          (IrValue *const[]){lim_np, inv_le}, 2);
                IrValue *nn_ok = emit_bi(&cb, ph_end, "and_Int1", i1_ty,
                                         (IrValue *const[]){inv_nn, no_ovf}, 2);
                if (nn_init) {
                    IrValue *in_nn = emit_bi(&cb, ph_end, "cmp_sge_Int64", i1_ty,
                                             (IrValue *const[]){nn_init, zero}, 2);
                    IrValue *in_le = emit_bi(&cb, ph_end, "cmp_sle_Int64", i1_ty,
                                             (IrValue *const[]){nn_init, nn_lim}, 2);
                    IrValue *in_ok = emit_bi(&cb, ph_end, "and_Int1", i1_ty,
                                             (IrValue *const[]){in_nn, in_le}, 2);
                    nn_ok = emit_bi(&cb, ph_end, "and_Int1", i1_ty,
                                    (IrValue *const[]){nn_ok, in_ok}, 2);
                }
                is_pow2 = emit_bi(&cb, ph_end, "and_Int1", i1_ty,
                                  (IrValue *const[]){is_pow2, nn_ok}, 2);
            }
            IrValue *nm_v = emit_bi(&cb, ph_end, "xor_Int64", i64_ty,
                                    (IrValue *const[]){m_v, neg1}, 2);

            IrBlock *bb_fast = irb_block(&cb);
            IrBlock *bb_slow = irb_block(&cb);
            IrBlock *bb_cont = irb_block(&cb);
            IrValue *join_rem = irb_param(&cb, bb_cont, i64_ty, false, IR_NONE);
            replace_single_value(f, arena, si->results[0], join_rem);

            lp_split_block_after(f, si, bb_cont);

            if (can_move_cf) {
                for (uint32_t k = 0; k < nmove_cf; k++) unlink_inst(move_cfs[k]);
            }

            irb_at(&cb, bb);
            irb_cond_br(&cb, is_pow2, bb_fast, bb_slow);

            irb_at(&cb, bb_fast);
            IrValue *fast_rem = NULL;
            if (x_nonneg || has_nn_guard) {
                fast_rem = emit_bi(&cb, NULL, "and_Int64", i64_ty,
                                   (IrValue *const[]){x, m_v}, 2);
            } else {
                IrValue *sh63 = emit_int_lit_at(&cb, NULL, i64_ty, 63);
                IrValue *mask = emit_bi(&cb, NULL, "ashr_Int64", i64_ty,
                                        (IrValue *const[]){x, sh63}, 2);
                IrValue *adj = emit_bi(&cb, NULL, "and_Int64", i64_ty,
                                       (IrValue *const[]){mask, m_v}, 2);
                IrValue *t = emit_bi(&cb, NULL, "add_Int64", i64_ty,
                                     (IrValue *const[]){x, adj}, 2);
                IrValue *q = emit_bi(&cb, NULL, "and_Int64", i64_ty,
                                     (IrValue *const[]){t, nm_v}, 2);
                fast_rem = emit_bi(&cb, NULL, "sub_Int64", i64_ty,
                                   (IrValue *const[]){x, q}, 2);
            }
            irb_br(&cb, bb_cont, &fast_rem, 1);

            /* Place bb_fast immediately after bb so the hot pow2 path falls through. */
            if (f->blocks.count >= 3 && f->blocks.items[f->blocks.count - 3] == bb_fast) {
                uint32_t bb_pos = UINT32_MAX;
                for (uint32_t bi2 = 0; bi2 < f->blocks.count; bi2++) {
                    if (f->blocks.items[bi2] == bb) { bb_pos = bi2; break; }
                }
                if (bb_pos != UINT32_MAX && bb_pos + 1u < f->blocks.count - 3u) {
                    uint32_t fp = f->blocks.count - 3u;
                    for (uint32_t k = fp; k > bb_pos + 1u; k--)
                        f->blocks.items[k] = f->blocks.items[k - 1u];
                    f->blocks.items[bb_pos + 1u] = bb_fast;
                }
            }

            irb_at(&cb, bb_slow);
            if (can_move_cf) {
                for (uint32_t k = 0; k < nmove_cf; k++) {
                    IrInst *cf = move_cfs[k];
                    IrValue *cond_v = cf->operands[0];
                    if (cond_v && cond_v->def && cond_v->def->block == bb &&
                        cond_v->uses == 1 && cond_v->def->op == IR_BUILTIN_OP) {
                        IrInst *cd = cond_v->def;
                        for (uint32_t a = 0; a < cd->operand_count; a++) {
                            IrValue *op = cd->operands[a];
                            if (op && op->def && op->def->block == bb && op->uses == 1 &&
                                op->def->op == IR_BUILTIN_OP &&
                                is_pure_nontrapping_builtin(op->def)) {
                                append_inst_to_block(op->def, bb_slow);
                            }
                        }
                        append_inst_to_block(cd, bb_slow);
                    }
                    (void)irb_inst(&cb, IR_COND_FAIL_OP, cf->operands, cf->operand_count,
                                   &cf->at, NULL, 0);
                    for (uint32_t j = 0; j < cf->operand_count; j++) cf->operands[j]->uses--;
                }
            }
            IrValue *slow_rem = emit_bi(&cb, NULL, "srem_Int64", i64_ty,
                                        (IrValue *const[]){x, d_orig}, 2);
            irb_br(&cb, bb_cont, &slow_rem, 1);

            for (uint32_t k = 0; k < si->operand_count; k++) si->operands[k]->uses--;
            ir_preds(f);
            return true;
        }
    }
    return false;
}

static bool try_unroll_loop(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    LoopBound lb;
    if (!find_loop_bound(L, &lb)) return false;
    uint64_t trips = 0;
    if (compute_const_trip_count(&lb, &trips)) {
        if (try_full_unroll(m, f, L, &lb, trips, arena)) return true;
        if (trips <= 4) return false;
    }
    return try_partial_unroll(m, f, L, &lb, arena);
}

/* ---- Public API ---- */

static bool fold_empty_created_preheaders(IrFunc *f, Arena *arena, uint32_t min_id) {
    (void)arena;
    if (f->block_count <= min_id) return false;
    bool removed_any = false;
    bool progress = true;
    while (progress) {
        progress = false;
        for (uint32_t bi = 1; bi < f->blocks.count; bi++) {
            IrBlock *bb = f->blocks.items[bi];
            if (!bb || bb->id < min_id) continue;
            if (!bb->first || bb->first != bb->last || bb->first->op != IR_BR_OP) continue;
            IrInst *br = bb->first;
            if (br->at.succ_count != 1) continue;
            IrBlock *target = br->at.succs[0].block;
            if (!target || target == bb) continue;
            /* Only fold pure pass-through parameter forwarding. */
            if (br->operand_count != bb->params.count) continue;
            bool exact = true;
            for (uint32_t k = 0; k < br->operand_count; k++) {
                if (br->operands[k] != bb->params.items[k]) { exact = false; break; }
            }
            if (!exact) continue;
            for (uint32_t p = 0; p < bb->params.count; p++) {
                if (bb->params.items[p]->uses != 1u) { exact = false; break; }
            }
            if (!exact) continue;
            /* Redirect every edge targeting bb straight to target. */
            for (uint32_t j = 0; j < f->blocks.count; j++) {
                IrBlock *ob = f->blocks.items[j];
                if (!ob || ob == bb || !ob->last) continue;
                for (uint32_t s = 0; s < ob->last->at.succ_count; s++) {
                    if (ob->last->at.succs[s].block == bb)
                        ob->last->at.succs[s].block = target;
                }
            }
            for (uint32_t n = 0; n < br->operand_count; n++) {
                if (br->operands[n] && br->operands[n]->uses) br->operands[n]->uses--;
            }
            br->block = NULL;
            bb->first = bb->last = NULL;
            for (uint32_t k = bi; k + 1 < f->blocks.count; k++)
                f->blocks.items[k] = f->blocks.items[k + 1];
            f->blocks.count--;
            removed_any = true;
            progress = true;
            break;
        }
    }
    if (removed_any) ir_preds(f);
    return removed_any;
}

static bool drop_dead_stack_partial_apply(IrFunc *f, Arena *arena) {
    if (!f || !f->blocks.count) return false;
    bool any = false;
    bool progress = true;
    while (progress) {
        progress = false;
        for (uint32_t b = 0; b < f->blocks.count && !progress; b++) {
            IrBlock *bb = f->blocks.items[b];
            for (IrInst *pa = bb->first; pa; pa = pa->next) {
                if (pa->op != IR_PARTIAL_APPLY_OP || !(pa->at.flags & IR_F_ON_STACK) ||
                    pa->result_count != 1)
                    continue;
                bool own_ok = true;
                for (uint32_t k = 0; k < pa->operand_count; k++) {
                    if (pa->operands[k]->own != IR_NONE) { own_ok = false; break; }
                }
                if (!own_ok) continue;
                IrValue *pv = pa->results[0];
                InstVec dead_uses = {0};
                bool dead = true;
                for (uint32_t ub = 0; ub < f->blocks.count && dead; ub++) {
                    for (IrInst *u = f->blocks.items[ub]->first; u; u = u->next) {
                        for (uint32_t k = 0; k < u->operand_count; k++) {
                            if (u->operands[k] != pv) continue;
                            if ((u->op == IR_DEALLOC_STACK_OP && k == 0) ||
                                u->op == IR_DEBUG_VALUE_OP) {
                                *ONE_PUSH(arena, &dead_uses) = u;
                            } else {
                                dead = false;
                                break;
                            }
                        }
                        if (!dead) break;
                    }
                }
                if (!dead) continue;
                for (uint32_t k = 0; k < dead_uses.count; k++) {
                    if (dead_uses.items[k]->block) detach_and_drop_inst(dead_uses.items[k]);
                }
                detach_and_drop_inst(pa);
                any = true;
                progress = true;
                break;
            }
        }
    }
    return any;
}

static bool is_trivial_scalar_or_wrapped(OneCx *cx, const Ty *ty) {
    const Ty *cur = ty;
    for (uint32_t d = 0; d < LP_MAX_PATH_DEPTH && cur; d++) {
        if (is_trivial_scalar_builtin(cur)) return true;
        const Dcl *fd = NULL;
        if (!is_single_field_trivial_struct(cx, cur, &fd) || !fd) return false;
        cur = ty_of_member(cx, cur, fd, NULL);
    }
    return false;
}

static bool is_local_slot_initialized_before(const IrFunc *f, const IrDom *dom,
                                             const IrInst *ci, const IrValue *slot) {
    for (const IrInst *p = ci->prev; p; p = p->prev) {
        if (p->op == IR_STORE_OP && p->operand_count == 2 && p->operands[1] == slot)
            return true;
        if (p->op == IR_COPY_ADDR_OP && p->operand_count == 2 && p->operands[1] == slot)
            return true;
    }
    if (!dom) return false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (bb == ci->block || !ir_dominates(dom, bb, ci->block)) continue;
        for (const IrInst *p = bb->first; p; p = p->next) {
            if (p->op == IR_STORE_OP && p->operand_count == 2 && p->operands[1] == slot)
                return true;
            if (p->op == IR_COPY_ADDR_OP && p->operand_count == 2 && p->operands[1] == slot)
                return true;
        }
    }
    return false;
}

static bool lower_trivial_copy_addr(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || !f->blocks.count) return false;
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    bool has_cand = false;
    for (uint32_t b = 0; b < f->blocks.count && !has_cand; b++) {
        for (const IrInst *ci = f->blocks.items[b]->first; ci; ci = ci->next) {
            if (ci->op == IR_COPY_ADDR_OP && ci->operand_count == 2 && ci->result_count == 0) {
                has_cand = true;
                break;
            }
            if (ci->op == IR_DESTROY_ADDR_OP && ci->operand_count == 1 &&
                ci->operands[0] && ci->operands[0]->is_addr &&
                is_local_stack_addr(ci->operands[0]) &&
                is_trivial_scalar_or_wrapped(m->cx, ci->operands[0]->ty)) {
                has_cand = true;
                break;
            }
        }
    }
    if (!has_cand) return false;
    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);

    bool any = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *ci = bb->first; ci; ) {
            IrInst *next = ci->next;
            if (ci->op == IR_COPY_ADDR_OP && ci->operand_count == 2 && ci->result_count == 0) {
                IrValue *src = ci->operands[0];
                IrValue *dst = ci->operands[1];
                if (src && dst && src->is_addr && dst->is_addr && src->ty == dst->ty &&
                    is_local_stack_addr(src) && is_local_stack_addr(dst) &&
                    is_trivial_scalar_or_wrapped(m->cx, src->ty) &&
                    is_local_slot_initialized_before(f, dom, ci, src)) {
                    IrInst *ld = ir_insert_before(ci, IR_LOAD_OP, &src, 1,
                                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    if (ld && ld->result_count == 1) {
                        IrValue *sops[2] = {ld->results[0], dst};
                        (void)ir_insert_before(ci, IR_STORE_OP, sops, 2,
                                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                        detach_and_drop_inst(ci);
                        any = true;
                    }
                }
            } else if (ci->op == IR_DESTROY_ADDR_OP && ci->operand_count == 1 &&
                       ci->operands[0] && ci->operands[0]->is_addr &&
                       is_local_stack_addr(ci->operands[0]) &&
                       is_trivial_scalar_or_wrapped(m->cx, ci->operands[0]->ty)) {
                detach_and_drop_inst(ci);
                any = true;
            }
            ci = next;
        }
    }
    return any;
}

/* ---- Read-only @in_guaranteed parameter scalarization, load CSE, and header hoist ---- */

static bool lp_is_readonly_ing_ptr(const IrFunc *f, const IrValue *ptr, uint32_t depth) {
    if (!ptr || depth > 4u) return false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n] != ptr) continue;
                if (i->op == IR_INDEX_RAW_POINTER_OP && n == 0 && i->result_count == 1) {
                    if (!lp_is_readonly_ing_ptr(f, i->results[0], depth + 1u)) return false;
                } else if (i->op == IR_POINTER_TO_ADDRESS_OP && n == 0 && i->result_count == 1) {
                    const IrValue *a = i->results[0];
                    for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                        for (const IrInst *j = f->blocks.items[b2]->first; j; j = j->next) {
                            for (uint32_t m = 0; m < j->operand_count; m++) {
                                if (j->operands[m] != a) continue;
                                if (j->op != IR_LOAD_OP || m != 0 || !(j->at.flags & IR_F_TRIVIAL))
                                    return false;
                            }
                        }
                    }
                } else if (i->op == IR_DEBUG_VALUE_OP) {
                    continue;
                } else {
                    return false;
                }
            }
        }
    }
    return true;
}

static bool lp_is_readonly_ing_addr(OneCx *cx, const IrFunc *f, const IrValue *addr, uint32_t depth) {
    if (!addr || !addr->is_addr || depth > 4u) return false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n] != addr) continue;
                switch (i->op) {
                case IR_LOAD_OP:
                case IR_LOAD_BORROW_OP:
                case IR_COPY_ADDR_OP:
                    if (n != 0) return false;
                    break;
                case IR_BEGIN_ACCESS_OP:
                    if ((i->at.flags & IR_F_MUTABLE) || i->result_count != 1) return false;
                    if (!lp_is_readonly_ing_addr(cx, f, i->results[0], depth + 1u)) return false;
                    break;
                case IR_STRUCT_ELEMENT_ADDR_OP:
                    if (n != 0 || i->result_count != 1) return false;
                    if (!lp_is_readonly_ing_addr(cx, f, i->results[0], depth + 1u)) return false;
                    break;
                case IR_ADDRESS_TO_POINTER_OP:
                case IR_UNCHECKED_BITCAST_OP:
                    if (n != 0 || i->result_count != 1 ||
                        !lp_is_readonly_ing_ptr(f, i->results[0], 0))
                        return false;
                    break;
                case IR_APPLY_OP: {
                    /* By Swift's @in_guaranteed ABI contract, indirect calls only see
                     * @in_guaranteed parameters immutably unless passed @inout/@out. */
                    if (n == 0 || !i->operands[0]->def) return false;
                    const IrFunc *cf = (i->operands[0]->def->op == IR_FUNCTION_REF_OP)
                        ? i->operands[0]->def->at.func : NULL;
                    if (cf && cf->sig) {
                        uint32_t ind_res = 0;
                        for (uint32_t ri = 0; ri < cf->sig->result_count; ri++) {
                            if (cf->sig->results[ri].conv == IR_INDIRECT_OUT ||
                                cf->sig->results[ri].conv == IR_PACK_OUT)
                                ind_res++;
                        }
                        if (cf->sig->error &&
                            (cf->sig->error->conv == IR_INDIRECT_OUT ||
                             cf->sig->error->conv == IR_PACK_OUT))
                            ind_res++;
                        uint32_t narg = i->operand_count - 1u;
                        uint32_t p_off = 0;
                        if (i->operands[0]->def->result_count == 1 && i->operand_count > 1) {
                            if (narg == cf->sig->param_count) p_off = n - 1u;
                            else if (narg == cf->sig->param_count + ind_res && n - 1u >= ind_res)
                                p_off = n - 1u - ind_res;
                            else return false;
                            if (p_off < cf->sig->param_count &&
                                cf->sig->params[p_off].conv != IR_INDIRECT_IN_GUARANTEED)
                                return false;
                        } else {
                            return false;
                        }
                    } else if (i->operands[0]->def->op == IR_WITNESS_METHOD_OP) {
                        /* Only allow if the callee slot is @in_guaranteed. */
                        const IrSig *csig = i->operands[0]->ty ? NULL : NULL;
                        (void)csig;
                        if (n != i->operand_count - 1u) return false;
                    } else {
                        return false;
                    }
                    break;
                }
                case IR_BEGIN_APPLY_OP:
                    if (n != i->operand_count - 1u) return false;
                    if (!i->operands[0]->def || i->operands[0]->def->op != IR_WITNESS_METHOD_OP)
                        return false;
                    if (i->operands[0]->def->at.decl &&
                        i->operands[0]->def->at.decl->kind == DCL_ACCESSOR &&
                        cx && dcl_accessor(cx, i->operands[0]->def->at.decl, DCL_MODIFY) ==
                              i->operands[0]->def->at.decl)
                        return false;
                    break;
                case IR_DEBUG_VALUE_OP:
                case IR_END_ACCESS_OP:
                    break;
                default:
                    return false;
                }
            }
        }
    }
    return true;
}

static bool lp_is_readonly_ing_param(OneCx *cx, const IrFunc *f, const IrValue *p) {
    if (!f || !f->sig || !f->blocks.count || !p || !p->is_addr || p->def) return false;
    if (p->block != f->blocks.items[0] || p->index >= f->sig->param_count) return false;
    if (f->sig->params[p->index].conv != IR_INDIRECT_IN_GUARANTEED) return false;
    return lp_is_readonly_ing_addr(cx, f, p, 0);
}

static bool lp_has_remaining_use(const IrFunc *f, const IrValue *v) {
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n] == v) return true;
            }
        }
    }
    return false;
}

/* Rewrites scalar/bitpattern reads through load_borrow on a read-only @in_guaranteed
 * struct parameter directly to struct_element_addr + load [trivial], eliminating
 * repeated full-struct stack copies inside loops. */
static bool scalarize_readonly_load_borrow(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || !f->sig || !f->blocks.count) return false;
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    IrBlock *entry = f->blocks.items[0];
    bool is_ro[16] = {0};
    bool any_ro = false;
    uint32_t np = entry->params.count < 16u ? entry->params.count : 16u;
    for (uint32_t k = 0; k < np; k++) {
        if (lp_is_readonly_ing_param(m->cx, f, entry->params.items[k])) {
            is_ro[k] = true;
            any_ro = true;
        }
    }
    if (!any_ro) return false;

    bool any = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *lb = bb->first; lb; ) {
            IrInst *lb_next = lb->next;
            if (lb->op == IR_LOAD_BORROW_OP && lb->operand_count == 1 && lb->result_count == 1) {
                IrValue *p = lb->operands[0];
                if (p && !p->def && p->block == entry && p->index < np && is_ro[p->index]) {
                    IrValue *bv = lb->results[0];
                    InstVec ses = {0};
                    InstVec ebs = {0};
                    bool ok_lb = true;
                    for (uint32_t ub = 0; ub < f->blocks.count && ok_lb; ub++) {
                        for (IrInst *u = f->blocks.items[ub]->first; u; u = u->next) {
                            for (uint32_t n = 0; n < u->operand_count; n++) {
                                if (u->operands[n] != bv) continue;
                                if (u->op == IR_STRUCT_EXTRACT_OP && n == 0 &&
                                    u->result_count == 1 && u->at.decl) {
                                    *ONE_PUSH(arena, &ses) = u;
                                } else if (u->op == IR_END_BORROW_OP && n == 0) {
                                    *ONE_PUSH(arena, &ebs) = u;
                                } else if (u->op == IR_DEBUG_VALUE_OP) {
                                    continue;
                                } else {
                                    ok_lb = false;
                                    break;
                                }
                            }
                        }
                    }
                    if (ses.count) {
                        bool all_rewritten = ok_lb;
                        for (uint32_t k = 0; k < ses.count; k++) {
                            IrInst *se = ses.items[k];
                            /* Check if se itself is trivial or feeds only castBitPatternFromBridgeObject
                             * (or a chain of struct_extracts leading to one). */
                            TlClass cls = tl_class(m->cx, se->results[0]->ty, NULL);
                            if (cls.known && cls.trivial &&
                                is_trivial_scalar_or_wrapped(m->cx, se->results[0]->ty)) {
                                IrValue *fa = ir_insert_before(
                                    se, IR_STRUCT_ELEMENT_ADDR_OP, &p, 1,
                                    &(IrAttrs){.decl = se->at.decl}, NULL, 0)->results[0];
                                IrValue *ld = ir_insert_before(
                                    se, IR_LOAD_OP, &fa, 1,
                                    &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                                replace_single_value(f, arena, se->results[0], ld);
                                detach_and_drop_inst(se);
                                any = true;
                                continue;
                            }
                            /* Rewrite every castBitPatternFromBridgeObject reachable via
                             * struct_extract* from se, even when se also has slow-path uses. */
                            typedef struct BpTarget {
                                IrInst *bp;
                                const Dcl *chain[LP_MAX_PATH_DEPTH];
                                uint32_t nc;
                            } BpTarget;
                            BpTarget bpts[8];
                            uint32_t nbpts = 0;
                            /* Walk downward from se through struct_extracts (bounded depth). */
                            typedef struct WalkNode {
                                IrValue *val;
                                const Dcl *chain[LP_MAX_PATH_DEPTH];
                                uint32_t nc;
                            } WalkNode;
                            WalkNode stk[16];
                            uint32_t sp = 0;
                            stk[sp].val = se->results[0];
                            stk[sp].chain[0] = se->at.decl;
                            stk[sp].nc = 1;
                            sp++;
                            bool has_other_use = false;
                            InstVec dead_ses = {0};
                            *ONE_PUSH(arena, &dead_ses) = se;
                            while (sp > 0) {
                                WalkNode wn = stk[--sp];
                                for (uint32_t ub = 0; ub < f->blocks.count; ub++) {
                                    for (IrInst *u = f->blocks.items[ub]->first; u; u = u->next) {
                                        for (uint32_t n = 0; n < u->operand_count; n++) {
                                            if (u->operands[n] != wn.val) continue;
                                            if (u->op == IR_BUILTIN_OP && u->operand_count == 1 &&
                                                u->result_count == 1 &&
                                                sv_eq_lit(u->at.text, "castBitPatternFromBridgeObject")) {
                                                if (nbpts < 8u) {
                                                    BpTarget *bt = &bpts[nbpts++];
                                                    bt->bp = u;
                                                    bt->nc = wn.nc;
                                                    for (uint32_t ci = 0; ci < wn.nc; ci++)
                                                        bt->chain[ci] = wn.chain[ci];
                                                } else {
                                                    has_other_use = true;
                                                }
                                            } else if (u->op == IR_STRUCT_EXTRACT_OP &&
                                                       u->result_count == 1 && u->at.decl &&
                                                       wn.nc < LP_MAX_PATH_DEPTH && sp < 16u) {
                                                *ONE_PUSH(arena, &dead_ses) = u;
                                                WalkNode *nx = &stk[sp++];
                                                nx->val = u->results[0];
                                                for (uint32_t ci = 0; ci < wn.nc; ci++)
                                                    nx->chain[ci] = wn.chain[ci];
                                                nx->chain[wn.nc] = u->at.decl;
                                                nx->nc = wn.nc + 1u;
                                            } else if (u->op == IR_DEBUG_VALUE_OP) {
                                                continue;
                                            } else {
                                                has_other_use = true;
                                            }
                                        }
                                    }
                                }
                            }
                            if (nbpts > 0) {
                                for (uint32_t bi = 0; bi < nbpts; bi++) {
                                    BpTarget *bt = &bpts[bi];
                                    IrValue *addr = p;
                                    for (uint32_t ci = 0; ci < bt->nc; ci++) {
                                        addr = ir_insert_before(
                                            bt->bp, IR_STRUCT_ELEMENT_ADDR_OP, &addr, 1,
                                            &(IrAttrs){.decl = bt->chain[ci]}, NULL, 0)->results[0];
                                    }
                                    IrValue *rp = ir_insert_before(
                                        bt->bp, IR_ADDRESS_TO_POINTER_OP, &addr, 1,
                                        NULL, NULL, 0)->results[0];
                                    IrValue *pa = ir_insert_before(
                                        bt->bp, IR_POINTER_TO_ADDRESS_OP, &rp, 1,
                                        &(IrAttrs){.ty = bt->bp->results[0]->ty}, NULL, 0)->results[0];
                                    IrValue *ld = ir_insert_before(
                                        bt->bp, IR_LOAD_OP, &pa, 1,
                                        &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                                    replace_single_value(f, arena, bt->bp->results[0], ld);
                                    detach_and_drop_inst(bt->bp);
                                    any = true;
                                }
                                if (!has_other_use) {
                                    for (uint32_t di = dead_ses.count; di > 0; di--)
                                        detach_and_drop_inst(dead_ses.items[di - 1]);
                                } else {
                                    /* Narrow remaining uses of se to a field-level load_borrow
                                     * so the parent 24-byte struct borrow can still be dropped! */
                                    IrValue *fa = ir_insert_before(
                                        lb, IR_STRUCT_ELEMENT_ADDR_OP, &p, 1,
                                        &(IrAttrs){.decl = se->at.decl}, NULL, 0)->results[0];
                                    IrValue *flb = ir_insert_before(
                                        lb, IR_LOAD_BORROW_OP, &fa, 1,
                                        NULL, NULL, 0)->results[0];
                                    replace_single_value(f, arena, se->results[0], flb);
                                    for (uint32_t ei = 0; ei < ebs.count; ei++) {
                                        (void)ir_insert_before(
                                            ebs.items[ei], IR_END_BORROW_OP, &flb, 1,
                                            NULL, NULL, 0);
                                    }
                                    detach_and_drop_inst(se);
                                    any = true;
                                }
                            } else {
                                all_rewritten = false;
                            }
                        }
                        if (all_rewritten && !lp_has_remaining_use(f, bv)) {
                            for (uint32_t k = 0; k < ebs.count; k++)
                                detach_and_drop_inst(ebs.items[k]);
                            detach_and_drop_inst(lb);
                            any = true;
                        } else if (all_rewritten) {
                            /* Only end_borrow (and debug_value) left on bv. */
                            bool only_eb = true;
                            for (uint32_t ub = 0; ub < f->blocks.count && only_eb; ub++) {
                                for (const IrInst *u = f->blocks.items[ub]->first; u; u = u->next) {
                                    for (uint32_t n = 0; n < u->operand_count; n++) {
                                        if (u->operands[n] == bv && u->op != IR_END_BORROW_OP &&
                                            u->op != IR_DEBUG_VALUE_OP)
                                            only_eb = false;
                                    }
                                }
                            }
                            if (only_eb) {
                                for (uint32_t k = 0; k < ebs.count; k++)
                                    detach_and_drop_inst(ebs.items[k]);
                                for (uint32_t ub = 0; ub < f->blocks.count; ub++) {
                                    for (IrInst *u = f->blocks.items[ub]->first; u; ) {
                                        IrInst *un = u->next;
                                        if (u->op == IR_DEBUG_VALUE_OP && u->operand_count >= 1 &&
                                            u->operands[0] == bv)
                                            detach_and_drop_inst(u);
                                        u = un;
                                    }
                                }
                                detach_and_drop_inst(lb);
                                any = true;
                            }
                        }
                    }
                }
            }
            lb = lb_next;
        }
    }
    return any;
}

typedef struct RoAddrKey {
    const IrValue *param;
    const Dcl *flds[LP_MAX_PATH_DEPTH];
    uint32_t nflds;
    bool has_offset;
    int64_t offset;
    const Ty *load_ty;
    IrValue *ent_val;
} RoAddrKey;

static bool trace_ro_param_load_addr(const IrValue *addr, const IrValue **param_out,
                                     const Dcl **flds_out, uint32_t *nflds_out,
                                     bool *has_off_out, int64_t *off_out) {
    if (!addr) return false;
    bool has_off = false;
    int64_t off = 0;
    const IrValue *cur = addr;
    if (cur->def && cur->def->op == IR_POINTER_TO_ADDRESS_OP && cur->def->operand_count == 1) {
        const IrValue *rp = cur->def->operands[0];
        if (rp->def && rp->def->op == IR_INDEX_RAW_POINTER_OP && rp->def->operand_count == 2) {
            if (!parse_i64_lit(rp->def->operands[1], &off)) return false;
            has_off = true;
            rp = rp->def->operands[0];
        }
        if (!rp->def || rp->def->op != IR_ADDRESS_TO_POINTER_OP || rp->def->operand_count != 1)
            return false;
        cur = rp->def->operands[0];
    }
    const Dcl *rev[LP_MAX_PATH_DEPTH];
    uint32_t nf = 0;
    while (cur && cur->def && cur->def->op == IR_STRUCT_ELEMENT_ADDR_OP &&
           cur->def->operand_count == 1 && cur->def->at.decl) {
        if (nf >= LP_MAX_PATH_DEPTH) return false;
        rev[nf++] = cur->def->at.decl;
        cur = cur->def->operands[0];
    }
    if (!cur || cur->def || !cur->is_addr) return false;
    *param_out = cur;
    for (uint32_t k = 0; k < nf; k++) flds_out[k] = rev[nf - 1u - k];
    *nflds_out = nf;
    *has_off_out = has_off;
    *off_out = off;
    return true;
}

static bool same_ro_key(const RoAddrKey *a, const IrValue *p, const Dcl *const *flds,
                        uint32_t nf, bool has_off, int64_t off, const Ty *ty) {
    if (a->param != p || a->nflds != nf || a->has_offset != has_off ||
        a->offset != off || a->load_ty != ty)
        return false;
    for (uint32_t k = 0; k < nf; k++) if (a->flds[k] != flds[k]) return false;
    return true;
}

/* Hoists and CSEs trivial loads from read-only @in_guaranteed parameters to entry,
 * eliminating redundant ArraySlice/struct field reloads in loop headers and bodies. */
static bool hoist_cse_readonly_ing_loads(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || !f->sig || !f->blocks.count) return false;
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    IrBlock *entry = f->blocks.items[0];
    if (!entry->last) return false;
    bool is_ro[16] = {0};
    bool any_ro = false;
    uint32_t np = entry->params.count < 16u ? entry->params.count : 16u;
    for (uint32_t k = 0; k < np; k++) {
        if (lp_is_readonly_ing_param(m->cx, f, entry->params.items[k])) {
            is_ro[k] = true;
            any_ro = true;
        }
    }
    if (!any_ro) return false;

    RoAddrKey keys[16];
    uint32_t nkeys = 0;
    bool any = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *ld = bb->first; ld; ) {
            IrInst *ld_next = ld->next;
            if (ld->op == IR_LOAD_OP && ld->operand_count == 1 && ld->result_count == 1 &&
                (ld->at.flags & IR_F_TRIVIAL) && is_trivial_scalar_or_wrapped(m->cx, ld->results[0]->ty)) {
                const IrValue *p = NULL;
                const Dcl *flds[LP_MAX_PATH_DEPTH];
                uint32_t nf = 0;
                bool has_off = false;
                int64_t off = 0;
                if (trace_ro_param_load_addr(ld->operands[0], &p, flds, &nf, &has_off, &off) &&
                    p->block == entry && p->index < np && is_ro[p->index]) {
                    const Ty *lty = ld->results[0]->ty;
                    int32_t found = -1;
                    for (uint32_t k = 0; k < nkeys; k++) {
                        if (same_ro_key(&keys[k], p, flds, nf, has_off, off, lty)) {
                            found = (int32_t)k;
                            break;
                        }
                    }
                    if (found < 0 && nkeys < 16u) {
                        /* Only hoist to entry if this load isn't already in entry. */
                        IrValue *ent_v = ld->results[0];
                        if (bb != entry) {
                            IrInst *anchor = entry->last;
                            IrValue *addr = (IrValue *)p;
                            for (uint32_t fi = 0; fi < nf; fi++) {
                                addr = ir_insert_before(
                                    anchor, IR_STRUCT_ELEMENT_ADDR_OP, &addr, 1,
                                    &(IrAttrs){.decl = flds[fi]}, NULL, 0)->results[0];
                            }
                            if (has_off) {
                                IrValue *rp = ir_insert_before(
                                    anchor, IR_ADDRESS_TO_POINTER_OP, &addr, 1,
                                    NULL, NULL, 0)->results[0];
                                IrB eb = {.m = m, .f = f, .block = entry, .loc = ld->loc, .scope = ld->scope};
                                const Ty *word_ty = ty_builtin(m->cx, "Word");
                                IrValue *ov = emit_int_lit_at(&eb, anchor, word_ty, off);
                                rp = ir_insert_before(
                                    anchor, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){rp, ov}, 2,
                                    NULL, NULL, 0)->results[0];
                                addr = ir_insert_before(
                                    anchor, IR_POINTER_TO_ADDRESS_OP, &rp, 1,
                                    &(IrAttrs){.ty = lty}, NULL, 0)->results[0];
                            } else if (addr->ty != lty) {
                                IrValue *rp = ir_insert_before(
                                    anchor, IR_ADDRESS_TO_POINTER_OP, &addr, 1,
                                    NULL, NULL, 0)->results[0];
                                addr = ir_insert_before(
                                    anchor, IR_POINTER_TO_ADDRESS_OP, &rp, 1,
                                    &(IrAttrs){.ty = lty}, NULL, 0)->results[0];
                            }
                            ent_v = ir_insert_before(
                                anchor, IR_LOAD_OP, &addr, 1,
                                &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                            replace_single_value(f, arena, ld->results[0], ent_v);
                            detach_and_drop_inst(ld);
                            any = true;
                        }
                        RoAddrKey *rk = &keys[nkeys++];
                        rk->param = p;
                        rk->nflds = nf;
                        for (uint32_t fi = 0; fi < nf; fi++) rk->flds[fi] = flds[fi];
                        rk->has_offset = has_off;
                        rk->offset = off;
                        rk->load_ty = lty;
                        rk->ent_val = ent_v;
                    } else if (found >= 0) {
                        replace_single_value(f, arena, ld->results[0], keys[found].ent_val);
                        detach_and_drop_inst(ld);
                        any = true;
                    }
                }
            }
            ld = ld_next;
        }
    }
    return any;
}

/* Entry-hoists native Array header decode (nonnative flag, count @ +16, elems @ +32)
 * for any read-only @in_guaranteed parameter's BridgeObject bit-pattern value loaded
 * in entry, exposing loop-invariant count/elems across mutating outer loops and
 * peeled iterations (enabling pow2 srem reduction and loop unswitching). */
static bool hoist_ing_array_headers(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || !f->sig || !f->blocks.count) return false;
    if (is_opt_size(m) || (keep_debug_scopes(m) && f->scopes.count != 0)) return false;
    if (f->block_count + 12u >= LP_MAX_BLOCKS) return false;
    IrBlock *entry = f->blocks.items[0];
    if (!entry->last) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i64_ty || !raw_ty || !i1_ty) return false;

    bool is_ro[16] = {0};
    uint32_t np = entry->params.count < 16u ? entry->params.count : 16u;
    for (uint32_t k = 0; k < np; k++)
        is_ro[k] = lp_is_readonly_ing_param(m->cx, f, entry->params.items[k]);

    bool any = false;
    for (IrInst *ld = entry->first; ld && ld != entry->last; ld = ld->next) {
        if (ld->op != IR_LOAD_OP || ld->operand_count != 1 || ld->result_count != 1 ||
            !(ld->at.flags & IR_F_TRIVIAL) || ld->results[0]->ty != i64_ty)
            continue;
        const IrValue *p = NULL;
        const Dcl *flds[LP_MAX_PATH_DEPTH];
        uint32_t nf = 0;
        bool has_off = false;
        int64_t off = 0;
        if (!trace_ro_param_load_addr(ld->operands[0], &p, flds, &nf, &has_off, &off) ||
            p->block != entry || p->index >= np || !is_ro[p->index])
            continue;
        IrValue *bits = ld->results[0];

        /* Count distinct nonnative checks on `bits` outside entry that decode count/elems. */
        typedef struct HdrSite {
            IrBlock *chk_bb, *fast_bb;
            IrInst *base_and, *base_ptr, *cnt_load, *el_ptr;
            IrInst *cond_inst;
        } HdrSite;
        HdrSite sites[16];
        uint32_t nsites = 0;
        for (uint32_t b = 1; b < f->blocks.count; b++) {
            IrBlock *bb = f->blocks.items[b];
            if (!bb->last || bb->last->op != IR_COND_BR_OP || bb->last->at.succ_count != 2) continue;
            if (bb->last->at.succs[0].count != 0 || bb->last->at.succs[1].count != 0) continue;
            const IrValue *bv = NULL;
            if (!is_nonnative_or_cond(bb->last->operands[0], &bv) || bv != bits) continue;
            IrBlock *fb = bb->last->at.succs[1].block;
            if (!fb || fb == bb || fb == entry) continue;
            IrInst *ba = NULL, *bp = NULL, *cl = NULL, *ep = NULL;
            for (IrInst *i = fb->first; i; i = i->next) {
                if (i->op == IR_BUILTIN_OP && i->operand_count == 2 &&
                    sv_eq_lit(i->at.text, "and_Int64") && i->operands[0] == bits) {
                    int64_t mk = 0;
                    if (parse_i64_lit(i->operands[1], &mk) && mk == INT64_C(0x0ffffffffffffff8))
                        ba = i;
                } else if (ba && i->op == IR_BUILTIN_OP && i->operand_count == 1 &&
                           sv_eq_lit(i->at.text, "inttoptr_RawPointer") &&
                           i->operands[0] == ba->results[0]) {
                    bp = i;
                } else if (bp && i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL) &&
                           i->operands[0]->def && i->operands[0]->def->op == IR_POINTER_TO_ADDRESS_OP &&
                           i->operands[0]->def->operands[0]->def &&
                           i->operands[0]->def->operands[0]->def->op == IR_INDEX_RAW_POINTER_OP &&
                           i->operands[0]->def->operands[0]->def->operands[0] == bp->results[0]) {
                    int64_t o = -1;
                    if (parse_i64_lit(i->operands[0]->def->operands[0]->def->operands[1], &o) && o == 16)
                        cl = i;
                } else if (bp && i->op == IR_INDEX_RAW_POINTER_OP &&
                           i->operands[0] == bp->results[0]) {
                    int64_t o = -1;
                    if (parse_i64_lit(i->operands[1], &o) && o == 32)
                        ep = i;
                }
            }
            if ((ba && bp && (cl || ep)) && nsites < 16u) {
                sites[nsites++] = (HdrSite){
                    .chk_bb = bb, .fast_bb = fb,
                    .base_and = ba, .base_ptr = bp, .cnt_load = cl, .el_ptr = ep,
                    .cond_inst = bb->last->operands[0]->def,
                };
            }
        }
        if (nsites < 2u) continue;

        /* Avoid re-hoisting if entry already ends with our nonnative check on bits. */
        if (entry->last->op == IR_COND_BR_OP) {
            const IrValue *ebv = NULL;
            if (is_nonnative_or_cond(entry->last->operands[0], &ebv) && ebv == bits)
                continue;
        }

        /* Emit single guarded header decode in entry -> (ent_slow, ent_fast) -> ent_cont. */
        IrB cb = {.m = m, .f = f, .block = entry, .loc = ld->loc, .scope = ld->scope};
        IrBlock *ent_slow = irb_block(&cb);
        IrBlock *ent_fast = irb_block(&cb);
        IrBlock *ent_cont = irb_block(&cb);
        IrValue *ent_nn = irb_param(&cb, ent_cont, i1_ty, false, IR_NONE);
        IrValue *ent_cnt = irb_param(&cb, ent_cont, i64_ty, false, IR_NONE);
        IrValue *ent_el = irb_param(&cb, ent_cont, raw_ty, false, IR_NONE);
        IrValue *ent_bp = irb_param(&cb, ent_cont, raw_ty, false, IR_NONE);
        IrValue *ent_bw = irb_param(&cb, ent_cont, i64_ty, false, IR_NONE);

        /* lp_split_block_after unlinks `at`, so re-append `ld` to `entry`. */
        lp_split_block_after(f, ld, ent_cont);
        ld->block = entry;
        ld->prev = entry->last;
        ld->next = NULL;
        if (entry->last) entry->last->next = ld;
        else entry->first = ld;
        entry->last = ld;

        irb_at(&cb, entry);
        IrValue *z64 = emit_int_lit_at(&cb, NULL, i64_ty, 0);
        IrValue *mk_nn = emit_int_lit_at(&cb, NULL, i64_ty, INT64_C(-4611686018427387903));
        IrValue *b_and = emit_bi(&cb, NULL, "and_Int64", i64_ty, (IrValue *const[]){bits, mk_nn}, 2);
        IrValue *b_ne = emit_bi(&cb, NULL, "cmp_ne_Int64", i1_ty, (IrValue *const[]){b_and, z64}, 2);
        IrValue *b_eq = emit_bi(&cb, NULL, "cmp_eq_Int64", i1_ty, (IrValue *const[]){bits, z64}, 2);
        IrValue *is_nn = emit_bi(&cb, NULL, "or_Int1", i1_ty, (IrValue *const[]){b_ne, b_eq}, 2);
        irb_cond_br(&cb, is_nn, ent_slow, ent_fast);

        irb_at(&cb, ent_slow);
        IrValue *z1 = emit_int_lit_at(&cb, NULL, i1_ty, 1);
        IrValue *z64_s = emit_int_lit_at(&cb, NULL, i64_ty, 0);
        IrValue *zrp = irb_inst(&cb, IR_BUILTIN_OP, &z64_s, 1,
                                &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                &raw_ty, 1)->results[0];
        irb_br(&cb, ent_cont, (IrValue *const[]){z1, z64_s, zrp, zrp, z64_s}, 5);

        irb_at(&cb, ent_fast);
        IrValue *z0 = emit_int_lit_at(&cb, NULL, i1_ty, 0);
        IrValue *mk_addr = emit_int_lit_at(&cb, NULL, i64_ty, INT64_C(0x0ffffffffffffff8));
        IrValue *bw = emit_bi(&cb, NULL, "and_Int64", i64_ty, (IrValue *const[]){bits, mk_addr}, 2);
        IrValue *bp = irb_inst(&cb, IR_BUILTIN_OP, &bw, 1,
                               &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                               &raw_ty, 1)->results[0];
        IrValue *o16 = emit_int_lit_at(&cb, NULL, i64_ty, 16);
        IrValue *c_rp = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                                 (IrValue *const[]){bp, o16}, 2, NULL, NULL, 0)->results[0];
        IrValue *c_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &c_rp, 1,
                                 &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
        IrValue *cnt = irb_inst(&cb, IR_LOAD_OP, &c_pa, 1,
                                &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        IrValue *o32 = emit_int_lit_at(&cb, NULL, i64_ty, 32);
        IrValue *el = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                               (IrValue *const[]){bp, o32}, 2, NULL, NULL, 0)->results[0];
        irb_br(&cb, ent_cont, (IrValue *const[]){z0, cnt, el, bp, bw}, 5);

        /* Rewrite all matched check sites to reuse the entry-hoisted values. */
        for (uint32_t s = 0; s < nsites; s++) {
            HdrSite *hs = &sites[s];
            hs->chk_bb->last->operands[0]->uses--;
            hs->chk_bb->last->operands[0] = ent_nn;
            ent_nn->uses++;
            if (hs->cnt_load) {
                replace_single_value(f, arena, hs->cnt_load->results[0], ent_cnt);
                detach_and_drop_inst(hs->cnt_load);
            }
            if (hs->el_ptr) {
                replace_single_value(f, arena, hs->el_ptr->results[0], ent_el);
                detach_and_drop_inst(hs->el_ptr);
            }
            if (hs->base_ptr && hs->base_ptr->results[0]->uses == 0) {
                detach_and_drop_inst(hs->base_ptr);
            } else if (hs->base_ptr) {
                replace_single_value(f, arena, hs->base_ptr->results[0], ent_bp);
                detach_and_drop_inst(hs->base_ptr);
            }
            if (hs->base_and && hs->base_and->results[0]->uses == 0) {
                detach_and_drop_inst(hs->base_and);
            } else if (hs->base_and) {
                replace_single_value(f, arena, hs->base_and->results[0], ent_bw);
                detach_and_drop_inst(hs->base_and);
            }
            (void)hs->cond_inst;
        }
        /* Also simplify single-use 2-pred diamond joins feeding srem_Int64 where
         * the fast pred passes ent_cnt and the check is ent_nn. */
        for (uint32_t b = 1; b < f->blocks.count; b++) {
            IrBlock *jb = f->blocks.items[b];
            if (jb->preds.count != 2 || jb->params.count != 1 ||
                jb->params.items[0]->ty != i64_ty)
                continue;
            IrBlock *p0 = jb->preds.items[0], *p1 = jb->preds.items[1];
            if (!p0->last || p0->last->op != IR_BR_OP || p0->last->at.succ_count != 1 ||
                p0->last->operand_count != 1)
                continue;
            if (!p1->last || p1->last->op != IR_BR_OP || p1->last->at.succ_count != 1 ||
                p1->last->operand_count != 1)
                continue;
            IrValue *v0 = p0->last->operands[0], *v1 = p1->last->operands[0];
            if ((v0 == ent_cnt && p0->preds.count == 1 && p0->preds.items[0]->last &&
                 p0->preds.items[0]->last->op == IR_COND_BR_OP &&
                 p0->preds.items[0]->last->operands[0] == ent_nn) ||
                (v1 == ent_cnt && p1->preds.count == 1 && p1->preds.items[0]->last &&
                 p1->preds.items[0]->last->op == IR_COND_BR_OP &&
                 p1->preds.items[0]->last->operands[0] == ent_nn)) {
                /* Wait: only safe to replace with ent_cnt on the !ent_nn path; leave
                 * srem_Int64 pattern matcher to handle this cleanly below. */
            }
        }
        ir_preds(f);
        any = true;
        break; /* entry block was split; stop iterating ld */
    }
    return any;
}

static bool is_diamond_invariant_fast_val(const NatLoop *L, const IrValue *d,
                                          const IrValue **inv_d_out,
                                          const IrValue **nn_cond_out) {
    if (!d || d->def || !d->block || d->block->preds.count < 2 ||
        d->block->preds.count > 4 || !is_in_loop(L, d->block))
        return false;
    IrBlock *jb = d->block;
    for (uint32_t pi = 0; pi < jb->preds.count; pi++) {
        IrBlock *fp = jb->preds.items[pi];
        if (!fp->last || fp->last->op != IR_BR_OP || fp->last->at.succ_count != 1 ||
            fp->last->at.succs[0].block != jb || d->index >= fp->last->at.succs[0].count)
            return false;
    }
    for (uint32_t pi = 0; pi < jb->preds.count; pi++) {
        IrBlock *fp = jb->preds.items[pi];
        IrValue *fv = peel_trivial_div(fp->last->operands[fp->last->at.succs[0].first + d->index]);
        if (!fv || !is_val_invariant(L, fv)) continue;
        if (fp->preds.count != 1) continue;
        IrBlock *cb = fp->preds.items[0];
        if (!cb->last || cb->last->op != IR_COND_BR_OP || cb->last->at.succ_count != 2)
            continue;
        if (cb->last->at.succs[1].block != fp) continue;
        IrValue *nn = cb->last->operands[0];
        if (!is_val_invariant(L, nn)) continue;
        IrBlock *sb = cb->last->at.succs[0].block;
        /* Verify every other predecessor of jb is only reachable from cb's true branch
         * (so whenever !nn, control necessarily came through fp and d == fv). */
        bool all_other_from_sb = true;
        for (uint32_t oj = 0; oj < jb->preds.count && all_other_from_sb; oj++) {
            if (oj == pi) continue;
            IrBlock *op = jb->preds.items[oj];
            if (op == sb) continue;
            if (op->preds.count == 1 && op->preds.items[0] == sb) continue;
            all_other_from_sb = false;
        }
        if (!all_other_from_sb) continue;
        *inv_d_out = fv;
        *nn_cond_out = nn;
        return true;
    }
    return false;
}

/* When a small cloneable loop computes signed pow2 remainder:
 *   rem = sub_Int64(x, and_Int64(add_Int64(x, and_Int64(ashr_Int64(x, 63), m)), ~m))
 * with x = add_Int64(inv_off, iv) where iv is a +1 header IV guarded by
 * (iv != hi || iv < hi), version the loop on the preheader condition
 * (inv_off >= 0 && iv_init >= 0 && hi >= 0 && iv_init <= hi &&
 *  inv_off <= INT64_MAX - hi [&& cnt > 0]).
 * In the TRUE loop, rem collapses to `and_Int64(x, m)`, and any bounds check
 * `cmp_uge_*(rem, cnt)` where m == cnt - 1 folds to 0 (dropping its cond_fail). */
static bool try_hoist_nonneg_pow2_rem_loop(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    if (is_opt_size(m)) return false;
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    IrBlock *ph = L->preheader;
    if (!ph || !ph->last || ph->last->op != IR_BR_OP) return false;
    if (L->latches.count != 1 || L->blocks.count > 16u || L->inst_count > 120u) return false;
    if (f->block_count + L->blocks.count + 4u >= LP_MAX_BLOCKS) return false;

    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i64_ty || !i1_ty) return false;

    IrInst *target_sub = NULL;
    IrValue *target_x = NULL, *target_m = NULL, *inv_off = NULL, *hi_v = NULL;
    IrValue *iv_init = NULL, *bound_cnt = NULL;
    const Dcl *iv_init_fld = NULL;
    IrDom *dom = ir_dom(f, arena);

    for (uint32_t bi = 0; bi < L->blocks.count && !target_sub; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        for (IrInst *si = bb->first; si; si = si->next) {
            if (si->op != IR_BUILTIN_OP || si->operand_count != 2 || si->result_count != 1 ||
                !sv_eq_lit(si->at.text, "sub_Int64") || si->results[0]->ty != i64_ty)
                continue;
            IrValue *x = si->operands[0];
            IrValue *q = si->operands[1];
            if (!x || !q || !q->def || q->def->op != IR_BUILTIN_OP ||
                !sv_eq_lit(q->def->at.text, "and_Int64") || q->def->operand_count != 2)
                continue;
            IrValue *t = q->def->operands[0];
            IrValue *not_m = q->def->operands[1];
            if (!t || !not_m || !t->def || t->def->op != IR_BUILTIN_OP ||
                !sv_eq_lit(t->def->at.text, "add_Int64") || t->def->operand_count != 2 ||
                t->def->operands[0] != x)
                continue;
            IrValue *adj = t->def->operands[1];
            if (!adj || !adj->def || adj->def->op != IR_BUILTIN_OP ||
                !sv_eq_lit(adj->def->at.text, "and_Int64") || adj->def->operand_count != 2)
                continue;
            IrValue *mask = adj->def->operands[0];
            IrValue *m_v = adj->def->operands[1];
            if (!mask || !m_v || !mask->def || mask->def->op != IR_BUILTIN_OP ||
                !sv_eq_lit(mask->def->at.text, "ashr_Int64") || mask->def->operand_count != 2 ||
                mask->def->operands[0] != x)
                continue;
            int64_t sh = 0;
            if (!parse_i64_lit(mask->def->operands[1], &sh) || sh != 63) continue;
            if (!is_val_invariant(L, m_v)) continue;
            /* Verify not_m is xor_Int64(m_v, -1). */
            int64_t xm = 0;
            if (!not_m->def || not_m->def->op != IR_BUILTIN_OP ||
                !sv_eq_lit(not_m->def->at.text, "xor_Int64") || not_m->def->operand_count != 2 ||
                not_m->def->operands[0] != m_v ||
                !parse_i64_lit(not_m->def->operands[1], &xm) || xm != -1)
                continue;
            /* Verify x = add_Int64(inv_off, iv) or add_Int64(iv, inv_off). */
            if (!x->def || x->def->op != IR_BUILTIN_OP ||
                !sv_eq_lit(x->def->at.text, "add_Int64") || x->def->operand_count != 2)
                continue;
            IrValue *cand_off = NULL, *cand_iv = NULL;
            if (is_val_invariant(L, x->def->operands[0])) {
                cand_off = x->def->operands[0];
                cand_iv = x->def->operands[1];
            } else if (is_val_invariant(L, x->def->operands[1])) {
                cand_off = x->def->operands[1];
                cand_iv = x->def->operands[0];
            }
            if (!cand_off || !cand_iv || cand_off->ty != i64_ty || cand_iv->ty != i64_ty) continue;
            IrValue *iv_i64 = cand_iv;
            IrValue *iv_hdr = cand_iv;
            const Dcl *iv_fld = NULL;
            if (iv_hdr->def && iv_hdr->def->op == IR_STRUCT_EXTRACT_OP &&
                iv_hdr->def->operand_count == 1 && iv_hdr->def->at.decl) {
                iv_fld = iv_hdr->def->at.decl;
                iv_hdr = iv_hdr->def->operands[0];
            }
            if (iv_hdr->def || iv_hdr->block != L->header) continue;
            IrBlock *latch = L->latches.items[0];
            if (!latch->last || (latch->last->op != IR_BR_OP && latch->last->op != IR_COND_BR_OP))
                continue;
            int32_t hsc = -1;
            for (uint32_t sc = 0; sc < latch->last->at.succ_count; sc++) {
                if (latch->last->at.succs[sc].block == L->header) { hsc = (int32_t)sc; break; }
            }
            if (hsc < 0 || iv_hdr->index >= latch->last->at.succs[hsc].count ||
                iv_hdr->index >= ph->last->operand_count)
                continue;
            IrValue *iv_next = latch->last->operands[latch->last->at.succs[hsc].first + iv_hdr->index];
            if (iv_fld && iv_next->def && iv_next->def->op == IR_STRUCT_OP &&
                iv_next->def->operand_count == 1)
                iv_next = iv_next->def->operands[0];
            int64_t step = 0;
            if ((!match_add_step(iv_next, iv_hdr, 64, &step) &&
                 !match_add_step(iv_next, iv_i64, 64, &step)) || step != 1)
                continue;
            /* Find dominating (iv != hi || iv < hi) guard with invariant hi. */
            IrValue *cand_hi = NULL;
            for (uint32_t gi = 0; gi < L->blocks.count && !cand_hi; gi++) {
                IrBlock *gb = L->blocks.items[gi];
                if (!gb->last || gb->last->op != IR_COND_BR_OP || gb->last->at.succ_count != 2)
                    continue;
                const IrValue *gc = gb->last->operands[0];
                if (!gc || !gc->def || gc->def->op != IR_BUILTIN_OP || gc->def->operand_count != 2)
                    continue;
                const IrValue *lhs = gc->def->operands[0];
                bool lhs_is_iv = (lhs == iv_i64 || lhs == iv_hdr ||
                                  (iv_fld && lhs && lhs->def &&
                                   lhs->def->op == IR_STRUCT_EXTRACT_OP &&
                                   lhs->def->operand_count == 1 &&
                                   lhs->def->operands[0] == iv_hdr));
                if ((sv_eq_lit(gc->def->at.text, "cmp_ne_Int64") ||
                     sv_eq_lit(gc->def->at.text, "cmp_slt_Int64")) &&
                    lhs_is_iv &&
                    is_val_invariant(L, gc->def->operands[1]) &&
                    gc->def->operands[1]->ty == i64_ty) {
                    IrBlock *tb = gb->last->at.succs[0].block;
                    if (is_in_loop(L, tb) && ir_dominates(dom, tb, bb))
                        cand_hi = gc->def->operands[1];
                } else if (sv_eq_lit(gc->def->at.text, "cmp_eq_Int64") &&
                           lhs_is_iv &&
                           is_val_invariant(L, gc->def->operands[1]) &&
                           gc->def->operands[1]->ty == i64_ty) {
                    IrBlock *fb = gb->last->at.succs[1].block;
                    if (is_in_loop(L, fb) && ir_dominates(dom, fb, bb))
                        cand_hi = gc->def->operands[1];
                }
            }
            if (!cand_hi) continue;
            IrValue *cand_init = ph->last->operands[iv_hdr->index];
            if (!cand_init || (!iv_fld && cand_init->ty != i64_ty)) continue;
            target_sub = si;
            target_x = x;
            target_m = m_v;
            inv_off = cand_off;
            hi_v = cand_hi;
            iv_init = cand_init;
            iv_init_fld = iv_fld;
        }
    }
    if (!target_sub) return false;

    /* Check cloneability, param ownership, and zero external SSA def uses. */
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        for (uint32_t p = 0; p < bb->params.count; p++) {
            if (bb->params.items[p]->own != IR_NONE) return false;
        }
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (!is_cloneable_inst(i)) return false;
        }
    }
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (is_in_loop(L, bb)) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                IrBlock *db = def_block(i->operands[k]);
                if (db && is_in_loop(L, db)) return false;
            }
        }
    }

    /* Check if target_m == sub_Int64(cnt, 1) for a loop-invariant cnt (lets us drop
     * cmp_uge_*(rem, cnt) bounds checks in the TRUE loop when cnt > 0). */
    if (target_m->def && target_m->def->op == IR_BUILTIN_OP &&
        sv_eq_lit(target_m->def->at.text, "sub_Int64") && target_m->def->operand_count == 2) {
        int64_t one = 0;
        if (parse_i64_lit(target_m->def->operands[1], &one) && one == 1 &&
            is_val_invariant(L, target_m->def->operands[0]) &&
            target_m->def->operands[0]->ty == i64_ty) {
            bound_cnt = target_m->def->operands[0];
        }
    }

    /* Clone L for the FALSE branch (original signed pow2 rem + bounds check verbatim). */
    uint32_t bcap = f->block_count;
    uint32_t vcap = f->value_count;
    uint32_t topo_n = 0;
    IrBlock *const *topo = ir_order(f, arena, &topo_n);
    IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, bcap);
    IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap);
    IrB cb = {.m = m, .f = f, .loc = target_sub->loc, .scope = target_sub->scope};

    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *orig = L->blocks.items[bi];
        IrBlock *nb = irb_block(&cb);
        bmap[orig->id] = nb;
        for (uint32_t p = 0; p < orig->params.count; p++) {
            IrValue *op = orig->params.items[p];
            vmap[op->id] = irb_param(&cb, nb, op->ty, op->is_addr, op->own);
        }
    }
    for (uint32_t k = 0; k < topo_n; k++) {
        IrBlock *orig = topo[k];
        if (!is_in_loop(L, orig) || orig->id >= bcap || !bmap[orig->id]) continue;
        irb_at(&cb, bmap[orig->id]);
        for (const IrInst *i = orig->first; i; i = i->next) {
            if (!clone_inst(&cb, NULL, i, vmap, vcap, bmap, bcap, arena, vmap)) {
                (void)remove_unreachable(m, f, arena);
                return false;
            }
        }
    }

    /* Transform TRUE loop (L): rem = and_Int64(x, m), and drop proven-false bounds check. */
    IrValue *old_rem = target_sub->results[0];
    IrValue *fast_rem = emit_bi(&cb, target_sub, "and_Int64", i64_ty,
                                (IrValue *const[]){target_x, target_m}, 2);
    replace_single_value(f, arena, old_rem, fast_rem);
    detach_and_drop_inst(target_sub);

    if (bound_cnt) {
        for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
            for (IrInst *i = L->blocks.items[bi]->first; i; ) {
                IrInst *next = i->next;
                if (i->op == IR_BUILTIN_OP && i->operand_count == 2 && i->result_count == 1 &&
                    bi_matches_prefix(i->at.text, "cmp_uge_") &&
                    same_scalar_expr(i->operands[0], fast_rem) &&
                    same_scalar_expr(i->operands[1], bound_cnt)) {
                    replace_single_value(f, arena, i->results[0],
                                         emit_int_lit_at(&cb, i, i1_ty, 0));
                }
                i = next;
            }
        }
        for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
            for (IrInst *i = L->blocks.items[bi]->first; i; ) {
                IrInst *next = i->next;
                int64_t cf = 0;
                if (i->op == IR_COND_FAIL_OP && parse_i64_lit(i->operands[0], &cf) && cf == 0)
                    detach_and_drop_inst(i);
                i = next;
            }
        }
    }

    /* Preheader guard: inv_off >= 0 && iv_init >= 0 && hi >= 0 && iv_init <= hi &&
     *                  inv_off <= (INT64_MAX - hi) [&& cnt > 0].
     * If L is nested inside an outer loop OL where inv_off, hi_v, [bound_cnt] are
     * OL-invariant and iv_init is OL's +1-stepped IV guarded by iv_init != hi_v
     * (or iv_init < hi_v), hoist the guard once into OL->preheader. */
    IrInst *ph_end = ph->last;
    if (iv_init_fld && iv_init->ty != i64_ty) {
        iv_init = ir_insert_before(ph_end, IR_STRUCT_EXTRACT_OP, &iv_init, 1,
                                   &(IrAttrs){.decl = iv_init_fld}, NULL, 0)->results[0];
    }
    IrInst *guard_end = ph_end;
    IrValue *guard_iv_init = iv_init;
    bool guard_strict_lt = false;
    /* Unwrap struct_extract / single-pred block-param / struct wrappers to locate
     * an enclosing outer loop's Int64 induction variable. */
    IrValue *cand_ol_iv = iv_init;
    for (uint32_t uw = 0; uw < 8u && cand_ol_iv; uw++) {
        if (cand_ol_iv->def &&
            (cand_ol_iv->def->op == IR_STRUCT_EXTRACT_OP ||
             cand_ol_iv->def->op == IR_STRUCT_OP) &&
            cand_ol_iv->def->operand_count == 1) {
            cand_ol_iv = cand_ol_iv->def->operands[0];
            continue;
        }
        if (!cand_ol_iv->def && cand_ol_iv->block && cand_ol_iv->block->preds.count == 1) {
            IrBlock *pb = cand_ol_iv->block->preds.items[0];
            if (pb && pb->last && pb->last->op == IR_BR_OP &&
                cand_ol_iv->index < pb->last->operand_count) {
                cand_ol_iv = pb->last->operands[cand_ol_iv->index];
                continue;
            }
            if (pb && pb->last && pb->last->op == IR_COND_BR_OP) {
                int32_t si = -1;
                for (uint32_t sc = 0; sc < pb->last->at.succ_count; sc++) {
                    if (pb->last->at.succs[sc].block == cand_ol_iv->block) {
                        si = (int32_t)sc;
                        break;
                    }
                }
                if (si >= 0 && cand_ol_iv->index < pb->last->at.succs[si].count) {
                    cand_ol_iv = pb->last->operands[pb->last->at.succs[si].first + cand_ol_iv->index];
                    continue;
                }
            }
        }
        break;
    }
    if (cand_ol_iv && !cand_ol_iv->def && cand_ol_iv->ty == i64_ty && cand_ol_iv->block) {
        NatLoop outer_loops[LP_MAX_LOOPS];
        uint32_t nouter = find_loops(f, arena, outer_loops, LP_MAX_LOOPS);
        for (uint32_t oi = 0; oi < nouter; oi++) {
            NatLoop *OL = &outer_loops[oi];
            if (OL->header == L->header || OL->header != cand_ol_iv->block) continue;
            if (!is_in_loop(OL, L->header) || !is_in_loop(OL, ph)) continue;
            if (OL->latches.count != 1) continue;
            if (!is_val_invariant(OL, inv_off) || !is_val_invariant(OL, hi_v)) continue;
            if (bound_cnt && !is_val_invariant(OL, bound_cnt)) continue;
            IrBlock *ol_latch = OL->latches.items[0];
            if (!ol_latch->last || (ol_latch->last->op != IR_BR_OP && ol_latch->last->op != IR_COND_BR_OP))
                continue;
            int32_t ol_hsc = -1;
            for (uint32_t sc = 0; sc < ol_latch->last->at.succ_count; sc++) {
                if (ol_latch->last->at.succs[sc].block == OL->header) { ol_hsc = (int32_t)sc; break; }
            }
            if (ol_hsc < 0 || cand_ol_iv->index >= ol_latch->last->at.succs[ol_hsc].count) continue;
            IrValue *ol_next = ol_latch->last->operands[ol_latch->last->at.succs[ol_hsc].first + cand_ol_iv->index];
            int64_t ostep = 0;
            if (!match_add_step(ol_next, cand_ol_iv, 64, &ostep) || ostep != 1) continue;
            /* Require an OL-header-dominating guard `cand_ol_iv != hi_v` or `cand_ol_iv < hi_v`,
             * or a rotated single-latch backedge guard `ol_next != hi_v` / `ol_next < hi_v`
             * (paired with strict `oi_val < hi_v` in OL->preheader). */
            bool has_ol_guard = false;
            bool need_strict_lt = false;
            for (uint32_t gi = 0; gi < OL->blocks.count && !has_ol_guard; gi++) {
                IrBlock *gb = OL->blocks.items[gi];
                if (!gb->last || gb->last->op != IR_COND_BR_OP || gb->last->at.succ_count != 2)
                    continue;
                const IrValue *gc = gb->last->operands[0];
                if (!gc || !gc->def || gc->def->op != IR_BUILTIN_OP || gc->def->operand_count != 2)
                    continue;
                if ((sv_eq_lit(gc->def->at.text, "cmp_ne_Int64") ||
                     sv_eq_lit(gc->def->at.text, "cmp_slt_Int64")) &&
                    gc->def->operands[0] == cand_ol_iv && gc->def->operands[1] == hi_v) {
                    IrBlock *tb = gb->last->at.succs[0].block;
                    if (is_in_loop(OL, tb) && ir_dominates(dom, tb, ph))
                        has_ol_guard = true;
                } else if (sv_eq_lit(gc->def->at.text, "cmp_eq_Int64") &&
                           gc->def->operands[0] == cand_ol_iv && gc->def->operands[1] == hi_v) {
                    IrBlock *fb = gb->last->at.succs[1].block;
                    if (is_in_loop(OL, fb) && ir_dominates(dom, fb, ph))
                        has_ol_guard = true;
                }
            }
            if (!has_ol_guard && ol_latch->last && ol_latch->last->op == IR_COND_BR_OP &&
                ol_latch->last->at.succ_count == 2) {
                const IrValue *lc = ol_latch->last->operands[0];
                if (lc && lc->def && lc->def->op == IR_BUILTIN_OP && lc->def->operand_count == 2 &&
                    lc->def->operands[0] == ol_next && lc->def->operands[1] == hi_v) {
                    if ((sv_eq_lit(lc->def->at.text, "cmp_ne_Int64") ||
                         sv_eq_lit(lc->def->at.text, "cmp_slt_Int64")) &&
                        ol_latch->last->at.succs[0].block == OL->header) {
                        has_ol_guard = true;
                        need_strict_lt = true;
                    } else if (sv_eq_lit(lc->def->at.text, "cmp_eq_Int64") &&
                               ol_latch->last->at.succs[1].block == OL->header) {
                        has_ol_guard = true;
                        need_strict_lt = true;
                    }
                }
            }
            if (!has_ol_guard) continue;
            if (!ensure_preheader(f, OL, arena) || !OL->preheader || !OL->preheader->last ||
                OL->preheader->last->op != IR_BR_OP ||
                cand_ol_iv->index >= OL->preheader->last->operand_count)
                continue;
            IrValue *oi_val = OL->preheader->last->operands[cand_ol_iv->index];
            if (!oi_val || oi_val->ty != i64_ty || !is_val_invariant(OL, oi_val)) continue;
            if (is_val_invariant(OL, inv_off) && is_val_invariant(OL, hi_v) &&
                (!bound_cnt || is_val_invariant(OL, bound_cnt))) {
                IrDom *dom_ol = ir_dom(f, arena);
                if (ir_dominates(dom_ol, OL->preheader, ph)) {
                    IrBlock *db_off = def_block(inv_off);
                    IrBlock *db_hi = def_block(hi_v);
                    IrBlock *db_cnt = bound_cnt ? def_block(bound_cnt) : NULL;
                    IrBlock *db_oi = def_block(oi_val);
                    if ((!db_off || ir_dominates(dom_ol, db_off, OL->preheader)) &&
                        (!db_hi || ir_dominates(dom_ol, db_hi, OL->preheader)) &&
                        (!db_cnt || ir_dominates(dom_ol, db_cnt, OL->preheader)) &&
                        (!db_oi || ir_dominates(dom_ol, db_oi, OL->preheader))) {
                        guard_end = OL->preheader->last;
                        guard_iv_init = oi_val;
                        guard_strict_lt = need_strict_lt;
                        break;
                    }
                }
            }
        }
    }
    IrValue *z0 = emit_int_lit_at(&cb, guard_end, i64_ty, 0);
    IrValue *imax = emit_int_lit_at(&cb, guard_end, i64_ty, INT64_MAX);
    IrValue *g1 = emit_bi(&cb, guard_end, "cmp_sge_Int64", i1_ty, (IrValue *const[]){inv_off, z0}, 2);
    IrValue *g2 = emit_bi(&cb, guard_end, "cmp_sge_Int64", i1_ty, (IrValue *const[]){guard_iv_init, z0}, 2);
    IrValue *g3 = emit_bi(&cb, guard_end, "cmp_sge_Int64", i1_ty, (IrValue *const[]){hi_v, z0}, 2);
    IrValue *g4 = emit_bi(&cb, guard_end, guard_strict_lt ? "cmp_slt_Int64" : "cmp_sle_Int64",
                          i1_ty, (IrValue *const[]){guard_iv_init, hi_v}, 2);
    IrValue *lim = emit_bi(&cb, guard_end, "sub_Int64", i64_ty, (IrValue *const[]){imax, hi_v}, 2);
    IrValue *g5 = emit_bi(&cb, guard_end, "cmp_sle_Int64", i1_ty, (IrValue *const[]){inv_off, lim}, 2);
    IrValue *g = emit_bi(&cb, guard_end, "and_Int1", i1_ty, (IrValue *const[]){g1, g2}, 2);
    g = emit_bi(&cb, guard_end, "and_Int1", i1_ty, (IrValue *const[]){g, g3}, 2);
    g = emit_bi(&cb, guard_end, "and_Int1", i1_ty, (IrValue *const[]){g, g4}, 2);
    g = emit_bi(&cb, guard_end, "and_Int1", i1_ty, (IrValue *const[]){g, g5}, 2);
    if (bound_cnt) {
        IrValue *g6 = emit_bi(&cb, guard_end, "cmp_sgt_Int64", i1_ty, (IrValue *const[]){bound_cnt, z0}, 2);
        g = emit_bi(&cb, guard_end, "and_Int1", i1_ty, (IrValue *const[]){g, g6}, 2);
    }

    uint32_t nph = ph_end->operand_count;
    IrValue **ph_args = nph ? ONE_NEW_N(arena, IrValue *, nph) : NULL;
    for (uint32_t k = 0; k < nph; k++) ph_args[k] = ph_end->operands[k];
    rewrite_cond_br(ph_end, g, L->header, ph_args, nph,
                    bmap[L->header->id], ph_args, nph, arena);
    (void)remove_unreachable(m, f, arena);
    return true;
}

/* A switch join may also carry the next iterator state. A parameter
 * used only in a unique destination gets its value directly from the
 * corresponding incoming edge. Reject ambiguous paths and live-outs. */
static bool forward_join_args(IrFunc *f, IrBlock *join, IrInst **stores, IrBlock **targets,
                              uint32_t count, Arena *arena) {
    if (!join->params.count) return true;
    IrValue **by = ONE_NEW_N(arena, IrValue *, f->value_count);
    for (uint32_t p = 0; p < join->params.count; ++p) {
        IrValue *v = join->params.items[p];
        if (v->own != IR_NONE || v->is_addr) return false;
        if (!v->uses) continue;
        for (uint32_t k = 0; k < count; ++k) {
            IrBlock *dst = targets[k];
            if (dst->preds.count != 1) continue;
            uint32_t uses = 0;
            for (IrInst *i = dst->first; i; i = i->next)
                for (uint32_t j = 0; j < i->operand_count; ++j)
                    uses += i->operands[j] == v;
            if (uses != v->uses) continue;
            if (by[v->id]) return false;
            IrInst *br = stores[k]->block->last;
            IrValue *src = br->operands[br->at.succs[0].first + p];
            if (src->ty != v->ty || src->own != IR_NONE || src->is_addr || def_block(src) == join)
                return false;
            by[v->id] = src;
        }
        if (!by[v->id]) return false;
    }
    ir_replace_uses(f, by);
    return true;
}

/* Fold trivial local enum slots used solely as store(enum)->br join->load->dealloc->switch_enum. */
static bool fold_local_enum_slot(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || !f->blocks.count) return false;
    bool candidate = false;
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        IrInst *sw = f->blocks.items[k]->last;
        if (sw && sw->op == IR_SWITCH_ENUM_OP && sw->prev && sw->prev->op == IR_DEALLOC_STACK_OP)
            candidate = true;
    }
    if (!candidate) return false;
    bool changed = false;
    for (int iter = 0; iter < 8; iter++) {
        ir_preds(f);
        bool round = false;
        for (uint32_t b = 0; b < f->blocks.count && !round; b++) {
            IrBlock *bb = f->blocks.items[b];
            for (IrInst *ai = bb->first; ai && !round; ai = ai->next) {
                if (ai->op != IR_ALLOC_STACK_OP || ai->result_count != 1) continue;
                IrValue *slot = ai->results[0];
                if (!slot || !slot->is_addr || !slot->ty || !ty_is(slot->ty, TY_NOMINAL)) continue;
                TlClass cls = tl_class(m->cx, slot->ty, NULL);
                if (!cls.known || !cls.trivial) continue;
                bool pinned = false;
                for (uint32_t s = 0; s < f->scopes.count; s++) {
                    if (f->scopes.items[s]->value == slot) { pinned = true; break; }
                }
                if (pinned) continue;

                IrInst *stores[8];
                uint32_t nstores = 0;
                IrInst *ld = NULL, *da = NULL;
                bool ok = true;
                for (uint32_t ub = 0; ub < f->blocks.count && ok; ub++) {
                    for (IrInst *u = f->blocks.items[ub]->first; u; u = u->next) {
                        bool uses = false;
                        for (uint32_t k = 0; k < u->operand_count; k++) {
                            if (u->operands[k] == slot) { uses = true; break; }
                        }
                        if (!uses) continue;
                        if (u->op == IR_STORE_OP && u->operand_count == 2 &&
                            u->operands[1] == slot && (u->at.flags & IR_F_TRIVIAL) &&
                            u->operands[0] && u->operands[0]->def &&
                            u->operands[0]->def->op == IR_ENUM_OP &&
                            u->operands[0]->def->operand_count <= 1 &&
                            nstores < 8u) {
                            stores[nstores++] = u;
                        } else if (u->op == IR_LOAD_OP && u->operand_count == 1 &&
                                   u->operands[0] == slot && (u->at.flags & IR_F_TRIVIAL) &&
                                   u->result_count == 1 && !ld) {
                            ld = u;
                        } else if (u->op == IR_DEALLOC_STACK_OP && u->operand_count == 1 &&
                                   u->operands[0] == slot && !da) {
                            da = u;
                        } else {
                            ok = false;
                            break;
                        }
                    }
                }
                if (!ok || !nstores || !ld || !da) continue;
                IrBlock *join = ld->block;
                if (!join || da->block != join || (join->params.count && keep_debug_scopes(m))) continue;
                IrInst *sw = join->last;
                if (!sw || sw->op != IR_SWITCH_ENUM_OP || sw->operand_count != 1 ||
                    sw->operands[0] != ld->results[0] || ld->results[0]->uses != 1)
                    continue;
                if (join->first != ld || ld->next != da || da->next != sw) continue;
                IrBlock *targets[8];
                if (join->preds.count != nstores) continue;
                for (uint32_t k = 0; k < nstores && ok; k++) {
                    IrInst *st = stores[k];
                    IrInst *ev = st->operands[0]->def;
                    IrBlock *sb = st->block;
                    if (!sb || !sb->last || sb->last->op != IR_BR_OP ||
                        sb->last->at.succ_count != 1 ||
                        sb->last->at.succs[0].block != join ||
                        sb->last->at.succs[0].count != join->params.count) {
                        ok = false;
                        break;
                    }
                    int match = -1;
                    for (uint32_t c = 0; c < sw->at.case_count; c++) {
                        if (!sw->at.cases[c].is_default && sw->at.cases[c].decl == ev->at.decl) {
                            match = (int)c;
                            break;
                        }
                    }
                    if (match < 0) { ok = false; break; }
                    IrBlock *dst = sw->at.succs[match].block;
                    if (!dst || sw->at.succs[match].count != 0) { ok = false; break; }
                    targets[k] = dst;
                    if (dst->params.count != ev->operand_count) { ok = false; break; }
                    if (dst->params.count != 0) {
                        uint32_t same_case = 0;
                        for (uint32_t j = 0; j < nstores; j++) {
                            if (stores[j]->operands[0]->def->at.decl == ev->at.decl) same_case++;
                        }
                        if (dst->preds.count != 1 || same_case != 1) { ok = false; break; }
                    }
                    for (uint32_t j = 0; j < k; j++) {
                        if (stores[j]->block == sb) { ok = false; break; }
                    }
                }
                if (!ok) continue;

                IrDom *dom = ir_dom(f, arena);
                if (!dom || !ir_dominates(dom, bb, join)) continue;
                for (uint32_t k = 0; k < nstores && ok; k++) {
                    if (!ir_dominates(dom, bb, stores[k]->block)) ok = false;
                }
                if (!ok || !forward_join_args(f, join, stores, targets, nstores, arena)) continue;

                for (uint32_t k = 0; k < nstores; k++) {
                    IrInst *st = stores[k];
                    IrValue *ev_v = st->operands[0];
                    IrInst *ev = ev_v->def;
                    IrBlock *sb = st->block;
                    IrBlock *dst = targets[k];
                    IrValue *payload = (ev->operand_count == 1) ? ev->operands[0] : NULL;
                    uint32_t pc = ev->operand_count;
                    rewrite_br_to(sb->last, dst, payload ? &payload : NULL, pc);
                    detach_and_drop_inst(st);
                    if (ev_v->uses == 0) detach_and_drop_inst(ev);
                }
                detach_and_drop_inst(sw);
                detach_and_drop_inst(da);
                detach_and_drop_inst(ld);
                detach_and_drop_inst(ai);
                (void)remove_unreachable(m, f, arena);
                round = true;
                changed = true;
            }
        }
        if (!round) break;
    }
    return changed;
}

static bool is_loop_inv_param_val(const IrValue *v, const IrValue *p,
                                  const IrDom *dom, const IrBlock *hdr) {
    if (!v || !p || v->own != IR_NONE || v->ty != p->ty) return false;
    IrBlock *db = def_block(v);
    if (!db) return true;
    return db != hdr && ir_dominates(dom, db, hdr);
}

/* Fold loop header block parameters that receive the exact same loop-invariant
 * value from every non-loop predecessor and pass themselves unchanged on every
 * loop-internal edge. */
/* True when `v` (inside L) can only carry the value of header param `p`
 * through non-header block params inside L (e.g. an inner if/else diamond
 * that threads an unmodified loop-invariant value around a call). */
static bool is_loop_inv_param_passthrough(const NatLoop *L, const IrValue *v,
                                          const IrValue *p, const IrBlock *hdr,
                                          const IrValue **vis, uint32_t *nvis,
                                          uint32_t depth) {
    if (v == p) return true;
    if (!v || v->def || !v->block || v->block == hdr || depth > 8u) return false;
    if (!is_in_loop(L, v->block) || !v->block->preds.count) return false;
    for (uint32_t k = 0; k < *nvis; k++) if (vis[k] == v) return true;
    if (*nvis >= 32u) return false;
    vis[(*nvis)++] = v;
    for (uint32_t e = 0; e < v->block->preds.count; e++) {
        const IrBlock *pb = v->block->preds.items[e];
        if (!pb || !pb->last || !is_in_loop(L, pb)) return false;
        bool matched = false;
        for (uint32_t s = 0; s < pb->last->at.succ_count; s++) {
            if (pb->last->at.succs[s].block == v->block &&
                v->index < pb->last->at.succs[s].count) {
                const IrValue *a = pb->last->operands[pb->last->at.succs[s].first + v->index];
                if (!is_loop_inv_param_passthrough(L, a, p, hdr, vis, nvis, depth + 1u))
                    return false;
                matched = true;
            }
        }
        if (!matched) return false;
    }
    return true;
}

static bool fold_inv_header_params(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    IrBlock *hdr = L->header;
    if (!hdr || !hdr->params.count) return false;
    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);

    bool any_fold = false;
    bool drop[64] = {0};
    IrValue *rep[64] = {0};
    uint32_t np = hdr->params.count;
    if (np > 64u) return false;

    for (uint32_t pi = 0; pi < np; pi++) {
        IrValue *p = hdr->params.items[pi];
        if (p->own != IR_NONE) continue;
        IrValue *init = NULL;
        bool ok = true;
        bool saw_entry = false, saw_back = false;
        for (uint32_t k = 0; k < hdr->preds.count && ok; k++) {
            IrBlock *pb = hdr->preds.items[k];
            IrInst *t = pb->last;
            if (!t) { ok = false; break; }
            bool in_l = is_in_loop(L, pb);
            for (uint32_t s = 0; s < t->at.succ_count; s++) {
                if (t->at.succs[s].block != hdr) continue;
                if (t->at.succs[s].count != np) { ok = false; break; }
                IrValue *arg = t->operands[t->at.succs[s].first + pi];
                if (in_l) {
                    saw_back = true;
                    const IrValue *vis[32];
                    uint32_t nvis = 0;
                    if (!is_loop_inv_param_passthrough(L, arg, p, hdr, vis, &nvis, 0)) {
                        ok = false;
                        break;
                    }
                } else {
                    saw_entry = true;
                    if (!init) init = arg;
                    else if (init != arg) { ok = false; break; }
                }
            }
        }
        if (ok && saw_entry && saw_back && init && init != p &&
            is_loop_inv_param_val(init, p, dom, hdr)) {
            drop[pi] = true;
            rep[pi] = init;
            any_fold = true;
        }
    }
    if (!any_fold) return false;

    /* Replace all uses of folded header params with their invariant init value. */
    uint32_t vcap = f->value_count ? f->value_count : 1;
    IrValue **by = ONE_NEW_N(arena, IrValue *, vcap);
    for (uint32_t pi = 0; pi < np; pi++) {
        if (drop[pi] && hdr->params.items[pi]->id < vcap)
            by[hdr->params.items[pi]->id] = rep[pi];
    }
    ir_replace_uses(f, by);

    /* Remove folded params from every incoming edge targeting hdr. */
    for (uint32_t k = 0; k < hdr->preds.count; k++) {
        IrBlock *pb = hdr->preds.items[k];
        IrInst *t = pb->last;
        if (!t || !t->at.succ_count) continue;
        bool need = false;
        for (uint32_t s = 0; s < t->at.succ_count; s++) {
            if (t->at.succs[s].block == hdr) { need = true; break; }
        }
        if (!need) continue;
        uint32_t own = ir_own_operands(t);
        ValVec nops = {0};
        for (uint32_t i = 0; i < own; i++) *ONE_PUSH(arena, &nops) = t->operands[i];
        IrSucc *ns = ONE_NEW_N(arena, IrSucc, t->at.succ_count);
        for (uint32_t s = 0; s < t->at.succ_count; s++) {
            IrSucc sc = t->at.succs[s];
            uint32_t first = nops.count;
            if (sc.block == hdr) {
                for (uint32_t pi = 0; pi < sc.count; pi++) {
                    if (pi < np && drop[pi]) continue;
                    *ONE_PUSH(arena, &nops) = t->operands[sc.first + pi];
                }
            } else {
                for (uint32_t pi = 0; pi < sc.count; pi++)
                    *ONE_PUSH(arena, &nops) = t->operands[sc.first + pi];
            }
            ns[s] = (IrSucc){.block = sc.block, .first = first, .count = nops.count - first};
        }
        IrAttrs at = t->at;
        at.succs = ns;
        IrOp top = t->op;
        IrB tb = {.m = m, .f = f, .loc = t->loc, .scope = t->scope};
        detach_and_drop_inst(t);
        irb_at(&tb, pb);
        (void)irb_inst(&tb, top, nops.items, nops.count, &at, NULL, 0);
    }

    /* Compact hdr->params and keep each surviving param's index exact. */
    uint32_t w = 0;
    for (uint32_t pi = 0; pi < np; pi++) {
        if (!drop[pi]) {
            IrValue *pv = hdr->params.items[pi];
            pv->index = w;
            hdr->params.items[w++] = pv;
        }
    }
    hdr->params.count = w;
    ir_preds(f);
    return true;
}

static bool match_bi2_comm(const IrValue *v, const char *bi,
                           const IrValue *a, const IrValue *b) {
    if (!v || !v->def || v->def->op != IR_BUILTIN_OP || v->def->operand_count != 2)
        return false;
    if (!sv_eq_cstr(v->def->at.text, bi)) return false;
    return (v->def->operands[0] == a && v->def->operands[1] == b) ||
           (v->def->operands[0] == b && v->def->operands[1] == a);
}

static bool match_cmp_val_lit0(const IrValue *v, const char *cmp, const IrValue *x) {
    if (!v || !v->def || v->def->op != IR_BUILTIN_OP || v->def->operand_count != 2)
        return false;
    if (!sv_eq_cstr(v->def->at.text, cmp)) return false;
    int64_t z = 1;
    return v->def->operands[0] == x && parse_i64_lit(v->def->operands[1], &z) && z == 0;
}

static bool match_cmp_pair(const IrValue *v, const char *cmp,
                           const IrValue *a, const IrValue *b) {
    if (!v || !v->def || v->def->op != IR_BUILTIN_OP || v->def->operand_count != 2)
        return false;
    if (!sv_eq_cstr(v->def->at.text, cmp)) return false;
    return v->def->operands[0] == a && v->def->operands[1] == b;
}

static bool is_proven_nonneg_init(const IrFunc *f, const IrDom *dom, const IrBlock *ph,
                                  const IrValue *v) {
    int64_t c = 0;
    if (parse_i64_lit(v, &c) && c >= 0) return true;
    if (v && v->def && v->def->op == IR_BUILTIN_OP && v->def->operand_count == 2 &&
        sv_eq_lit(v->def->at.text, "and_Int64") &&
        ((parse_i64_lit(v->def->operands[1], &c) && c >= 0) ||
         (parse_i64_lit(v->def->operands[0], &c) && c >= 0)))
        return true;
    /* Signed square x*x whose smul_with_overflow check dominates ph is always >= 0. */
    if (v && v->def && v->def->op == IR_BUILTIN_OP && v->def->operand_count == 2 &&
        sv_eq_lit(v->def->at.text, "mul_Int64") &&
        v->def->operands[0] == v->def->operands[1]) {
        const IrValue *x = v->def->operands[0];
        for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
            const IrBlock *bb = f->blocks.items[bi];
            if (!ir_dominates(dom, bb, ph)) continue;
            for (const IrInst *i = bb->first; i; i = i->next) {
                if (i->op == IR_COND_FAIL_OP && i->operand_count == 1 &&
                    i->operands[0]->def && i->operands[0]->def->op == IR_TUPLE_EXTRACT_OP &&
                    i->operands[0]->def->at.index == 1 &&
                    i->operands[0]->def->operands[0]->def &&
                    i->operands[0]->def->operands[0]->def->op == IR_BUILTIN_OP &&
                    sv_eq_lit(i->operands[0]->def->operands[0]->def->at.text,
                              "smul_with_overflow_Int64") &&
                    i->operands[0]->def->operands[0]->def->operands[0] == x &&
                    i->operands[0]->def->operands[0]->def->operands[1] == x) {
                    return true;
                }
            }
        }
    }
    return false;
}

static bool is_proven_lt_at_ph(const IrDom *dom, const IrBlock *ph,
                               const IrValue *a, const IrValue *b) {
    for (const IrBlock *cur = ph; cur; ) {
        if (cur->preds.count != 1) break;
        const IrBlock *pred = cur->preds.items[0];
        if (!pred || !ir_dominates(dom, pred, ph)) break;
        const IrInst *t = pred->last;
        if (t && t->op == IR_COND_BR_OP && t->at.succ_count == 2) {
            if (t->at.succs[0].block == cur &&
                match_cmp_pair(t->operands[0], "cmp_slt_Int64", a, b))
                return true;
            if (t->at.succs[1].block == cur &&
                match_cmp_pair(t->operands[0], "cmp_sge_Int64", a, b))
                return true;
        }
        cur = pred;
    }
    return false;
}

/* True when `arr_cnt` is loaded from offset 16 of a local Array initialized solely
 * by Array(repeating:count:) with count == `lim` and never reassigned/escaped. */
static bool is_array_count_eq_lim(const IrFunc *f, const IrValue *arr_cnt, const IrValue *lim) {
    if (!arr_cnt || !lim) return false;
    if (same_scalar_expr(arr_cnt, lim)) return true;
    const IrInst *ld = arr_cnt->def;
    if (!ld || ld->op != IR_LOAD_OP || !(ld->at.flags & IR_F_TRIVIAL)) return false;
    const IrValue *pa = ld->operands[0];
    if (!pa || !pa->def || pa->def->op != IR_POINTER_TO_ADDRESS_OP) return false;
    const IrValue *irp = pa->def->operands[0];
    if (!irp || !irp->def || irp->def->op != IR_INDEX_RAW_POINTER_OP) return false;
    int64_t off = -1;
    if (!parse_i64_lit(irp->def->operands[1], &off) || off != 16) return false;
    const IrValue *bp = irp->def->operands[0];
    if (!bp || !bp->def || bp->def->op != IR_BUILTIN_OP ||
        !sv_eq_lit(bp->def->at.text, "inttoptr_RawPointer"))
        return false;
    const IrValue *ba = bp->def->operands[0];
    if (!ba || !ba->def || ba->def->op != IR_BUILTIN_OP ||
        !sv_eq_lit(ba->def->at.text, "and_Int64"))
        return false;
    const IrValue *bits = ba->def->operands[0];
    const IrValue *slot = NULL;
    if (bits && bits->def && bits->def->op == IR_LOAD_OP && (bits->def->at.flags & IR_F_TRIVIAL)) {
        const IrValue *spa = bits->def->operands[0];
        if (!spa || !spa->def || spa->def->op != IR_POINTER_TO_ADDRESS_OP) return false;
        const IrValue *sap = spa->def->operands[0];
        if (!sap || !sap->def || sap->def->op != IR_ADDRESS_TO_POINTER_OP) return false;
        slot = sap->def->operands[0];
    } else {
        const IrValue *bl = lp_unwrap_bridge_load(bits);
        if (!bl || bl->def->operand_count != 1) return false;
        slot = bl->def->operands[0];
    }
    while (slot && slot->def && (slot->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                                 slot->def->op == IR_BEGIN_ACCESS_OP))
        slot = slot->def->operands[0];
    if (!slot || !slot->def || slot->def->op != IR_ALLOC_STACK_OP) return false;
    if (!is_non_escaping_local_array(f, slot)) return false;

    /* Find the unique init store to `slot` and confirm it comes from Array(repeating:count:)
     * with no length-changing calls referencing `slot`. */
    const IrInst *init_app = NULL;
    uint32_t nstores = 0;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *i = f->blocks.items[bi]->first; i; i = i->next) {
            if (i->op == IR_APPLY_OP || i->op == IR_BEGIN_APPLY_OP) {
                bool refs_slot = false;
                for (uint32_t k = 0; k < i->operand_count && !refs_slot; k++) {
                    if (inst_refs_value_tree(i->operands[k], slot, 0)) refs_slot = true;
                }
                if (refs_slot) {
                    const char *sym = (i->operand_count && i->operands[0]->def &&
                                       i->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                                       i->operands[0]->def->at.func)
                        ? i->operands[0]->def->at.func->symbol : NULL;
                    if (!sym || (strcmp(sym, "$sSayxSicig") != 0 &&
                                 strcmp(sym, "$sSa5countSivg") != 0 &&
                                 strcmp(sym, "$sSa7isEmptySbvg") != 0))
                        return false;
                }
            }
            if (i->op == IR_STORE_OP && i->operand_count == 2 && i->operands[1] == slot) {
                nstores++;
                const IrValue *sv = i->operands[0];
                if (sv->def && sv->def->op == IR_APPLY_OP && sv->def->operand_count >= 3 &&
                    sv->def->operands[0]->def &&
                    sv->def->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                    sv->def->operands[0]->def->at.func &&
                    sv->def->operands[0]->def->at.func->symbol &&
                    strcmp(sv->def->operands[0]->def->at.func->symbol,
                           "$sSa9repeating5countSayxGx_SitcfC") == 0) {
                    init_app = sv->def;
                }
            }
        }
    }
    if (nstores != 1u || !init_app) return false;
    const IrValue *cnt_arg = init_app->operands[2];
    if (same_scalar_expr(cnt_arg, lim)) return true;
    /* Match Swift.Int param vs struct_extract %param, #Swift.Int._value. */
    if (lim->def && lim->def->op == IR_STRUCT_EXTRACT_OP &&
        lim->def->operand_count == 1 && lim->def->operands[0] == cnt_arg)
        return true;
    if (cnt_arg->def && cnt_arg->def->op == IR_STRUCT_OP &&
        cnt_arg->def->operand_count == 1 &&
        same_scalar_expr(cnt_arg->def->operands[0], lim))
        return true;
    return false;
}

/* Simplify an inlined positive-stride StrideTo loop:
 *   ph:   br hdr(cmp_sle(step, 0), m_init)
 *   hdr(%done, %m): cond_br %done, exit_bb, body_bb
 *   body_bb:
 *     next = add(m, step)
 *     ov   = sadd_with_overflow(m, step, 0).1
 *     done_next = ov | ((step > 0 & next >= lim) | (step <= 0 & next <= lim))
 *     [optional] cond_fail(cmp_uge(m, cnt)) where 0 <= m_init < lim == cnt
 *     br hdr(done_next, next)
 * into a rotated do-while comparing `m < (lim - step)` (exact for m >= 0, step > 0, lim > 0). */
static bool simplify_stride_loop(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    if (keep_debug_scopes(m) && f->scopes.count != 0) return false;
    if (L->blocks.count < 1u || L->blocks.count > 2u || L->latches.count != 1u) return false;
    IrBlock *hdr = L->header;
    IrBlock *ph = L->preheader;
    if (!ph || !ph->last || ph->last->op != IR_BR_OP) return false;
    if (hdr->params.count != 2u) return false;
    if (!hdr->first || hdr->first != hdr->last || hdr->last->op != IR_COND_BR_OP)
        return false;
    if (hdr->last->at.succ_count != 2u ||
        hdr->last->at.succs[0].count != 0 || hdr->last->at.succs[1].count != 0)
        return false;

    IrBlock *exit_bb = hdr->last->at.succs[0].block;
    IrBlock *body_bb = hdr->last->at.succs[1].block;
    if (is_in_loop(L, exit_bb) || !is_in_loop(L, body_bb) || body_bb == hdr)
        return false;
    if (!body_bb->last || body_bb->last->op != IR_BR_OP ||
        body_bb->last->at.succ_count != 1u ||
        body_bb->last->at.succs[0].block != hdr ||
        body_bb->last->at.succs[0].count != 2u)
        return false;
    if (ph->last->at.succ_count != 1u ||
        ph->last->at.succs[0].block != hdr ||
        ph->last->at.succs[0].count != 2u)
        return false;

    /* Identify which header param is `done` (Int1) and which is `m` (Int64). */
    int done_idx = -1;
    if (hdr->last->operands[0] == hdr->params.items[0]) done_idx = 0;
    else if (hdr->last->operands[0] == hdr->params.items[1]) done_idx = 1;
    else return false;
    int m_idx = 1 - done_idx;
    IrValue *done_p = hdr->params.items[done_idx];
    IrValue *m_p = hdr->params.items[m_idx];
    const Ty *i64_ty_chk = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty_chk = ty_builtin(m->cx, "Int1");
    if (!i64_ty_chk || !i1_ty_chk || m_p->ty != i64_ty_chk || done_p->ty != i1_ty_chk)
        return false;
    if (done_p->own != IR_NONE || m_p->own != IR_NONE) return false;

    /* Neither header param may escape outside L. */
    if (done_p->uses != 1u) return false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (is_in_loop(L, bb)) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                if (i->operands[k] == m_p || i->operands[k] == done_p)
                    return false;
            }
        }
    }

    IrValue *done_init = ph->last->operands[ph->last->at.succs[0].first + (uint32_t)done_idx];
    IrValue *m_init = ph->last->operands[ph->last->at.succs[0].first + (uint32_t)m_idx];
    IrValue *done_next = body_bb->last->operands[body_bb->last->at.succs[0].first + (uint32_t)done_idx];
    IrValue *m_next = body_bb->last->operands[body_bb->last->at.succs[0].first + (uint32_t)m_idx];

    /* Match done_init = cmp_sle_Int64(step, 0). */
    if (!done_init->def || done_init->def->op != IR_BUILTIN_OP ||
        done_init->def->operand_count != 2 ||
        !sv_eq_lit(done_init->def->at.text, "cmp_sle_Int64"))
        return false;
    int64_t zc = 1;
    if (!parse_i64_lit(done_init->def->operands[1], &zc) || zc != 0) return false;
    IrValue *step = done_init->def->operands[0];
    if (!is_val_invariant(L, step)) return false;

    /* Match m_next = add_Int64(m_p, step). */
    if (!match_bi2_comm(m_next, "add_Int64", m_p, step)) return false;

    /* Match done_next = or_Int1(ov, or_Int1(and(pos, ge), and(nonpos, le))). */
    if (!done_next->def || done_next->def->op != IR_BUILTIN_OP ||
        done_next->def->operand_count != 2 ||
        !sv_eq_lit(done_next->def->at.text, "or_Int1"))
        return false;
    IrValue *ov = NULL, *dir_or = NULL;
    for (int side = 0; side < 2; side++) {
        IrValue *cand_ov = done_next->def->operands[side];
        IrValue *cand_or = done_next->def->operands[1 - side];
        if (cand_ov->def && cand_ov->def->op == IR_TUPLE_EXTRACT_OP &&
            cand_ov->def->at.index == 1 &&
            cand_ov->def->operands[0]->def &&
            cand_ov->def->operands[0]->def->op == IR_BUILTIN_OP &&
            sv_eq_lit(cand_ov->def->operands[0]->def->at.text, "sadd_with_overflow_Int64") &&
            cand_ov->def->operands[0]->def->operand_count == 3 &&
            ((cand_ov->def->operands[0]->def->operands[0] == m_p &&
              cand_ov->def->operands[0]->def->operands[1] == step) ||
             (cand_ov->def->operands[0]->def->operands[0] == step &&
              cand_ov->def->operands[0]->def->operands[1] == m_p))) {
            int64_t cin = 1;
            if (parse_i64_lit(cand_ov->def->operands[0]->def->operands[2], &cin) && cin == 0) {
                ov = cand_ov;
                dir_or = cand_or;
                break;
            }
        }
    }
    if (!ov || !dir_or || !dir_or->def || dir_or->def->op != IR_BUILTIN_OP ||
        dir_or->def->operand_count != 2 || !sv_eq_lit(dir_or->def->at.text, "or_Int1"))
        return false;

    IrValue *lim = NULL;
    bool got_pos = false, got_neg = false;
    for (int side = 0; side < 2; side++) {
        IrValue *arm = dir_or->def->operands[side];
        if (!arm->def || arm->def->op != IR_BUILTIN_OP || arm->def->operand_count != 2 ||
            !sv_eq_lit(arm->def->at.text, "and_Int1"))
            return false;
        IrValue *x0 = arm->def->operands[0], *x1 = arm->def->operands[1];
        for (int sw = 0; sw < 2; sw++) {
            IrValue *c = sw ? x1 : x0;
            IrValue *cmp = sw ? x0 : x1;
            if (match_cmp_val_lit0(c, "cmp_sgt_Int64", step) &&
                cmp->def && cmp->def->op == IR_BUILTIN_OP && cmp->def->operand_count == 2 &&
                sv_eq_lit(cmp->def->at.text, "cmp_sge_Int64") &&
                cmp->def->operands[0] == m_next && is_val_invariant(L, cmp->def->operands[1])) {
                if (!lim) lim = cmp->def->operands[1];
                else if (lim != cmp->def->operands[1]) return false;
                got_pos = true;
                break;
            }
            if (match_cmp_val_lit0(c, "cmp_sle_Int64", step) &&
                cmp->def && cmp->def->op == IR_BUILTIN_OP && cmp->def->operand_count == 2 &&
                sv_eq_lit(cmp->def->at.text, "cmp_sle_Int64") &&
                cmp->def->operands[0] == m_next && is_val_invariant(L, cmp->def->operands[1])) {
                if (!lim) lim = cmp->def->operands[1];
                else if (lim != cmp->def->operands[1]) return false;
                got_neg = true;
                break;
            }
        }
    }
    if (!got_pos || !got_neg || !lim) return false;

    const Ty *i64_ty = m_p->ty;
    const Ty *i1_ty = done_p->ty;
    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    bool nonneg_init = is_proven_nonneg_init(f, dom, ph, m_init);
    bool lt_lim_init = is_proven_lt_at_ph(dom, ph, m_init, lim);
    if (!nonneg_init || !lt_lim_init) return false;

    IrB cb = {.m = m, .f = f, .loc = body_bb->last->loc};
    IrInst *ph_end = ph->last;
    IrValue *inv_lim = emit_bi(&cb, ph_end, "sub_Int64", i64_ty,
                               (IrValue *const[]){lim, step}, 2);
    if (!inv_lim) return false;

    IrValue *skip = done_init;

    /* Replace header param `m_p` with a fresh param on `body_bb`. */
    IrValue *m_new = irb_param(&cb, body_bb, i64_ty, false, IR_NONE);
    uint32_t vcap = f->value_count ? f->value_count : 1;
    IrValue **by = ONE_NEW_N(arena, IrValue *, vcap);
    if (m_p->id < vcap) by[m_p->id] = m_new;
    ir_replace_uses(f, by);

    /* Eliminate bounds checks `cmp_uge_Int64(m_new, cnt)` since 0 <= m_init < lim == cnt. */
    for (IrInst *i = body_bb->first; i; i = i->next) {
        if (i->op == IR_COND_FAIL_OP && i->operand_count == 1 &&
            i->operands[0]->def && i->operands[0]->def->op == IR_BUILTIN_OP &&
            i->operands[0]->def->operand_count == 2 &&
            sv_eq_lit(i->operands[0]->def->at.text, "cmp_uge_Int64") &&
            i->operands[0]->def->operands[0] == m_new &&
            is_array_count_eq_lim(f, i->operands[0]->def->operands[1], lim)) {
            IrValue *f0 = emit_int_lit_at(&cb, i, i1_ty, 0);
            set_inst_operand(i, 0, f0);
        }
    }

    /* Rewrite ph -> cond_br skip, exit_bb, body_bb(m_init)
     * and body_bb -> cont = cmp_slt_Int64(m_new, inv_lim); cond_br cont, body_bb(m_next), exit_bb. */
    rewrite_cond_br(ph_end, skip, exit_bb, NULL, 0, body_bb, &m_init, 1u, arena);
    IrValue *cont = emit_bi(&cb, body_bb->last, "cmp_slt_Int64", i1_ty,
                            (IrValue *const[]){m_new, inv_lim}, 2);
    rewrite_cond_br(body_bb->last, cont, body_bb, &m_next, 1u, exit_bb, NULL, 0, arena);

    /* Drop now-dead cond_fail(0) and dead done_next/ov instructions inside body_bb. */
    for (IrInst *i = body_bb->last; i; ) {
        IrInst *pv = i->prev;
        if (i->op == IR_COND_FAIL_OP && i->operand_count == 1) {
            int64_t fc = 1;
            if (parse_i64_lit(i->operands[0], &fc) && fc == 0) {
                detach_and_drop_inst(i);
            }
        } else if (i->result_count == 1 && i->results[0]->uses == 0 &&
                   (i->op == IR_BUILTIN_OP || i->op == IR_TUPLE_EXTRACT_OP ||
                    i->op == IR_INTEGER_LITERAL_OP)) {
            detach_and_drop_inst(i);
        }
        i = pv;
    }
    (void)remove_unreachable(m, f, arena);
    return true;
}

static bool lp_is_ro_uniq_guard_inst(const IrInst *i) {
    if (!i) return false;
    if (i->op == IR_DEBUG_VALUE_OP || is_licm_pure_inst(i)) return true;
    if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL) &&
        i->result_count == 1 && i->results[0]->own == IR_NONE)
        return true;
    if (i->op == IR_COND_FAIL_OP) return true;
    if (i->op == IR_BUILTIN_OP) {
        StrView bt = i->at.text;
        return sv_eq_lit(bt, "sadd_with_overflow_Int64") ||
               sv_eq_lit(bt, "ssub_with_overflow_Int64") ||
               sv_eq_lit(bt, "smul_with_overflow_Int64") ||
               sv_eq_lit(bt, "inttoptr_RawPointer") ||
               sv_eq_lit(bt, "inttoptr_Word") ||
               sv_eq_lit(bt, "castBitPatternFromBridgeObject");
    }
    return false;
}

static bool sink_preheader_unique_past_ro_hdr(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    if (is_opt_size(m) || (keep_debug_scopes(m) && f->scopes.count != 0)) return false;
    if (!L || !L->header || !L->preheader || !L->header->last) return false;
    if (L->header->last->op != IR_COND_BR_OP || L->header->last->at.succ_count != 2) return false;
    if (L->header->last->at.succs[0].count != 0 || L->header->last->at.succs[1].count != 0)
        return false;
    if (f->block_count + 4u >= LP_MAX_BLOCKS) return false;

    ir_preds(f);
    /* Support both ph -> ph_uniq -> L->header and ph -> ph_uniq -> ph_fast -> L->header. */
    IrBlock *ph_fast = NULL;
    IrBlock *ph_uniq = L->preheader;
    if (ph_uniq->last && ph_uniq->last->op == IR_BR_OP &&
        ph_uniq->last->at.succ_count == 1 && ph_uniq->last->at.succs[0].block == L->header &&
        ph_uniq->preds.count == 1 && ph_uniq->params.count == 0) {
        ph_fast = ph_uniq;
        ph_uniq = ph_fast->preds.items[0];
    }
    if (!ph_uniq || !ph_uniq->last || ph_uniq->last->op != IR_COND_BR_OP ||
        ph_uniq->last->at.succ_count != 2 || ph_uniq->preds.count != 1 ||
        ph_uniq->params.count != 0)
        return false;

    IrBlock *u_true = ph_uniq->last->at.succs[0].block;
    IrBlock *u_false = ph_uniq->last->at.succs[1].block;
    IrBlock *expected_true = ph_fast ? ph_fast : L->header;
    if (u_true != expected_true || is_in_loop(L, u_false)) return false;
    if (ph_fast && ph_uniq->last->at.succs[0].count != 0) return false;

    /* Verify ph_uniq->last condition is is_unique or swift_isUniquelyReferenced_nonNull_native. */
    const IrValue *uc = ph_uniq->last->operands[0];
    if (!uc || !uc->def) return false;
    bool is_u_op = (uc->def->op == IR_IS_UNIQUE_OP && uc->def->operand_count == 1);
    bool is_u_call = (uc->def->op == IR_APPLY_OP && uc->def->operand_count == 2 &&
                      uc->def->operands[0] && uc->def->operands[0]->def &&
                      uc->def->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                      uc->def->operands[0]->def->at.func &&
                      uc->def->operands[0]->def->at.func->symbol &&
                      strcmp(uc->def->operands[0]->def->at.func->symbol,
                             "swift_isUniquelyReferenced_nonNull_native") == 0);
    if (!is_u_op && !is_u_call) return false;

    /* Verify ph_uniq has only pure ops / fref / the uniqueness check itself. */
    for (const IrInst *i = ph_uniq->first; i && i != ph_uniq->last; i = i->next) {
        if (i == uc->def) continue;
        if (is_u_call && i == uc->def->operands[0]->def) continue;
        if (lp_is_ro_uniq_guard_inst(i) && i->op != IR_COND_FAIL_OP && i->op != IR_LOAD_OP) continue;
        return false;
    }
    /* Verify ph_fast (if present) has only pure ops and trivial loads. */
    if (ph_fast) {
        for (const IrInst *i = ph_fast->first; i && i != ph_fast->last; i = i->next) {
            if (lp_is_ro_uniq_guard_inst(i) && i->op != IR_COND_FAIL_OP) continue;
            return false;
        }
    }

    /* Verify ph = ph_uniq->preds[0] is a nonnative-or-null guard jumping to ph_uniq. */
    IrBlock *ph = ph_uniq->preds.items[0];
    if (!ph || !ph->last || ph->last->op != IR_COND_BR_OP || ph->last->at.succ_count != 2)
        return false;
    if (ph->last->at.succs[1].block != ph_uniq || ph->last->at.succs[1].count != 0)
        return false;
    const IrValue *nn = ph->last->operands[0];
    if (!nn || !nn->def || nn->def->op != IR_BUILTIN_OP ||
        !sv_eq_lit(nn->def->at.text, "or_Int1"))
        return false;

    /* Verify L->header branches to (orig_exit, body) with 0 args and is strictly read-only. */
    IrBlock *d0 = L->header->last->at.succs[0].block;
    IrBlock *d1 = L->header->last->at.succs[1].block;
    IrBlock *orig_exit = NULL, *body = NULL;
    if (!is_in_loop(L, d0) && d0->params.count == 0 && is_in_loop(L, d1) && d1 != L->header) {
        orig_exit = d0; body = d1;
    } else if (!is_in_loop(L, d1) && d1->params.count == 0 && is_in_loop(L, d0) && d0 != L->header) {
        orig_exit = d1; body = d0;
    } else {
        return false;
    }
    for (const IrInst *i = L->header->first; i && i != L->header->last; i = i->next) {
        if (!lp_is_ro_uniq_guard_inst(i)) return false;
    }
    /* Ensure no value defined in L->header escapes directly outside L. */
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (is_in_loop(L, bb)) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                if (def_block(i->operands[k]) == L->header) return false;
            }
        }
    }

    uint32_t bcap = f->block_count;
    uint32_t vcap = f->value_count;
    IrBlock *hdr_br_src = ph_fast ? ph_fast : ph_uniq;
    uint32_t nph = hdr_br_src->last->at.succs[0].count;
    uint32_t ph_first = hdr_br_src->last->at.succs[0].first;
    if (nph != L->header->params.count) return false;

    IrSucc s0 = ph->last->at.succs[0];
    if (s0.count > 16u) return false;
    IrValue *s0_args[16];
    for (uint32_t k = 0; k < s0.count; k++) s0_args[k] = ph->last->operands[s0.first + k];

    IrB cb = {.m = m, .f = f, .loc = L->header->last->loc};
    IrBlock *ph_ro = irb_block(&cb);
    irb_at(&cb, ph_ro);
    irb_br(&cb, ph_uniq, NULL, 0);
    IrInst *ro_term = ph_ro->last;

    /* Move pure defs from ph_uniq (e.g. bits & ptr_mask, inttoptr) and all defs
     * from ph_fast (cnt load, el_ptr) into ph_ro so they dominate both ph_uniq and L->header. */
    for (IrInst *i = ph_uniq->first; i && i != ph_uniq->last; ) {
        IrInst *nx = i->next;
        if (i != uc->def && !(is_u_call && i == uc->def->operands[0]->def)) {
            move_inst_before(i, ro_term);
        }
        i = nx;
    }
    if (ph_fast) {
        for (IrInst *i = ph_fast->first; i && i != ph_fast->last; ) {
            IrInst *nx = i->next;
            move_inst_before(i, ro_term);
            i = nx;
        }
    }

    /* Clone L->header's read-only check into ph_ro: orig_exit stays orig_exit, body -> ph_uniq. */
    IrValue **vmap_ro = ONE_NEW_N(arena, IrValue *, vcap);
    IrBlock **bmap_ro = ONE_NEW_N(arena, IrBlock *, bcap);
    for (uint32_t p = 0; p < nph; p++) {
        vmap_ro[L->header->params.items[p]->id] = hdr_br_src->last->operands[ph_first + p];
    }
    bmap_ro[orig_exit->id] = orig_exit;
    bmap_ro[body->id] = ph_uniq;
    detach_and_drop_inst(ro_term);
    irb_at(&cb, ph_ro);
    for (const IrInst *i = L->header->first; i; i = i->next) {
        if (!clone_inst(&cb, NULL, i, vmap_ro, vcap, bmap_ro, bcap, arena, vmap_ro)) {
            (void)remove_unreachable(m, f, arena);
            return false;
        }
    }

    /* Redirect ph's native edge to ph_ro instead of ph_uniq. */
    rewrite_cond_br(ph->last, ph->last->operands[0], s0.block, s0_args, s0.count,
                    ph_ro, NULL, 0, arena);
    return true;
}

/* Return the number of addressable lanes. Packed bits, padded elements
 * and irregular lane counts cannot be indexed as an array of scalars. */
static uint32_t vector_lanes(const Ty *vec, const Ty *elem) {
    uint32_t bits;
    if (!ty_is(vec, TY_BUILTIN) || !ty_is(elem, TY_BUILTIN) ||
        !((builtin_int_bits(elem, &bits) && bits >= 8) ||
          is_builtin_ty(elem, "FPIEEE16") || is_builtin_ty(elem, "FPIEEE32") ||
          is_builtin_ty(elem, "FPIEEE64"))) return 0;
    StrView s = vec->as.builtin, el = elem->as.builtin;
    if (!sv_starts_with_cstr(s, "Vec")) return 0;
    uint32_t k = 3, n = 0;
    while (k < s.len && s.ptr[k] >= '0' && s.ptr[k] <= '9') {
        n = n * 10 + s.ptr[k++] - '0';
        if (n > 64) return 0;
    }
    if (n < 2 || (n & (n - 1)) || k + 1 + el.len != s.len || s.ptr[k] != 'x' ||
        memcmp(s.ptr + k + 1, el.ptr, el.len)) return 0;
    return n;
}

/* A packed value may be wrapped in one-field records. Prove that the
 * entire element can be read with the width and stride of its lanes. */
typedef struct {
    const Ty *ty[LP_MAX_PATH_DEPTH + 1];
    const Dcl *field[LP_MAX_PATH_DEPTH];
    uint32_t depth, lanes, bytes;
} LaneLayout;

static bool lane_layout(OneCx *cx, const Ty *ty, LaneLayout *p) {
    p->ty[0] = ty;
    while (ty_is(ty, TY_NOMINAL)) {
        DclList fields;
        const Dcl *d = ty_decl(ty);
        if (!d || d->kind != DCL_STRUCT || p->depth >= LP_MAX_PATH_DEPTH ||
            !dcl_fields(cx, d, &fields) || fields.count != 1) return false;
        p->field[p->depth] = fields.items[0];
        ty = ty_of_member(cx, ty, fields.items[0], NULL);
        if (!ty) return false;
        p->ty[++p->depth] = ty;
    }
    if (!ty_is(ty, TY_BUILTIN) || !sv_starts_with_cstr(ty->as.builtin, "Vec")) return false;
    const char *lanes[] = {"Int8", "Int16", "Int32"};
    for (uint32_t i = 0; i < 3; ++i) {
        p->lanes = vector_lanes(ty, ty_builtin(cx, lanes[i]));
        if (p->lanes) { p->bytes = p->lanes << i; break; }
    }
    if (p->bytes < 16 || p->bytes > 256) return false;
    for (uint32_t i = 0; i < p->depth; ++i) {
        uint32_t off;
        const TlInfo *t = tl_info(cx, p->ty[i], NULL);
        if (!t || !t->fixed || !t->is.known || !t->is.trivial || t->is.address_only || t->addressable ||
            t->size != p->bytes || t->stride != p->bytes ||
            !tl_field_offset(cx, p->ty[i], p->field[i], 0, NULL, &off) || off) return false;
    }
    return true;
}

static IrValue *lane_root(const LaneLayout *p, IrValue *v) {
    for (uint32_t k = p->depth; k; --k) {
        if (v->ty != p->ty[k] || !v->def || v->def->op != IR_STRUCT_EXTRACT_OP ||
            v->def->at.decl != p->field[k - 1]) return NULL;
        v = v->def->operands[0];
    }
    return v->ty == p->ty[0] ? v : NULL;
}

static IrValue *lane_contents(const LaneLayout *p, IrValue *v) {
    for (uint32_t k = 0; k < p->depth; ++k) {
        if (v->ty != p->ty[k] || !v->def || v->def->op != IR_STRUCT_OP || v->def->operand_count != 1)
            return NULL;
        v = v->def->operands[0];
    }
    return v->ty == p->ty[p->depth] ? v : NULL;
}

static IrValue *lane_wrap(const LaneLayout *p, IrInst *before, IrValue *v) {
    for (uint32_t k = p->depth; k; --k)
        v = ir_insert_before(before, IR_STRUCT_OP, &v, 1, &(IrAttrs){.ty = p->ty[k - 1]}, NULL, 0)->results[0];
    return v;
}

static IrValue *lane_stream(const NatLoop *l, const LaneLayout *p, IrBlock *read,
                            IrBlock *body, IrValue *v, IrInst **load) {
    v = lane_root(p, v);
    if (!v) return NULL;
    if (!v->def && read != body && v->block == body) v = read->last->operands[v->index];
    IrInst *ld = v->def;
    if (!ld || ld->op != IR_LOAD_OP || !is_in_loop(l, ld->block) || !(ld->at.flags & IR_F_TRIVIAL))
        return NULL;
    IrInst *idx = ld->operands[0]->def;
    if (!idx || idx->op != IR_INDEX_ADDR_OP || idx->operands[1] != l->header->params.items[0])
        return NULL;
    IrInst *addr = idx->operands[0]->def;
    if (!addr || addr->op != IR_POINTER_TO_ADDRESS_OP || !is_val_invariant(l, addr->operands[0]) ||
        !is_builtin_ty(addr->operands[0]->ty, "RawPointer")) return NULL;
    *load = ld;
    return addr->operands[0];
}

/* A fresh, initialized local cannot alias an incoming stream. Require that
 * the only address used before the loop is the initialization destination,
 * and that the only change in the loop is a wrapping multiply-add. */
static bool fold_packed_product(IrModule *m, IrFunc *f, NatLoop *l, Arena *arena) {
    IrBlock *head = l->header, *pre = l->preheader;
    IrInst *test = head->first, *term = head->last;
    if (l->blocks.count > 3 || l->latches.count != 1 || head->params.count != 1 ||
        head->preds.count != 2 || !pre || !test || test->next != term || term->op != IR_COND_BR_OP ||
        term->operand_count != 1 || term->at.number != IR_OPEN || test->op != IR_BUILTIN_OP ||
        !sv_eq_lit(test->at.text, "cmp_ult_Int64") || test->operand_count != 2 ||
        term->operands[0] != test->results[0]) return false;
    IrBlock *read = term->at.succs[0].block, *exit = term->at.succs[1].block;
    IrBlock *body = l->latches.items[0];
    IrValue *iv = head->params.items[0], *limit = test->operands[1];
    IrInst *entry = pre->last, *back = body->last;
    int64_t z, inc;
    if (entry->op != IR_BR_OP || entry->operand_count != 1 ||
        !is_in_loop(l, read) || is_in_loop(l, exit) || read->preds.count != 1 ||
        body->preds.count != 1 || read->last->op != IR_BR_OP ||
        (read != body && read->last->at.succs[0].block != body) ||
        back->op != IR_BR_OP || back->at.succs[0].block != head || back->operand_count != 1 ||
        !is_builtin_ty(iv->ty, "Int64") || !is_val_invariant(l, limit) || test->operands[0] != iv ||
        !parse_i64_lit(entry->operands[0], &z) || z) return false;
    IrInst *step = back->operands[0]->def;
    if (!step || step->op != IR_BUILTIN_OP || !sv_eq_lit(step->at.text, "add_Int64") ||
        step->operand_count != 2 || step->operands[0] != iv ||
        !parse_i64_lit(step->operands[1], &inc) || inc != 1) return false;
    IrInst *store = NULL;
    for (IrInst *i = body->first; i; i = i->next)
        if (i->op == IR_STORE_OP) store = i;
    if (!store || !(store->at.flags & IR_F_TRIVIAL)) return false;
    IrValue *addr = store->operands[1], *slot = addr;
    IrInst *access = NULL;
    if (addr->def && addr->def->op == IR_BEGIN_ACCESS_OP) {
        access = addr->def;
        if (access->block != body || access->at.flags & IR_F_DYNAMIC) return false;
        slot = access->operands[0];
    }
    LaneLayout p = {0};
    if (!slot->def || slot->def->op != IR_ALLOC_STACK_OP || !lane_layout(m->cx, slot->ty, &p))
        return false;
    /* A buffer's empty case can bypass the preheader. The seed still
     * dominates every visit if its block is the only incoming edge. */
    IrBlock *scope = slot->def->block;
    if (scope != pre && (pre->preds.count != 1 || pre->preds.items[0] != scope ||
                         is_in_loop(l, scope))) return false;
    IrValue *result = lane_contents(&p, store->operands[0]);
    IrInst *add = result ? result->def : NULL;
    if (!add || add->op != IR_BUILTIN_OP || ir_find_builtin(add->at.text) != IR_BI_ADD ||
        add->operand_count != 2) return false;
    unsigned a = add->operands[0]->def && add->operands[0]->def->op == IR_BUILTIN_OP ? 0 : 1;
    IrInst *mul = add->operands[a]->def;
    IrValue *old = lane_root(&p, add->operands[1 - a]);
    if (!mul || mul->op != IR_BUILTIN_OP || ir_find_builtin(mul->at.text) != IR_BI_MUL ||
        mul->operand_count != 2 || !old || !old->def || old->def->op != IR_LOAD_OP ||
        old->def->block != body || !(old->def->at.flags & IR_F_TRIVIAL) ||
        old->def->operands[0] != addr) return false;
    IrInst *x = NULL, *y = NULL;
    IrValue *left = lane_stream(l, &p, read, body, mul->operands[0], &x);
    IrValue *right = lane_stream(l, &p, read, body, mul->operands[1], &y);
    if (!left || !right) return false;
    IrValue *init = NULL;
    for (uint32_t j = 0; j < f->blocks.count; ++j) {
        IrBlock *bb = f->blocks.items[j];
        for (IrInst *i = bb->first; i; i = i->next) {
            if (!is_in_loop(l, bb)) {
                for (uint32_t k = 0; k < i->operand_count; ++k) {
                    if (is_in_loop(l, def_block(i->operands[k]))) return false;
                    if (i->operands[k] != slot) continue;
                    if (bb == scope) {
                        if (i->op != IR_STORE_OP || k != 1 || init || !(i->at.flags & IR_F_TRIVIAL))
                            return false;
                        init = i->operands[0];
                        if (init->ty != slot->ty || init->is_addr) return false;
                    } else if (bb == pre || (i->op != IR_DEALLOC_STACK_OP && i->op != IR_LOAD_OP &&
                                             i->op != IR_BEGIN_ACCESS_OP)) return false;
                }
                continue;
            }
            if (i == test || i == step || i == x || i == y || i == access || i == old->def ||
                i == store || i == add || i == mul || i == bb->last) continue;
            if (i->op == IR_END_ACCESS_OP && access && i->operands[0] == addr) continue;
            for (uint32_t k = 0; k < i->operand_count; ++k)
                if (i->operands[k]->own != IR_NONE) return false;
            switch (i->op) {
            case IR_INTEGER_LITERAL_OP: case IR_INDEX_ADDR_OP: case IR_POINTER_TO_ADDRESS_OP:
            case IR_STRUCT_EXTRACT_OP: case IR_STRUCT_OP: break;
            default: return false;
            }
        }
    }
    if (!init) return false;
    /* Project an incoming or computed seed on the taken edge only. */
    IrValue *packed = lane_contents(&p, init);
    if (!packed) {
        packed = init;
        for (uint32_t k = 0; k < p.depth; ++k)
            packed = ir_insert_before(entry, IR_STRUCT_EXTRACT_OP, &packed, 1,
                                      &(IrAttrs){.decl = p.field[k]}, NULL, 0)->results[0];
    }
    const Ty *vec = p.ty[p.depth];
    const char *name = one_printf(m->cx->arena, "rapid_fp_dot_%.*s", (int)vec->as.builtin.len,
                                  vec->as.builtin.ptr);
    IrB b = {.m = m, .f = f};
    IrValue *sum = emit_bi(&b, entry, name, vec, (IrValue *[]){left, right, limit, packed}, 4);
    IrValue *out = lane_wrap(&p, entry, sum);
    ir_insert_before(entry, IR_STORE_OP, (IrValue *[]){out, slot}, 2, &store->at, NULL, 0);
    rewrite_br_to(entry, exit, NULL, 0);
    remove_unreachable(m, f, arena);
    return true;
}

/* A bounded induction proof for multi-block counted loops. Track exact
 * integers and offsets from an invariant base. Only equality can cancel a
 * symbolic base. An unknown condition aborts the proof, and no code is
 * changed unless we reach the exit from the actual initial arguments. */
typedef struct {
    const IrValue *base;
    uint64_t n;
    bool known;
} IvFact;

static IvFact iv_number(uint64_t n) { return (IvFact){.known = true, .n = n}; }

static IvFact iv_binary(const IrInst *i, IvFact x, IvFact y) {
    uint32_t width;
    if (!x.known || !y.known || !builtin_int_bits(i->operands[0]->ty, &width) ||
        i->operands[0]->ty != i->operands[1]->ty) return (IvFact){0};
    uint64_t mask = bit_mask_for_width(width);
    IrBuiltin id = ir_find_builtin(i->at.text);
    if (id == IR_BI_ADD && (!x.base || !y.base)) {
        IvFact sum = iv_number((x.n + y.n) & mask);
        sum.base = x.base ? x.base : y.base;
        return sum;
    }
    if (x.base != y.base) return (IvFact){0};
    if (id == IR_BI_CMP) {
        if (bi_matches_prefix(i->at.text, "cmp_eq_")) return iv_number(x.n == y.n);
        if (bi_matches_prefix(i->at.text, "cmp_ne_")) return iv_number(x.n != y.n);
        if (x.base) return (IvFact){0};
        int64_t a = sign_extend_bits(x.n, width), b = sign_extend_bits(y.n, width);
        if (bi_matches_prefix(i->at.text, "cmp_slt_")) return iv_number(a < b);
        if (bi_matches_prefix(i->at.text, "cmp_sge_")) return iv_number(a >= b);
        if (bi_matches_prefix(i->at.text, "cmp_ult_")) return iv_number(x.n < y.n);
        if (bi_matches_prefix(i->at.text, "cmp_uge_")) return iv_number(x.n >= y.n);
    }
    if (x.base) return (IvFact){0};
    if (id == IR_BI_SUB) return iv_number((x.n - y.n) & mask);
    if (id == IR_BI_XOR) return iv_number(x.n ^ y.n);
    if (id == IR_BI_AND) return iv_number(x.n & y.n);
    if (id == IR_BI_OR) return iv_number(x.n | y.n);
    return (IvFact){0};
}

/* A small counted fill may span several blocks, with its next index
 * carried by joins. Record a distinct definition for every visit. Mark
 * dependencies backwards from calls and memory operations so induction
 * arithmetic and discarded control paths do not count as copies. */
typedef struct {
    IrValue *invariant;
    uint32_t id;
} IvRef;

typedef struct {
    IrInst *inst;
    IvRef args[4];
    IrValue *out;
    uint64_t number;
    const Ty *literal;
    bool live;
} IvCopy;

typedef struct {
    IvRef *refs;
    ONE_VEC(IvCopy) ops;
    uint32_t period;
} IvPlan;

static IvRef iv_ref(const IvPlan *plan, const NatLoop *l, IrValue *v) {
    return is_val_invariant(l, v) ? (IvRef){.invariant = v} : plan->refs[v->id];
}

static bool iv_record(IvPlan *plan, const NatLoop *l, IrInst *i, IvFact fact, Arena *arena) {
    if (i->result_count > 1 || i->operand_count > 4 ||
        (i->result_count && i->results[0]->own != IR_NONE) || plan->ops.count >= LP_MAX_TRACE_OPS) return false;
    bool live = false;
    switch (i->op) {
    case IR_STORE_OP: case IR_LOAD_OP:
        if (!(i->at.flags & IR_F_TRIVIAL)) return false;
        live = true;
        break;
    case IR_BEGIN_ACCESS_OP: case IR_END_ACCESS_OP:
        if (i->at.flags & IR_F_DYNAMIC) return false;
        live = true;
        break;
    case IR_APPLY_OP: {
        IrInst *fn = i->operands[0]->def;
        if (!fn || fn->op != IR_FUNCTION_REF_OP || !fn->at.func) return false;
        const IrSig *sig = fn->at.func->sig;
        if (!sig || sig->generics || sig->async || sig->error || sig->coro != IR_CORO_NONE ||
            sig->caller_iso || sig->erased_iso || i->at.subs || i->at.flags & IR_F_AWAIT) return false;
        live = true;
        break;
    }
    case IR_BUILTIN_OP:
        if (ir_effects_builtin(i) != IR_EFF_NONE) return false;
        break;
    case IR_INDEX_ADDR_OP: case IR_INTEGER_LITERAL_OP: case IR_FUNCTION_REF_OP:
    case IR_STRUCT_OP: case IR_STRUCT_EXTRACT_OP: case IR_TUPLE_EXTRACT_OP: break;
    default: return false;
    }
    IvCopy *c = ONE_PUSH(arena, &plan->ops);
    *c = (IvCopy){.inst = i, .live = live};
    for (uint32_t j = 0; j < i->operand_count; ++j) {
        if (i->operands[j]->own != IR_NONE) return false;
        c->args[j] = iv_ref(plan, l, i->operands[j]);
        if (!c->args[j].invariant && !c->args[j].id) return false;
    }
    if (i->result_count) {
        IrValue *v = i->results[0];
        plan->refs[v->id] = (IvRef){.id = plan->ops.count};
        if (fact.known && !fact.base && fact.n <= INT64_MAX &&
            (builtin_int_bits(v->ty, NULL) || is_builtin_ty(v->ty, "Word"))) {
            c->literal = v->ty;
            c->number = fact.n;
        }
    }
    return true;
}

/* For longer fills compare every live instruction of every visit. The
 * only varying literal may be the zero-based index. A reference into a
 * previous visit, a missing effect, or a different exit rejects the plan. */
static bool repeated_fill(const IvPlan *plan, uint32_t trips) {
    uint32_t period = plan->period;
    if (!period || period > plan->ops.count / trips) return false;
    for (uint32_t j = period * trips; j < plan->ops.count; ++j)
        if (plan->ops.items[j].live) return false;
    bool indexed = false;
    for (uint32_t j = 0; j < period; ++j) {
        const IvCopy *a = &plan->ops.items[j];
        bool varying = a->live && a->literal && a->number != a[period].number;
        if (varying) {
            const Ty *type = a->literal;
            if (a->number || (!is_builtin_ty(type, "Word") && !is_builtin_ty(type, "Int64")))
                return false;
            indexed = true;
        }
        for (uint32_t step = 1; step < trips; ++step) {
            const IvCopy *b = a + step * period;
            if (b->live != a->live) return false;
            if (!a->live) continue;
            if (b->inst != a->inst || b->literal != a->literal) return false;
            if (a->literal) {
                if (b->number != (varying ? step : a->number)) return false;
                continue;
            }
            for (uint32_t k = 0; k < a->inst->operand_count; ++k) {
                IvRef x = a->args[k], y = b->args[k];
                if (x.invariant != y.invariant || y.id != (x.id ? x.id + step * period : 0))
                    return false;
            }
        }
    }
    return indexed;
}

static void emit_fill_body(IrB *b, IrInst *entry, IvPlan *plan, IrValue *index) {
    uint32_t n = index ? plan->period : plan->ops.count;
    for (uint32_t j = 0; j < n; ++j) {
        IvCopy *c = &plan->ops.items[j];
        if (!c->live) continue;
        IrInst *i = c->inst;
        if (c->literal) {
            if (index && c->number != c[n].number)
                c->out = c->literal == index->ty ? index :
                    emit_bi(b, entry, "truncOrBitCast_Int64_Word", c->literal, &index, 1);
            else c->out = emit_int_lit_at(b, entry, c->literal, (int64_t)c->number);
            continue;
        }
        IrValue *ops[4];
        for (uint32_t k = 0; k < i->operand_count; ++k) {
            IvRef ref = c->args[k];
            ops[k] = ref.id ? plan->ops.items[ref.id - 1].out : ref.invariant;
        }
        bool typed = i->op == IR_BUILTIN_OP && i->result_count;
        const Ty *ty = typed ? i->results[0]->ty : NULL;
        IrInst *next = entry
            ? ir_insert_before(entry, i->op, ops, i->operand_count, &i->at, typed ? &ty : NULL, typed)
            : irb_inst(b, i->op, ops, i->operand_count, &i->at, typed ? &ty : NULL, typed);
        next->loc = i->loc;
        if (i->result_count) c->out = next->results[0];
    }
}

/* When the trace overwrites every lane of a fresh local, the initial
 * vector need never be materialized. Close the entire use chain so a
 * call producing a lane cannot observe the partially filled value. */
static void drop_covered_initializer(const IvPlan *plan, IrBlock *pre, IrBlock *exit) {
    uint64_t written = 0;
    IrInst *index = NULL;
    for (uint32_t j = 0; j < plan->ops.count; ++j) {
        const IvCopy *c = &plan->ops.items[j];
        if (!c->live || c->literal || c->inst->op != IR_STORE_OP) continue;
        if (!c->args[1].id) return;
        const IvCopy *at = &plan->ops.items[c->args[1].id - 1];
        if (at->literal || at->inst->op != IR_INDEX_ADDR_OP || !at->args[0].invariant ||
            !at->args[1].id || (index && index != at->inst)) return;
        index = at->inst;
        if (c->inst->operands[1] != index->results[0]) return;
        const IvCopy *k = &plan->ops.items[at->args[1].id - 1];
        if (!k->literal || k->number >= 64) return;
        written |= UINT64_C(1) << k->number;
    }
    if (!index || index->results[0]->uses != 1) return;
    IrValue *base = index->operands[0];
    if (base->uses != 1 || !base->def || base->def->op != IR_POINTER_TO_ADDRESS_OP) return;
    IrValue *raw = base->def->operands[0];
    if (raw->uses != 1 || !raw->def || raw->def->op != IR_ADDRESS_TO_POINTER_OP) return;
    IrValue *slot = raw->def->operands[0];
    if (slot->uses != 4 || !slot->def || slot->def->op != IR_ALLOC_STACK_OP ||
        slot->def->block != pre) return;
    uint32_t lanes = vector_lanes(slot->ty, base->ty);
    if (!lanes || written != bit_mask_for_width(lanes)) return;
    IrInst *read = exit->first;
    if (read->op != IR_LOAD_OP || !(read->at.flags & IR_F_TRIVIAL) || read->operands[0] != slot ||
        read->next->op != IR_DEALLOC_STACK_OP || read->next->operands[0] != slot) return;
    for (IrInst *i = slot->def->next; i; i = i->next) {
        if (i->op != IR_STORE_OP || i->operands[1] != slot || !(i->at.flags & IR_F_TRIVIAL))
            continue;
        IrInst *init = i->operands[0]->def;
        if (!init || init->op != IR_BUILTIN_OP || ir_find_builtin(init->at.text) != IR_BI_ZERO)
            return;
        ir_remove(i);
        if (!init->results[0]->uses) ir_remove(init);
        return;
    }
}

static bool emit_counted_fill(IrModule *m, IrFunc *f, NatLoop *l, IvPlan *plan, IrBlock *exit,
                              uint32_t trips, Arena *arena) {
    if (!plan->refs || exit->params.count) return false;
    uint32_t cost = 0;
    bool stored = false;
    for (uint32_t j = plan->ops.count; j; --j) {
        IvCopy *c = &plan->ops.items[j - 1];
        if (!c->live || c->literal) continue;
        IrInst *i = c->inst;
        if (i->op == IR_STORE_OP) stored = true;
        if (i->op != IR_BEGIN_ACCESS_OP && i->op != IR_END_ACCESS_OP &&
            i->op != IR_FUNCTION_REF_OP && i->op != IR_INTEGER_LITERAL_OP) ++cost;
        for (uint32_t k = 0; k < i->operand_count; ++k)
            if (c->args[k].id) plan->ops.items[c->args[k].id - 1].live = true;
    }
    if (!stored) return false;
    bool repeat = trips > LP_MAX_UNROLL_FULL;
    if (repeat) {
        if (cost > LP_MAX_PARTIAL_4X * trips || !repeated_fill(plan, trips)) return false;
    } else if (cost > LP_MAX_UNROLL_COST) return false;
    for (uint32_t j = 0; j < f->blocks.count; ++j) {
        IrBlock *bb = f->blocks.items[j];
        if (is_in_loop(l, bb)) continue;
        for (IrInst *i = bb->first; i; i = i->next)
            for (uint32_t k = 0; k < i->operand_count; ++k)
                if (is_in_loop(l, def_block(i->operands[k]))) return false;
    }
    IrB b = {.m = m, .f = f};
    IrInst *entry = l->preheader->last;
    drop_covered_initializer(plan, l->preheader, exit);
    if (!repeat) {
        emit_fill_body(&b, entry, plan, NULL);
        rewrite_br_to(entry, exit, NULL, 0);
    } else {
        /* No remainder or runtime trip checks are needed. Keep the calls
         * and stores in their original order within each group. */
        uint32_t group = trips % 4 == 0 ? 4 : trips % 2 == 0 ? 2 : 1;
        const Ty *word = ty_builtin(m->cx, "Int64");
        IrValue *zero = emit_int_lit_at(&b, entry, word, 0);
        IrValue *limit = emit_int_lit_at(&b, entry, word, trips);
        IrBlock *loop = irb_block(&b);
        IrValue *iv = irb_param(&b, loop, word, false, IR_NONE);
        rewrite_br_to(entry, loop, &zero, 1);
        irb_at(&b, loop);
        IrValue *idx = iv;
        for (uint32_t k = 1; k <= group; ++k) {
            emit_fill_body(&b, NULL, plan, idx);
            IrValue *delta = irb_int(&b, word, k);
            idx = emit_bi(&b, NULL, "add_Int64", word, (IrValue *[]){iv, delta}, 2);
        }
        IrValue *more = emit_bi(&b, NULL, "cmp_ult_Int64", ty_builtin(m->cx, "Int1"),
                                (IrValue *[]){idx, limit}, 2);
        IrSucc branches[] = {{loop, 1, 1}, {exit, 2, 0}};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, idx}, 2,
                 &(IrAttrs){.succs = branches, .succ_count = 2}, NULL, 0);
    }
    remove_unreachable(m, f, arena);
    return true;
}

/* A map is legal only if each scalar input is extracted once per
 * output, in the same order as the stores. A second visit to the same
 * input or a store without all of its inputs invalidates the trace. */
typedef struct {
    IrInst *store, *get[3];
    IrValue *slot, *exit_arg, *count_mask, *cast_input;
    uint32_t inputs, required, seen, writes, lanes;
} LaneMap;

typedef struct {
    const NatLoop *loop;
    IvFact *values;
    uint8_t *outcomes;
    IrBlock *exit;
    IrInst *extract;
    uint64_t lanes;
    uint32_t trips, reads;
    bool pure, indexed;
    IvPlan *plan;
    LaneMap *map;
} IvTrace;

static IvFact iv_fact(const IvTrace *tr, const IrValue *v, uint32_t depth) {
    if (depth > 6 || v->own != IR_NONE || v->is_addr) return (IvFact){0};
    if (!is_val_invariant(tr->loop, v)) return tr->values[v->id];
    const IrInst *d = v->def;
    if (d && d->op == IR_UNDEF_OP) return (IvFact){0};
    int64_t n;
    uint32_t width;
    if (parse_i64_lit(v, &n) && builtin_int_bits(v->ty, &width))
        return iv_number((uint64_t)n & bit_mask_for_width(width));
    if (d && d->op == IR_STRUCT_OP && d->operand_count == 1)
        return iv_fact(tr, d->operands[0], depth + 1);
    if (d && d->op == IR_STRUCT_EXTRACT_OP &&
        is_single_field_trivial_struct(d->block->func->module->cx, d->operands[0]->ty, NULL))
        return iv_fact(tr, d->operands[0], depth + 1);
    if (tr->map) {
        if (d && d->op == IR_LOAD_OP && (d->at.flags & IR_F_TRIVIAL) && d->prev &&
            d->prev->op == IR_STORE_OP && (d->prev->at.flags & IR_F_TRIVIAL) &&
            d->prev->operands[1] == d->operands[0])
            return iv_fact(tr, d->prev->operands[0], depth + 1);
        /* A rotated entry may pass the initial index through a single
         * predecessor. Do not pick one of two edges from the same block. */
        if (!d && v->block == tr->loop->preheader && v->block->preds.count == 1) {
            IrInst *term = v->block->preds.items[0]->last;
            if (term->op == IR_BR_OP || term->op == IR_COND_BR_OP) {
                IrSucc *edge = NULL;
                for (uint32_t k = 0; k < term->at.succ_count; ++k) {
                    if (term->at.succs[k].block != v->block) continue;
                    if (edge) return (IvFact){0};
                    edge = &term->at.succs[k];
                }
                if (edge && v->index < edge->count)
                    return iv_fact(tr, term->operands[edge->first + v->index], depth + 1);
            }
        }
        if (d && d->op == IR_BUILTIN_OP && d->operand_count == 2 && ir_find_builtin(d->at.text) == IR_BI_CMP)
            return iv_binary(d, iv_fact(tr, d->operands[0], depth + 1), iv_fact(tr, d->operands[1], depth + 1));
    }
    if (d && d->op == IR_BUILTIN_OP && d->operand_count == 2 && is_builtin_ty(v->ty, "Int64") &&
        ir_find_builtin(d->at.text) == IR_BI_ADD)
        return iv_binary(d, iv_fact(tr, d->operands[0], depth + 1), iv_fact(tr, d->operands[1], depth + 1));
    return (IvFact){.known = true, .base = v};
}

static IvFact iv_eval(IvTrace *tr, IrInst *i) {
    IvFact unknown = {0};
    int64_t n;
    uint32_t width;
    if (i->op == IR_INTEGER_LITERAL_OP && parse_i64_lit(i->results[0], &n) &&
        builtin_int_bits(i->results[0]->ty, &width))
        return iv_number((uint64_t)n & bit_mask_for_width(width));
    if (i->op == IR_STRUCT_OP && i->operand_count == 1)
        return iv_fact(tr, i->operands[0], 0);
    if (i->op == IR_STRUCT_EXTRACT_OP &&
        is_single_field_trivial_struct(i->block->func->module->cx, i->operands[0]->ty, NULL))
        return iv_fact(tr, i->operands[0], 0);
    if (i->op == IR_TUPLE_EXTRACT_OP) {
        IrInst *d = i->operands[0]->def;
        if (i->at.index == 1 && d && d->op == IR_BUILTIN_OP &&
            sv_eq_lit(d->at.text, "sadd_with_overflow_Int64") && d->operand_count == 3) {
            IvFact x = iv_fact(tr, d->operands[0], 0), y = iv_fact(tr, d->operands[1], 0);
            if (!x.known || !y.known || x.base || y.base) return unknown;
            uint64_t sum = x.n + y.n;
            return iv_number(((sum ^ x.n) & (sum ^ y.n)) >> 63);
        }
        return unknown;
    }
    if (i->op == IR_COND_FAIL_OP) {
        IvFact cond = iv_fact(tr, i->operands[0], 0);
        bool safe = cond.known && !cond.base && !cond.n;
        tr->outcomes[i->operands[0]->id] |= safe ? 1 : 3;
        if (!safe) tr->pure = false;
        return unknown;
    }
    if (i->op == IR_BUILTIN_OP && i->result_count == 1) {
        IrBuiltin id = ir_find_builtin(i->at.text);
        if (id == IR_BI_VEC_GET && i->operand_count == 2) {
            ++tr->reads;
            IvFact at = iv_fact(tr, i->operands[1], 0);
            if (!at.known || at.base || at.n >= 64 || (tr->extract && tr->extract != i) ||
                (tr->lanes & (UINT64_C(1) << at.n))) tr->pure = false;
            else {
                tr->extract = i;
                tr->lanes |= UINT64_C(1) << at.n;
            }
            return unknown;
        }
        if (id == IR_BI_SADD_O) return unknown;
        if ((id == IR_BI_TRUNC_OR || id == IR_BI_TRUNC || id == IR_BI_ZEXT) && i->operand_count == 1) {
            IvFact x = iv_fact(tr, i->operands[0], 0);
            if (x.known && !x.base && builtin_int_bits(i->results[0]->ty, &width))
                return iv_number(x.n & bit_mask_for_width(width));
            if (x.known && !x.base && id == IR_BI_ZEXT && is_builtin_ty(i->results[0]->ty, "Word") &&
                builtin_int_bits(i->operands[0]->ty, &width) && width <= 32) return x;
            if (x.known && !x.base && x.n <= UINT32_MAX &&
                sv_eq_lit(i->at.text, "truncOrBitCast_Int64_Word")) return x;
            return unknown;
        }
        if (i->operand_count == 2 && (id == IR_BI_CMP || id == IR_BI_ADD || id == IR_BI_SUB ||
                                      id == IR_BI_XOR || id == IR_BI_AND || id == IR_BI_OR))
            return iv_binary(i, iv_fact(tr, i->operands[0], 0), iv_fact(tr, i->operands[1], 0));
    }
    tr->pure = false;
    return unknown;
}

static bool trace_lane(IvTrace *tr, IrInst *i) {
    LaneMap *map = tr->map;
    if (i == map->store) {
        if (map->seen != map->required || map->writes >= map->lanes) return false;
        IvFact index = iv_fact(tr, i->operands[1]->def->operands[1], 0);
        if (!index.known || index.base || index.n != map->writes) return false;
        ++map->writes;
        map->seen = 0;
    } else if (i->op == IR_BUILTIN_OP && ir_find_builtin(i->at.text) == IR_BI_VEC_GET) {
        IvFact index = iv_fact(tr, i->operands[1], 0);
        if (!index.known || index.base || index.n != map->writes) return false;
        for (unsigned k = 0; k < map->inputs; ++k) {
            if (map->get[k] != i) continue;
            if (map->seen & (1u << k)) return false;
            map->seen |= 1u << k;
        }
    } else if (i->op == IR_COND_FAIL_OP) {
        if (tr->outcomes[i->operands[0]->id] != 1) return false;
    }
    return true;
}

static bool trace_counted_loop(IvTrace *tr, Arena *arena) {
    const NatLoop *l = tr->loop;
    IrFunc *f = l->header->func;
    if (!l->preheader || l->preheader->last->op != IR_BR_OP || l->latches.count != 1 ||
        l->blocks.count < 2 || l->blocks.count > 20 || l->inst_count > 128 || f->value_count > 8192)
        return false;
    bool candidate = false, indexed = false, stores = false;
    for (uint32_t k = 0; k < l->blocks.count; ++k) {
        IrBlock *bb = l->blocks.items[k];
        if (bb->params.count > 8) return false;
        for (uint32_t p = 0; p < bb->preds.count; ++p)
            if (!is_in_loop(l, bb->preds.items[p]) &&
                (bb != l->header || bb->preds.items[p] != l->preheader)) return false;
        for (IrInst *i = bb->first; i; i = i->next) {
            indexed |= i->op == IR_INDEX_ADDR_OP;
            stores |= i->op == IR_STORE_OP;
            if (i->op == IR_COND_FAIL_OP ||
                (i->op == IR_BUILTIN_OP && ir_find_builtin(i->at.text) == IR_BI_VEC_GET)) candidate = true;
        }
    }
    tr->indexed = indexed && stores;
    if (!candidate && !tr->indexed) return false;
    if (tr->plan) tr->plan->refs = ONE_NEW_N(arena, IvRef, f->value_count);
    tr->pure = true;
    tr->values = ONE_NEW_N(arena, IvFact, f->value_count);
    tr->outcomes = ONE_NEW_N(arena, uint8_t, f->value_count);
    IrInst *term = l->preheader->last;
    unsigned edge = 0, steps = 0;
    for (;;) {
        IrSucc s = term->at.succs[edge];
        IrBlock *bb = s.block;
        if (!is_in_loop(l, bb)) {
            tr->exit = bb;
            if (tr->map) {
                if (s.count != bb->params.count || s.count > 1) return false;
                if (s.count) tr->map->exit_arg = term->operands[s.first];
            }
            if (s.count || bb->params.count) tr->pure = false;
            return tr->trips != 0;
        }
        if (bb == l->header && term->block != l->preheader) {
            if (++tr->trips > 64) return false;
            if (tr->plan && tr->trips == 1) tr->plan->period = tr->plan->ops.count;
            if (tr->reads != 1) tr->pure = false;
            tr->reads = 0;
        }
        if (++steps > 65 * l->blocks.count) return false;
        IvFact args[8] = {0};
        if (term->op != IR_SWITCH_ENUM_OP) {
            if (bb->params.count != s.count) return false;
            for (uint32_t k = 0; k < s.count; ++k)
                args[k] = iv_fact(tr, term->operands[s.first + k], 0);
        }
        if (tr->plan) {
            if (term->op == IR_SWITCH_ENUM_OP) return false;
            IvRef refs[8];
            for (uint32_t k = 0; k < s.count; ++k) {
                if (bb->params.items[k]->own != IR_NONE) return false;
                refs[k] = iv_ref(tr->plan, l, term->operands[s.first + k]);
                /* Give a proven header index the same representation on
                 * entry and on the backedge, even when used directly. */
                IrValue *param = bb->params.items[k];
                if (bb == l->header && !param->is_addr && is_builtin_ty(param->ty, "Int64") &&
                    args[k].known && !args[k].base && args[k].n <= INT64_MAX) {
                    if (tr->plan->ops.count >= LP_MAX_TRACE_OPS) return false;
                    *ONE_PUSH(arena, &tr->plan->ops) = (IvCopy){.literal = param->ty, .number = args[k].n};
                    refs[k] = (IvRef){.id = tr->plan->ops.count};
                }
            }
            for (uint32_t k = 0; k < s.count; ++k) tr->plan->refs[bb->params.items[k]->id] = refs[k];
        }
        for (uint32_t k = 0; k < bb->params.count; ++k) tr->values[bb->params.items[k]->id] = args[k];
        for (IrInst *i = bb->first; i && i != bb->last; i = i->next) {
            IvFact r = iv_eval(tr, i);
            if (tr->map && !trace_lane(tr, i)) return false;
            if (tr->plan) {
                if (i->op == IR_COND_FAIL_OP) {
                    if (tr->outcomes[i->operands[0]->id] != 1) return false;
                } else if (!iv_record(tr->plan, l, i, r, arena)) return false;
            }
            for (uint32_t k = 0; k < i->result_count; ++k)
                tr->values[i->results[k]->id] = k == 0 ? r : (IvFact){0};
        }
        term = bb->last;
        if (term->op == IR_BR_OP) edge = 0;
        else if (term->op == IR_COND_BR_OP) {
            IvFact cond = iv_fact(tr, term->operands[0], 0);
            if (!cond.known || cond.base || term->at.number != IR_OPEN) return false;
            tr->outcomes[term->operands[0]->id] |= cond.n ? 2 : 1;
            edge = cond.n ? 0 : 1;
        } else if (term->op == IR_SWITCH_ENUM_OP) {
            if (tr->plan) return false;
            /* Other cases leave the loop early. Following the unique continuing
             * edge overapproximates the executions that reach the next test. */
            tr->pure = false;
            edge = UINT32_MAX;
            for (uint32_t k = 0; k < term->at.succ_count; ++k) {
                if (!is_in_loop(l, term->at.succs[k].block)) continue;
                if (edge != UINT32_MAX) return false;
                edge = k;
            }
            if (edge == UINT32_MAX) return false;
        } else return false;
    }
}

/* A closed reduction must consume exactly one lane on every backedge,
 * all lanes once, with no other loop-local values observable at the exit. */
static bool fold_lane_sum(IrModule *m, IrFunc *f, const IvTrace *tr, Arena *arena) {
    const NatLoop *l = tr->loop;
    IrInst *get = tr->extract;
    if (!tr->pure || !get || tr->reads || is_opt_size(m) ||
        !is_val_invariant(l, get->operands[0]) ||
        !is_builtin_ty(get->operands[1]->ty, "Int32")) return false;
    const Ty *elem = get->results[0]->ty;
    uint32_t bits, n = vector_lanes(get->operands[0]->ty, elem);
    if (!builtin_int_bits(elem, &bits) || !n || n != tr->trips ||
        tr->lanes != bit_mask_for_width(n) || n * bits < 64 || n * bits > 512) return false;
    IrBlock *head = l->header;
    IrInst *pre = l->preheader->last, *back = l->latches.items[0]->last;
    if (back->op != IR_BR_OP || back->at.succs[0].block != head) return false;
    for (uint32_t k = 0; k < head->params.count; ++k) {
        IrValue *acc = head->params.items[k], *init = pre->operands[k], *next = back->operands[k];
        if (acc->own != IR_NONE || acc->is_addr) continue;
        bool wrap = acc->ty != elem;
        const Dcl *field = NULL;
        if (wrap) {
            if (!is_single_field_trivial_struct(m->cx, acc->ty, &field) ||
                !next->def || next->def->op != IR_STRUCT_OP || next->def->operand_count != 1)
                continue;
            next = next->def->operands[0];
        }
        IrInst *add = next->def;
        if (next->ty != elem || !add || add->op != IR_BUILTIN_OP || add->operand_count != 2 ||
            ir_find_builtin(add->at.text) != IR_BI_ADD) continue;
        unsigned a = add->operands[0] == get->results[0] ? 0 : 1;
        if (add->operands[a] != get->results[0]) continue;
        IrValue *prev = add->operands[1 - a];
        if (wrap) {
            if (!prev->def || prev->def->op != IR_STRUCT_EXTRACT_OP || prev->def->at.decl != field)
                continue;
            prev = prev->def->operands[0];
        }
        if (prev != acc) continue;
        for (uint32_t j = 0; j < f->blocks.count; ++j) {
            IrBlock *bb = f->blocks.items[j];
            if (is_in_loop(l, bb)) continue;
            for (IrInst *i = bb->first; i; i = i->next)
                for (uint32_t p = 0; p < i->operand_count; ++p)
                    if (i->operands[p] != acc && is_in_loop(l, def_block(i->operands[p]))) return false;
        }

        /* Keep ordinary, typed extract/add operations in IR. This is also
         * the fallback if the machine combiner cannot cover the tree. */
        IrB b = {.m = m, .f = f};
        IrValue *sum = NULL;
        for (uint32_t j = 0; j < n; ++j) {
            IrValue *idx = emit_int_lit_at(&b, pre, get->operands[1]->ty, j);
            IrValue *v = ir_insert_before(pre, IR_BUILTIN_OP, (IrValue *[]){get->operands[0], idx},
                                          2, &get->at, &elem, 1)->results[0];
            sum = sum ? ir_insert_before(pre, IR_BUILTIN_OP, (IrValue *[]){sum, v}, 2,
                                          &add->at, &elem, 1)->results[0] : v;
        }
        if (wrap) {
            if (init->def && init->def->op == IR_STRUCT_OP) init = init->def->operands[0];
            else init = ir_insert_before(pre, IR_STRUCT_EXTRACT_OP, &init, 1,
                                         &(IrAttrs){.decl = field}, NULL, 0)->results[0];
        }
        int64_t seed;
        if (!parse_i64_lit(init, &seed) || seed)
            sum = ir_insert_before(pre, IR_BUILTIN_OP, (IrValue *[]){init, sum}, 2,
                                   &add->at, &elem, 1)->results[0];
        if (wrap)
            sum = ir_insert_before(pre, IR_STRUCT_OP, &sum, 1,
                                   &(IrAttrs){.ty = acc->ty}, NULL, 0)->results[0];
        replace_single_value(f, arena, acc, sum);
        rewrite_br_to(pre, tr->exit, NULL, 0);
        remove_unreachable(m, f, arena);
        return true;
    }
    return false;
}

/* For a loop with early exits or diamonds a single trace cannot justify
 * unrolling. Instead propagate exact facts along every possible edge of
 * each iteration. Merge before visiting a join, forget disagreeing facts,
 * and require all paths to terminate within the budget. Only boolean
 * results that agree on every visit can be replaced. */
static IvFact iv_test_eval(IvTrace *tr, IrInst *i) {
    if (i->op == IR_BUILTIN_OP && i->operand_count == 2) {
        IrBuiltin id = ir_find_builtin(i->at.text);
        uint32_t width;
        if ((id == IR_BI_SHL || id == IR_BI_LSHR || id == IR_BI_SUB || id == IR_BI_MUL) &&
            builtin_int_bits(i->operands[0]->ty, &width) && i->operands[0]->ty == i->operands[1]->ty) {
            IvFact x = iv_fact(tr, i->operands[0], 0), y = iv_fact(tr, i->operands[1], 0);
            if (!x.known || !y.known || x.base || y.base) return (IvFact){0};
            uint64_t mask = bit_mask_for_width(width);
            if (id == IR_BI_SUB) return iv_number((x.n - y.n) & mask);
            if (id == IR_BI_MUL) return iv_number((x.n * y.n) & mask);
            if (y.n >= width) return (IvFact){0};
            return iv_number(id == IR_BI_SHL ? (x.n << y.n) & mask : x.n >> y.n);
        }
    }
    if (i->op == IR_TUPLE_EXTRACT_OP && i->at.index == 1) {
        IrInst *d = i->operands[0]->def;
        if (d && d->op == IR_BUILTIN_OP && d->operand_count == 3 &&
            sv_eq_lit(d->at.text, "smul_with_overflow_Int64")) {
            IvFact x = iv_fact(tr, d->operands[0], 0), y = iv_fact(tr, d->operands[1], 0);
            if (!x.known || !y.known || x.base || y.base) return (IvFact){0};
            int64_t product;
            return iv_number(__builtin_mul_overflow((int64_t)x.n, (int64_t)y.n, &product));
        }
    }
    return iv_eval(tr, i);
}

static bool fold_branched_tests(IvTrace *tr, Arena *scratch) {
    const NatLoop *l = tr->loop;
    IrBlock *head = l->header, *latch = l->latches.items[0];
    IrFunc *f = head->func;
    IrInst *entry = l->preheader->last;
    if (!head->params.count || entry->at.succs[0].block != head || head->params.count != entry->at.succs[0].count ||
        latch->last->op != IR_BR_OP || latch->last->at.succs[0].block != head) return false;
    bool seed = false;
    memset(tr->values, 0, sizeof(IvFact) * f->value_count);
    memset(tr->outcomes, 0, f->value_count);
    for (uint32_t p = 0; p < head->params.count; ++p) {
        IvFact a = iv_fact(tr, entry->operands[entry->at.succs[0].first + p], 0);
        tr->values[head->params.items[p]->id] = a;
        seed |= a.known && !a.base;
    }
    if (!seed) return false;
    /* Apart from the single backedge the subgraph must be acyclic. */
    IrBlock **order = ONE_NEW_N(scratch, IrBlock *, l->blocks.count);
    bool *seen = ONE_NEW_N(scratch, bool, l->bcap);
    uint32_t count = 0;
    while (count < l->blocks.count) {
        uint32_t start = count;
        for (uint32_t k = 0; k < l->blocks.count; ++k) {
            IrBlock *bb = l->blocks.items[k];
            if (seen[bb->id]) continue;
            bool ready = true;
            for (uint32_t j = 0; j < bb->preds.count; ++j) {
                IrBlock *pred = bb->preds.items[j];
                if (bb == head && (pred == latch || pred == l->preheader)) continue;
                if (!is_in_loop(l, pred) || !seen[pred->id]) ready = false;
            }
            if (!ready) continue;
            IrInst *end = bb->last;
            if (end->op != IR_BR_OP && (end->op != IR_COND_BR_OP || end->at.number != IR_OPEN))
                return false;
            order[count++] = bb;
            seen[bb->id] = true;
        }
        if (start == count) return false;
    }
    for (unsigned trip = 0; ; ++trip) {
        if (trip > 64) return false;
        memset(seen, 0, l->bcap * sizeof(bool));
        seen[head->id] = true;
        bool repeat = false;
        for (uint32_t k = 0; k < count; ++k) {
            IrBlock *bb = order[k];
            if (!seen[bb->id]) continue;
            for (IrInst *i = bb->first; i != bb->last; i = i->next) {
                if (!i->result_count) continue;
                IvFact x = iv_test_eval(tr, i);
                for (uint32_t r = 0; r < i->result_count; ++r)
                    tr->values[i->results[r]->id] = r ? (IvFact){0} : x;
                if ((i->op == IR_BUILTIN_OP || i->op == IR_TUPLE_EXTRACT_OP) &&
                    is_builtin_ty(i->results[0]->ty, "Int1") && i->result_count == 1)
                    tr->outcomes[i->results[0]->id] |= !x.known || x.base ? 3 : x.n ? 2 : 1;
            }
            IrInst *end = bb->last;
            IvFact cond = end->op == IR_COND_BR_OP ? iv_fact(tr, end->operands[0], 0) : (IvFact){0};
            for (uint32_t e = 0; e < end->at.succ_count; ++e) {
                IrSucc s = end->at.succs[e];
                if (!is_in_loop(l, s.block) || (cond.known && !cond.base && e != !cond.n)) continue;
                if (s.count != s.block->params.count) return false;
                if (s.block == head && (bb != latch || repeat)) return false;
                IvFact args[8];
                for (uint32_t p = 0; p < s.count; ++p)
                    args[p] = iv_fact(tr, end->operands[s.first + p], 0);
                for (uint32_t p = 0; p < s.count; ++p) {
                    IvFact *old = &tr->values[s.block->params.items[p]->id];
                    if (s.block == head || !seen[s.block->id]) *old = args[p];
                    else if (!args[p].known || old->base != args[p].base || old->n != args[p].n)
                        *old = (IvFact){0};
                }
                seen[s.block->id] = true;
                repeat |= s.block == head;
            }
        }
        if (!repeat) {
            if (!trip) return false;
            break;
        }
    }
    uint32_t n = 0;
    for (uint32_t v = 0; v < f->value_count; ++v)
        if (tr->outcomes[v] == 1 || tr->outcomes[v] == 2) ++n;
    if (!n) return false;
    IrValue **by = ONE_NEW_N(scratch, IrValue *, f->value_count + n);
    IrB b = {.m = f->module, .f = f};
    bool changed = false;
    for (uint32_t k = 0; k < count; ++k) {
        for (IrInst *i = order[k]->first; i; i = i->next) {
            if (i->result_count != 1 || !i->results[0]->uses) continue;
            IrValue *v = i->results[0];
            uint8_t paths = tr->outcomes[v->id];
            if (paths != 1 && paths != 2) continue;
            by[v->id] = emit_int_lit_at(&b, i, v->ty, paths == 2);
            changed = true;
        }
    }
    if (changed) ir_replace_uses(f, by);
    return changed;
}

static bool fold_counted_checks(IrModule *m, IrFunc *f, NatLoop *l, Arena *arena, bool unroll, bool *any) {
    IvTrace tr = {.loop = l};
    Arena scratch;
    arena_init(&scratch, 4096);
    if (!trace_counted_loop(&tr, &scratch)) {
        /* Changing values alone leaves the current loop forest usable. */
        if (tr.values) *any |= fold_branched_tests(&tr, &scratch);
        arena_free(&scratch);
        return false;
    }
    if (fold_lane_sum(m, f, &tr, arena)) {
        arena_free(&scratch);
        return true;
    }
    if (unroll && !is_opt_size(m) && tr.indexed) {
        IvPlan plan = {0};
        IvTrace fill = {.loop = l, .plan = &plan};
        if (trace_counted_loop(&fill, &scratch) &&
            emit_counted_fill(m, f, l, &plan, fill.exit, fill.trips, arena)) {
            arena_free(&scratch);
            return true;
        }
    }
    bool changed = false;
    for (uint32_t k = 0; k < l->blocks.count; ++k) {
        IrBlock *bb = l->blocks.items[k];
        for (IrInst *i = bb->first, *next; i; i = next) {
            next = i->next;
            if (i->op == IR_COND_FAIL_OP && tr.outcomes[i->operands[0]->id] == 1) {
                ir_remove(i);
                changed = true;
            } else if (i->op == IR_COND_BR_OP) {
                uint8_t paths = tr.outcomes[i->operands[0]->id];
                if (paths != 1 && paths != 2) continue;
                IrSucc s = i->at.succs[paths == 1];
                rewrite_br_to(i, s.block, i->operands + s.first, s.count);
                changed = true;
            }
        }
    }
    arena_free(&scratch);
    if (changed) remove_unreachable(m, f, arena);
    return changed;
}

/* Walk back from the write to the dominating read on every path. A
 * backedge through the same store is also an intervening write. */
static bool unchanged_vector_slot(IrFunc *f, IrValue *slot, IrInst *read, IrInst *write, Arena *arena) {
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                if (i->operands[k] != slot) continue;
                if ((i->op == IR_STORE_OP && k == 1 && (i->at.flags & IR_F_TRIVIAL)) ||
                    (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL)) ||
                    i->op == IR_DEALLOC_STACK_OP) continue;
                return false;
            }
        }
    }
    bool *seen = ONE_NEW_N(arena, bool, f->block_count);
    BlkVec work = {0};
    IrBlock *bb = write->block;
    IrInst *last = write->prev;
    for (;;) {
        IrInst *i = last;
        for (; i && i != read; i = i->prev) {
            if (i == slot->def || (i->op == IR_STORE_OP && i->operands[1] == slot) ||
                (i->op == IR_DEALLOC_STACK_OP && i->operands[0] == slot)) return false;
        }
        if (!i) {
            if (!bb->preds.count) return false;
            for (uint32_t p = 0; p < bb->preds.count; ++p) {
                IrBlock *pred = bb->preds.items[p];
                if (!seen[pred->id]) {
                    seen[pred->id] = true;
                    *ONE_PUSH(arena, &work) = pred;
                }
            }
        }
        if (!work.count) return true;
        bb = work.items[--work.count];
        last = bb->last;
    }
}

/* Keep a single conversion per lane. A sign- or zero-extension before
 * conversion to floating point is exact when the signedness agrees. */
static IrValue *lane_cast_input(IrInst *op, IrBuiltin id, uint32_t bits, bool fp) {
    IrValue *v = op->operands[0];
    uint32_t width;
    bool from_int = builtin_int_bits(v->ty, &width);
    if (from_int && (id == IR_BI_SI_TO_FP || id == IR_BI_UI_TO_FP) &&
        v->def && v->def->op == IR_BUILTIN_OP && v->def->operand_count == 1) {
        IrBuiltin ext = ir_find_builtin(v->def->at.text);
        bool sign = ext == IR_BI_SEXT || ext == IR_BI_SEXT_OR;
        bool zero = ext == IR_BI_ZEXT || ext == IR_BI_ZEXT_OR;
        if ((sign && id == IR_BI_SI_TO_FP) || (zero && id == IR_BI_UI_TO_FP)) {
            v = v->def->operands[0];
            uint32_t src;
            if (!builtin_int_bits(v->ty, &src) || src > width) return NULL;
            width = src;
        }
    }
    if (!from_int) width = is_builtin_ty(v->ty, "FPIEEE32") ? 32 : is_builtin_ty(v->ty, "FPIEEE64") ? 64 : 0;
    if (width != 8 && width != 16 && width != 32 && width != 64) return NULL;
    switch (id) {
    case IR_BI_SEXT: case IR_BI_SEXT_OR: case IR_BI_ZEXT: case IR_BI_ZEXT_OR:
        return from_int && !fp && width < bits ? v : NULL;
    case IR_BI_TRUNC: case IR_BI_TRUNC_OR: return from_int && !fp && width > bits ? v : NULL;
    case IR_BI_FPEXT: return !from_int && fp && width < bits ? v : NULL;
    case IR_BI_FPTRUNC: return !from_int && fp && width > bits ? v : NULL;
    case IR_BI_SI_TO_FP: case IR_BI_UI_TO_FP: return from_int && fp && width <= bits ? v : NULL;
    case IR_BI_FP_TO_SI: case IR_BI_FP_TO_UI: return !from_int && !fp && width >= bits ? v : NULL;
    default: return NULL;
    }
}

/* Accept only elementwise operations whose packed forms preserve the
 * precision and order of the corresponding scalar expression. */
static bool lane_operation(IrInst *op, LaneMap *map) {
    if (!op || op->op != IR_BUILTIN_OP || op->result_count != 1 || op->at.subs ||
        !op->operand_count || op->operand_count > 3) return false;
    const Ty *elem = op->results[0]->ty;
    map->lanes = vector_lanes(map->slot->ty, elem);
    if (!map->lanes || op->at.text.len <= elem->as.builtin.len ||
        memcmp(op->at.text.ptr + op->at.text.len - elem->as.builtin.len,
               elem->as.builtin.ptr, elem->as.builtin.len)) return false;
    unsigned bits;
    bool fp = !builtin_int_bits(elem, &bits);
    if (fp) bits = is_builtin_ty(elem, "FPIEEE32") ? 32 : is_builtin_ty(elem, "FPIEEE64") ? 64 : 0;
    /* The trace tracks at most 64 lanes. Each group is emitted
     * independently, including when a lane spans several bytes. */
    if (bits != 8 && bits != 16 && bits != 32 && bits != 64) return false;
    IrBuiltin id = ir_find_builtin(op->at.text);
    map->inputs = op->operand_count;
    if (map->inputs == 1 && op->operands[0]->ty != elem) {
        map->cast_input = lane_cast_input(op, id, bits, fp);
        return map->cast_input != NULL;
    }
    if (map->lanes * bits < 64) return false;
    switch (id) {
    case IR_BI_CTLZ: case IR_BI_CTTZ: {
        int64_t n;
        if (bits > 32 || op->operand_count != 2 || !is_builtin_ty(op->operands[1]->ty, "Int1") ||
            !parse_i64_lit(op->operands[1], &n) || n) return false;
        map->inputs = 1;
        break;
    }
    case IR_BI_MUL: return !fp && bits != 64;
    case IR_BI_BSWAP: return !fp && bits >= 16;
    case IR_BI_ADD: case IR_BI_SUB: case IR_BI_AND: case IR_BI_OR: case IR_BI_XOR:
    case IR_BI_SHL: case IR_BI_LSHR: case IR_BI_ASHR:
    case IR_BI_CTPOP: break;
    case IR_BI_FADD: case IR_BI_FSUB: case IR_BI_FMUL: case IR_BI_FDIV:
    case IR_BI_FNEG: case IR_BI_FP_ABS: case IR_BI_FP_SQRT: case IR_BI_FP_MAXNUM:
    case IR_BI_FP_MINNUM: case IR_BI_FP_FMA: case IR_BI_FP_TRUNC: case IR_BI_FP_FLOOR:
    case IR_BI_FP_CEIL: case IR_BI_FP_NEARBYINT: case IR_BI_FP_RINT: case IR_BI_FP_ROUND:
        return fp;
    default: return false;
    }
    return !fp;
}

/* Recover an invariant vector through projections of immutable values.
 * During validation the projections are only inspected, never cloned. */
static IrValue *lane_input(NatLoop *l, IrValue *v, IrInst *entry, unsigned budget) {
    if (!budget || v->is_addr || v->own != IR_NONE) return NULL;
    if (is_val_invariant(l, v)) return v;
    IrInst *d = v->def;
    if (d && (d->op == IR_INTEGER_LITERAL_OP || d->op == IR_FLOAT_LITERAL_OP))
        return entry ? ir_insert_before(entry, d->op, NULL, 0, &d->at, NULL, 0)->results[0] : v;
    if (!d || d->op != IR_STRUCT_EXTRACT_OP) return NULL;
    IrValue *src = lane_input(l, d->operands[0], entry, budget - 1);
    if (!src || !entry) return src;
    return ir_insert_before(entry, IR_STRUCT_EXTRACT_OP, &src, 1, &d->at, NULL, 0)->results[0];
}

/* Some subscripts leave a private temporary with a single dead store. */
static bool dead_lane_slot(const NatLoop *l, const IrValue *v) {
    return v->def && v->def->op == IR_ALLOC_STACK_OP && is_in_loop(l, v->def->block) && v->uses == 2;
}

static bool dead_lane_store(const NatLoop *l, const IrInst *i) {
    IrValue *v = i->operands[1];
    IrInst *next = i->next;
    if (v->def && v->def->op == IR_BEGIN_ACCESS_OP) {
        if (v->uses != 2 || v->def != i->prev || v->def->at.flags & IR_F_DYNAMIC ||
            next->op != IR_END_ACCESS_OP || next->operands[0] != v) return false;
        next = next->next;
        v = v->def->operands[0];
    }
    return dead_lane_slot(l, v) && v->def->block == i->block && next &&
           next->op == IR_DEALLOC_STACK_OP && next->operands[0] == v;
}

static bool lane_body(NatLoop *l, LaneMap *map) {
    for (uint32_t k = 0; k < l->blocks.count; ++k) {
        IrBlock *bb = l->blocks.items[k];
        if (bb->last->op != IR_BR_OP && bb->last->op != IR_COND_BR_OP) return false;
        for (IrInst *i = bb->first; i != bb->last; i = i->next) {
            if (i->result_count && i->results[0]->own != IR_NONE) return false;
            switch (i->op) {
            case IR_INTEGER_LITERAL_OP: case IR_FLOAT_LITERAL_OP:
            case IR_STRUCT_OP: case IR_STRUCT_EXTRACT_OP:
            case IR_TUPLE_EXTRACT_OP: case IR_COND_FAIL_OP: case IR_INDEX_ADDR_OP:
            case IR_ADDRESS_TO_POINTER_OP: case IR_POINTER_TO_ADDRESS_OP: break;
            case IR_BEGIN_ACCESS_OP:
                if (i->at.flags & IR_F_DYNAMIC || !dead_lane_slot(l, i->operands[0])) return false;
                break;
            case IR_END_ACCESS_OP:
                if (!is_in_loop(l, def_block(i->operands[0]))) return false;
                break;
            case IR_ALLOC_STACK_OP:
                if (!dead_lane_slot(l, i->results[0])) return false;
                break;
            case IR_DEALLOC_STACK_OP:
                if (!dead_lane_slot(l, i->operands[0])) return false;
                break;
            case IR_LOAD_OP:
                if (i->results[0]->uses || !(i->at.flags & IR_F_TRIVIAL) ||
                    !i->operands[0]->def || i->operands[0]->def->op != IR_ALLOC_STACK_OP) return false;
                break;
            case IR_STORE_OP: {
                IrValue *a = i->operands[1];
                if (!(i->at.flags & IR_F_TRIVIAL)) return false;
                if (dead_lane_store(l, i)) break;
                if (map->store || !a->def || a->def->block != bb || a->def->op != IR_INDEX_ADDR_OP)
                    return false;
                IrInst *p = a->def->operands[0]->def;
                if (!p || p->op != IR_POINTER_TO_ADDRESS_OP) return false;
                IrInst *raw = p->operands[0]->def;
                if (!raw || raw->op != IR_ADDRESS_TO_POINTER_OP) return false;
                map->store = i;
                map->slot = raw->operands[0];
                if (!is_val_invariant(l, map->slot) || !map->slot->def ||
                    map->slot->def->op != IR_ALLOC_STACK_OP) return false;
                break;
            }
            case IR_BUILTIN_OP: {
                IrBuiltin id = ir_find_builtin(i->at.text);
                if (id != IR_BI_VEC_GET && id != IR_BI_FP_FMA && !is_pure_nontrapping_builtin(i))
                    return false;
                break;
            }
            default: return false;
            }
        }
    }
    if (!map->store) return false;
    IrInst *op = map->store->operands[0]->def;
    if (!lane_operation(op, map) || !is_in_loop(l, op->block)) return false;
    IrBuiltin id = ir_find_builtin(op->at.text);
    for (uint32_t k = 0; k < map->inputs; ++k) {
        IrValue *v = map->cast_input ? map->cast_input : op->operands[k];
        if (!map->cast_input && v->ty != op->results[0]->ty) return false;
        if (lane_input(l, v, NULL, 5)) continue;
        IrInst *get = v->def;
        /* Preserve an explicit per-element shift mask. Narrow elements can
         * wrap their shift counts before the operation itself sees them. */
        if (k == 1 && (id == IR_BI_SHL || id == IR_BI_LSHR || id == IR_BI_ASHR) &&
            get && get->op == IR_BUILTIN_OP && ir_find_builtin(get->at.text) == IR_BI_AND &&
            get->operand_count == 2 && is_in_loop(l, get->block)) {
            unsigned mask = lane_input(l, get->operands[1], NULL, 5) ? 1 : 0;
            if (get->operands[mask]->ty != v->ty || !lane_input(l, get->operands[mask], NULL, 5)) return false;
            map->count_mask = get->operands[mask];
            get = get->operands[1 - mask]->def;
        }
        if (!get || !is_in_loop(l, get->block) || get->op != IR_BUILTIN_OP ||
            ir_find_builtin(get->at.text) != IR_BI_VEC_GET || get->results[0]->ty != v->ty ||
            vector_lanes(get->operands[0]->ty, v->ty) != map->lanes ||
            !lane_input(l, get->operands[0], NULL, 5)) return false;
        map->get[k] = get;
        map->required |= 1u << k;
    }
    return map->required != 0;
}

/* A scalar is a single lane. Selecting lane zero for each result element
 * keeps its bit representation unchanged, including signed zeros. */
static IrValue *lane_splat(IrB *b, IrInst *at, LaneMap *map, IrValue *value) {
    Arena *arena = b->m->cx->arena;
    StrView elem = value->ty->as.builtin;
    const char *indices = one_printf(arena, "Vec%uxInt8", map->lanes);
    const char *name = one_printf(arena, "shufflevector_%.*s_%s", (int)elem.len, elem.ptr, indices);
    IrValue *zeros = emit_bi(b, at, "zeroInitializer", ty_builtin(b->m->cx, indices), NULL, 0);
    return emit_bi(b, at, name, map->slot->ty, (IrValue *[]){value, value, zeros}, 3);
}

/* The bounded promotion rounds can finish on earlier loops, leaving a
 * private index in memory. Retry promotion only for a lane loop whose
 * header still reads a scalar allocated in its preheader. */
static bool lane_index_in_memory(NatLoop *loops, uint32_t index) {
    NatLoop *l = &loops[index];
    if (!l->preheader || l->header->preds.count != 2 || l->latches.count != 1 ||
        l->blocks.count > 16 || l->inst_count > 128) return false;
    /* Only retry innermost loops. An earlier transformation can have
     * split an inner exit since the loop membership table was built. */
    for (uint32_t j = 0; j < index; ++j)
        if (is_in_loop(l, loops[j].header)) return false;
    bool counter = false, read = false, write = false;
    for (IrInst *i = l->header->first; i; i = i->next) {
        if (i->op != IR_LOAD_OP || !(i->at.flags & IR_F_TRIVIAL)) continue;
        IrValue *v = i->operands[0];
        if (v->def && v->def->op == IR_ALLOC_STACK_OP && v->def->block == l->preheader &&
            is_trivial_scalar_or_wrapped(l->header->func->module->cx, v->ty)) counter = true;
    }
    if (!counter) return false;
    for (uint32_t k = 0; k < l->blocks.count; ++k) {
        for (IrInst *i = l->blocks.items[k]->first; i; i = i->next) {
            if (i->op == IR_BUILTIN_OP && ir_find_builtin(i->at.text) == IR_BI_VEC_GET) read = true;
            if (i->op == IR_STORE_OP && i->operands[1]->def &&
                i->operands[1]->def->op == IR_INDEX_ADDR_OP) write = true;
        }
    }
    return read && write;
}

static bool fold_lane_map(IrModule *m, IrFunc *f, NatLoop *l, Arena *arena) {
    LaneMap map = {0};
    if (l->header->preds.count != 2 || l->latches.count != 1 || l->blocks.count > 20 ||
        l->inst_count > 128) return false;
    for (uint32_t k = 0; k < 2; ++k) {
        IrBlock *bb = l->header->preds.items[k];
        if (!is_in_loop(l, bb) && bb->last->op == IR_BR_OP) l->preheader = bb;
    }
    if (!l->preheader || !lane_body(l, &map)) return false;
    IvTrace tr = {.loop = l, .map = &map};
    if (!trace_counted_loop(&tr, arena) || map.seen || map.writes != map.lanes) return false;

    /* The only value allowed to escape is a proven final index, either
     * carried by the exit edge or used directly by the exit block. */
    IrValue *live = map.exit_arg;
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        IrBlock *bb = f->blocks.items[k];
        if (is_in_loop(l, bb)) continue;
        for (IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t j = 0; j < i->operand_count; ++j) {
                IrValue *v = i->operands[j];
                if (!is_in_loop(l, def_block(v))) continue;
                if (map.exit_arg || bb != tr.exit || bb->preds.count != 1 || (live && live != v)) return false;
                live = v;
            }
        }
    }
    IrInst *entry = l->preheader->last;
    IrB b = {.m = m, .f = f};
    IrValue *out = live;
    if (live && !is_val_invariant(l, live)) {
        IvFact value = iv_fact(&tr, live, 0);
        if (!value.known || value.base || value.n > INT64_MAX) return false;
        const Ty *ty = live->ty;
        const Dcl *field;
        if (is_single_field_trivial_struct(m->cx, ty, &field)) ty = ty_of_member(m->cx, ty, field, NULL);
        if (!is_builtin_ty(ty, "Int64")) return false;
        out = emit_int_lit_at(&b, entry, ty, (int64_t)value.n);
        if (ty != live->ty) out = ir_insert_before(entry, IR_STRUCT_OP, &out, 1,
                                                    &(IrAttrs){.ty = live->ty}, NULL, 0)->results[0];
        if (!map.exit_arg) replace_single_value(f, arena, live, out);
    }
    IrInst *op = map.store->operands[0]->def;
    IrValue *args[3];
    for (uint32_t k = 0; k < map.inputs; ++k) {
        if (map.get[k]) args[k] = lane_input(l, map.get[k]->operands[0], entry, 5);
        else args[k] = lane_splat(&b, entry, &map, lane_input(l, op->operands[k], entry, 5));
    }
    if (map.count_mask) {
        IrValue *mask = lane_splat(&b, entry, &map, lane_input(l, map.count_mask, entry, 5));
        StrView ty = map.slot->ty->as.builtin;
        const char *name = one_printf(m->cx->arena, "and_%.*s", (int)ty.len, ty.ptr);
        args[1] = emit_bi(&b, entry, name, map.slot->ty, (IrValue *[]){args[1], mask}, 2);
    }
    if (op->operand_count > map.inputs) args[1] = emit_int_lit_at(&b, entry, op->operands[1]->ty, 0);
    StrView name = op->at.text, suffix = op->results[0]->ty->as.builtin, vec = map.slot->ty->as.builtin;
    const char *packed;
    if (map.cast_input) {
        StrView src = args[0]->ty->as.builtin;
        const char *stem = ir_builtins[ir_find_builtin(name)].name;
        packed = one_printf(m->cx->arena, "%.*s%.*s_%.*s", (int)strlen(stem) - 1, stem,
                            (int)src.len, src.ptr, (int)vec.len, vec.ptr);
    } else {
        packed = one_printf(m->cx->arena, "%.*s%.*s", (int)(name.len - suffix.len), name.ptr,
                            (int)vec.len, vec.ptr);
    }
    IrValue *result = emit_bi(&b, entry, packed, map.slot->ty, args, op->operand_count);
    ir_insert_before(entry, IR_STORE_OP, (IrValue *[]){result, map.slot}, 2, &map.store->at, NULL, 0);
    rewrite_br_to(entry, tr.exit, &out, map.exit_arg != NULL);
    return true;
}

static bool combine_local_vectors(IrModule *m, IrInst *store);

/* The lane mask consumes only low bits. Apply it before any narrowing
 * conversion so the original index can also be used at an earlier read. */
static IrValue *lane_index_source(IrValue *idx) {
    if (idx->is_addr || idx->own != IR_NONE) return NULL;
    if (is_builtin_ty(idx->ty, "Int64")) return idx;
    if (!is_builtin_ty(idx->ty, "Int32")) return NULL;
    IrInst *i = idx->def;
    if (i && i->op == IR_BUILTIN_OP && i->operand_count == 1 &&
        !i->operands[0]->is_addr && i->operands[0]->own == IR_NONE &&
        is_builtin_ty(i->operands[0]->ty, "Int64") &&
        (sv_eq_lit(i->at.text, "trunc_Int64_Int32") || sv_eq_lit(i->at.text, "truncOrBitCast_Int64_Int32")))
        return i->operands[0];
    return idx;
}

static IrValue *local_lane_address(IrB *b, IrInst *at, IrValue *slot, IrValue *idx,
                                   const Ty *elem, uint32_t lanes) {
    bool wide = is_builtin_ty(idx->ty, "Int64");
    const char *op = wide ? "and_Int64" : "and_Int32";
    IrValue *n = idx;
    int64_t bound;
    IrInst *i = idx->def;
    if (!i || i->op != IR_BUILTIN_OP || i->operand_count != 2 || !sv_eq_lit(i->at.text, op) ||
        !parse_i64_lit(i->operands[1], &bound) || (uint64_t)bound >= lanes) {
        IrValue *mask = emit_int_lit_at(b, at, idx->ty, lanes - 1);
        n = emit_bi(b, at, op, idx->ty, (IrValue *[]){idx, mask}, 2);
    }
    IrValue *offset = emit_bi(b, at, wide ? "truncOrBitCast_Int64_Word" : "zext_Int32_Word",
                              ty_builtin(b->m->cx, "Word"), &n, 1);
    IrValue *raw = ir_insert_before(at, IR_ADDRESS_TO_POINTER_OP, &slot, 1, NULL, NULL, 0)->results[0];
    IrValue *base = ir_insert_before(at, IR_POINTER_TO_ADDRESS_OP, &raw, 1,
                                     &(IrAttrs){.ty = elem}, NULL, 0)->results[0];
    return ir_insert_before(at, IR_INDEX_ADDR_OP, (IrValue *[]){base, offset}, 2,
                            NULL, NULL, 0)->results[0];
}

/* v = insert(load v, x, i) writes just one element of a private vector.
 * Mask the index even in unchecked code so no other slot can be touched. */
static bool narrow_vector_updates(IrModule *m, IrFunc *f, Arena *arena, bool *reads_lanes) {
    bool changed = false, preds_ready = false;
    IrB b = {.m = m, .f = f};
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        for (IrInst *st = f->blocks.items[k]->first, *next; st; st = next) {
            next = st->next;
            if (st->op == IR_BUILTIN_OP && sv_starts_with_cstr(st->at.text, "extractelement_"))
                *reads_lanes = true;
            if (st->op != IR_STORE_OP || !(st->at.flags & IR_F_TRIVIAL)) continue;
            if (!is_opt_size(m) && combine_local_vectors(m, st)) {
                changed = true;
                continue;
            }
            IrValue *slot = st->operands[1], *val = st->operands[0];
            IrInst *ins = val->def;
            if (!ins || ins->op != IR_BUILTIN_OP || ins->operand_count != 3 ||
                (val->uses > 1 && ins->next != st) ||
                ir_find_builtin(ins->at.text) != IR_BI_VEC_SET || !slot->def ||
                slot->def->op != IR_ALLOC_STACK_OP) continue;
            IrValue *old = ins->operands[0], *elem = ins->operands[1], *idx = ins->operands[2];
            IrInst *ld = old->def;
            if (!ld || ld->op != IR_LOAD_OP || ld->operands[0] != slot || old->uses != 1 ||
                !(ld->at.flags & IR_F_TRIVIAL) || old->ty != val->ty || elem->is_addr || idx->is_addr)
                continue;
            uint32_t lanes = vector_lanes(val->ty, elem->ty);
            idx = lane_index_source(idx);
            if (!lanes || !idx) continue;
            if (!preds_ready) { ir_preds(f); preds_ready = true; }
            if (!unchanged_vector_slot(f, slot, ld, st, arena)) continue;

            IrValue *addr = local_lane_address(&b, st, slot, idx, elem->ty, lanes);
            ir_insert_before(st, IR_STORE_OP, (IrValue *[]){elem, addr}, 2, &st->at, NULL, 0);
            /* When the store immediately follows the insertion it dominates
             * every other use of the new value. Snapshot the updated slot
             * once, before any later instruction can write it again. */
            if (val->uses > 1) move_inst_before(ld, st);
            ir_remove(st);
            if (val->uses) replace_single_value(f, arena, val, old);
            ir_remove(ins);
            if (!old->uses) ir_remove(ld);
            changed = true;
        }
    }
    return changed;
}

/* Project a read through the borrowed reference already present in a
 * one-field record. Specialization can leave behind two private copies,
 * a reference cast, and a store/load round trip through a second record.
 * Require a closed, straight-line observation with no writes to the source. */
static bool single_record_field(OneCx *cx, const Ty *ty, const Dcl *field) {
    const Dcl *d = ty_is(ty, TY_NOMINAL) ? ty_decl(ty) : NULL;
    DclList fields;
    return d && d->kind == DCL_STRUCT && !(d->flags & (DCL_F_NONCOPYABLE | DCL_F_RAW_LAYOUT)) &&
           dcl_fields(cx, d, &fields) && fields.count == 1 && fields.items[0] == field;
}

static bool static_access_of(const IrInst *i, const IrValue *addr, IrAccess kind) {
    return i && i->op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC) &&
           i->at.number == (uint64_t)kind && i->operands[0] == addr;
}

static bool unary_use(const IrInst *i, IrOp op, const IrValue *v) {
    return i && i->op == op && i->operand_count == 1 && i->operands[0] == v;
}

static bool vector_record_layout(OneCx *cx, const GenSig *gen, const Ty *ty,
                                 const Dcl *field, uint32_t bytes) {
    if (!single_record_field(cx, ty, field)) return false;
    const TlInfo *t = tl_info(cx, ty, gen);
    uint32_t offset;
    return t && t->fixed && t->is.known && t->is.trivial && !t->is.address_only &&
           !t->addressable && !t->raw_layout && t->size == bytes && t->stride == bytes &&
           tl_field_offset(cx, ty, field, 0, gen, &offset) && !offset;
}

/* Keep the observation at the original load. A write, a call or the end
 * of the allocation may intervene before the element is consumed. */
static bool narrow_vector_read(IrB *b, IrInst *get) {
    if (get->op != IR_BUILTIN_OP || get->operand_count != 2 || get->result_count != 1 ||
        !sv_starts_with_cstr(get->at.text, "extractelement_")) return false;
    IrValue *vec = get->operands[0], *idx = lane_index_source(get->operands[1]);
    const Ty *elem = get->results[0]->ty;
    uint32_t lanes = vector_lanes(vec->ty, elem), bits;
    if (!idx || !lanes || vec->uses != 1 || vec->own != IR_NONE) return false;
    if (!builtin_int_bits(elem, &bits)) {
        if (is_builtin_ty(elem, "FPIEEE64")) bits = 64;
        else if (is_builtin_ty(elem, "FPIEEE32")) bits = 32;
        else if (is_builtin_ty(elem, "FPIEEE16")) bits = 16;
        else return false;
    }
    uint32_t bytes = lanes * (bits / 8);
    if (bytes < 16) return false;
    IrInst *read = vec->def;
    while (read && read->op == IR_STRUCT_EXTRACT_OP) {
        IrValue *base = read->operands[0];
        if (base->uses != 1 || base->own != IR_NONE || read->block != get->block ||
            !vector_record_layout(b->m->cx, b->f->generics, base->ty, read->at.decl, bytes)) return false;
        read = base->def;
    }
    if (!read || read->block != get->block || read->op != IR_LOAD_OP ||
        !(read->at.flags & IR_F_TRIVIAL) || (read->at.flags & IR_F_TAKE)) return false;
    IrValue *slot = read->operands[0];
    if (!slot->def || slot->def->op != IR_ALLOC_STACK_OP) return false;
    if (idx->def && idx->def->block == read->block) {
        IrInst *p = read->prev;
        while (p && p != idx->def) p = p->prev;
        if (!p) return false;
    }
    IrValue *addr = local_lane_address(b, read, slot, idx, elem, lanes);
    move_inst_before(get, read);
    set_inst_operand(get, 0, addr);
    --get->operands[1]->uses;
    get->operand_count = 1;
    get->op = IR_LOAD_OP;
    get->at = (IrAttrs){.flags = IR_F_TRIVIAL};
    for (IrInst *i = vec->def; i != read;) {
        IrInst *prev = i->operands[0]->def;
        ir_remove(i);
        i = prev;
    }
    ir_remove(read);
    return true;
}

static void emit_local_map(IrModule *m, IrInst *store, IrValue *addr[2], unsigned dst,
                           uint32_t bytes, uint32_t width, bool fp, IrBuiltin op,
                           const char *suffix) {
    IrB b = {.m = m, .f = store->block->func};
    IrValue *args[5];
    for (unsigned j = 0; j < 2; ++j)
        args[j] = ir_insert_before(store, IR_ADDRESS_TO_POINTER_OP, &addr[j], 1, NULL, NULL, 0)->results[0];
    args[2] = args[dst];
    const Ty *word = ty_builtin(m->cx, "Int64");
    /* Limit code growth by keeping at most eight groups in the body. */
    uint32_t chunk = bytes > 128 ? 128 : bytes;
    args[3] = emit_int_lit_at(&b, store, word, bytes / chunk);
    args[4] = emit_int_lit_at(&b, store, word, chunk);
    const char *stem = ir_builtins[op].name;
    const char *name = one_printf(m->cx->arena, "rapid_fp_affine_map_binary_%.*s%sVec%ux%s%u",
        (int)strlen(stem) - 1, stem, suffix, chunk / width, fp ? "FPIEEE" : "Int", width * 8);
    emit_bi(&b, store, name, NULL, args, 5);
}

/* The old loop's dead initializers may remain until scalar cleanup.
 * Leave them in place and skip only value construction without effects. */
static IrInst *local_vector_input(IrInst *i) {
    while (i && (i->op == IR_INTEGER_LITERAL_OP || i->op == IR_STRUCT_OP ||
           (i->op == IR_BUILTIN_OP && sv_eq_lit(i->at.text, "zeroInitializer")))) i = i->prev;
    return i;
}

static bool local_vector_op(IrBuiltin id, bool fp) {
    if (fp) return id == IR_BI_FADD || id == IR_BI_FSUB || id == IR_BI_FMUL || id == IR_BI_FDIV;
    return id == IR_BI_AND || id == IR_BI_OR || id == IR_BI_XOR ||
           id == IR_BI_ADD || id == IR_BI_SUB || id == IR_BI_MUL;
}

/* Two consecutive local reads followed by one or two operations on
 * those same inputs. Account for every use, including a reused operand
 * of a noncommutative operation. Each source is a distinct whole slot. */
static bool adjacent_local_map(IrModule *m, IrInst *store, IrInst *op, IrBuiltin id,
                               uint32_t bytes, uint32_t width, bool fp) {
    IrValue *dst = store->operands[1];
    if (!dst->def || dst->def->op != IR_ALLOC_STACK_OP) return false;
    const Ty *ty = op->results[0]->ty;
    IrInst *first = op;
    IrBuiltin kind = id;
    unsigned side = 0, reused = 2;
    if (op->prev && op->prev->op == IR_BUILTIN_OP) {
        first = op->prev;
        if (first->result_count != 1 || first->results[0]->ty != ty || first->results[0]->uses != 1 ||
            first->operand_count != 2) return false;
        side = op->operands[0] == first->results[0] ? 0 : 1;
        if (op->operands[side] != first->results[0]) return false;
        reused = op->operands[1 - side] == first->operands[0] ? 0 : 1;
        if (op->operands[1 - side] != first->operands[reused]) return false;
        kind = ir_find_builtin(first->at.text);
        if (!local_vector_op(kind, fp) || (kind == IR_BI_MUL && width == 8)) return false;
    }
    const GenSig *gen = store->block->func->generics;
    IrInst *at = first->prev;
    IrValue *addr[2] = {0};
    for (unsigned k = 0; k < 2; ++k) {
        at = local_vector_input(at);
        unsigned which = first->operands[0]->def == at ? 0 : 1;
        IrValue *v = first->operands[which];
        if (addr[which] || v->ty != ty || v->uses != 1u + (which == reused)) return false;
        while (at && at == v->def && at->op == IR_STRUCT_EXTRACT_OP) {
            v = at->operands[0];
            if (v->uses != 1 || !vector_record_layout(m->cx, gen, v->ty, at->at.decl, bytes))
                return false;
            at = local_vector_input(at->prev);
        }
        if (!at || at != v->def || at->op != IR_LOAD_OP || !(at->at.flags & IR_F_TRIVIAL)) return false;
        addr[which] = at->operands[0];
        if (!addr[which]->def || addr[which]->def->op != IR_ALLOC_STACK_OP) return false;
        at = at->prev;
    }
    if (addr[0] == addr[1] || (addr[0] != dst && addr[1] != dst)) return false;
    const char *stem = ir_builtins[id].name;
    const char *suffix = first == op ? "" : one_printf(m->cx->arena, "%c%u_%.*s",
        side ? 'r' : 'l', reused, (int)strlen(stem) - 1, stem);
    IrInst *end = store->prev;
    emit_local_map(m, store, addr, dst == addr[1], bytes, width, fp, kind, suffix);
    ir_remove(store);
    bool reads = false;
    while (end != at) {
        IrInst *prev = end->prev;
        if (!reads || end->op == IR_LOAD_OP || end->op == IR_STRUCT_EXTRACT_OP) ir_remove(end);
        if (end == first) reads = true;
        end = prev;
    }
    return true;
}

/* Consume a completed vector directly from its local storage. The
 * temporary and the accumulator are distinct allocations, and no
 * intervening operation can read, write, or capture either address. */
static bool combine_local_vectors(IrModule *m, IrInst *store) {
    IrValue *val = store->operands[0], *dst = store->operands[1];
    IrInst *last = store;
    while (val->def && val->def->op == IR_STRUCT_OP) {
        if (val->uses != 1 || val->def->operand_count != 1 || val->def != last->prev) return false;
        last = val->def;
        val = last->operands[0];
    }
    IrInst *op = val->def;
    if (!op || op != last->prev || op->op != IR_BUILTIN_OP || op->operand_count != 2 ||
        val->uses != 1 || !ty_is(val->ty, TY_BUILTIN) ||
        !sv_starts_with_cstr(val->ty->as.builtin, "Vec")) return false;
    IrBuiltin id = ir_find_builtin(op->at.text);
    bool fp = local_vector_op(id, true);
    if (!fp && !local_vector_op(id, false)) return false;
    uint32_t bytes = 0, width = 0;
    const char *elem[] = {"Int8", "Int16", "Int32", "Int64", "FPIEEE32", "FPIEEE64"};
    for (unsigned k = fp ? 4 : 0; k < (fp ? 6u : 4u); ++k) {
        uint32_t lanes = vector_lanes(val->ty, ty_builtin(m->cx, elem[k]));
        if (!lanes) continue;
        if (id == IR_BI_MUL && k == 3) return false;
        width = 1u << (k >= 4 ? k - 2 : k);
        bytes = lanes * width;
        break;
    }
    if (bytes < 16) return false;
    if (adjacent_local_map(m, store, op, id, bytes, width, fp)) return true;
    for (unsigned k = 0; k < 2; ++k) {
        IrValue *v = op->operands[k];
        if (v->ty != val->ty || v->uses != 1 || !v->def || v->def->op != IR_LOAD_OP ||
            !(v->def->at.flags & IR_F_TRIVIAL) || v->def->block != store->block) return false;
    }
    unsigned lhs = op->operands[0]->def == op->prev ? 0 : 1;
    IrInst *read = op->operands[lhs]->def, *other = op->operands[1-lhs]->def;
    IrValue *src = other->operands[0], *field = read->operands[0];
    if (read != op->prev || !src->def || src->def->op != IR_ALLOC_STACK_OP ||
        !unary_use(other->next, IR_DEALLOC_STACK_OP, src)) return false;
    const GenSig *gen = store->block->func->generics;
    IrInst *at = read->prev;
    for (IrInst *box = op->next; box != store; box = box->next) {
        if (!at || at != field->def || at->op != IR_STRUCT_ELEMENT_ADDR_OP ||
            at->operands[0]->ty != box->results[0]->ty ||
            !vector_record_layout(m->cx, gen, at->operands[0]->ty, at->at.decl, bytes)) return false;
        field = at->operands[0];
        at = at->prev;
    }
    if (field != dst) return false;
    IrValue *root = dst;
    if (at && at == dst->def && at->op == IR_BEGIN_ACCESS_OP) {
        root = at->operands[0];
        if (!static_access_of(at, root, IR_ACCESS_MODIFY)) return false;
        at = at->prev;
    }
    if (root == src || !root->def || root->def->op != IR_ALLOC_STACK_OP) return false;
    while (at && at->op == IR_END_ACCESS_OP) {
        IrInst *start = at->operands[0]->def;
        if (!start || start->op != IR_BEGIN_ACCESS_OP || start->at.flags & IR_F_DYNAMIC) return false;
        at = at->prev;
    }
    if (at != other->next) return false;

    last = store->prev;
    IrValue *addr[] = {op->operands[0]->def->operands[0], op->operands[1]->def->operands[0]};
    emit_local_map(m, store, addr, lhs, bytes, width, fp, id, "");
    move_inst_before(at, store);
    ir_remove(store);
    while (last != op) {
        IrInst *prev = last->prev;
        ir_remove(last);
        last = prev;
    }
    ir_remove(op);
    ir_remove(read);
    ir_remove(other);
    return true;
}

static IrInst *borrow_record_field(OneCx *cx, IrInst *copy) {
    if (!(copy->at.flags & IR_F_INIT) || copy->at.flags & IR_F_TAKE) return NULL;
    IrValue *src = copy->operands[0], *slot = copy->operands[1];
    IrInst *alloc = slot->def, *i = copy->next;
    if (!alloc || alloc->op != IR_ALLOC_STACK_OP || alloc->block != copy->block ||
        slot->uses != 4 || src->ty != slot->ty) return NULL;
    if (unary_use(i, IR_END_ACCESS_OP, src)) {
        if (!src->def || src->def->op != IR_BEGIN_ACCESS_OP || src->def->at.number != IR_ACCESS_READ ||
            (src->def->at.flags & IR_F_DYNAMIC)) return NULL;
        src = src->def->operands[0];
        i = i->next;
    }
    if (!unary_use(i, IR_LOAD_BORROW_OP, slot)) return NULL;
    IrInst *borrow = i;
    IrValue *v = i->results[0];
    i = i->next;
    while (i && (i->op == IR_STRUCT_EXTRACT_OP || i->op == IR_INTEGER_LITERAL_OP)) {
        if (i->op == IR_STRUCT_EXTRACT_OP) {
            if (i->operands[0] != v || !single_record_field(cx, v->ty, i->at.decl)) return NULL;
            v = i->results[0];
        }
        i = i->next;
    }
    if (v->own != IR_GUARANTEED ||
        !(is_builtin_ty(v->ty, "BridgeObject") || is_builtin_ty(v->ty, "NativeObject")) ||
        !unary_use(i, IR_COPY_VALUE_OP, v)) return NULL;
    IrInst *first = i, *cast = i->next;
    if (!unary_use(cast, IR_UNCHECKED_REF_CAST_OP, first->results[0]) ||
        !cast->next || cast->next->op != IR_ALLOC_STACK_OP) return NULL;
    IrValue *ref = cast->results[0], *box = cast->next->results[0];
    if (!ty_is(ref->ty, TY_NOMINAL) || !ty_decl(ref->ty) || ty_decl(ref->ty)->kind != DCL_CLASS) return NULL;
    i = cast->next->next;
    bool copied = unary_use(i, IR_COPY_VALUE_OP, ref);
    IrValue *stored = copied ? i->results[0] : ref;
    if (copied) i = i->next;
    IrValue *dest = box;
    if (static_access_of(i, box, IR_ACCESS_MODIFY)) {
        dest = i->results[0];
        i = i->next;
    }
    if (!unary_use(i, IR_STRUCT_ELEMENT_ADDR_OP, dest) ||
        !single_record_field(cx, box->ty, i->at.decl)) return NULL;
    IrInst *field = i;
    i = i->next;
    if (!i || i->op != IR_STORE_OP || !(i->at.flags & IR_F_INIT) ||
        i->operands[0] != stored || i->operands[1] != field->results[0]) return NULL;
    i = i->next;
    if (dest != box) {
        if (!unary_use(i, IR_END_ACCESS_OP, dest)) return NULL;
        i = i->next;
    }
    if (!unary_use(i, IR_LOAD_OP, box) || !(i->at.flags & (IR_F_COPY | IR_F_TAKE))) return NULL;
    IrValue *loaded = i->results[0];
    bool take = i->at.flags & IR_F_TAKE;
    i = i->next;
    if (!take) {
        if (!unary_use(i, IR_DESTROY_ADDR_OP, box)) return NULL;
        i = i->next;
    }
    if (!unary_use(i, IR_DEALLOC_STACK_OP, box)) return NULL;
    i = i->next;
    if (copied) {
        if (!unary_use(i, IR_DESTROY_VALUE_OP, ref)) return NULL;
        i = i->next;
    }
    if (!unary_use(i, IR_BEGIN_BORROW_OP, loaded)) return NULL;
    IrValue *record = i->results[0];
    i = i->next;
    if (!unary_use(i, IR_STRUCT_EXTRACT_OP, record) || i->at.decl != field->at.decl ||
        !unary_use(i->next, IR_BEGIN_BORROW_OP, i->results[0])) return NULL;
    IrValue *owner = i->next->results[0];
    IrInst *projection = i->next->next;
    if (!unary_use(projection, IR_REF_ELEMENT_ADDR_OP, owner) || owner->ty != ref->ty) return NULL;

    IrValue *address = projection->results[0], *access = NULL;
    i = projection->next;
    if (static_access_of(i, address, IR_ACCESS_READ)) {
        address = access = i->results[0];
        i = i->next;
    }
    while (unary_use(i, IR_STRUCT_ELEMENT_ADDR_OP, address)) {
        address = i->results[0];
        i = i->next;
    }
    if (!unary_use(i, IR_LOAD_OP, address) || !(i->at.flags & IR_F_TRIVIAL)) return NULL;
    IrInst *read = i;
    i = i->next;
    if (access) {
        if (!unary_use(i, IR_END_ACCESS_OP, access)) return NULL;
        i = i->next;
    }
    IrInst *tail = i;
    if (!unary_use(i, IR_END_BORROW_OP, owner) || !unary_use(i->next, IR_END_BORROW_OP, record) ||
        !unary_use(i->next->next, IR_DESTROY_VALUE_OP, loaded)) return NULL;
    IrInst *end = i->next->next->next;
    if (!unary_use(end, IR_END_BORROW_OP, borrow->results[0]) ||
        !unary_use(end->next, IR_DESTROY_ADDR_OP, slot) ||
        !unary_use(end->next->next, IR_DEALLOC_STACK_OP, slot)) return NULL;
    for (IrInst *def = borrow; def != end; def = def->next) {
        if (!def->result_count || def == read || def->op == IR_INTEGER_LITERAL_OP) continue;
        IrValue *value = def->results[0];
        unsigned uses = 0;
        for (IrInst *u = def->next; u != end->next; u = u->next)
            for (uint32_t j = 0; j < u->operand_count; ++j) uses += u->operands[j] == value;
        if (uses != value->uses) return NULL;
    }

    IrInst *next = end->next->next->next;
    set_inst_operand(borrow, 0, src);
    IrInst *view = ir_insert_before(first, IR_UNCHECKED_REF_CAST_OP, &v, 1, &cast->at, NULL, 0);
    set_inst_operand(projection, 0, view->results[0]);
    while (end->prev != tail) ir_remove(end->prev);
    ir_remove(tail);
    while (projection->prev != view) ir_remove(projection->prev);
    ir_remove(end->next->next);
    ir_remove(end->next);
    ir_remove(copy);
    ir_remove(alloc);
    return next;
}

static bool forward_record_reads(IrModule *m, IrFunc *f) {
    bool changed = false;
    for (uint32_t j = 0; j < f->blocks.count; ++j) {
        for (IrInst *i = f->blocks.items[j]->first; i; ) {
            IrInst *after = i->op == IR_COPY_ADDR_OP ? borrow_record_field(m->cx, i) : NULL;
            if (after) changed = true;
            i = after ? after : i->next;
        }
    }
    return changed;
}

/* A sequence of checked updates may touch several independent buffers. No
 * single buffer can be hoisted past another one's fallback. Follow only the
 * native, unique edges, prove that the entire path preserves every header,
 * and version the path as a unit. Each fallback executes the original code. */
typedef struct UpdateBuffer {
    IrValue *root;
    const Dcl *fields[LP_MAX_PATH_DEPTH];
    uint32_t depth;
    const Ty *elem;
    bool native, unique;
    IrValue *bits, *count;
} UpdateBuffer;

typedef struct UpdatePath {
    IrBlock *blocks[48];
    const NatLoop *loop;
    UpdateBuffer buffers[4];
    uint32_t nblocks, nbufs;
    UpdateBuffer **bits, **counts;
    struct { UpdateBuffer *buf; const IrValue *idx; } checked[32];
    uint32_t nchecked;
} UpdatePath;

/* A private slot must already contain a record or array at loop entry.
 * All effects on the selected path are checked by update_inst. In
 * particular, an accessor that could detach a buffer stays on the slow path. */
static bool update_root(const UpdatePath *p, IrFunc *f, IrValue *v) {
    if (!v || !v->is_addr) return false;
    if (v->def) {
        if (!p->loop || v->def->op != IR_ALLOC_STACK_OP || is_in_loop(p->loop, v->def->block))
            return false;
        for (IrInst *i = v->def->next; i; i = i->next)
            if (i->op == IR_STORE_OP && i->operands[1] == v &&
                (i->at.flags & (IR_F_INIT | IR_F_TRIVIAL))) return true;
        return false;
    }
    if (v->block != f->blocks.items[0]) return false;
    uint32_t k = v->index - ir_sig_first_param(f->sig);
    return k < f->sig->param_count && f->sig->params[k].conv == IR_INDIRECT_INOUT;
}

static UpdateBuffer *update_buffer(UpdatePath *p, IrFunc *f, IrValue *bits) {
    IrValue *root = NULL;
    const Dcl *fields[LP_MAX_PATH_DEPTH];
    uint32_t depth = 0;
    const IrValue *array = NULL;
    if (!is_builtin_ty(bits->ty, "Int64")) return NULL;
    if (bits->def->op == IR_LOAD_OP) {
        const IrValue *v = lp_bridge_bits_slot(bits->def->operands[0]);
        if (!v || !is_builtin_ty(v->ty, "BridgeObject")) return NULL;
        while (v->def) {
            IrInst *i = v->def;
            if (i->op == IR_STRUCT_ELEMENT_ADDR_OP && i->at.decl && depth < LP_MAX_PATH_DEPTH) {
                fields[depth++] = i->at.decl;
                if (depth == 3) array = i->operands[0];
            } else if (i->op == IR_ALLOC_STACK_OP) {
                break;
            } else if (i->op != IR_BEGIN_ACCESS_OP || (i->at.flags & IR_F_DYNAMIC)) {
                return NULL;
            }
            v = i->operands[0];
        }
        root = (IrValue *)v;
    } else {
        if (!trace_rw_bridge_bits(bits, &root, fields, &depth, &array, NULL) || !array ||
            !is_builtin_ty(bits->def->operands[0]->ty, "BridgeObject")) return NULL;
    }
    if (!array || !lp_is_array_type(array->ty) || array->ty->as.nominal.arg_count != 1 ||
        depth < 3 || !update_root(p, f, root)) return NULL;
    for (uint32_t k = 0; k < p->nbufs; ++k) {
        UpdateBuffer *buf = &p->buffers[k];
        if (root == buf->root && same_dcl_chain(fields, depth, buf->fields, buf->depth)) return buf;
    }
    if (p->nbufs == 4) return NULL;
    const TlInfo *t = tl_info(f->module->cx, array->ty->as.nominal.args[0], f->generics);
    if (!t || !t->fixed || !t->is.known || !t->is.trivial || !t->size ||
        t->is.address_only || t->addressable || t->align > 16) return NULL;
    UpdateBuffer *buf = &p->buffers[p->nbufs++];
    buf->root = root;
    /* Multi-buffer dispatch checks every tag before entering the clone,
     * including headers whose original checks have already folded away. */
    buf->native = p->loop != NULL;
    buf->depth = depth;
    buf->elem = array->ty->as.nominal.args[0];
    memcpy(buf->fields, fields, depth * sizeof(fields[0]));
    return buf;
}

/* Accept only a masked object pointer derived from a header read on this
 * path. A raw pointer from outside the loop could refer to stale storage. */
static IrValue *update_object_bits(const IrValue *ptr) {
    const IrInst *i = ptr->def;
    int64_t n;
    if (!i || i->op != IR_BUILTIN_OP || i->operand_count != 1) return NULL;
    bool word = sv_eq_lit(i->at.text, "inttoptr_Word");
    if (!word && !sv_eq_lit(i->at.text, "inttoptr_RawPointer")) return NULL;
    i = i->operands[0]->def;
    if (!i || i->op != IR_BUILTIN_OP || i->operand_count != 2 ||
        !sv_eq_lit(i->at.text, word ? "and_Word" : "and_Int64") ||
        !parse_i64_lit(i->operands[1], &n) || n != INT64_C(0x0ffffffffffffff8)) return NULL;
    return i->operands[0];
}

static IrValue *update_base_bits(const IrValue *addr, int64_t offset) {
    const IrInst *i = addr->def;
    if (!i || i->op != IR_POINTER_TO_ADDRESS_OP) return NULL;
    i = i->operands[0]->def;
    int64_t n;
    if (!i || i->op != IR_INDEX_RAW_POINTER_OP || !parse_i64_lit(i->operands[1], &n) ||
        n != offset) return NULL;
    return update_object_bits(i->operands[0]);
}

static UpdateBuffer *update_base(UpdatePath *p, const IrValue *addr, int64_t offset) {
    IrValue *bits = update_base_bits(addr, offset);
    return bits ? p->bits[bits->id] : NULL;
}

static bool update_access(UpdatePath *p, IrFunc *f, IrInst *i) {
    bool write = i->op == IR_STORE_OP;
    if (!(i->at.flags & IR_F_TRIVIAL)) return false;
    IrValue *addr = i->operands[write ? 1 : 0];
    if (!write && lp_bridge_bits_slot(addr))
        return (p->bits[i->results[0]->id] = update_buffer(p, f, i->results[0])) != NULL;
    UpdateBuffer *buf = update_base(p, addr, 16);
    if (buf && !write && buf->native && is_builtin_ty(addr->ty, "Int64")) {
        p->counts[i->results[0]->id] = buf;
        return true;
    }
    if (!addr->def || addr->def->op != IR_INDEX_ADDR_OP) return false;
    buf = update_base(p, addr->def->operands[0], 32);
    if (!buf || !buf->native || addr->ty != buf->elem) return false;
    if (!write) return true;
    /* Never classify a write by the constant base offset alone. An
     * unchecked negative index could overwrite a header or a count. */
    if (!buf->unique) return false;
    for (uint32_t k = 0; k < p->nchecked; ++k)
        if (p->checked[k].buf == buf && p->checked[k].idx == addr->def->operands[1]) return true;
    return false;
}

static bool update_inst(UpdatePath *p, IrFunc *f, IrInst *i) {
    for (uint32_t k = 0; k < i->result_count; ++k)
        if (i->results[k]->own == IR_OWNED) return false;
    switch (i->op) {
    case IR_LOAD_OP: case IR_STORE_OP:
        return update_access(p, f, i);
    case IR_COND_FAIL_OP: {
        IrInst *cmp = i->operands[0]->def;
        if (cmp && cmp->op == IR_BUILTIN_OP && sv_eq_lit(cmp->at.text, "cmp_uge_Int64") &&
            p->nchecked < 32 && p->counts[cmp->operands[1]->id]) {
            p->checked[p->nchecked].buf = p->counts[cmp->operands[1]->id];
            p->checked[p->nchecked++].idx = cmp->operands[0];
        }
        return true;
    }
    case IR_BUILTIN_OP:
        if (sv_eq_lit(i->at.text, "castBitPatternFromBridgeObject"))
            return (p->bits[i->results[0]->id] = update_buffer(p, f, i->results[0])) != NULL;
        return is_pure_nontrapping_builtin(i);
    case IR_BEGIN_ACCESS_OP:
        return !(i->at.flags & IR_F_DYNAMIC);
    case IR_INTEGER_LITERAL_OP: case IR_FLOAT_LITERAL_OP:
    case IR_DEBUG_VALUE_OP: case IR_FIX_LIFETIME_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP: case IR_STRUCT_EXTRACT_OP: case IR_STRUCT_OP:
    case IR_TUPLE_OP: case IR_TUPLE_EXTRACT_OP: case IR_INDEX_ADDR_OP:
    case IR_INDEX_RAW_POINTER_OP: case IR_POINTER_TO_ADDRESS_OP: case IR_ADDRESS_TO_POINTER_OP:
    case IR_FUNCTION_REF_OP: case IR_ALLOC_STACK_OP: case IR_DEALLOC_STACK_OP:
    case IR_END_ACCESS_OP: case IR_LOAD_BORROW_OP: case IR_END_BORROW_OP:
        return true;
    default:
        return false;
    }
}

/* A folded native-storage test leaves a single uniqueness branch. Match
 * its address or the exact masked pointer, never just its result type. */
static IrInst *update_unique_test(IrInst *t) {
    if (t->op != IR_COND_BR_OP || t->operand_count != 1 || t->operands[0]->uses != 1)
        return NULL;
    IrInst *i = t->operands[0]->def;
    if (!i || i != t->prev || i->result_count != 1) return NULL;
    if (i->op == IR_IS_UNIQUE_OP && i->operand_count == 1) return i;
    return i->operand_count == 2 && !(i->at.flags & IR_F_AWAIT) &&
           lp_is_dom_uniq_safe_call(i, false) ? i : NULL;
}

static IrValue *update_unique_bits(IrInst *test, IrInst *before) {
    if (test->op == IR_APPLY_OP) return update_object_bits(test->operands[1]);
    for (IrInst *i = before->prev; i; i = i->prev)
        if (i->op == IR_LOAD_OP && lp_bridge_bits_slot(i->operands[0]) == test->operands[0])
            return i->results[0];
    return NULL;
}

static bool update_plan(IrFunc *f, NatLoop *l, UpdatePath *p) {
    IrBlock *bb = l->header;
    for (;;) {
        if (!is_in_loop(l, bb) || p->nblocks >= 47) return false;
        for (uint32_t k = 0; k < p->nblocks; ++k)
            if (p->blocks[k] == bb) return false;
        p->blocks[p->nblocks++] = bb;
        for (uint32_t k = 0; k < bb->params.count; ++k)
            if (bb->params.items[k]->own != IR_NONE || bb->params.items[k]->is_addr) return false;
        IrInst *t = bb->last;
        IrInst *test = update_unique_test(t);
        for (IrInst *i = bb->first; i != t; i = i->next)
            if (i != test && !update_inst(p, f, i)) return false;
        if (t->op == IR_BR_OP) {
            bb = t->at.succs[0].block;
            continue;
        }
        if (t->op != IR_COND_BR_OP) return false;
        IrBlock *yes = t->at.succs[0].block, *no = t->at.succs[1].block;
        if (!test && ((yes == l->header && !is_in_loop(l, no)) ||
                      (no == l->header && !is_in_loop(l, yes)))) break;
        if (t->operand_count != 1 || !is_in_loop(l, yes) || !is_in_loop(l, no)) return false;
        if (test) {
            IrValue *raw = update_unique_bits(test, test);
            UpdateBuffer *buf = raw ? p->bits[raw->id] : NULL;
            if (!buf || yes == no) return false;
            buf->unique = true;
            bb = yes;
            continue;
        }
        const IrValue *bits;
        if (!is_nonnative_or_cond(t->operands[0], &bits)) return false;
        UpdateBuffer *buf = p->bits[bits->id];
        if (!buf) return false;
        buf->native = true;
        IrValue *raw;
        IrBlock *fast;
        if (!match_is_unique_mid_bb(no, yes, bits, &raw, &fast, 0)) {
            bb = no;
            continue;
        }
        if (no->params.count || no->last->operands[0]->uses != 1 ||
            (raw && (bits->def->op != IR_LOAD_OP ||
                     lp_bridge_bits_slot(bits->def->operands[0]) != raw))) return false;
        for (IrInst *i = no->first; i != no->last; i = i->next)
            if (i != no->last->operands[0]->def && !update_inst(p, f, i)) return false;
        p->blocks[p->nblocks++] = no;
        buf->unique = true;
        bb = fast;
    }
    if (p->nbufs < 2) return false;
    for (uint32_t k = 0; k < p->nbufs; ++k)
        if (!p->buffers[k].unique) return false;
    /* All live-outs must be explicit branch arguments. */
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        IrBlock *other = f->blocks.items[k];
        if (is_in_loop(l, other)) continue;
        for (IrInst *i = other->first; i; i = i->next)
            for (uint32_t j = 0; j < i->operand_count; ++j)
                if (is_in_loop(l, def_block(i->operands[j]))) return false;
    }
    return true;
}

static IrValue *update_guard(IrB *b, UpdateBuffer *buf, IrBlock *slow) {
    const Ty *i64 = ty_builtin(b->m->cx, "Int64"), *i1 = ty_builtin(b->m->cx, "Int1");
    IrValue *raw = buf->root;
    for (uint32_t n = buf->depth; n; --n) raw = irb_field(b, raw, buf->fields[n - 1]);
    IrValue *rp = irb_inst(b, IR_ADDRESS_TO_POINTER_OP, &raw, 1, NULL, NULL, 0)->results[0];
    IrValue *bits = irb_load(b, irb_cast(b, IR_POINTER_TO_ADDRESS_OP, rp, i64), IR_F_TRIVIAL);
    IrValue *zero = irb_int(b, i64, 0);
    IrValue *mask = irb_int(b, i64, INT64_C(-4611686018427387903));
    IrValue *flags = emit_bi(b, NULL, "and_Int64", i64, (IrValue *[]){bits, mask}, 2);
    IrValue *tag = emit_bi(b, NULL, "cmp_ne_Int64", i1, (IrValue *[]){flags, zero}, 2);
    IrValue *nil = emit_bi(b, NULL, "cmp_eq_Int64", i1, (IrValue *[]){bits, zero}, 2);
    IrValue *bad = emit_bi(b, NULL, "or_Int1", i1, (IrValue *[]){tag, nil}, 2);
    IrBlock *check = irb_block(b), *next = irb_block(b);
    irb_cond_br(b, bad, slow, check);
    irb_at(b, check);
    IrValue *unique = irb_inst(b, IR_IS_UNIQUE_OP, &raw, 1, NULL, NULL, 0)->results[0];
    irb_cond_br(b, unique, next, slow);
    irb_at(b, next);
    IrValue *pm = irb_int(b, i64, INT64_C(0x0ffffffffffffff8));
    IrValue *ptr = emit_bi(b, NULL, "and_Int64", i64, (IrValue *[]){bits, pm}, 2);
    IrValue *base = emit_bi(b, NULL, "inttoptr_RawPointer", rp->ty, &ptr, 1);
    IrValue *off = irb_int(b, i64, 16);
    IrValue *a = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){base, off}, 2,
                          NULL, NULL, 0)->results[0];
    buf->count = irb_load(b, irb_cast(b, IR_POINTER_TO_ADDRESS_OP, a, i64), IR_F_TRIVIAL);
    buf->bits = bits;
    return base;
}

static bool version_multi_update(IrModule *m, IrFunc *f, NatLoop *l, Arena *arena) {
    if (!m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED ||
        keep_debug_scopes(m) || !f->sig || f->sig->async ||
        f->sig->coro != IR_CORO_NONE || !l->preheader || l->latches.count != 1 ||
        l->blocks.count < 6 || l->inst_count > 512 || f->block_count + 12 >= LP_MAX_BLOCKS)
        return false;
    uint32_t guards = 0;
    for (uint32_t k = 0; k < l->blocks.count; ++k) {
        IrInst *t = l->blocks.items[k]->last;
        if (t->op == IR_COND_BR_OP &&
            (is_nonnative_or_cond(t->operands[0], NULL) || update_unique_test(t))) ++guards;
    }
    if (guards < 2) return false;
    uint32_t vc = f->value_count, bc = f->block_count;
    UpdatePath p = {.loop = l, .bits = ONE_NEW_N(arena, UpdateBuffer *, vc),
                    .counts = ONE_NEW_N(arena, UpdateBuffer *, vc)};
    if (!update_plan(f, l, &p)) return false;
    IrBlock *head = l->header;
    IrB b = {.m = m, .f = f, .loc = head->first->loc, .implicit = true};
    IrBlock *dispatch = irb_block(&b), *slow = irb_block(&b), *fast = irb_block(&b);
    IrBlock **blocks = ONE_NEW_N(arena, IrBlock *, bc);
    IrValue **map = ONE_NEW_N(arena, IrValue *, vc);
    blocks[head->id] = fast;
    for (uint32_t k = 0; k < head->params.count; ++k) {
        IrValue *v = head->params.items[k];
        irb_param(&b, dispatch, v->ty, false, IR_NONE);
        map[v->id] = irb_param(&b, fast, v->ty, false, IR_NONE);
    }
    irb_at(&b, slow);
    irb_br(&b, head, dispatch->params.items, dispatch->params.count);
    irb_at(&b, dispatch);
    for (uint32_t k = 0; k < p.nbufs; ++k) update_guard(&b, &p.buffers[k], slow);
    irb_br(&b, fast, dispatch->params.items, dispatch->params.count);
    irb_at(&b, fast);
    for (uint32_t k = 0; k < p.nblocks; ++k) {
        IrBlock *bb = p.blocks[k];
        for (IrInst *i = bb->first; i != bb->last; i = i->next) {
            if (i->op == IR_IS_UNIQUE_OP || i->op == IR_APPLY_OP) continue;
            if (i->result_count == 1) {
                uint32_t id = i->results[0]->id;
                if (p.bits[id]) { map[id] = p.bits[id]->bits; continue; }
                if (p.counts[id]) { map[id] = p.counts[id]->count; continue; }
            }
            clone_inst(&b, NULL, i, map, vc, NULL, 0, arena, map);
        }
        IrInst *t = bb->last;
        if (k + 1 == p.nblocks) {
            clone_inst(&b, NULL, t, map, vc, blocks, bc, arena, NULL);
            /* Recheck on the next iteration after any fallback. A shared
             * buffer may have acquired private storage in the meantime. */
            for (uint32_t j = 0; j < 2; ++j)
                if (t->at.succs[j].block == head) t->at.succs[j].block = dispatch;
        } else if (t->op == IR_BR_OP) {
            for (uint32_t j = 0; j < t->operand_count; ++j) {
                IrValue *v = t->operands[j];
                map[p.blocks[k + 1]->params.items[j]->id] = map[v->id] ? map[v->id] : v;
            }
        }
    }
    l->preheader->last->at.succs[0].block = dispatch;
    ir_preds(f);
    return true;
}

/* Recognize adjacent scaled updates after pointer strength reduction.
 * Each update reads its two inputs after the previous store. The second
 * destination is the first source, so a packed implementation must read
 * the old elements in the same order when the windows overlap. */
typedef struct {
    IrValue *dst, *src, *scale;
    char op, side;
} ScaledUpdate;

static bool update_bi(const IrInst *i, const char *name) {
    return i && i->op == IR_BUILTIN_OP && sv_eq_lit(i->at.text, name);
}

static IrInst *update_read(IrFunc *f, IrValue *v, const Ty *lane, unsigned width) {
    if (!v || v->ty != lane) return NULL;
    IrInst *d = v->def;
    if (d && d->op == IR_STRUCT_EXTRACT_OP) {
        const Ty *ty = d->operands[0]->ty;
        const TlInfo *info = tl_info(f->module->cx, ty, f->generics);
        const Dcl *field = NULL;
        uint32_t offset;
        if (!info || !info->fixed || !info->is.trivial || info->is.address_only || info->addressable ||
            info->size != width || info->stride != width ||
            !is_single_field_trivial_struct(f->module->cx, ty, &field) || field != d->at.decl ||
            !tl_field_offset(f->module->cx, ty, field, 0, f->generics, &offset) || offset) return NULL;
        d = d->operands[0]->def;
    }
    if (!d || d->op != IR_LOAD_OP || !(d->at.flags & IR_F_TRIVIAL)) return NULL;
    IrInst *addr = d->operands[0]->def;
    return addr && addr->op == IR_POINTER_TO_ADDRESS_OP ? d : NULL;
}

static bool scaled_update(IrFunc *f, IrBlock *h, IrInst *store, IrInst *loads[2], ScaledUpdate *u) {
    IrValue *out = store->operands[0];
    if (!(store->at.flags & IR_F_TRIVIAL)) return false;
    if (out->def && out->def->op == IR_STRUCT_OP && out->def->operand_count == 1) out = out->def->operands[0];
    const Ty *lane = out->ty;
    unsigned width = is_builtin_ty(lane, "FPIEEE64") ? 8 : is_builtin_ty(lane, "FPIEEE32") ? 4 : 0;
    IrInst *add = out->def;
    if (!width || !add || add->operand_count != 2 || out->is_addr) return false;
    if (update_bi(add, width == 8 ? "fadd_FPIEEE64" : "fadd_FPIEEE32")) u->op = 'a';
    else if (update_bi(add, width == 8 ? "fsub_FPIEEE64" : "fsub_FPIEEE32")) u->op = 's';
    else return false;
    IrInst *mul = add->operands[1]->def;
    if (!update_bi(mul, width == 8 ? "fmul_FPIEEE64" : "fmul_FPIEEE32") || mul->operand_count != 2)
        return false;
    IrInst *dst = update_read(f, add->operands[0], lane, width);
    if (!dst || dst->operands[0] != store->operands[1]) return false;
    for (unsigned k = 0; k < 2; ++k) {
        IrValue *scale = mul->operands[k];
        if (scale->ty != lane || scale->is_addr || scale->own != IR_NONE ||
            def_block(scale) == h || def_block(scale) == store->block) continue;
        IrInst *src = update_read(f, mul->operands[1-k], lane, width);
        if (!src || !((loads[0] == src && loads[1] == dst) || (loads[1] == src && loads[0] == dst)))
            continue;
        u->dst = dst->operands[0]->def->operands[0];
        u->src = src->operands[0]->def->operands[0];
        u->scale = scale;
        u->side = k == 0 ? 'l' : 'r';
        return true;
    }
    return false;
}

static bool version_scaled_pair(IrModule *m, IrFunc *f, IrBlock *h) {
    if (h->params.count != 4 || h->preds.count != 2 || !h->last || h->last->op != IR_COND_BR_OP ||
        h->last->operand_count != 1 || h->last->at.number != IR_OPEN || h->first->next != h->last ||
        !update_bi(h->first, "cmp_slt_Int64") || h->first->operands[0] != h->params.items[0] ||
        h->last->operands[0]->def != h->first || f->block_count + 2 >= LP_MAX_BLOCKS) return false;
    IrValue *iv = h->params.items[0], *limit = h->first->operands[1];
    IrBlock *body = h->last->at.succs[0].block, *exit = h->last->at.succs[1].block;
    if (body == exit || body == h || exit == h || body->params.count || body->preds.count != 1 ||
        !is_builtin_ty(iv->ty, "Int64") || iv->is_addr || iv->own != IR_NONE ||
        def_block(limit) == h || def_block(limit) == body) return false;
    IrBlock *pre = h->preds.items[h->preds.items[0] == body];
    IrInst *entry = pre->last, *back = body->last;
    if (!entry || (entry->op != IR_BR_OP && entry->op != IR_COND_BR_OP) ||
        entry->at.succs[0].block != h || entry->at.succs[0].count != 4 ||
        (entry->op == IR_COND_BR_OP && entry->at.succs[1].block == h) ||
        !back || back->op != IR_BR_OP || back->at.succs[0].block != h || back->operand_count != 4)
        return false;
    int64_t seed, step;
    IrInst *inc = back->operands[0]->def;
    if (!parse_i64_lit(entry->operands[entry->at.succs[0].first], &seed) || seed ||
        !update_bi(inc, "add_Int64") || inc->operands[0] != iv ||
        !parse_i64_lit(inc->operands[1], &step) || step != 1) return false;

    ScaledUpdate ops[2] = {0};
    IrInst *loads[2];
    IrValue *counts[3];
    unsigned stores = 0, reads = 0, checks = 0;
    for (IrInst *i = body->first; i != back; i = i->next) {
        if (i->result_count > 1 || (i->result_count && i->results[0]->own != IR_NONE)) return false;
        switch (i->op) {
        case IR_LOAD_OP:
            if (reads == 2) return false;
            loads[reads++] = i;
            break;
        case IR_STORE_OP:
            if (stores == 2 || reads != 2 || !scaled_update(f, h, i, loads, &ops[stores])) return false;
            ++stores;
            reads = 0;
            break;
        case IR_COND_FAIL_OP: {
            IrInst *bad = i->operands[0]->def;
            if (checks == 3 || !update_bi(bad, "cmp_uge_Int64") || bad->operands[0] != iv) return false;
            IrValue *n = bad->operands[1];
            if (def_block(n) == h || def_block(n) == body) return false;
            counts[checks++] = n;
            break;
        }
        case IR_BUILTIN_OP:
            switch (ir_find_builtin(i->at.text)) {
            case IR_BI_ADD: case IR_BI_SADD_O: case IR_BI_CMP:
            case IR_BI_FADD: case IR_BI_FSUB: case IR_BI_FMUL: break;
            default: return false;
            }
            break;
        case IR_INTEGER_LITERAL_OP: case IR_STRUCT_OP: case IR_STRUCT_EXTRACT_OP:
        case IR_POINTER_TO_ADDRESS_OP: case IR_INDEX_RAW_POINTER_OP: break;
        default: return false;
        }
    }
    if (reads || stores != 2 || ops[0].src != ops[1].dst || ops[0].scale->ty != ops[1].scale->ty)
        return false;
    const Ty *lane = ops[0].scale->ty;
    unsigned width = is_builtin_ty(lane, "FPIEEE64") ? 8 : 4;
    IrValue *streams[] = {ops[0].dst, ops[1].dst, ops[1].src};
    for (unsigned p = 1; p <= 3; ++p) {
        IrValue *v = h->params.items[p];
        IrInst *next = back->operands[p]->def;
        int64_t stride;
        if (!is_builtin_ty(v->ty, "RawPointer") || v->is_addr || v->own != IR_NONE ||
            !next || next->op != IR_INDEX_RAW_POINTER_OP ||
            next->operands[0] != v || !parse_i64_lit(next->operands[1], &stride) || stride != width ||
            (v != streams[0] && v != streams[1] && v != streams[2])) return false;
    }
    for (uint32_t j = 0; j < f->blocks.count; ++j) {
        IrBlock *bb = f->blocks.items[j];
        if (bb == h || bb == body) continue;
        for (IrInst *i = bb->first; i; i = i->next)
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                IrBlock *d = def_block(i->operands[k]);
                if (d == h || d == body) return false;
            }
    }

    /* Only bypass checks when every subscript in the original loop is
     * valid. On failure the original path preserves even partial writes. */
    IrB b = {.m = m, .f = f, .loc = entry->loc, .implicit = true};
    IrBlock *guard = irb_block(&b), *fast = irb_block(&b);
    IrValue *args[5];
    for (unsigned k = 0; k < 4; ++k)
        args[k + 1] = irb_param(&b, guard, h->params.items[k]->ty, false, IR_NONE);
    irb_at(&b, guard);
    const Ty *bit = h->first->results[0]->ty;
    IrValue *min = irb_int(&b, iv->ty, 16 / width);
    args[0] = emit_bi(&b, NULL, "cmp_sge_Int64", bit, (IrValue *[]){limit, min}, 2);
    for (unsigned k = 0; k < checks; ++k) {
        IrValue *ok = emit_bi(&b, NULL, "cmp_ule_Int64", bit, (IrValue *[]){limit, counts[k]}, 2);
        args[0] = emit_bi(&b, NULL, "and_Int1", bit, (IrValue *[]){args[0], ok}, 2);
    }
    IrSucc edges[] = {{fast, 1, 0}, {h, 1, 4}};
    irb_inst(&b, IR_COND_BR_OP, args, 5, &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    irb_at(&b, fast);
    const Ty *pair = ty_tuple(m->cx, (TyElem[]){{.type = lane}, {.type = lane}}, 2);
    IrValue *scales = irb_tuple(&b, pair, (IrValue *[]){ops[0].scale, ops[1].scale}, 2);
    const char *name = one_printf(m->cx->arena, "rapid_fp_affine_map_pair_%c%c%c%c_FPIEEE%u",
                                  ops[0].op, ops[0].side, ops[1].op, ops[1].side, width * 8);
    IrValue *inputs[] = {args[1 + streams[0]->index], args[1 + streams[1]->index],
                         args[1 + streams[2]->index], limit, scales};
    irb_builtin(&b, name, NULL, NULL, inputs, 5);
    irb_br(&b, exit, NULL, 0);
    entry->at.succs[0].block = guard;
    return true;
}

/* Evaluate the shift/mask tree at a single iteration, including masks
 * formed by extending a comparison. Limit work even on shared DAGs. */
static IvFact chunk_constant(IrValue *v, IrValue *iv, unsigned k, unsigned *fuel) {
    if (!*fuel) return (IvFact){0};
    --*fuel;
    if (v == iv) return iv_number(k);
    unsigned width;
    if (!builtin_int_bits(v->ty, &width)) return (IvFact){0};
    uint64_t mask = bit_mask_for_width(width);
    int64_t n;
    if (parse_i64_lit(v, &n)) return iv_number((uint64_t)n & mask);
    IrInst *i = v->def;
    if (!i || i->op != IR_BUILTIN_OP || !i->operand_count) return (IvFact){0};
    IrBuiltin op = ir_find_builtin(i->at.text);
    IvFact x = chunk_constant(i->operands[0], iv, k, fuel);
    if (i->operand_count == 1 && x.known) {
        if (op == IR_BI_TRUNC || op == IR_BI_TRUNC_OR || op == IR_BI_ZEXT) return iv_number(x.n & mask);
        if (op == IR_BI_SEXT && builtin_int_bits(i->operands[0]->ty, &width))
            return iv_number((uint64_t)sign_extend_bits(x.n, width) & mask);
    }
    if (i->operand_count != 2) return (IvFact){0};
    IvFact y = chunk_constant(i->operands[1], iv, k, fuel);
    if (op == IR_BI_AND && ((x.known && !x.n) || (y.known && !y.n))) return iv_number(0);
    if (!x.known || !y.known) return (IvFact){0};
    if (op == IR_BI_SHL && y.n < width) return iv_number((x.n << y.n) & mask);
    if (op == IR_BI_MUL) return iv_number((x.n * y.n) & mask);
    if (op == IR_BI_SUB) return iv_number((x.n - y.n) & mask);
    return iv_binary(i, x, y);
}

/* Each narrow operand must be exactly its own adjacent slice of one
 * invariant word. In particular, a reversed, repeated or missing slice
 * cannot be combined into a word operation. */
static IrValue *chunk_source(IrValue *part, IrValue *iv, uint32_t trips) {
    uint32_t width, bits;
    if (!builtin_int_bits(part->ty, &width) || width < 8 || !part->def ||
        part->def->op != IR_BUILTIN_OP) return NULL;
    IrBuiltin narrow = ir_find_builtin(part->def->at.text);
    if (narrow != IR_BI_TRUNC && narrow != IR_BI_TRUNC_OR) return NULL;
    IrValue *word = part->def->operands[0];
    if (!builtin_int_bits(word->ty, &bits) || bits != trips * width) return NULL;
    IrValue *source = NULL;
    for (uint32_t k = 0; k < trips; ++k) {
        IrValue *v = word;
        unsigned fuel = 96;
        for (;;) {
            IrInst *op = v->def;
            if (!op || op->op != IR_BUILTIN_OP || op->operand_count != 2) return NULL;
            IrBuiltin id = ir_find_builtin(op->at.text);
            if (id == IR_BI_LSHR || id == IR_BI_ASHR) {
                IvFact amount = chunk_constant(op->operands[1], iv, k, &fuel);
                if (!amount.known || amount.n != width * k || (source && source != op->operands[0]))
                    return NULL;
                source = op->operands[0];
                break;
            }
            if (id != IR_BI_OR && id != IR_BI_XOR && id != IR_BI_AND) return NULL;
            uint64_t identity = id == IR_BI_AND ? bit_mask_for_width(bits) : 0;
            IvFact right = chunk_constant(op->operands[1], iv, k, &fuel);
            if (right.known && right.n == identity) v = op->operands[0];
            else {
                IvFact left = chunk_constant(op->operands[0], iv, k, &fuel);
                if (!left.known || left.n != identity) return NULL;
                v = op->operands[1];
            }
        }
    }
    return source;
}

typedef struct {
    UpdateBuffer buffer;
    IrValue *iv, *index, *limit, *count, *cursor, *carried, *addr, *word, *step;
    IrInst *advance, *next, *overflow, *read, *limit_bits, *limit_root;
    IrBlock *head, *test, *gate, *mid, *fast, *slow, *back, *wide;
    IrBuiltin op;
    unsigned trips, carry;
    bool packed;
} WordUpdate;

static IrValue *static_root(IrValue *a) {
    while (a->def && a->def->op == IR_BEGIN_ACCESS_OP && !(a->def->at.flags & IR_F_DYNAMIC))
        a = a->def->operands[0];
    return a;
}

static IrInst *scalar_load(IrValue *v) {
    IrInst *i = v->def;
    if (i && i->op == IR_STRUCT_EXTRACT_OP &&
        is_single_field_trivial_struct(i->block->func->module->cx, i->operands[0]->ty, NULL))
        i = i->operands[0]->def;
    return i && i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL) ? i : NULL;
}

static bool plus_one(IrInst *add, IrValue *v) {
    int64_t n;
    return update_bi(add, "add_Int64") && add->operands[0] == v &&
           parse_i64_lit(add->operands[1], &n) && n == 1;
}

/* A bound can be invariant in its own right, or a read of a stored
 * header field of the very same buffer. Only the tail elements change. */
static bool stable_update_limit(NatLoop *l, WordUpdate *u, UpdateBuffer *buf) {
    IrValue *limit = u->limit;
    if (is_val_invariant(l, limit)) return true;
    IrInst *read = scalar_load(limit);
    if (!read || read->block != l->header) return false;
    IrValue *v = static_root(read->operands[0]);
    IrValue *bits = update_base_bits(v, 16);
    if (bits) {
        if (!update_bi(bits->def, "castBitPatternFromBridgeObject") ||
            bits->def->operand_count != 1) return false;
        u->limit_bits = bits->def;
        v = bits->def->operands[0];
    } else {
        while (v->def && v->def->op == IR_STRUCT_ELEMENT_ADDR_OP)
            v = static_root(v->def->operands[0]);
        if (!v->def || v->def->op != IR_REF_ELEMENT_ADDR_OP || !v->def->at.decl) return false;
        const Dcl *field = v->def->at.decl, *owner = field->parent;
        if (!owner || owner->kind != DCL_CLASS || owner->parent != ty_decl(buf->root->ty)->parent ||
            !sv_eq_lit(owner->name, "__ContiguousArrayStorageBase") ||
            !sv_eq_lit(field->name, "countAndCapacity")) return false;
        IrInst *cast = v->def->operands[0]->def;
        if (!cast || cast->op != IR_UNCHECKED_REF_CAST_OP) return false;
        v = cast->operands[0];
    }
    for (unsigned i = 0; i < buf->depth; ++i) {
        if (!v->def || v->def->op != IR_STRUCT_EXTRACT_OP || v->def->at.decl != buf->fields[i])
            return false;
        v = v->def->operands[0];
    }
    if (!v->def || (v->def->op != IR_LOAD_BORROW_OP &&
        !(v->def->op == IR_LOAD_OP && (v->def->at.flags & IR_F_TRIVIAL))) ||
        static_root(v->def->operands[0]) != buf->root) return false;
    u->limit_root = v->def;
    return true;
}

static bool word_op(WordUpdate *u, const IrInst *op) {
    if (!op || op->op != IR_BUILTIN_OP || op->operand_count != 2 || op->result_count != 1) return false;
    u->op = ir_find_builtin(op->at.text);
    return u->op == IR_BI_AND || u->op == IR_BI_OR || u->op == IR_BI_XOR;
}

static bool word_delta(const WordUpdate *u, const IrValue *step) {
    int64_t n;
    return u->step ? step == u->step : parse_i64_lit(step, &n) && n == 1;
}

static bool match_word_store(NatLoop *l, WordUpdate *u, IrInst *store) {
    IrValue *out = store->operands[0];
    if (out->def && out->def->op == IR_STRUCT_OP && out->def->operand_count == 1)
        out = out->def->operands[0];
    IrInst *op = out->def;
    if (!word_op(u, op)) return false;
    u->addr = store->operands[1];
    for (unsigned k = 0; k < 2; ++k) {
        IrInst *load = scalar_load(op->operands[k]);
        if (!load || load->operands[0] != u->addr) continue;
        u->read = load;
        u->word = chunk_source(op->operands[1-k], u->iv, u->trips);
        break;
    }
    if (!u->word || !is_val_invariant(l, u->word) || u->read->block != u->fast ||
        u->read->prev != u->addr->def || store->next != u->fast->last) return false;
    const TlInfo *ti = tl_info(u->head->func->module->cx, u->addr->ty, u->head->func->generics);
    unsigned bits;
    if (!ti || !ti->fixed || ti->raw_layout || !builtin_int_bits(out->ty, &bits) ||
        ti->size * 8 != bits || ti->size != ti->stride) return false;
    for (IrInst *i = u->read; i != store; i = i->next) {
        if (i->result_count != 1 || i->results[0]->uses != 1 || !i->next || !i->next->operand_count ||
            (i->next->operands[0] != i->results[0] &&
             (i->next != op || op->operands[1] != i->results[0]))) return false;
    }
    return true;
}

static bool chunk_blocks(NatLoop *l, WordUpdate *u, UpdatePath *p) {
    IrBlock *head = l->header;
    IrFunc *f = head->func;
    /* An already packed loop has a second branch for whole words.
     * Both forms must return to the same latch. */
    uint32_t blocks = l->blocks.count;
    if ((u->packed ? blocks != 8 : blocks != 7 && blocks != 6) ||
        l->latches.count != 1 || l->inst_count > 200 ||
        (head->params.count != 1 && head->params.count != 2) || head->last->op != IR_COND_BR_OP)
        return false;
    if (head->params.count == 2) u->carried = head->params.items[1];
    u->head = head;
    u->back = l->latches.items[0];
    u->test = head->last->at.succs[0].block;
    if (!is_in_loop(l, u->test) || is_in_loop(l, head->last->at.succs[1].block) ||
        u->test->last->op != IR_COND_BR_OP || is_in_loop(l, u->test->last->at.succs[1].block) ||
        u->back->last->op != IR_BR_OP) return false;
    u->gate = u->test->last->at.succs[0].block;
    IrInst *t = u->gate->last;
    if (!is_in_loop(l, u->gate)) return false;
    /* Simplifying a tag check can leave a plain edge to the uniqueness
     * test until the next control-flow pass joins the two blocks. */
    if (t->op == IR_BR_OP && !t->operand_count) {
        u->mid = t->at.succs[0].block;
        if (!is_in_loop(l, u->mid)) return false;
        t = u->mid->last;
    }
    if (t->op != IR_COND_BR_OP) return false;
    const IrValue *bits;
    IrInst *direct = update_unique_test(t);
    if (direct) {
        bits = update_unique_bits(direct, u->mid ? u->gate->last : direct);
        u->fast = t->at.succs[0].block;
        u->slow = t->at.succs[1].block;
    } else {
        if (u->mid || !is_nonnative_or_cond(t->operands[0], &bits) ||
            !bits->def || bits->def->op != IR_LOAD_OP) return false;
        u->slow = t->at.succs[0].block;
        u->mid = t->at.succs[1].block;
        IrValue *raw;
        if (!match_is_unique_mid_bb(u->mid, u->slow, bits, &raw, &u->fast, u->slow->params.count) ||
            (raw && lp_bridge_bits_slot(bits->def->operands[0]) != raw)) return false;
    }
    if (!bits || !bits->def || bits->def->op != IR_LOAD_OP || bits->def->block != u->gate ||
        u->slow->params.count > (unsigned)(u->carried != NULL) ||
        (!u->packed && (u->fast->last->op != IR_BR_OP || u->fast->last->at.succs[0].block != u->back)) ||
        u->slow->last->op != IR_BR_OP || u->slow->last->at.succs[0].block != u->back)
        return false;
    IrBlock *body[] = {u->test, u->gate, u->mid, u->fast, u->slow, u->back};
    for (unsigned k = 0; k < 6; ++k) {
        IrBlock *bb = body[k];
        if (!bb) continue;
        unsigned preds = bb == u->back ? 2u + u->packed : (bb == u->slow && !direct) ? 2u : 1u;
        if (!is_in_loop(l, bb) || bb == head || (k < 4 && bb->params.count) ||
            bb->preds.count != preds) return false;
        for (unsigned j = 0; j < k; ++j) if (bb == body[j]) return false;
    }
    IrInst *range = head->last->operands[0]->def, *bound = u->test->last->operands[0]->def;
    int64_t trips;
    if (!update_bi(range, "cmp_slt_Int64") || !update_bi(bound, "cmp_slt_Int64") ||
        !parse_i64_lit(bound->operands[1], &trips) || (trips != 2 && trips != 4 && trips != 8))
        return false;
    u->trips = (unsigned)trips;
    u->iv = bound->operands[0];
    u->index = range->operands[0];
    u->limit = range->operands[1];
    u->next = lp_unwrap_int(u->back->last->operands[0])->def;
    if (u->packed) {
        if (u->mid || !direct || direct->op != IR_IS_UNIQUE_OP || !u->carried || u->back->params.count != 2 ||
            u->fast->last->op != IR_COND_BR_OP) return false;
        u->wide = u->fast->last->at.succs[0].block;
        IrInst *br = u->wide->last;
        if (!is_in_loop(l, u->wide) || u->wide->params.count || u->wide->preds.count != 1 ||
            br->op != IR_BR_OP || br->at.succs[0].block != u->back || br->operand_count != 2) return false;
        u->carry = br->operands[0] == u->carried ? 0 : 1;
        if (br->operands[u->carry] != u->carried || !parse_i64_lit(br->operands[1 - u->carry], &trips) ||
            trips != u->trips) return false;
        u->step = u->back->params.items[1 - u->carry];
    }
    if (lp_unwrap_int(u->iv) != head->params.items[0] || !update_bi(u->next, "add_Int64") ||
        u->next->operands[0] != u->iv || !word_delta(u, u->next->operands[1]) ||
        u->next->block != u->back || u->next->results[0]->uses != 1) return false;
    if (u->back->params.count != (unsigned)(u->carried != NULL) + u->packed) return false;
    if (u->carried) {
        /* The promoted cursor is passed by value on the checked edge,
         * written through at the latch, and carried back to the test. */
        IrValue *updated = u->back->last->operands[1];
        if (lp_unwrap_int(u->index) != u->carried || (!u->packed && u->fast->last->operands[0] != u->carried) ||
            updated->own != IR_NONE || updated->is_addr || !updated->def ||
            updated->def->block != u->back) return false;
        for (IrInst *i = u->back->first; i; i = i->next)
            if (i->op == IR_STORE_OP && i->operands[0] == updated) u->cursor = static_root(i->operands[1]);
        if (!u->cursor) return false;
    } else {
        IrInst *load = scalar_load(u->index);
        if (!load || load->block != head) return false;
        u->cursor = static_root(load->operands[0]);
    }
    if (u->cursor->def || u->cursor->block != f->blocks.items[0]) return false;
    uint32_t n = u->cursor->index - ir_sig_first_param(f->sig);
    if (n >= f->sig->param_count || f->sig->params[n].conv != IR_INDIRECT_INOUT) return false;
    UpdateBuffer *buf = update_buffer(p, f, (IrValue *)bits);
    if (!buf || buf->depth != 3 || !stable_update_limit(l, u, buf)) return false;
    buf->native = buf->unique = true;
    u->buffer = *buf;
    return true;
}

/* A previously packed word contributes one complete store. The record
 * check implies both bounds, a zero initial lane and natural alignment. */
static bool packed_word_store(WordUpdate *u, UpdatePath *p) {
    IrBlock *wide = u->wide;
    IrInst *cast = wide->first;
    if (!cast || cast->op != IR_POINTER_TO_ADDRESS_OP ||
        !unary_use(cast->next, IR_LOAD_OP, cast->results[0]) || !(cast->next->at.flags & IR_F_TRIVIAL))
        return false;
    IrValue *rp = cast->operands[0];
    IrInst *op = cast->next->next, *store = wide->last->prev;
    if (!word_op(u, op) || op->operands[0] != cast->next->results[0] ||
        op->next != store || store->op != IR_STORE_OP || !(store->at.flags & IR_F_TRIVIAL) ||
        store->operands[0] != op->results[0] || store->operands[1] != cast->results[0] ||
        !rp->def || rp->def->op != IR_ADDRESS_TO_POINTER_OP) return false;
    u->read = cast->next;
    u->word = op->operands[1];
    u->addr = rp->def->operands[0];
    IrInst *idx = u->addr->def;
    if (!idx || idx->op != IR_INDEX_ADDR_OP || u->addr->ty != u->buffer.elem ||
        p->checked[0].idx != idx->operands[1] || update_base(p, idx->operands[0], 32) != p->checked[0].buf)
        return false;
    unsigned bits;
    const TlInfo *elt = tl_info(wide->func->module->cx, u->addr->ty, wide->func->generics);
    if (!builtin_int_bits(u->word->ty, &bits) || !elt || !elt->fixed || elt->raw_layout ||
        elt->size != elt->stride || bits != u->trips * elt->size * 8) return false;
    IrInst *guard = u->fast->last->operands[0]->def;
    int64_t n;
    IrValue *limits[] = {u->count, u->limit};
    for (unsigned k = 0; k < 2; ++k) {
        if (!update_bi(guard, "and_Int1")) return false;
        IrInst *cmp = guard->operands[1]->def;
        if (!update_bi(cmp, "cmp_ule_Int64") || cmp->operands[1] != limits[k]) return false;
        IrInst *add = cmp->operands[0]->def;
        if (!update_bi(add, "add_Int64") || add->operands[0] != u->index ||
            !parse_i64_lit(add->operands[1], &n) || n != u->trips) return false;
        guard = guard->operands[0]->def;
    }
    if (!update_bi(guard, "cmp_eq_Int64") || !parse_i64_lit(guard->operands[1], &n) || n) return false;
    IrInst *flags = guard->operands[0]->def;
    if (!update_bi(flags, "or_Int64") || flags->operands[1] != u->iv) return false;
    IrInst *mask = flags->operands[0]->def;
    if (!update_bi(mask, "and_Int64") || !parse_i64_lit(mask->operands[1], &n) || n != bits / 8 - 1) return false;
    IrInst *ptr = mask->operands[0]->def;
    return update_bi(ptr, "ptrtoint_Int64") && ptr->operands[0] == rp;
}

/* The scalar cursor must be exclusive and independent of the buffer.
 * A private index argument may convey its current value to the subscript.
 * No other writes, traps or calls may be skipped on the native path. */
static bool match_word_update(NatLoop *l, WordUpdate *u, Arena *arena) {
    UpdatePath p = {0};
    if (!chunk_blocks(l, u, &p)) return false;
    IrFunc *f = u->head->func;
    p.bits = ONE_NEW_N(arena, UpdateBuffer *, f->value_count);
    p.counts = ONE_NEW_N(arena, UpdateBuffer *, f->value_count);
    IrInst *temp = NULL, *cursor = NULL, *store = NULL, *checked = NULL;
    IrInst *limit = scalar_load(u->limit);
    IrBlock *path[] = {u->head, u->test, u->gate, u->mid, u->fast, u->back};
    for (unsigned k = 0; k < 6; ++k) {
        IrBlock *bb = path[k];
        if (!bb) continue;
        for (IrInst *i = bb->first; i != bb->last; i = i->next) {
            if (i == u->limit_bits || i == u->limit_root) continue;
            if (bb == (u->mid ? u->mid : u->gate) && i == bb->last->operands[0]->def) continue;
            if (i->op == IR_REF_ELEMENT_ADDR_OP || i->op == IR_UNCHECKED_REF_CAST_OP ||
                i->op == IR_WITNESS_METHOD_OP) {
                if (i->result_count != 1 || i->results[0]->own == IR_OWNED) return false;
                continue;
            }
            if (i->op == IR_STORE_OP && bb != u->fast) {
                if (!(i->at.flags & IR_F_TRIVIAL)) return false;
                IrValue *a = i->operands[1];
                if (bb == u->gate && a->def && a->def->block == bb && a->def->op == IR_ALLOC_STACK_OP && !temp) {
                    IrInst *src = scalar_load(i->operands[0]);
                    if (u->carried ? i->operands[0] != u->carried :
                        (!src || !is_in_loop(l, src->block) || static_root(src->operands[0]) != u->cursor))
                        return false;
                    temp = i;
                } else if (bb == u->back && static_root(a) == u->cursor && !cursor) cursor = i;
                else return false;
                continue;
            }
            if (i->op == IR_LOAD_OP) {
                if (!(i->at.flags & IR_F_TRIVIAL)) return false;
                IrValue *a = i->operands[0];
                if (i == limit || static_root(a) == u->cursor || (temp && a == temp->operands[1])) continue;
            }
            if (i->op == IR_COND_FAIL_OP) {
                IrInst *cmp = i->operands[0]->def;
                int64_t value;
                if (parse_i64_lit(i->operands[0], &value) && !value) continue;
                if (bb == u->back && !checked && cmp && cmp->op == IR_TUPLE_EXTRACT_OP &&
                    cmp->at.index == 1) { checked = cmp; continue; }
                if (bb != u->fast || u->count || !update_bi(cmp, "cmp_uge_Int64")) return false;
                u->count = cmp->operands[1];
            }
            if (i->op == IR_STORE_OP) {
                if (store) return false;
                store = i;
            }
            if (!update_inst(&p, f, i)) return false;
        }
    }
    if (!cursor || !u->count || p.nbufs != 1 || p.nchecked != 1) return false;
    if (u->packed) {
        if (store || !packed_word_store(u, &p)) return false;
    } else if (!store || !match_word_store(l, u, store)) return false;
    IrValue *subscript = u->addr->def->operands[1];
    if (!u->carried || lp_unwrap_int(subscript) != u->carried) {
        IrInst *index = scalar_load(subscript);
        if (!index || !is_in_loop(l, index->block)) return false;
        if ((!temp || index->operands[0] != temp->operands[1]) &&
            (u->carried || static_root(index->operands[0]) != u->cursor)) return false;
    }
    u->advance = lp_unwrap_int(cursor->operands[0])->def;
    if (!update_bi(u->advance, "add_Int64") || u->advance->block != u->back ||
        !word_delta(u, u->advance->operands[1])) return false;
    IrValue *current = u->advance->operands[0];
    if (u->carried) {
        if (lp_unwrap_int(current) != u->back->params.items[u->carry] ||
            cursor->operands[0] != u->back->last->operands[1]) return false;
    } else {
        IrInst *load = scalar_load(current);
        if (!load || !is_in_loop(l, load->block) || static_root(load->operands[0]) != u->cursor) return false;
    }
    if (checked) {
        u->overflow = checked->operands[0]->def;
        if (!update_bi(u->overflow, "sadd_with_overflow_Int64") ||
            u->overflow->block != u->back || u->overflow->operands[0] != current ||
            !word_delta(u, u->overflow->operands[1]) ||
            u->overflow->results[0]->uses != 1) return false;
    }
    return true;
}

/* A run of updates may consume consecutive words of one value. Require
 * the exact representation before reading that value as packed lanes. */
static IrValue *word_record(IrFunc *f, WordUpdate *u, unsigned index, unsigned width) {
    IrInst *i = u->word->def;
    if (i && i->op == IR_STRUCT_EXTRACT_OP) {
        if (!vector_record_layout(f->module->cx, f->generics, i->operands[0]->ty,
                                  i->at.decl, width)) return NULL;
        i = i->operands[0]->def;
    }
    if (!i || i->op != IR_TUPLE_EXTRACT_OP || i->at.index != index) return NULL;
    IrValue *v = i->operands[0];
    if (!ty_is(v->ty, TY_TUPLE) || v->own != IR_NONE || v->is_addr || def_block(v) != f->blocks.items[0])
        return NULL;
    const TlInfo *t = tl_info(f->module->cx, v->ty, f->generics);
    uint32_t off, n = v->ty->as.tuple.count;
    if (!t || !t->fixed || !t->is.known || !t->is.trivial || t->is.address_only ||
        t->addressable || t->raw_layout || n < 2 || n > 64 || t->size != n * width ||
        t->size != t->stride || t->size % 16 || t->size > 128 ||
        !tl_field_offset(f->module->cx, v->ty, NULL, index, f->generics, &off) ||
        off != index * width) return NULL;
    return v;
}

/* Account for the accesses between two updates. The only data flowing
 * into the next loop is a fresh read of the same exclusive cursor. */
static bool word_link(WordUpdate *u, IrBlock *pre, IrBlock *exit, IrValue **cursor) {
    IrInst *i = exit->first;
    if (!i || i->op != IR_END_ACCESS_OP || !i->operands[0]->def || i->operands[0]->def->block != pre ||
        !static_access_of(i->operands[0]->def, u->cursor, IR_ACCESS_MODIFY)) return false;
    IrValue *pos = i->operands[0];
    i = i->next;
    if (!i || i->op != IR_END_ACCESS_OP || !i->operands[0]->def || i->operands[0]->def->block != pre ||
        !static_access_of(i->operands[0]->def, u->buffer.root, IR_ACCESS_MODIFY)) return false;
    IrValue *array = i->operands[0];
    bool first = pre == pre->func->blocks.items[0];
    for (IrInst *p = pre->first; p != pre->last; p = p->next) {
        if (p == pos->def || p == array->def) continue;
        if (first && unary_use(p, IR_LOAD_OP, pos) && (p->at.flags & IR_F_TRIVIAL) && !*cursor) {
            *cursor = p->results[0];
            continue;
        }
        if (p->result_count != 1 || p->results[0]->own != IR_NONE ||
            (p->op != IR_INTEGER_LITERAL_OP && p->op != IR_STRUCT_OP &&
             p->op != IR_STRUCT_EXTRACT_OP && p->op != IR_TUPLE_EXTRACT_OP)) return false;
    }
    if (!*cursor || pre->last->operands[1] != *cursor) return false;
    *cursor = NULL;
    if (exit->last->op == IR_BR_OP) return i->next == exit->last;
    if (exit->last->op != IR_COND_BR_OP || exit->last->operand_count != 1) return false;
    for (i = i->next; i != exit->last; i = i->next) {
        if (i->result_count && i->results[0]->own == IR_OWNED) return false;
        switch (i->op) {
        case IR_BEGIN_ACCESS_OP:
            if (!static_access_of(i, u->cursor, IR_ACCESS_READ) &&
                !static_access_of(i, u->buffer.root, IR_ACCESS_READ)) return false;
            break;
        case IR_END_ACCESS_OP: case IR_END_BORROW_OP:
            if (def_block(i->operands[0]) != exit) return false;
            break;
        case IR_LOAD_OP:
            if (*cursor || !(i->at.flags & IR_F_TRIVIAL) || static_root(i->operands[0]) != u->cursor)
                return false;
            *cursor = i->results[0];
            break;
        case IR_LOAD_BORROW_OP:
            if (static_root(i->operands[0]) != u->buffer.root) return false;
            break;
        case IR_STRUCT_EXTRACT_OP: case IR_INTEGER_LITERAL_OP:
        case IR_INDEX_RAW_POINTER_OP: case IR_POINTER_TO_ADDRESS_OP: break;
        case IR_BUILTIN_OP:
            if (!update_bi(i, "castBitPatternFromBridgeObject") && !is_pure_nontrapping_builtin(i)) return false;
            break;
        default: return false;
        }
    }
    IrInst *test = exit->last->operands[0]->def;
    return *cursor && update_bi(test, "cmp_eq_Int64") && test->operands[1] == u->limit &&
           lp_unwrap_int(test->operands[0]) == *cursor;
}

/* If every slice fits, a single native storage check covers the whole
 * record. Keep the original loops for partial and shared destinations. */
static bool version_word_run(IrModule *m, IrFunc *f, NatLoop *loops, uint32_t count, Arena *arena) {
    if (count < 2 || f->sig->async || f->sig->coro != IR_CORO_NONE || f->sig->error ||
        f->block_count + 4 >= LP_MAX_BLOCKS) return false;
    IrBlock *entry = f->blocks.items[0], *pre = entry, *done = NULL;
    IrValue *tuple = NULL, *cursor = NULL;
    WordUpdate first = {0};
    unsigned width = 0, n = 0;
    for (;;) {
        if (pre->last->op != IR_BR_OP || pre->last->operand_count != 2) return false;
        int64_t start;
        if (!parse_i64_lit(lp_unwrap_int(pre->last->operands[0]), &start) || start) return false;
        IrBlock *head = pre->last->at.succs[0].block;
        NatLoop *l = NULL;
        for (unsigned k = 0; k < count; ++k)
            if (loops[k].header == head) l = &loops[k];
        WordUpdate u = {.packed = true};
        if (!l || head->preds.count != 2 || !match_word_update(l, &u, arena) ||
            !u.limit_bits || u.buffer.root == u.cursor) return false;
        IrBlock *exit = head->last->at.succs[1].block;
        if (exit != u.test->last->at.succs[1].block || exit->params.count || exit->preds.count != 2 ||
            !word_link(&u, pre, exit, &cursor)) return false;
        if (!n) {
            unsigned bits;
            if (!builtin_int_bits(u.word->ty, &bits) || (bits != 16 && bits != 32 && bits != 64)) return false;
            width = bits / 8;
            first = u;
            tuple = word_record(f, &u, n, width);
            if (!tuple || !cursor) return false;
            done = exit->last->at.succs[0].block;
            if (done->params.count || done->first != done->last || done->last->op != IR_RETURN_OP ||
                done->last->operand_count) return false;
        } else if (u.cursor != first.cursor || u.buffer.root != first.buffer.root ||
                   !same_dcl_chain(u.buffer.fields, u.buffer.depth, first.buffer.fields, first.buffer.depth) ||
                   u.trips != first.trips || u.word->ty != first.word->ty || u.op != first.op ||
                   word_record(f, &u, n, width) != tuple || exit->last->at.succs[0].block != done)
            return false;
        ++n;
        if (!cursor) break;
        if (n >= tuple->ty->as.tuple.count) return false;
        pre = exit->last->at.succs[1].block;
        if (pre->preds.count != 1 || pre->params.count) return false;
    }
    if (tuple->ty->as.tuple.count != n) return false;

    IrValue *initial = entry->last->operands[1];
    const Ty *i64 = ty_builtin(m->cx, "Int64"), *bit = ty_builtin(m->cx, "Int1");
    const Dcl *field = NULL;
    if (initial->ty != i64 && (!is_single_field_trivial_struct(m->cx, initial->ty, &field) ||
        ty_of_member(m->cx, initial->ty, field, NULL) != i64)) return false;
    IrInst *cleanup = first.head->last->at.succs[1].block->first;
    IrValue *pos = cleanup->operands[0], *array = cleanup->next->operands[0];
    IrB b = {.f = f, .m = m, .loc = first.read->loc, .implicit = true};
    IrBlock *slow = irb_block(&b), *fast = irb_block(&b);
    append_inst_to_block(entry->last, slow);
    irb_at(&b, entry);
    UpdateBuffer buf = first.buffer;
    buf.root = array;
    IrValue *storage = update_guard(&b, &buf, slow);
    /* Comparing both endpoints as unsigned rejects a negative cursor
     * even if adding the record length would wrap it back into range. */
    IrValue *start = field ? irb_field(&b, initial, field) : initial;
    IrValue *len = irb_int(&b, i64, n * first.trips);
    IrValue *end = emit_bi(&b, NULL, "add_Int64", i64, (IrValue *[]){start, len}, 2);
    IrValue *lo = emit_bi(&b, NULL, "cmp_ult_Int64", bit, (IrValue *[]){start, buf.count}, 2);
    IrValue *hi = emit_bi(&b, NULL, "cmp_ule_Int64", bit, (IrValue *[]){end, buf.count}, 2);
    IrValue *ok = emit_bi(&b, NULL, "and_Int1", bit, (IrValue *[]){lo, hi}, 2);
    /* The payload starts on a word boundary and all subsequent offsets
     * are whole words. One alignment test covers every packed edge. */
    IrValue *mask = irb_int(&b, i64, first.trips - 1);
    IrValue *low = emit_bi(&b, NULL, "and_Int64", i64, (IrValue *[]){start, mask}, 2);
    IrValue *aligned = emit_bi(&b, NULL, "cmp_eq_Int64", bit, (IrValue *[]){low, irb_int(&b, i64, 0)}, 2);
    ok = emit_bi(&b, NULL, "and_Int1", bit, (IrValue *[]){ok, aligned}, 2);
    irb_cond_br(&b, ok, fast, slow);
    irb_at(&b, fast);
    IrValue *off = irb_int(&b, i64, 32);
    IrValue *data = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){storage, off}, 2,
                             NULL, NULL, 0)->results[0];
    IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, data, buf.elem);
    IrValue *addr[] = {irb_index_addr(&b, base, start), irb_alloc_stack(&b, tuple->ty, NULL)};
    irb_store(&b, tuple, addr[1], IR_F_TRIVIAL);
    irb_dealloc_stack(&b, addr[1]);
    /* Insert the packed read and write immediately before deallocation. */
    emit_local_map(m, fast->last, addr, 0, n * width, width, false, first.op, "");
    IrValue *next = field ? irb_struct(&b, initial->ty, &end, 1) : end;
    irb_store(&b, next, pos, IR_F_TRIVIAL);
    irb_end_access(&b, pos);
    irb_end_access(&b, array);
    irb_br(&b, done, NULL, 0);
    return true;
}

/* Pack consecutive low-to-high slices on little-endian layouts. Retain
 * the existing first index and uniqueness checks. Only advance by a word
 * from lane zero at an aligned address with space under both limits.
 * The nonnegative index is below a native count, so adding at most eight
 * cannot wrap unsigned. Both original checked increments see the stride. */
static bool version_word_update(IrModule *m, IrFunc *f, NatLoop *l, Arena *arena) {
    WordUpdate u = {0};
    if (!f->sig || f->sig->async || f->sig->coro != IR_CORO_NONE ||
        f->block_count + 2 >= LP_MAX_BLOCKS || !match_word_update(l, &u, arena)) return false;
    unsigned width;
    if (!builtin_int_bits(u.word->ty, &width)) return false;
    IrB b = {.f = f, .m = m, .loc = u.read->loc, .implicit = true};
    IrBlock *single = irb_block(&b), *group = irb_block(&b);
    const Ty *i64 = u.iv->ty, *bit = ty_builtin(m->cx, "Int1");
    IrValue *step = irb_param(&b, u.back, i64, false, IR_NONE);
    set_inst_operand(u.advance, 1, step);
    set_inst_operand(u.next, 1, step);
    if (u.overflow) set_inst_operand(u.overflow, 1, step);
    IrValue *one = emit_int_lit_at(&b, u.gate->last, i64, 1);
    unsigned carry = u.carried != NULL;
    IrValue *args[] = {carry ? u.slow->last->operands[0] : one, one};
    rewrite_br_to(u.slow->last, u.back, args, carry + 1);
    IrInst *first = u.read;
    while (first) {
        IrInst *next = first->next;
        append_inst_to_block(first, single);
        if (first->result_count) first->results[0]->block = single;
        first = next;
    }
    if (carry) args[0] = u.carried;
    rewrite_br_to(single->last, u.back, args, carry + 1);
    irb_at(&b, u.fast);
    IrValue *rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &u.addr, 1, NULL, NULL, 0)->results[0];
    IrValue *ptr = emit_bi(&b, NULL, "ptrtoint_Int64", i64, &rp, 1);
    IrValue *mask = irb_int(&b, i64, width / 8 - 1);
    IrValue *low = emit_bi(&b, NULL, "and_Int64", i64, (IrValue *[]){ptr, mask}, 2);
    IrValue *flags = emit_bi(&b, NULL, "or_Int64", i64, (IrValue *[]){low, u.iv}, 2);
    IrValue *zero = irb_int(&b, i64, 0);
    IrValue *ok = emit_bi(&b, NULL, "cmp_eq_Int64", bit, (IrValue *[]){flags, zero}, 2);
    IrValue *n = irb_int(&b, i64, u.trips);
    IrValue *end = emit_bi(&b, NULL, "add_Int64", i64, (IrValue *[]){u.index, n}, 2);
    IrValue *limits[] = {u.limit, u.count};
    for (unsigned k = 0; k < 2; ++k) {
        IrValue *fits = emit_bi(&b, NULL, "cmp_ule_Int64", bit, (IrValue *[]){end, limits[k]}, 2);
        ok = emit_bi(&b, NULL, "and_Int1", bit, (IrValue *[]){ok, fits}, 2);
    }
    irb_cond_br(&b, ok, group, single);
    irb_at(&b, group);
    IrValue *a = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, rp, u.word->ty);
    IrValue *old = irb_load(&b, a, IR_F_TRIVIAL);
    const char *op = u.op == IR_BI_XOR ? "xor_" : u.op == IR_BI_AND ? "and_" : "or_";
    IrValue *v = emit_bi(&b, NULL, bi_int_name(m->cx->arena, op, width), u.word->ty,
                         (IrValue *[]){old, u.word}, 2);
    irb_store(&b, v, a, IR_F_TRIVIAL);
    args[carry] = n;
    irb_br(&b, u.back, args, carry + 1);
    return true;
}

/* Split a bottom-tested loop at the first unproven subscript. For
 * 0 <= offset < count, the unsigned interval [0, count - offset)
 * covers both i and i + offset. Keep the original checked loop as
 * the suffix, including all stores preceding a possible failure. */
static bool version_checked_prefix(IrModule *m, IrFunc *f, NatLoop *l, Arena *arena) {
    IrBlock *h = l->header, *pre = l->preheader;
    if (l->blocks.count != 1 || !pre || pre->preds.count > 1 ||
        l->inst_count > 96 || f->block_count + 3 >= LP_MAX_BLOCKS ||
        !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED ||
        keep_debug_scopes(m)) return false;
    IrInst *term = h->last;
    uint32_t n = h->params.count;
    if (!n || n > 8 || term->op != IR_COND_BR_OP || term->at.succs[0].block != h ||
        term->at.succs[1].block == h || term->at.succs[1].count) return false;
    IrInst *cmp = term->operands[0]->def;
    if (!update_bi(cmp, "cmp_slt_Int64") || term->operands[0]->uses != 1 ||
        !is_val_invariant(l, cmp->operands[1]))
        return false;
    IrValue *next = cmp->operands[0], *x, *y;
    if (!lp_match_add_pair(next, &x, &y)) return false;
    IrValue *iv = NULL, *step = NULL, *start = NULL;
    for (uint32_t k = 0; k < n; ++k) {
        IrValue *v = h->params.items[k];
        if (v->own != IR_NONE || v->is_addr) return false;
        if (term->operands[term->at.succs[0].first + k] != next || (v != x && v != y)) continue;
        iv = v;
        step = x == iv ? y : x;
        start = pre->last->operands[k];
    }
    if (!iv || !is_val_invariant(l, step) || !is_builtin_ty(iv->ty, "Int64") ||
        step->ty != iv->ty) return false;

    IrValue *count = NULL, *offset = NULL;
    bool base = false;
    for (IrInst *i = h->first; i != term; i = i->next) {
        if (i->op == IR_BEGIN_ACCESS_OP) {
            if (i->at.flags & IR_F_DYNAMIC) return false;
            IrInst *end = i->next;
            while (end != term && (end->op != IR_END_ACCESS_OP ||
                   end->operands[0] != i->results[0])) end = end->next;
            if (end == term) return false;
            continue;
        }
        if (i->op == IR_END_ACCESS_OP) {
            if (def_block(i->operands[0]) != h) return false;
            continue;
        }
        if (!is_cloneable_inst(i)) return false;
        if (i->op != IR_COND_FAIL_OP) continue;
        IrInst *d = i->operands[0]->def;
        if (!update_bi(d, "cmp_uge_Int64")) continue;
        if (count && count != d->operands[1]) return false;
        count = d->operands[1];
        if (d->operands[0] == iv) { base = true; continue; }
        if (!lp_match_add_pair(d->operands[0], &x, &y) || (x != iv && y != iv)) return false;
        IrValue *bias = x == iv ? y : x;
        if (offset && offset != bias) return false;
        offset = bias;
    }
    if (!base || !is_val_invariant(l, count) || !is_val_invariant(l, offset) ||
        count->ty != iv->ty || offset->ty != iv->ty) return false;
    for (IrInst *i = h->first; i != term; i = i->next) {
        if (i->op != IR_COND_FAIL_OP) continue;
        IrInst *d = i->operands[0]->def;
        if (update_bi(d, "cmp_uge_Int64")) continue;
        if (!d || d->op != IR_TUPLE_EXTRACT_OP || d->at.index != 1) return false;
        IrInst *add = d->operands[0]->def;
        int64_t flag;
        if (!update_bi(add, "sadd_with_overflow_Int64") || add->operand_count != 3 ||
            !parse_i64_lit(add->operands[2], &flag) || flag) return false;
        x = add->operands[0];
        y = add->operands[1];
        if (y == iv) { y = x; x = iv; }
        if (x != iv || (y != step && y != offset)) return false;
    }
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        IrBlock *other = f->blocks.items[k];
        if (other == h) continue;
        for (IrInst *i = other->first; i; i = i->next)
            for (uint32_t j = 0; j < i->operand_count; ++j)
                if (def_block(i->operands[j]) == h) return false;
    }

    uint32_t vc = f->value_count;
    IrValue **map = ONE_NEW_N(arena, IrValue *, vc);
    IrB b = {.m = m, .f = f, .block = pre, .loc = term->loc, .implicit = true};
    IrBlock *fast = irb_block(&b), *finish = irb_block(&b);
    const Ty *word = iv->ty, *bit = ty_builtin(m->cx, "Int1");
    IrInst *br = pre->last;
    IrValue *zero = emit_int_lit_at(&b, br, word, 0);
    IrValue *end = emit_bi(&b, br, "sub_Int64", word, (IrValue *[]){count, offset}, 2);
    /* Positive end and step imply their sum fits iff its sign bit is clear. */
    IrValue *last = emit_bi(&b, br, "add_Int64", word, (IrValue *[]){end, step}, 2);
    IrValue *checks[] = {
        emit_bi(&b, br, "cmp_sge_Int64", bit, (IrValue *[]){count, zero}, 2),
        emit_bi(&b, br, "cmp_ult_Int64", bit, (IrValue *[]){offset, count}, 2),
        emit_bi(&b, br, "cmp_sgt_Int64", bit, (IrValue *[]){step, zero}, 2),
        emit_bi(&b, br, "cmp_sge_Int64", bit, (IrValue *[]){last, zero}, 2),
        emit_bi(&b, br, "cmp_ult_Int64", bit, (IrValue *[]){start, end}, 2),
    };
    IrValue *ok = checks[0];
    for (uint32_t k = 1; k < sizeof(checks) / sizeof(*checks); ++k)
        ok = emit_bi(&b, br, "and_Int1", bit, (IrValue *[]){ok, checks[k]}, 2);
    /* Compute min(limit, end) once so the hot backedge uses one comparison.
     * A negative limit still executes the first iteration of a do-while. */
    IrValue *limit = cmp->operands[1];
    IrValue *less = emit_bi(&b, br, "cmp_slt_Int64", bit, (IrValue *[]){end, limit}, 2);
    IrValue *mask = emit_bi(&b, br, "sext_Int1_Int64", word, &less, 1);
    IrValue *diff = emit_bi(&b, br, "sub_Int64", word, (IrValue *[]){end, limit}, 2);
    IrValue *delta = emit_bi(&b, br, "and_Int64", word, (IrValue *[]){diff, mask}, 2);
    IrValue *stop = emit_bi(&b, br, "add_Int64", word, (IrValue *[]){limit, delta}, 2);
    for (uint32_t k = 0; k < n; ++k) {
        IrValue *v = h->params.items[k];
        map[v->id] = irb_param(&b, fast, v->ty, false, IR_NONE);
    }
    rewrite_cond_br(br, ok, fast, br->operands, n, h, br->operands, n, arena);
    irb_at(&b, fast);
    for (IrInst *i = h->first; i != term; i = i->next)
        if (i != cmp && i->op != IR_COND_FAIL_OP)
            clone_inst(&b, NULL, i, map, vc, NULL, 0, arena, map);
    IrValue *args[9];
    for (uint32_t k = 0; k < n; ++k) {
        IrValue *v = term->operands[term->at.succs[0].first + k];
        args[k + 1] = map[v->id] ? map[v->id] : v;
    }
    IrSucc repeat[] = {{fast, 1, n}, {finish, n + 1, 0}};
    args[0] = emit_bi(&b, NULL, "cmp_slt_Int64", bit, (IrValue *[]){map[next->id], stop}, 2);
    irb_inst(&b, IR_COND_BR_OP, args, n + 1,
             &(IrAttrs){.succs = repeat, .succ_count = 2, .number = IR_OPEN}, NULL, 0);
    irb_at(&b, finish);
    IrSucc resume[] = {{h, 1, n}, {term->at.succs[1].block, n + 1, 0}};
    args[0] = emit_bi(&b, NULL, "cmp_slt_Int64", bit, (IrValue *[]){map[next->id], limit}, 2);
    irb_inst(&b, IR_COND_BR_OP, args, n + 1,
             &(IrAttrs){.succs = resume, .succ_count = 2, .number = IR_OPEN}, NULL, 0);
    ir_preds(f);
    return true;
}

/* Enter a pure, equality-terminated counting loop on its final iteration.
 * The unsigned distance to the last index is the number of skipped steps,
 * even across a wrapping backedge. Running that last iteration preserves
 * all live outputs, including the values just before the final update. */
static bool skip_linear_prefix(IrModule *m, IrFunc *f, NatLoop *l) {
    IrBlock *h = l->header;
    IrInst *t = h->last, *pre = l->preheader->last;
    if (l->blocks.count != 1 || h->params.count != 2 || h->preds.count != 2 ||
        pre->op != IR_BR_OP || pre->at.succs[0].block != h ||
        t->op != IR_COND_BR_OP || t->at.number != IR_OPEN) return false;
    IrInst *cmp = t->operands[0]->def;
    bool eq = update_bi(cmp, "cmp_eq_Int64");
    if (!eq && !update_bi(cmp, "cmp_ne_Int64")) return false;
    IrSucc back = t->at.succs[eq], exit = t->at.succs[!eq];
    if (back.block != h || exit.block == h) return false;
    IrInst *trap = NULL;
    for (IrInst *i = h->first; i != t; i = i->next) {
        if (i->op == IR_COND_FAIL_OP && !trap) trap = i;
        else if (!is_licm_pure_inst(i)) return false;
    }
    const Ty *word = ty_builtin(m->cx, "Int64");
    IrValue *limit = cmp->operands[1], *test = cmp->operands[0];
    if (!is_val_invariant(l, limit)) return false;
    uint32_t idx = 0;
    for (; idx < 2; idx++) {
        IrValue *iv = h->params.items[idx], *next = t->operands[back.first + idx];
        if ((test == iv || test == next) && plus_one(next->def, iv)) break;
    }
    if (idx == 2) return false;
    IrValue *acc = h->params.items[1 - idx], *next = t->operands[back.first + 1 - idx];
    const Dcl *field = NULL;
    if (acc->ty != word) {
        if (!is_single_field_trivial_struct(m->cx, acc->ty, &field) ||
            !next->def || next->def->op != IR_STRUCT_OP || next->def->operand_count != 1)
            return false;
        next = next->def->operands[0];
    }
    IrInst *update = next->def;
    bool sub = update_bi(update, "sub_Int64");
    if (!sub && !update_bi(update, "add_Int64")) return false;
    IrValue *x = update->operands[0], *step = update->operands[1];
    if (field ? (!x->def || x->def->op != IR_STRUCT_EXTRACT_OP ||
                 x->def->operands[0] != acc || x->def->at.decl != field) : x != acc) return false;
    int64_t k;
    bool unit = parse_i64_lit(step, &k) && k == 1;
    const char *check = NULL;
    if (trap) {
        IrInst *flag = trap->operands[0]->def;
        if (!unit || !flag || flag->op != IR_TUPLE_EXTRACT_OP || flag->at.index != 1) return false;
        IrInst *pair = flag->operands[0]->def;
        if (!pair || pair->op != IR_BUILTIN_OP || pair->operand_count != 3 ||
            pair->operands[0] != x || pair->operands[1] != step) return false;
        IrBuiltin id = ir_find_builtin(pair->at.text);
        if (id == (sub ? IR_BI_SSUB_O : IR_BI_SADD_O)) check = "cmp_slt_Int64";
        else if (id == (sub ? IR_BI_USUB_O : IR_BI_UADD_O)) check = "cmp_ult_Int64";
        else return false;
    } else if (!unit && !is_val_invariant(l, step)) return false;

    IrB b = {.m = m, .f = f, .block = l->preheader, .loc = pre->loc};
    IrValue *last = limit;
    if (test != h->params.items[idx]) {
        IrValue *one = emit_int_lit_at(&b, pre, word, 1);
        last = emit_bi(&b, pre, "sub_Int64", word, (IrValue *[]){limit, one}, 2);
    }
    IrValue *count = emit_bi(&b, pre, "sub_Int64", word, (IrValue *[]){last, pre->operands[idx]}, 2);
    IrValue *delta = unit ? count : emit_bi(&b, pre, "mul_Int64", word, (IrValue *[]){count, step}, 2);
    IrValue *seed = pre->operands[1 - idx];
    if (field) seed = ir_insert_before(pre, IR_STRUCT_EXTRACT_OP, &seed, 1,
                                       &(IrAttrs){.decl = field}, NULL, 0)->results[0];
    IrValue *prior = emit_bi(&b, pre, sub ? "sub_Int64" : "add_Int64", word,
                             (IrValue *[]){seed, delta}, 2);
    if (check) {
        /* At most one wrap is possible for unit steps. Reversing the order
         * of the endpoints detects it without interpreting count as signed. */
        IrValue *bad = emit_bi(&b, pre, check, ty_builtin(m->cx, "Int1"),
                               (IrValue *[]){sub ? seed : prior, sub ? prior : seed}, 2);
        ir_insert_before(pre, IR_COND_FAIL_OP, &bad, 1, &trap->at, NULL, 0);
    }
    if (field) prior = ir_insert_before(pre, IR_STRUCT_OP, &prior, 1,
                                        &(IrAttrs){.ty = acc->ty}, NULL, 0)->results[0];
    set_inst_operand(pre, idx, last);
    set_inst_operand(pre, 1 - idx, prior);
    rewrite_br_to(t, exit.block, t->operands + exit.first, exit.count);
    ir_preds(f);
    return true;
}

/* A call-free recurrence with just one global read/modify/write can carry
 * the value on its backedge. Keep the dynamic check on entry to the first
 * iteration: the caller might already have an outstanding access. No other
 * memory operation or access may observe the longer scope or the sunk store. */
static bool promote_global_access(IrModule *m, IrFunc *f, NatLoop *l, Arena *arena) {
    IrBlock *h = l->header, *pre = l->preheader;
    IrInst *t = h->last;
    if (l->blocks.count != 1 || !pre || pre->last->op != IR_BR_OP ||
        pre->last->at.succs[0].block != h || h->preds.count != 2 ||
        t->op != IR_COND_BR_OP || t->at.number != IR_OPEN) return false;
    uint32_t back = t->at.succs[0].block == h ? 0 : 1;
    IrSucc *s = t->at.succs;
    IrBlock *exit = s[1 - back].block;
    if (s[back].block != h || exit == h) return false;

    IrInst *begin = NULL, *load = NULL, *store = NULL, *end = NULL;
    for (IrInst *i = h->first; i != t; i = i->next) {
        if (i->op == IR_BEGIN_ACCESS_OP) {
            if (begin || !(i->at.flags & IR_F_DYNAMIC) || i->at.number != IR_ACCESS_MODIFY ||
                !i->operands[0]->def || i->operands[0]->def->op != IR_GLOBAL_ADDR_OP ||
                i->results[0]->uses != 3) return false;
            begin = i;
        } else if (i->op == IR_LOAD_OP) {
            if (!begin || load || !(i->at.flags & IR_F_TRIVIAL) ||
                i->operands[0] != begin->results[0] ||
                !is_trivial_scalar_or_wrapped(m->cx, i->results[0]->ty)) return false;
            load = i;
        } else if (i->op == IR_STORE_OP) {
            if (!load || store || !(i->at.flags & IR_F_TRIVIAL) ||
                i->operands[1] != begin->results[0]) return false;
            store = i;
        } else if (i->op == IR_END_ACCESS_OP) {
            if (!store || end || i->operands[0] != begin->results[0]) return false;
            end = i;
        } else if (i->op == IR_COND_FAIL_OP) {
            if (!begin) return false;
        } else if (!is_licm_pure_inst(i)) return false;
    }
    if (!end) return false;

    if (exit->preds.count != 1) {
        for (uint32_t i = 0; i < exit->params.count; i++)
            if (exit->params.items[i]->own != IR_NONE) return false;
        exit = split_exit_edge(f, t, 1 - back, arena);
        if (!exit) return false;
    }
    IrInst *global = begin->operands[0]->def;
    if (global->block == h) {
        move_inst_before(global, pre->last);
        global->results[0]->block = pre;
    }
    move_inst_before(begin, pre->last);
    begin->results[0]->block = pre;
    move_inst_before(load, pre->last);
    IrValue *initial = load->results[0];
    initial->block = pre;
    move_inst_before(end, exit->first);
    move_inst_before(store, end);

    IrB b = {.m = m, .f = f, .block = h, .loc = load->loc};
    uint32_t n = h->params.count;
    IrValue *carry = irb_param(&b, h, initial->ty, false, IR_NONE);
    replace_single_value(f, arena, initial, carry);
    IrValue **args = ONE_NEW_N(arena, IrValue *, n + 1);
    for (uint32_t i = 0; i < n; i++) args[i] = pre->last->operands[i];
    args[n] = initial;
    rewrite_br_to(pre->last, h, args, n + 1);
    for (uint32_t i = 0; i < n; i++) args[i] = t->operands[s[back].first + i];
    args[n] = store->operands[0];
    rewrite_cond_br(t, t->operands[0],
                    s[0].block, back == 0 ? args : t->operands + s[0].first, s[0].count + (back == 0),
                    s[1].block, back == 1 ? args : t->operands + s[1].first, s[1].count + (back == 1), arena);
    ir_preds(f);
    return true;
}

bool ir_opt_loop_pass_with(IrModule *m, IrFunc *f, Arena *arena, uint32_t flags) {
    if (!m || !f || f->is_declaration || f->refused || f->stage != IR_CANONICAL) return false;
    if (f->blocks.count < 2 || f->block_count >= LP_MAX_BLOCKS) return false;
    if (!flags) return false;

    uint32_t initial_block_count = f->block_count;
    bool any = drop_dead_stack_partial_apply(f, arena);
    any |= lower_trivial_copy_addr(m, f, arena);
    if (flags & IR_LOOP_LICM) {
        if (!keep_debug_scopes(m)) any |= forward_record_reads(m, f);
        any |= scalarize_readonly_load_borrow(m, f, arena);
        any |= hoist_cse_readonly_ing_loads(m, f, arena);
        if (hoist_ing_array_headers(m, f, arena)) any = true;
    }
    NatLoop loops[LP_MAX_LOOPS];

    if ((flags & IR_LOOP_IDIOM) && !keep_debug_scopes(m)) any |= fold_local_enum_slot(m, f, arena);

    /* Phase 1: Scalar accumulator promotion + LoopRotate + LICM + IndVarSimplify. */
    for (uint32_t round = 0; round < 3; round++) {
        bool round_changed = false;
        uint32_t nloops = find_loops(f, arena, loops, LP_MAX_LOOPS);
        if (!nloops) break;
        for (uint32_t li = 0; li < nloops; li++) {
            NatLoop *L = &loops[li];
            /* Only skip creating a preheader if no pass can possibly act on this loop. */
            if (loop_has_unspecialized_dispatch(L) && !(flags & IR_LOOP_LICM)) continue;
            if (!ensure_preheader(f, L, arena)) continue;
            if ((flags & IR_LOOP_UNSWITCH) && version_multi_update(m, f, L, arena)) {
                round_changed = true; any = true; break;
            }
            if ((flags & IR_LOOP_IDIOM) && !keep_debug_scopes(m) && !is_opt_size(m) &&
                fold_packed_product(m, f, L, arena)) {
                round_changed = true; any = true; break;
            }
            if ((flags & IR_LOOP_INDVAR) && !keep_debug_scopes(m) &&
                fold_counted_checks(m, f, L, arena, flags & IR_LOOP_UNROLL, &any)) {
                round_changed = true; any = true; break;
            }
            if ((flags & IR_LOOP_INDVAR) && !keep_debug_scopes(m) && skip_linear_prefix(m, f, L)) {
                round_changed = true; any = true; break;
            }
            if ((flags & IR_LOOP_LICM) && !keep_debug_scopes(m) && promote_global_access(m, f, L, arena)) {
                round_changed = true; any = true; break;
            }
            if ((flags & IR_LOOP_LICM) && promote_loop_slots(m, f, L, arena, false)) {
                round_changed = true; any = true; break;
            }
            if ((flags & IR_LOOP_ROTATE) && try_rotate_loop(m, f, L, arena)) {
                round_changed = true; any = true; break;
            }
            if ((flags & IR_LOOP_LICM) && licm_loop(m, f, L, arena)) {
                round_changed = true; any = true;
            }
            if ((flags & IR_LOOP_INDVAR) && fold_inv_header_params(m, f, L, arena)) {
                round_changed = true; any = true; break;
            }
            if ((flags & IR_LOOP_INDVAR) && simplify_stride_loop(m, f, L, arena)) {
                round_changed = true; any = true; break;
            }
            if ((flags & IR_LOOP_INDVAR) && indvar_simplify_loop(m, f, L, arena)) {
                round_changed = true; any = true;
            }
            if ((flags & IR_LOOP_DELETE) && try_delete_loop(m, f, L, arena)) {
                round_changed = true; any = true; break;
            }
            if ((flags & IR_LOOP_IDIOM) && try_loop_idiom_memcpy(m, f, L, arena)) {
                round_changed = true; any = true; break;
            }
        }
        if (!round_changed) break;
    }

    /* Phase 2: Array unique/read hoist + SimpleLoopUnswitch + Masked BCE unswitch + srem pow2. */
    bool phase2_changed = false;
    if (flags & IR_LOOP_UNSWITCH) {
        IrBlock *skip_u_hdrs[16];
        uint32_t skip_u_cnt = 0;
        for (uint32_t u = 0; u < 8u; u++) {
            uint32_t nloops = find_loops(f, arena, loops, LP_MAX_LOOPS);
            bool did = false;
            for (uint32_t li = 0; li < nloops; li++) {
                bool seen = false;
                for (uint32_t s = 0; s < skip_u_cnt; s++) {
                    if (skip_u_hdrs[s] == loops[li].header) { seen = true; break; }
                }
                if (seen) continue;
                if (!ensure_preheader(f, &loops[li], arena)) continue;
                IrBlock *hdr = loops[li].header;
                if (version_checked_prefix(m, f, &loops[li], arena) ||
                    try_hoist_inv_branch_loop(m, f, &loops[li], arena) ||
                    try_hoist_array_unique_loop(m, f, &loops[li], arena) ||
                    try_hoist_array_read_loop(m, f, &loops[li], arena) ||
                    try_hoist_ing_array_reads_loop(m, f, &loops[li], arena) ||
                    try_hoist_slice_guard_loop(m, f, &loops[li], arena) ||
                    try_unswitch_loop(m, f, &loops[li], arena) ||
                    try_unswitch_masked_bce(m, f, &loops[li], arena)) {
                    if (skip_u_cnt < 16u) skip_u_hdrs[skip_u_cnt++] = hdr;
                    any = true;
                    phase2_changed = true;
                    did = true;
                    break;
                }
            }
            if (!did) break;
        }
    }
    if (phase2_changed) {
        if (fold_local_enum_slot(m, f, arena)) any = true;
        if (flags & IR_LOOP_LICM) {
            for (uint32_t pr = 0; pr < 4u; pr++) {
                uint32_t nloops_pr = find_loops(f, arena, loops, LP_MAX_LOOPS);
                bool did = false;
                for (uint32_t li = 0; li < nloops_pr; li++) {
                    if (!ensure_preheader(f, &loops[li], arena)) continue;
                    if (promote_loop_slots(m, f, &loops[li], arena, false)) {
                        any = true;
                        did = true;
                        break;
                    }
                    if (licm_loop(m, f, &loops[li], arena)) {
                        any = true;
                        did = true;
                        break;
                    }
                }
                if (!did) break;
            }
        }
    }

    if (flags & IR_LOOP_INDVAR) {
        bool dom_bce_changed = false;
        uint32_t nloops2 = find_loops(f, arena, loops, LP_MAX_LOOPS);
        for (uint32_t li = 0; li < nloops2; li++) {
            if (indvar_simplify_loop(m, f, &loops[li], arena)) any = true;
            if (fold_nonneg_sdiv_pow2_in_loop(m, f, &loops[li], arena)) any = true;
            if (elim_dom_bounds_checks_in_loop(m, f, &loops[li], arena)) {
                any = true;
                dom_bce_changed = true;
            }
        }
        /* Fold constant and_Int1 and cond_br exposed by DOM BCE so dead slow-path
         * blocks are removed before re-running array unique hoisting. */
        if (dom_bce_changed && (flags & IR_LOOP_UNSWITCH)) {
            for (int fiter = 0; fiter < 4; fiter++) {
                bool fc = false;
                for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
                    IrBlock *bb = f->blocks.items[bi];
                    for (IrInst *i = bb->first; i; ) {
                        IrInst *nx = i->next;
                        if (i->op == IR_BUILTIN_OP && i->operand_count == 2 &&
                            i->result_count == 1 && sv_eq_lit(i->at.text, "and_Int1")) {
                            int64_t a = -1, b = -1;
                            bool ha = parse_i64_lit(i->operands[0], &a);
                            bool hb = parse_i64_lit(i->operands[1], &b);
                            if (ha && hb) {
                                IrValue *lv = emit_int_lit_at(&(IrB){.m = m, .f = f, .block = bb, .loc = i->loc},
                                                              i, i->results[0]->ty, (a && b) ? 1 : 0);
                                replace_single_value(f, arena, i->results[0], lv);
                                detach_and_drop_inst(i);
                                fc = true;
                            }
                        } else if (i->op == IR_COND_BR_OP && i->at.succ_count == 2) {
                            int64_t cv = -1;
                            if (parse_i64_lit(i->operands[0], &cv) && (cv == 0 || cv == 1)) {
                                IrSucc sc = i->at.succs[cv ? 0 : 1];
                                IrValue *ops_buf[16];
                                if (sc.count <= 16u) {
                                    for (uint32_t k = 0; k < sc.count; k++)
                                        ops_buf[k] = i->operands[sc.first + k];
                                    IrB bb_b = {.m = m, .f = f, .block = bb, .loc = i->loc, .scope = i->scope};
                                    detach_and_drop_inst(i);
                                    irb_br(&bb_b, sc.block, sc.count ? ops_buf : NULL, sc.count);
                                    fc = true;
                                }
                            }
                        }
                        i = nx;
                    }
                }
                if (!fc) break;
            }
            (void)remove_unreachable(m, f, arena);
            uint32_t nloops_u = find_loops(f, arena, loops, LP_MAX_LOOPS);
            bool u_did = false;
            for (uint32_t li = 0; li < nloops_u; li++) {
                if (!ensure_preheader(f, &loops[li], arena)) continue;
                if (try_hoist_array_unique_loop(m, f, &loops[li], arena)) {
                    any = true;
                    u_did = true;
                    break;
                }
            }
            if (u_did) {
                (void)remove_unreachable(m, f, arena);
                uint32_t nloops_b2 = find_loops(f, arena, loops, LP_MAX_LOOPS);
                for (uint32_t li = 0; li < nloops_b2; li++) {
                    if (elim_dom_bounds_checks_in_loop(m, f, &loops[li], arena))
                        any = true;
                }
            }
        }
        if (flags & IR_LOOP_UNSWITCH) {
            uint32_t nloops_su = find_loops(f, arena, loops, LP_MAX_LOOPS);
            for (uint32_t li = 0; li < nloops_su; li++) {
                if (!ensure_preheader(f, &loops[li], arena)) continue;
                if (sink_preheader_unique_past_ro_hdr(m, f, &loops[li], arena)) {
                    any = true;
                    break;
                }
            }
            uint32_t nloops_ob = find_loops(f, arena, loops, LP_MAX_LOOPS);
            for (uint32_t li = 0; li < nloops_ob; li++) {
                if (!ensure_preheader(f, &loops[li], arena)) continue;
                if (try_unswitch_offset_bce(m, f, &loops[li], arena)) {
                    any = true;
                    break;
                }
            }
        }
        for (uint32_t sr = 0; sr < 8u; sr++) {
            uint32_t nloops = find_loops(f, arena, loops, LP_MAX_LOOPS);
            bool did = false;
            for (uint32_t li = 0; li < nloops; li++) {
                if (!ensure_preheader(f, &loops[li], arena)) continue;
                if (try_strength_reduce_srem_loop(m, f, &loops[li], arena)) {
                    any = true;
                    did = true;
                    break;
                }
            }
            if (!did) break;
        }
        /* Re-run invariant-branch hoist once so newly emitted pow2 guards
         * (e.g. from srem strength reduction) can hoist out of inner loops. */
        if (flags & IR_LOOP_UNSWITCH) {
            uint32_t nloops = find_loops(f, arena, loops, LP_MAX_LOOPS);
            for (uint32_t li = 0; li < nloops; li++) {
                if (!ensure_preheader(f, &loops[li], arena)) continue;
                if (try_hoist_inv_branch_loop(m, f, &loops[li], arena)) {
                    any = true;
                    break;
                }
            }
            uint32_t nloops_p = find_loops(f, arena, loops, LP_MAX_LOOPS);
            for (uint32_t li = 0; li < nloops_p; li++) {
                if (!ensure_preheader(f, &loops[li], arena)) continue;
                if (try_hoist_nonneg_pow2_rem_loop(m, f, &loops[li], arena)) {
                    any = true;
                    break;
                }
            }
            uint32_t nloops_m = find_loops(f, arena, loops, LP_MAX_LOOPS);
            for (uint32_t li = 0; li < nloops_m; li++) {
                if (fold_masked_cmp_uge_in_loop(m, f, &loops[li], arena)) any = true;
            }
            if (elim_dup_cmp_uge_dom(m, f, arena)) any = true;
            if (fwd_array_header_loads(m, f, arena)) any = true;
        }
    }

    /* Phase 3: LoopUnroll (full constant-trip + 2x/4x partial unroll). */
    if (flags & IR_LOOP_UNROLL) {
        uint32_t unroll_budget = is_opt_size(m) ? 1u : 4u;
        IrBlock *skip_hdrs[16];
        uint32_t skip_count = 0;
        for (uint32_t u = 0; u < unroll_budget; u++) {
            uint32_t nloops = find_loops(f, arena, loops, LP_MAX_LOOPS);
            bool did = false;
            for (uint32_t li = 0; li < nloops; li++) {
                bool seen = false;
                for (uint32_t s = 0; s < skip_count; s++) {
                    if (skip_hdrs[s] == loops[li].header) { seen = true; break; }
                }
                if (seen) continue;
                if (!ensure_preheader(f, &loops[li], arena)) continue;
                IrBlock *hdr = loops[li].header;
                if (try_unroll_loop(m, f, &loops[li], arena)) {
                    if (skip_count < 16u) skip_hdrs[skip_count++] = hdr;
                    any = true; did = true; break;
                }
            }
            if (!did) break;
        }
    }

    /* Match both direct cursor loads and promoted cursors from a callee
     * that was optimized before inlining. */
    if ((flags & IR_LOOP_IDIOM) && !keep_debug_scopes(m) && m->cx->options &&
        m->cx->options->optimize == ONE_LEVEL_SPEED && f->blocks.count >= 8 &&
        f->sig && f->sig->param_count >= 2) {
        for (uint32_t j = 0; j < f->sig->param_count; ++j) {
            const IrSlotTy *s = &f->sig->params[j];
            if (s->conv != IR_INDIRECT_INOUT || !lp_is_array_type(s->ty)) continue;
            uint32_t n = find_loops(f, arena, loops, LP_MAX_LOOPS);
            if (version_word_run(m, f, loops, n, arena)) any = true;
            for (uint32_t k = 0; k < n; ++k)
                if (version_word_update(m, f, &loops[k], arena)) any = true;
            ir_preds(f);
            break;
        }
    }

    /* Forward exclusive scalar arguments after loop versioning. Check
     * all uses, including slow paths, before carrying values across
     * the backedge of each disjoint loop. */
    if ((flags & IR_LOOP_LICM) && !keep_debug_scopes(m) && m->cx->options &&
        m->cx->options->optimize == ONE_LEVEL_SPEED && f->sig &&
        !f->sig->async && f->sig->coro == IR_CORO_NONE) {
        for (uint32_t p = 0; p < f->sig->param_count; ++p) {
            if (f->sig->params[p].conv != IR_INDIRECT_INOUT ||
                !is_trivial_scalar_or_wrapped(m->cx, f->sig->params[p].ty)) continue;
            uint32_t n = find_loops(f, arena, loops, LP_MAX_LOOPS);
            for (uint32_t k = 0; k < n; ++k) {
                NatLoop *l = &loops[k];
                if (l->latches.count != 1 || l->header->preds.count != 2) continue;
                bool nested = false;
                for (uint32_t j = 0; j < k; ++j)
                    if (is_in_loop(l, loops[j].header)) nested = true;
                if (nested) continue;
                for (uint32_t j = 0; j < 2; ++j) {
                    IrBlock *pre = l->header->preds.items[j];
                    if (!is_in_loop(l, pre) && pre->last->op == IR_BR_OP) l->preheader = pre;
                }
                if (l->preheader && promote_loop_slots(m, f, l, arena, true)) any = true;
            }
            break;
        }
    }

    bool packed = false, reads_lanes = false;
    /* Fold empty br-only preheaders created above (whether or not a pass fired). */
    if ((flags & IR_LOOP_IDIOM) && !keep_debug_scopes(m)) {
        any |= narrow_vector_updates(m, f, arena, &reads_lanes);
        if (reads_lanes && !is_opt_size(m)) {
            uint32_t n = find_loops(f, arena, loops, LP_MAX_LOOPS);
            for (uint32_t k = 0; k < n; ++k) {
                Arena scratch;
                arena_init(&scratch, 4096);
                if (fold_lane_map(m, f, &loops[k], &scratch)) packed = any = true;
                else if (lane_index_in_memory(loops, k) &&
                         promote_loop_slots(m, f, &loops[k], arena, false)) {
                    any = true;
                    packed |= fold_lane_map(m, f, &loops[k], &scratch);
                }
                arena_free(&scratch);
            }
        }
    }
    (void)fold_empty_created_preheaders(f, arena, initial_block_count);
    if ((flags & IR_LOOP_IDIOM) && !is_opt_size(m) && !keep_debug_scopes(m)) {
        ir_preds(f);
        for (uint32_t k = 1, n = f->blocks.count; k < n; ++k)
            if (version_scaled_pair(m, f, f->blocks.items[k])) {
                ir_preds(f);
                any = true;
            }
    }
    if ((flags & IR_LOOP_IDIOM) && !is_opt_size(m) && !keep_debug_scopes(m) &&
        f->blocks.count >= 8 && f->sig && f->sig->param_count >= 2) {
        for (uint32_t j = 0; j < f->sig->param_count; ++j) {
            const IrSlotTy *s = &f->sig->params[j];
            if (s->conv != IR_INDIRECT_INOUT || !lp_is_array_type(s->ty)) continue;
            uint32_t n = find_loops(f, arena, loops, LP_MAX_LOOPS);
            if (version_word_run(m, f, loops, n, arena)) any = true;
            for (uint32_t k = 0; k < n; ++k)
                if (version_word_update(m, f, &loops[k], arena)) any = true;
            ir_preds(f);
            break;
        }
    }
    if (any) (void)remove_unreachable(m, f, arena);
    if (packed && flags == IR_LOOP_ALL) {
        /* A folded lane loop can leave the packed producer and its
         * consumer separated by a private result slot and an empty exit. */
        ir_opt_cfg_simplify(m, f, arena);
        ir_opt_cfg_rle(m, f, arena);
        ir_opt_cfg_dse(m, f, arena);
        for (uint32_t j = 0; j < f->blocks.count; ++j)
            for (IrInst *i = f->blocks.items[j]->first, *next; i; i = next) {
                next = i->next;
                if (i->op == IR_STORE_OP && (i->at.flags & IR_F_TRIVIAL)) combine_local_vectors(m, i);
            }
    }
    /* Give complete maps and reductions the first opportunity. */
    if (reads_lanes && !is_opt_size(m)) {
        IrB b = {.m = m, .f = f};
        for (uint32_t k = 0; k < f->blocks.count; ++k)
            for (IrInst *i = f->blocks.items[k]->first, *next; i; i = next) {
                next = i->next;
                any |= narrow_vector_read(&b, i);
            }
    }
    return any;
}

static IrFunc *lp_get_or_make_memchr(IrModule *m) {
    static const char *const sym = "memchr";
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn;
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    if (!raw_ty || !word_ty) return NULL;
    IrSlotTy params[3] = {
        {.ty = raw_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = raw_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {
        .rep = IR_REP_THIN,
        .params = params, .param_count = 3,
        .results = &res, .result_count = 1,
    };
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    return ir_func(m, sym, IR_EXTERNAL, sig, NULL);
}

static bool lp_peel_byte_eq_needle(const IrValue *cond, const IrValue *idx,
                                   const IrBlock *scan_bb,
                                   const IrValue **base_out,
                                   const IrValue **needle_out,
                                   bool *invert_out) {
    if (!cond || !cond->def || cond->def->op != IR_BUILTIN_OP || cond->def->operand_count != 2)
        return false;
    bool is_eq = sv_eq_lit(cond->def->at.text, "cmp_eq_Int64") ||
                 sv_eq_lit(cond->def->at.text, "cmp_eq_Int8") ||
                 sv_eq_lit(cond->def->at.text, "cmp_eq_Int32");
    bool is_ne = sv_eq_lit(cond->def->at.text, "cmp_ne_Int64") ||
                 sv_eq_lit(cond->def->at.text, "cmp_ne_Int8") ||
                 sv_eq_lit(cond->def->at.text, "cmp_ne_Int32");
    if (!is_eq && !is_ne) return false;
    for (int side = 0; side < 2; side++) {
        const IrValue *lv = cond->def->operands[side];
        const IrValue *nv = cond->def->operands[1 - side];
        if (!nv || (nv->def && nv->def->block == scan_bb)) continue;
        /* Peel zext_Int8_Int64 / zext_Int8_Int32 and single-field byte wrapper struct_extract. */
        for (int d = 0; d < 3 && lv && lv->def; d++) {
            if (lv->def->op == IR_BUILTIN_OP && lv->def->operand_count == 1 &&
                (sv_eq_lit(lv->def->at.text, "zext_Int8_Int64") ||
                 sv_eq_lit(lv->def->at.text, "zext_Int8_Int32"))) {
                lv = lv->def->operands[0];
            } else if (lv->def->op == IR_STRUCT_EXTRACT_OP && lv->def->operand_count == 1) {
                lv = lv->def->operands[0];
            } else {
                break;
            }
        }
        if (!lv || !lv->def || lv->def->op != IR_LOAD_OP ||
            !(lv->def->at.flags & IR_F_TRIVIAL) || lv->def->operand_count != 1)
            continue;
        bool is_byte_ty = is_builtin_ty(lv->ty, "Int8");
        if (!is_byte_ty && lv->ty && ty_is(lv->ty, TY_NOMINAL)) {
            const Dcl *nd = ty_decl(lv->ty);
            if (nd && nd->kind == DCL_STRUCT) {
                DclList fl;
                if (dcl_fields(lv->def->block->func->module->cx, nd, &fl) && fl.count == 1) {
                    const Ty *ft = ty_of_member(lv->def->block->func->module->cx, lv->ty, fl.items[0], NULL);
                    if (is_builtin_ty(ft, "Int8")) is_byte_ty = true;
                }
            }
        }
        if (!is_byte_ty) continue;
        const IrValue *pa = lv->def->operands[0];
        if (pa && pa->def && pa->def->op == IR_STRUCT_ELEMENT_ADDR_OP && pa->def->operand_count == 1)
            pa = pa->def->operands[0];
        const IrValue *base = NULL;
        if (pa && pa->def && pa->def->op == IR_INDEX_ADDR_OP &&
            pa->def->operand_count == 2 && pa->def->operands[1] == idx) {
            const IrValue *ba = pa->def->operands[0];
            if (ba && ba->def && ba->def->op == IR_POINTER_TO_ADDRESS_OP &&
                ba->def->operand_count == 1)
                base = ba->def->operands[0];
        } else if (pa && pa->def && pa->def->op == IR_POINTER_TO_ADDRESS_OP &&
                   pa->def->operand_count == 1) {
            const IrValue *ir = pa->def->operands[0];
            if (ir && ir->def && ir->def->op == IR_INDEX_RAW_POINTER_OP &&
                ir->def->operand_count == 2 && ir->def->operands[1] == idx)
                base = ir->def->operands[0];
        }
        if (!base || (base->def && base->def->block == scan_bb)) continue;
        *base_out = base;
        *needle_out = nv;
        *invert_out = is_ne;
        return true;
    }
    return false;
}

static IrValue *lp_extract_single_builtin(IrB *cb, IrValue *v, const Ty *want_ty) {
    if (!v || !want_ty) return NULL;
    if (v->ty == want_ty) return v;
    for (int d = 0; d < 3 && v && v->ty && ty_is(v->ty, TY_NOMINAL); d++) {
        if (v->def && v->def->op == IR_STRUCT_OP && v->def->operand_count == 1) {
            v = v->def->operands[0];
            if (v->ty == want_ty) return v;
            continue;
        }
        const Dcl *nd = ty_decl(v->ty);
        if (!nd || nd->kind != DCL_STRUCT) return NULL;
        DclList fl;
        if (!dcl_fields(cb->m->cx, nd, &fl) || fl.count != 1) return NULL;
        IrAttrs at = {.decl = fl.items[0]};
        IrInst *ex = irb_inst(cb, IR_STRUCT_EXTRACT_OP, &v, 1, &at, NULL, 0);
        if (!ex || ex->result_count != 1) return NULL;
        v = ex->results[0];
        if (v->ty == want_ty) return v;
    }
    return (v && v->ty == want_ty) ? v : NULL;
}

/* Recognize a 2-block inner byte-scan sub-loop:
 *   scan(j, ...):   if base[j] == needle { goto found } else { goto step }
 *   step():         j1 = j + 1; if j1 < hi { goto scan(j1, ...) } else { goto exit }
 * (even when `found` may later fall back into `step` for subsequent matches)
 * and replace the byte scan in `scan` with libc `memchr`. */
static bool try_loop_idiom_memchr(IrModule *m, IrFunc *f, Arena *arena) {
    if (is_opt_size(m) || keep_debug_scopes(m)) return false;
    if (!f || !f->blocks.count || f->block_count + 4u >= LP_MAX_BLOCKS) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i32_ty = ty_builtin(m->cx, "Int32");
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i64_ty || !i32_ty || !word_ty || !raw_ty || !i1_ty) return false;

    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    bool changed = false;

    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *scan_bb = f->blocks.items[bi];
        if (!scan_bb->last || scan_bb->last->op != IR_COND_BR_OP ||
            scan_bb->last->at.succ_count != 2)
            continue;
        if (scan_bb->params.count == 0) continue;

        /* Verify scan_bb is purely a single byte load + eq/ne check. */
        uint32_t sc_cnt = 0;
        bool scan_pure = true;
        for (const IrInst *it = scan_bb->first; it && it != scan_bb->last; it = it->next) {
            sc_cnt++;
            if (sc_cnt > 12u) { scan_pure = false; break; }
            if (ir_may_call(it) || it->op == IR_STORE_OP || it->op == IR_COND_FAIL_OP ||
                it->op == IR_IS_UNIQUE_OP) { scan_pure = false; break; }
        }
        if (!scan_pure) continue;

        /* Find matching (idx param, base, needle, found_bb, step_bb). */
        IrValue *idx = NULL;
        const IrValue *base = NULL;
        const IrValue *needle = NULL;
        bool inv = false;
        for (uint32_t p = 0; p < scan_bb->params.count; p++) {
            IrValue *pv = scan_bb->params.items[p];
            if (pv->own != IR_NONE || pv->is_addr || pv->ty != i64_ty) continue;
            if (lp_peel_byte_eq_needle(scan_bb->last->operands[0], pv, scan_bb,
                                       &base, &needle, &inv)) {
                idx = pv;
                break;
            }
        }
        if (!idx || !base || !needle) continue;
        uint32_t found_si = inv ? 1u : 0u;
        uint32_t step_si = inv ? 0u : 1u;
        IrSucc *found_sc = &scan_bb->last->at.succs[found_si];
        IrSucc *step_sc = &scan_bb->last->at.succs[step_si];
        IrBlock *found_bb = found_sc->block;
        IrBlock *step_bb = step_sc->block;
        if (!found_bb || !step_bb || found_bb == scan_bb || step_bb == scan_bb ||
            found_bb == step_bb)
            continue;
        if (found_bb->preds.count != 1) continue;
        /* Preserve any existing edge args passed into found_bb (they must not reference scan_bb). */
        uint32_t orig_found_n = found_sc->count;
        if (orig_found_n > 8u) continue;
        IrValue *orig_found_args[8];
        bool fargs_ok = true;
        for (uint32_t k = 0; k < orig_found_n; k++) {
            IrValue *av = scan_bb->last->operands[found_sc->first + k];
            if (!av || (av->def && av->def->block == scan_bb) || av == idx) {
                fargs_ok = false;
                break;
            }
            orig_found_args[k] = av;
        }
        if (!fargs_ok) continue;

        /* Verify step_bb does j1 = idx + 1; if j1 < hi goto scan(j1, ...) else goto exit. */
        if (!step_bb->last || step_bb->last->op != IR_COND_BR_OP ||
            step_bb->last->at.succ_count != 2)
            continue;
        IrValue *step_cond = step_bb->last->operands[0];
        if (!step_cond || !step_cond->def || step_cond->def->op != IR_BUILTIN_OP ||
            step_cond->def->operand_count != 2 ||
            !sv_eq_lit(step_cond->def->at.text, "cmp_slt_Int64"))
            continue;
        IrValue *j1_raw = step_cond->def->operands[0];
        IrValue *hi_raw = step_cond->def->operands[1];
        IrValue *j1 = (IrValue *)lp_unwrap_int(j1_raw);
        IrValue *hi = (IrValue *)lp_unwrap_int(hi_raw);
        if (!j1 || !j1->def || j1->def->op != IR_BUILTIN_OP ||
            j1->def->operand_count != 2 ||
            !sv_eq_lit(j1->def->at.text, "add_Int64"))
            continue;
        int64_t inc = 0;
        bool ok_inc = (j1->def->operands[0] == idx && parse_i64_lit(j1->def->operands[1], &inc) && inc == 1) ||
                      (j1->def->operands[1] == idx && parse_i64_lit(j1->def->operands[0], &inc) && inc == 1);
        if (!ok_inc || !hi || (hi->def && (hi->def->block == scan_bb || hi->def->block == step_bb)))
            continue;
        IrSucc *loop_sc = &step_bb->last->at.succs[0];
        IrSucc *exit_sc = &step_bb->last->at.succs[1];
        if (loop_sc->block != scan_bb || loop_sc->count != scan_bb->params.count) continue;
        IrValue *j_back = step_bb->last->operands[loop_sc->first + idx->index];
        if (j_back != j1 && j_back != j1_raw && lp_unwrap_int(j_back) != j1) continue;
        /* Only safe when step_bb carries no other side effects or loop-mutated state. */
        bool step_ok = true;
        for (const IrInst *it = step_bb->first; it && it != step_bb->last; it = it->next) {
            if (it == j1->def || it == step_cond->def ||
                it->op == IR_INTEGER_LITERAL_OP ||
                it->op == IR_STRUCT_OP || it->op == IR_STRUCT_EXTRACT_OP)
                continue;
            step_ok = false;
            break;
        }
        if (!step_ok) continue;
        IrBlock *exit_bb = exit_sc->block;
        if (!exit_bb || exit_bb == scan_bb || exit_bb == step_bb)
            continue;
        /* When scan_bb jumps directly to exit_bb (j >= hi or memchr == NULL),
         * map any exit_sc args that pass through step_bb->params straight from step_sc. */
        uint32_t orig_exit_n = exit_sc->count;
        if (orig_exit_n > 8u) continue;
        IrValue *orig_exit_args[8];
        bool eargs_ok = true;
        for (uint32_t k = 0; k < orig_exit_n; k++) {
            IrValue *ev = step_bb->last->operands[exit_sc->first + k];
            if (!ev) { eargs_ok = false; break; }
            if (!ev->def && ev->block == step_bb && ev->index < step_sc->count) {
                ev = scan_bb->last->operands[step_sc->first + ev->index];
            } else if (ev->def && (ev->def->block == scan_bb || ev->def->block == step_bb)) {
                eargs_ok = false;
                break;
            } else if (ev == idx) {
                eargs_ok = false;
                break;
            }
            if (!ev) { eargs_ok = false; break; }
            orig_exit_args[k] = ev;
        }
        if (!eargs_ok) continue;

        /* Verify every use of `idx` outside `scan_bb` and `step_bb` is dominated by `found_bb`. */
        bool idx_dom_ok = true;
        for (uint32_t b2 = 0; b2 < f->blocks.count && idx_dom_ok; b2++) {
            IrBlock *ub = f->blocks.items[b2];
            if (ub == scan_bb || ub == step_bb) continue;
            for (const IrInst *it = ub->first; it && idx_dom_ok; it = it->next) {
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (it->operands[k] == idx && !ir_dominates(dom, found_bb, ub)) {
                        idx_dom_ok = false;
                        break;
                    }
                }
            }
        }
        if (!idx_dom_ok) continue;
        /* Also ensure `step_bb` only passes `exit_sc->count == 0` and doesn't leak scan_bb defs. */
        for (uint32_t b2 = 0; b2 < f->blocks.count && idx_dom_ok; b2++) {
            IrBlock *ub = f->blocks.items[b2];
            if (ub == scan_bb) continue;
            for (const IrInst *it = ub->first; it && idx_dom_ok; it = it->next) {
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    const IrValue *ov = it->operands[k];
                    if (ov && ov->def && ov->def->block == scan_bb) {
                        idx_dom_ok = false;
                        break;
                    }
                }
            }
        }
        if (!idx_dom_ok) continue;

        /* Also verify no backedge from `found_bb` / downstream loops directly into `scan_bb`
         * expects anything other than normal `idx` value (handled!). Verify `base` and `needle`
         * dominate `scan_bb` and `hi` dominates `scan_bb`. */
        IrBlock *base_bb = def_block(base);
        IrBlock *needle_bb = def_block(needle);
        IrBlock *hi_bb = def_block(hi);
        if (!base_bb || !ir_dominates(dom, base_bb, scan_bb) ||
            !needle_bb || !ir_dominates(dom, needle_bb, scan_bb) ||
            !hi_bb || !ir_dominates(dom, hi_bb, scan_bb))
            continue;

        const Ty *i8_ty = ty_builtin(m->cx, "Int8");
        IrValue *base_bb_val = (IrValue *)base;
        IrValue *needle_src = (IrValue *)needle;
        IrValue *hi_src = (IrValue *)hi;
        if (!i8_ty || !base_bb_val || base_bb_val->ty != raw_ty || !hi_src || !needle_src)
            continue;
        IrFunc *memchr_fn = lp_get_or_make_memchr(m);
        if (!memchr_fn) continue;

        /* Rewrite scan_bb:
         *   scan_bb(j, ...):
         *     ok = (j >= 0) & (j < hi)
         *     cond_br ok, call_bb, exit_bb
         *   call_bb:
         *     p = memchr(base + j, needle_i32, Word(hi - j))
         *     cond_br (ptrtoint(p) != 0), hit_bb, exit_bb
         *   hit_bb:
         *     hit_j = Int64(ptrtoint(p) - ptrtoint(base))
         *     br found_bb(hit_j)   (new param of found_bb replaces idx everywhere outside scan_bb!)
         */
        IrB cb = {.m = m, .f = f, .block = scan_bb, .loc = scan_bb->last->loc, .scope = scan_bb->last->scope};
        IrBlock *call_bb = irb_block(&cb);
        IrBlock *hit_bb = irb_block(&cb);
        IrValue *hit_param = irb_param(&cb, found_bb, i64_ty, false, IR_NONE);

        /* Replace all non-scan_bb uses of `idx` with `hit_param`. */
        for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
            IrBlock *ub = f->blocks.items[b2];
            if (ub == scan_bb) continue;
            for (IrInst *it = ub->first; it; it = it->next) {
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (it->operands[k] == idx) set_inst_operand(it, k, hit_param);
                }
            }
        }
        /* Restore step_bb's `hit_param + 1` -> yes, it already uses hit_param!
         * Remove old instructions in scan_bb. */
        while (scan_bb->first) detach_and_drop_inst(scan_bb->first);

        irb_at(&cb, scan_bb);
        IrValue *hi_val = lp_extract_single_builtin(&cb, hi_src, i64_ty);
        if (!hi_val) { f->refused = true; return false; }
        IrValue *z64 = emit_int_lit_at(&cb, NULL, i64_ty, 0);
        IrValue *ge0 = emit_bi(&cb, NULL, "cmp_sge_Int64", i1_ty, (IrValue *[]){idx, z64}, 2);
        IrValue *lthi = emit_bi(&cb, NULL, "cmp_slt_Int64", i1_ty, (IrValue *[]){(IrValue *)idx, hi_val}, 2);
        IrValue *ok = emit_bi(&cb, NULL, "and_Int1", i1_ty, (IrValue *[]){ge0, lthi}, 2);
        irb_cond_br(&cb, ok, call_bb, exit_bb);
        if (orig_exit_n) {
            rewrite_cond_br(scan_bb->last, ok, call_bb, NULL, 0,
                            exit_bb, orig_exit_args, orig_exit_n, arena);
        }

        irb_at(&cb, call_bb);
        IrValue *start_p = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                                    (IrValue *[]){base_bb_val, (IrValue *)idx}, 2, NULL, NULL, 0)->results[0];
        IrValue *needle_i8 = lp_extract_single_builtin(&cb, needle_src, i8_ty);
        IrValue *needle_w = NULL;
        if (needle_i8) {
            needle_w = emit_bi(&cb, NULL, "zext_Int8_Word", word_ty, &needle_i8, 1);
        } else {
            IrValue *ni64 = lp_extract_single_builtin(&cb, needle_src, i64_ty);
            if (!ni64) { f->refused = true; return false; }
            needle_w = emit_bi(&cb, NULL, "zextOrBitCast_Int64_Word", word_ty, &ni64, 1);
        }
        IrValue *rem64 = emit_bi(&cb, NULL, "sub_Int64", i64_ty, (IrValue *[]){hi_val, (IrValue *)idx}, 2);
        IrValue *rem_w = emit_bi(&cb, NULL, "zextOrBitCast_Int64_Word", word_ty, &rem64, 1);
        IrValue *fref = irb_func_ref(&cb, memchr_fn);
        IrValue *found_p = irb_inst(&cb, IR_APPLY_OP, (IrValue *[]){fref, start_p, needle_w, rem_w}, 4,
                                    NULL, NULL, 0)->results[0];
        IrValue *fp_w = emit_bi(&cb, NULL, "ptrtoint_Word", word_ty, &found_p, 1);
        IrValue *z_w = emit_int_lit_at(&cb, NULL, word_ty, 0);
        IrValue *has_hit = emit_bi(&cb, NULL, "cmp_ne_Word", i1_ty, (IrValue *[]){fp_w, z_w}, 2);
        irb_cond_br(&cb, has_hit, hit_bb, exit_bb);
        if (orig_exit_n) {
            rewrite_cond_br(call_bb->last, has_hit, hit_bb, NULL, 0,
                            exit_bb, orig_exit_args, orig_exit_n, arena);
        }

        irb_at(&cb, hit_bb);
        IrValue *base_w = emit_bi(&cb, NULL, "ptrtoint_Word", word_ty, &base_bb_val, 1);
        IrValue *diff_w = emit_bi(&cb, NULL, "sub_Word", word_ty, (IrValue *[]){fp_w, base_w}, 2);
        IrValue *hit_j = emit_bi(&cb, NULL, "zextOrBitCast_Word_Int64", i64_ty, &diff_w, 1);
        IrValue *f_out_args[9];
        for (uint32_t k = 0; k < orig_found_n; k++) f_out_args[k] = orig_found_args[k];
        f_out_args[orig_found_n] = hit_j;
        irb_br(&cb, found_bb, f_out_args, orig_found_n + 1u);

        changed = true;
        break;
    }
    if (changed) ir_preds(f);
    return changed;
}

/* Forward the winning loaded field value across a two-step select-min diamond:
 *   pred: cond_br (l < n), cmp_a, join(i)
 *   cmp_a: a = load &base[l].F; b = load &base[i].F; cond_br (a < b), join(l), join(i)
 *   join(best): cond_br (r < n), cmp_b, exit(best)
 *   cmp_b: c = load &base[r].F; d = load &base[best].F; cond_br (c < d), exit(r), exit(best)
 *   exit(best2): cond_br (best2 == i), done, swap
 * When pred->r == pred->l + 1 (non-wrapping because n is a heap/array count < 2^60),
 * pred's false edge goes directly to done, join receives (best, best_val), and cmp_b
 * reuses best_val instead of reloading &base[best].F. */
static bool lp_is_indexed_field_load(const IrValue *v, const IrValue **base_out,
                                     const IrValue **idx_out, const Dcl **fld_out,
                                     uint64_t *shift_out, const IrValue **raw_out) {
    if (!v || !v->def) return false;
    const IrValue *cur = v;
    const IrValue *raw = v;
    if (cur->def->op == IR_STRUCT_EXTRACT_OP && cur->def->operand_count == 1) {
        cur = cur->def->operands[0];
    }
    if (!cur || !cur->def || cur->def->op != IR_LOAD_OP ||
        !(cur->def->at.flags & IR_F_TRIVIAL) || cur->def->operand_count != 1)
        return false;
    const IrValue *fa = cur->def->operands[0];
    if (!fa || !fa->def || fa->def->op != IR_STRUCT_ELEMENT_ADDR_OP ||
        fa->def->operand_count != 1 || !fa->def->at.decl)
        return false;
    const IrValue *pa = fa->def->operands[0];
    if (!pa || !pa->def || pa->def->op != IR_POINTER_TO_ADDRESS_OP ||
        pa->def->operand_count != 1)
        return false;
    const IrValue *irp = pa->def->operands[0];
    if (!irp || !irp->def || irp->def->op != IR_INDEX_RAW_POINTER_OP ||
        irp->def->operand_count != 2)
        return false;
    const IrValue *off = irp->def->operands[1];
    if (!off || !off->def || off->def->op != IR_BUILTIN_OP ||
        off->def->operand_count != 2 || !sv_eq_lit(off->def->at.text, "shl_Int64"))
        return false;
    int64_t sh = 0;
    if (!parse_i64_lit(off->def->operands[1], &sh) || sh < 0 || sh > 8) return false;
    const IrValue *idx = off->def->operands[0];
    if (base_out) *base_out = irp->def->operands[0];
    if (idx_out) *idx_out = idx;
    if (fld_out) *fld_out = fa->def->at.decl;
    if (shift_out) *shift_out = (uint64_t)sh;
    if (raw_out) *raw_out = raw;
    return true;
}

static bool lp_is_extract_of(const IrValue *raw, const IrValue *val) {
    if (raw == val) return true;
    if (raw && raw->def && raw->def->op == IR_STRUCT_EXTRACT_OP &&
        raw->def->operand_count == 1 && raw->def->operands[0] == val)
        return true;
    if (val && val->def && val->def->op == IR_STRUCT_OP &&
        val->def->operand_count == 1 && val->def->operands[0] == raw)
        return true;
    return false;
}

static void lp_append_cond_br_args_local(IrInst *cbr, IrValue *a0, IrValue *a1, Arena *arena) {
    uint32_t t0_f = cbr->at.succs[0].first;
    uint32_t t0_c = cbr->at.succs[0].count;
    uint32_t t1_f = cbr->at.succs[1].first;
    uint32_t t1_c = cbr->at.succs[1].count;
    uint32_t nc = 1u + t0_c + 1u + t1_c + 1u;
    IrValue **ops = ONE_NEW_N(arena, IrValue *, nc);
    uint32_t p = 0;
    ops[p++] = cbr->operands[0];
    uint32_t nt0_f = p;
    for (uint32_t k = 0; k < t0_c; k++) ops[p++] = cbr->operands[t0_f + k];
    ops[p++] = a0; a0->uses++;
    uint32_t nt1_f = p;
    for (uint32_t k = 0; k < t1_c; k++) ops[p++] = cbr->operands[t1_f + k];
    ops[p++] = a1; a1->uses++;
    cbr->operands = ops;
    cbr->operand_count = p;
    cbr->at.succs[0].first = nt0_f;
    cbr->at.succs[0].count = t0_c + 1u;
    cbr->at.succs[1].first = nt1_f;
    cbr->at.succs[1].count = t1_c + 1u;
}

static bool lp_match_2i_plus_c(const IrValue *v, const IrValue **i_out, int64_t *c_out) {
    if (!v || !v->def || v->def->op != IR_BUILTIN_OP || v->def->operand_count != 2)
        return false;
    bool is_add = sv_eq_lit(v->def->at.text, "add_Int64");
    bool is_or = sv_eq_lit(v->def->at.text, "or_Int64");
    if (!is_add && !is_or) return false;
    int64_t c = 0;
    const IrValue *sh = NULL;
    if (parse_i64_lit(v->def->operands[1], &c)) {
        sh = v->def->operands[0];
    } else if (parse_i64_lit(v->def->operands[0], &c)) {
        sh = v->def->operands[1];
    } else {
        return false;
    }
    if (is_or && c != 1) return false;
    if (!sh || !sh->def || sh->def->op != IR_BUILTIN_OP || sh->def->operand_count != 2 ||
        !sv_eq_lit(sh->def->at.text, "shl_Int64"))
        return false;
    int64_t k = 0;
    if (!parse_i64_lit(sh->def->operands[1], &k) || k != 1) return false;
    if (i_out) *i_out = sh->def->operands[0];
    if (c_out) *c_out = c;
    return true;
}

static bool fwd_select_min_field_load(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !m->cx || !f || f->blocks.count < 5 || is_opt_size(m)) return false;
    bool has_sea = false, has_shl = false, has_slt = false;
    for (uint32_t bi = 0; bi < f->blocks.count && !(has_sea && has_shl && has_slt); bi++) {
        for (const IrInst *it = f->blocks.items[bi]->first; it; it = it->next) {
            if (it->op == IR_STRUCT_ELEMENT_ADDR_OP) has_sea = true;
            else if (it->op == IR_BUILTIN_OP) {
                if (!has_shl && sv_eq_lit(it->at.text, "shl_Int64")) has_shl = true;
                else if (!has_slt && sv_eq_lit(it->at.text, "cmp_slt_Int64")) has_slt = true;
            }
            if (has_sea && has_shl && has_slt) break;
        }
    }
    if (!(has_sea && has_shl && has_slt)) return false;
    ir_preds(f);
    bool changed = false;

    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb_join = f->blocks.items[bi];
        if (!bb_join || bb_join->params.count != 1 || (bb_join->preds.count != 2 && bb_join->preds.count != 3)) continue;
        if (!bb_join->first || !bb_join->last ||
            bb_join->last->op != IR_COND_BR_OP || bb_join->last->at.succ_count != 2)
            continue;
        if (bb_join->first != bb_join->last && bb_join->first->next != bb_join->last)
            continue;
        IrValue *best_p = bb_join->params.items[0];
        IrValue *c_r = bb_join->last->operands[0];
        if (bb_join->first != bb_join->last && bb_join->first != c_r->def)
            continue;
        if (!c_r || !c_r->def || c_r->def->op != IR_BUILTIN_OP ||
            c_r->def->operand_count != 2 || !sv_eq_lit(c_r->def->at.text, "cmp_slt_Int64"))
            continue;
        IrValue *r_raw = c_r->def->operands[0];
        IrValue *lim = c_r->def->operands[1];
        IrBlock *bb_cmp_b = bb_join->last->at.succs[0].block;
        IrBlock *bb_exit = bb_join->last->at.succs[1].block;
        if (!bb_cmp_b || !bb_exit || bb_cmp_b->preds.count != 1 ||
            bb_join->last->at.succs[0].count != 0 ||
            bb_join->last->at.succs[1].count != 1 ||
            bb_join->last->operands[bb_join->last->at.succs[1].first] != best_p)
            continue;

        /* Identify bb_cmp_a (loads a, b and selects) and bb_pred (checks l < lim). */
        IrBlock *bb_cmp_a = NULL, *bb_pred = NULL;
        for (uint32_t pi = 0; pi < bb_join->preds.count; pi++) {
            IrBlock *pb = bb_join->preds.items[pi];
            if (!pb || !pb->last || pb->last->op != IR_COND_BR_OP || pb->last->at.succ_count != 2)
                continue;
            if (pb->last->at.succs[0].block == bb_join && pb->last->at.succs[1].block == bb_join) {
                bb_cmp_a = pb;
            } else if (pb->last->at.succs[1].block == bb_join &&
                       pb->last->at.succs[0].block != bb_join) {
                bb_pred = pb;
            }
        }
        if (!bb_cmp_a || !bb_pred) continue;
        if (bb_pred->last->at.succs[0].block != bb_cmp_a) continue;
        if (bb_pred->last->at.succs[1].count != 1) continue;
        IrValue *c_l = bb_pred->last->operands[0];
        if (!c_l || !c_l->def || c_l->def->op != IR_BUILTIN_OP ||
            c_l->def->operand_count != 2 || !sv_eq_lit(c_l->def->at.text, "cmp_slt_Int64") ||
            c_l->def->operands[1] != lim)
            continue;
        IrValue *l_raw = c_l->def->operands[0];
        const IrValue *i_raw_l = NULL, *i_raw_r = NULL;
        int64_t cl = 0, cr = 0;
        if (!lp_match_2i_plus_c(l_raw, &i_raw_l, &cl) ||
            !lp_match_2i_plus_c(r_raw, &i_raw_r, &cr) ||
            i_raw_l != i_raw_r || cl != 1 || cr != 2)
            continue;
        /* Verify lim is a non-negative heap/array count load (+16) so 2*i+2 cannot wrap
         * (peeling struct_extract of single-pred block params like bb11(%116)). */
        {
            const IrValue *lv = lim;
            for (int d = 0; d < 4 && lv; d++) {
                if (lv->def && lv->def->op == IR_STRUCT_EXTRACT_OP && lv->def->operand_count == 1) {
                    lv = lv->def->operands[0];
                } else if (lv->def && lv->def->op == IR_STRUCT_OP && lv->def->operand_count == 1) {
                    lv = lv->def->operands[0];
                } else if (!lv->def && lv->block && lv->block->preds.count == 1) {
                    const IrBlock *pb = lv->block->preds.items[0];
                    if (pb && pb->last && pb->last->op == IR_BR_OP && pb->last->at.succ_count == 1 &&
                        lv->index < pb->last->at.succs[0].count) {
                        lv = pb->last->operands[pb->last->at.succs[0].first + lv->index];
                    } else {
                        break;
                    }
                } else {
                    break;
                }
            }
            if (!lv || !lv->def || lv->def->op != IR_LOAD_OP ||
                !lp_hdr_count_addr_raw(lv->def->operands[0]))
                continue;
        }
        IrValue *pred_i = bb_pred->last->operands[bb_pred->last->at.succs[1].first];
        if (!lp_is_extract_of(i_raw_l, pred_i)) continue;

        /* Verify bb_exit checks (best2 == i) -> bb_done, else bb_swap. */
        if (bb_exit->params.count != 1 || !bb_exit->last ||
            bb_exit->last->op != IR_COND_BR_OP || bb_exit->last->at.succ_count != 2 ||
            bb_exit->last->at.succs[0].count != 0 || bb_exit->last->at.succs[1].count != 0)
            continue;
        IrValue *c_eq = bb_exit->last->operands[0];
        if (!c_eq || !c_eq->def || c_eq->def->op != IR_BUILTIN_OP ||
            c_eq->def->operand_count != 2 || !sv_eq_lit(c_eq->def->at.text, "cmp_eq_Int64"))
            continue;
        if (!lp_is_extract_of(c_eq->def->operands[0], bb_exit->params.items[0]) ||
            c_eq->def->operands[1] != i_raw_l)
            continue;
        IrBlock *bb_done = bb_exit->last->at.succs[0].block;
        if (!bb_done || bb_done->params.count != 0) continue;

        /* Match bb_cmp_a: cmp_slt(ld_l, ld_i) -> join(l), join(i). */
        IrValue *c_a = bb_cmp_a->last->operands[0];
        if (!c_a || !c_a->def || c_a->def->op != IR_BUILTIN_OP ||
            c_a->def->operand_count != 2 || !sv_eq_lit(c_a->def->at.text, "cmp_slt_Int64"))
            continue;
        if (bb_cmp_a->last->at.succs[0].count != 1 || bb_cmp_a->last->at.succs[1].count != 1)
            continue;
        IrValue *a_t_arg = bb_cmp_a->last->operands[bb_cmp_a->last->at.succs[0].first];
        IrValue *a_f_arg = bb_cmp_a->last->operands[bb_cmp_a->last->at.succs[1].first];
        if (!lp_is_extract_of(l_raw, a_t_arg) || a_f_arg != pred_i) continue;

        const IrValue *base_l = NULL, *idx_l = NULL, *raw_l = NULL;
        const IrValue *base_i = NULL, *idx_i = NULL, *raw_i = NULL;
        const Dcl *fld_l = NULL, *fld_i = NULL;
        uint64_t sh_l = 0, sh_i = 0;
        if (!lp_is_indexed_field_load(c_a->def->operands[0], &base_l, &idx_l, &fld_l, &sh_l, &raw_l) ||
            !lp_is_indexed_field_load(c_a->def->operands[1], &base_i, &idx_i, &fld_i, &sh_i, &raw_i))
            continue;
        if (base_l != base_i || fld_l != fld_i || sh_l != sh_i ||
            idx_l != l_raw || idx_i != i_raw_l)
            continue;
        if (!raw_l || !raw_i || raw_l->ty != raw_i->ty) continue;
        /* Ensure bb_cmp_a has no stores or calls. */
        bool clean = true;
        for (const IrInst *it = bb_cmp_a->first; it && it != bb_cmp_a->last; it = it->next) {
            if (ir_may_call(it) || it->op == IR_STORE_OP) { clean = false; break; }
        }
        if (!clean) continue;

        /* Match bb_cmp_b: cmp_slt(ld_r, ld_best) -> exit(r), exit(best). */
        if (!bb_cmp_b->last || bb_cmp_b->last->op != IR_COND_BR_OP ||
            bb_cmp_b->last->at.succ_count != 2 ||
            bb_cmp_b->last->at.succs[0].block != bb_exit ||
            bb_cmp_b->last->at.succs[1].block != bb_exit ||
            bb_cmp_b->last->at.succs[0].count != 1 ||
            bb_cmp_b->last->at.succs[1].count != 1)
            continue;
        IrValue *c_b = bb_cmp_b->last->operands[0];
        if (!c_b || !c_b->def || c_b->def->op != IR_BUILTIN_OP ||
            c_b->def->operand_count != 2 || !sv_eq_lit(c_b->def->at.text, "cmp_slt_Int64"))
            continue;
        if (bb_cmp_b->last->operands[bb_cmp_b->last->at.succs[1].first] != best_p) continue;
        const IrValue *base_b = NULL, *idx_b = NULL, *raw_b = NULL;
        const Dcl *fld_b = NULL;
        uint64_t sh_b = 0;
        if (!lp_is_indexed_field_load(c_b->def->operands[1], &base_b, &idx_b, &fld_b, &sh_b, &raw_b))
            continue;
        if (base_b != base_l || fld_b != fld_l || sh_b != sh_l ||
            !lp_is_extract_of(idx_b, best_p) || !raw_b || raw_b->ty != raw_l->ty)
            continue;
        for (const IrInst *it = bb_cmp_b->first; it && it != bb_cmp_b->last; it = it->next) {
            if (ir_may_call(it) || it->op == IR_STORE_OP) { clean = false; break; }
        }
        if (!clean) continue;

        /* Also check lp_is_indexed_field_load for bb_cmp_a/bb_cmp_b using raw_l/raw_i. */
        IrValue *raw_l_val = (IrValue *)raw_l;
        IrValue *raw_i_val = (IrValue *)raw_i;
        IrValue *raw_b_val = (IrValue *)raw_b;
        /* Rewrite:
         * 1. Redirect bb_pred false edge straight to bb_done (0 args).
         * 2. Add best_val param to bb_join; pass (raw_l, raw_i) from bb_cmp_a.
         * 3. Replace redundant raw_b load in bb_cmp_b with best_val param. */
        {
            IrInst *pbr = bb_pred->last;
            IrValue *new_ops[1] = {pbr->operands[0]};
            pbr->operands = ONE_NEW_N(m->cx->arena, IrValue *, 1);
            pbr->operands[0] = new_ops[0];
            pbr->operand_count = 1;
            pbr->at.succs[1].block = bb_done;
            pbr->at.succs[1].first = 1;
            pbr->at.succs[1].count = 0;
            pred_i->uses--;
        }
        IrB jb = {.m = m, .f = f, .block = bb_join, .loc = bb_join->last->loc,
                  .scope = bb_join->last->scope};
        IrValue *best_val_p = irb_param(&jb, bb_join, raw_l_val->ty, false, IR_NONE);
        lp_append_cond_br_args_local(bb_cmp_a->last, raw_l_val, raw_i_val, m->cx->arena);
        replace_single_value(f, arena, raw_b_val, best_val_p);
        /* Remove the now-dead redundant load and its single-use address chain. */
        if (raw_b_val->uses == 0 && raw_b_val->def &&
            raw_b_val->def->block == bb_cmp_b) {
            IrInst *cur = raw_b_val->def;
            while (cur && cur->block == bb_cmp_b &&
                   (cur->op == IR_STRUCT_EXTRACT_OP || cur->op == IR_LOAD_OP ||
                    cur->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                    cur->op == IR_POINTER_TO_ADDRESS_OP ||
                    cur->op == IR_INDEX_RAW_POINTER_OP ||
                    (cur->op == IR_BUILTIN_OP && sv_eq_lit(cur->at.text, "shl_Int64")))) {
                bool any_used = false;
                for (uint32_t k = 0; k < cur->result_count; k++) {
                    if (cur->results[k]->uses > 0) { any_used = true; break; }
                }
                if (any_used) break;
                IrInst *next_dead = (cur->operand_count >= 1 && cur->operands[0]->def &&
                                     cur->operands[0]->def->block == bb_cmp_b)
                                        ? cur->operands[0]->def
                                        : NULL;
                if (cur->op == IR_INDEX_RAW_POINTER_OP && cur->operand_count == 2 &&
                    cur->operands[1]->def && cur->operands[1]->def->block == bb_cmp_b)
                    next_dead = cur->operands[1]->def;
                ir_remove(cur);
                cur = next_dead;
            }
        }
        changed = true;
        ir_preds(f);
        break;
    }
    return changed;
}

/* Hoist invariant local non-escaping Array header loads (rawValue, +16 count,
 * +32 elems ptr) out of call-free loops whose only stores are element payload
 * writes (>= +32) or non-aliasing stack scalar stores. */
static const IrValue *lp_match_arr_borrow_bits(const IrValue *bits, const IrValue **slot_out,
                                               const IrValue **lb_out, const IrValue **acc_out) {
    if (!bits || !bits->def || bits->def->op != IR_BUILTIN_OP ||
        bits->def->operand_count != 1 ||
        !sv_eq_lit(bits->def->at.text, "castBitPatternFromBridgeObject"))
        return NULL;
    const IrValue *c = bits->def->operands[0];
    int steps = 0;
    while (c && c->def && c->def->op == IR_STRUCT_EXTRACT_OP &&
           c->def->operand_count == 1 && steps < 4) {
        c = c->def->operands[0];
        steps++;
    }
    if (steps != 3 || !c || !c->def || c->def->op != IR_LOAD_BORROW_OP ||
        c->def->operand_count != 1)
        return NULL;
    const IrValue *acc = c->def->operands[0];
    const IrValue *slot = acc;
    if (acc && acc->def && acc->def->op == IR_BEGIN_ACCESS_OP &&
        acc->def->at.number == IR_ACCESS_READ && acc->def->operand_count == 1)
        slot = acc->def->operands[0];
    if (!slot || !slot->is_addr || !slot->def || slot->def->op != IR_ALLOC_STACK_OP)
        return NULL;
    if (slot_out) *slot_out = slot;
    if (lb_out) *lb_out = c;
    if (acc_out) *acc_out = acc;
    return slot;
}

static bool hoist_invariant_local_array_hdr(IrModule *m, IrFunc *f, NatLoop *L, Arena *arena) {
    if (!m || !f || !L || !L->preheader || !L->preheader->last || is_opt_size(m))
        return false;
    /* Require loop has zero calls and every store is either payload (>= +32)
     * or a non-Array local scalar stack store. */
    for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        for (const IrInst *it = bb->first; it; it = it->next) {
            if (ir_may_call(it)) return false;
            if (it->op == IR_COPY_ADDR_OP || it->op == IR_DESTROY_ADDR_OP ||
                it->op == IR_DEALLOC_STACK_OP || it->op == IR_DESTROY_VALUE_OP)
                return false;
            if (it->op == IR_STORE_OP) {
                if (lp_is_array_payload_store(it)) continue;
                if (it->operand_count == 2 && (it->at.flags & (IR_F_TRIVIAL | IR_F_INIT))) {
                    const IrValue *dr = it->operands[1];
                    while (dr && dr->def &&
                           (dr->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                            dr->def->op == IR_BEGIN_ACCESS_OP) &&
                           dr->def->operand_count == 1)
                        dr = dr->def->operands[0];
                    if (dr && dr->def && dr->def->op == IR_ALLOC_STACK_OP &&
                        !is_non_escaping_local_array(f, dr))
                        continue;
                }
                return false;
            }
        }
    }

    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !raw_ty) return false;
    bool changed = false;

    /* Collect up to 4 distinct local non-escaping Array slots referenced in L. */
    const IrValue *slots[4] = {NULL, NULL, NULL, NULL};
    uint32_t nslots = 0;
    for (uint32_t bi = 0; bi < L->blocks.count && nslots < 4; bi++) {
        IrBlock *bb = L->blocks.items[bi];
        for (IrInst *it = bb->first; it; it = it->next) {
            if (it->result_count != 1) continue;
            const IrValue *s = NULL;
            if (it->op == IR_BUILTIN_OP) {
                s = lp_match_arr_borrow_bits(it->results[0], NULL, NULL, NULL);
            } else if (it->op == IR_LOAD_OP && (it->at.flags & IR_F_TRIVIAL) &&
                       it->operand_count == 1) {
                const IrValue *bs = lp_bridge_bits_slot(it->operands[0]);
                if (bs) {
                    const IrValue *r = bs;
                    for (int d = 0; d < 6 && r && r->def &&
                         (r->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                          r->def->op == IR_BEGIN_ACCESS_OP) &&
                         r->def->operand_count == 1; d++)
                        r = r->def->operands[0];
                    if (r && r->is_addr && r->def && r->def->op == IR_ALLOC_STACK_OP) s = r;
                }
            }
            if (!s || !is_non_escaping_local_array(f, s)) continue;
            if (!s->def || is_in_loop(L, s->def->block)) continue;
            /* Verify no store in L touches s directly. */
            bool safe = true;
            for (uint32_t bj = 0; bj < L->blocks.count && safe; bj++) {
                for (const IrInst *u = L->blocks.items[bj]->first; u; u = u->next) {
                    if (u->op == IR_STORE_OP && u->operand_count == 2 &&
                        !lp_is_array_payload_store(u) &&
                        lp_slot_may_alias_bridge_store(f, s, u->operands[1])) {
                        safe = false;
                        break;
                    }
                }
            }
            if (!safe) continue;
            bool dup = false;
            for (uint32_t k = 0; k < nslots; k++) if (slots[k] == s) dup = true;
            if (!dup) slots[nslots++] = s;
        }
    }

    for (uint32_t si = 0; si < nslots; si++) {
        IrValue *slot = (IrValue *)slots[si];
        /* Locate Swift.Array._buffer._storage.rawValue field chain from first use. */
        const Dcl *f_buf = NULL, *f_stor = NULL, *f_raw = NULL;
        for (uint32_t bi = 0; bi < L->blocks.count && !f_raw; bi++) {
            for (const IrInst *it = L->blocks.items[bi]->first; it; it = it->next) {
                if (it->op == IR_BUILTIN_OP && it->result_count == 1) {
                    const IrValue *ms = NULL;
                    if (lp_match_arr_borrow_bits(it->results[0], &ms, NULL, NULL) == slot) {
                        const IrInst *e3 = it->operands[0]->def;
                        const IrInst *e2 = e3 ? e3->operands[0]->def : NULL;
                        const IrInst *e1 = e2 ? e2->operands[0]->def : NULL;
                        if (e1 && e2 && e3 && e1->at.decl && e2->at.decl && e3->at.decl) {
                            f_buf = e1->at.decl; f_stor = e2->at.decl; f_raw = e3->at.decl;
                            break;
                        }
                    }
                } else if (it->op == IR_LOAD_OP && (it->at.flags & IR_F_TRIVIAL) &&
                           it->operand_count == 1) {
                    const IrValue *bs = lp_bridge_bits_slot(it->operands[0]);
                    if (!bs || !bs->def || bs->def->op != IR_STRUCT_ELEMENT_ADDR_OP) continue;
                    const IrInst *s3 = bs->def;
                    const IrInst *s2 = s3->operands[0]->def;
                    const IrInst *s1 = s2 ? s2->operands[0]->def : NULL;
                    if (!s1 || !s2 || s1->op != IR_STRUCT_ELEMENT_ADDR_OP ||
                        s2->op != IR_STRUCT_ELEMENT_ADDR_OP) continue;
                    const IrValue *r = s1->operands[0];
                    if (r && r->def && r->def->op == IR_BEGIN_ACCESS_OP && r->def->operand_count == 1)
                        r = r->def->operands[0];
                    if (r == slot && s1->at.decl && s2->at.decl && s3->at.decl) {
                        f_buf = s1->at.decl; f_stor = s2->at.decl; f_raw = s3->at.decl;
                        break;
                    }
                }
            }
        }
        if (!f_buf || !f_stor || !f_raw) continue;

        /* Preheader: load rawValue bits once (as Builtin.Int64). */
        IrInst *pos = L->preheader->last;
        IrInst *s1 = ir_insert_before(pos, IR_STRUCT_ELEMENT_ADDR_OP, &slot, 1,
                                      &(IrAttrs){.decl = f_buf}, NULL, 0);
        IrInst *s2 = s1 && s1->result_count == 1
            ? ir_insert_before(pos, IR_STRUCT_ELEMENT_ADDR_OP, &s1->results[0], 1,
                               &(IrAttrs){.decl = f_stor}, NULL, 0) : NULL;
        IrInst *s3 = s2 && s2->result_count == 1
            ? ir_insert_before(pos, IR_STRUCT_ELEMENT_ADDR_OP, &s2->results[0], 1,
                               &(IrAttrs){.decl = f_raw}, NULL, 0) : NULL;
        IrInst *ap = s3 && s3->result_count == 1
            ? ir_insert_before(pos, IR_ADDRESS_TO_POINTER_OP, &s3->results[0], 1, NULL, NULL, 0) : NULL;
        IrInst *pa = ap && ap->result_count == 1
            ? ir_insert_before(pos, IR_POINTER_TO_ADDRESS_OP, &ap->results[0], 1,
                               &(IrAttrs){.ty = i64_ty}, NULL, 0) : NULL;
        IrInst *hb = pa && pa->result_count == 1
            ? ir_insert_before(pos, IR_LOAD_OP, &pa->results[0], 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0) : NULL;
        if (!hb || hb->result_count != 1) continue;
        IrValue *h_bits = hb->results[0];
        /* Also pre-compute masked pointer and +16 count in the preheader so inner-loop
         * bounds checks and element addresses become loop-invariant immediately. */
        IrValue *c_mask = emit_int_lit_at(&(IrB){.m = m, .f = f, .block = L->preheader}, pos,
                                          i64_ty, INT64_C(0x0FFFFFFFFFFFFFF8));
        IrValue *h_mw = emit_bi(&(IrB){.m = m, .f = f, .block = L->preheader}, pos,
                                "and_Int64", i64_ty, (IrValue *[]){h_bits, c_mask}, 2);
        IrValue *h_ptr = emit_bi(&(IrB){.m = m, .f = f, .block = L->preheader}, pos,
                                 "inttoptr_RawPointer", raw_ty, &h_mw, 1);
        IrValue *c16 = emit_int_lit_at(&(IrB){.m = m, .f = f, .block = L->preheader}, pos, i64_ty, 16);
        IrInst *h_cp = ir_insert_before(pos, IR_INDEX_RAW_POINTER_OP,
                                        (IrValue *[]){h_ptr, c16}, 2, NULL, NULL, 0);
        IrInst *h_ca = h_cp && h_cp->result_count == 1
            ? ir_insert_before(pos, IR_POINTER_TO_ADDRESS_OP, &h_cp->results[0], 1,
                               &(IrAttrs){.ty = i64_ty}, NULL, 0) : NULL;
        IrInst *h_cnt_i = h_ca && h_ca->result_count == 1
            ? ir_insert_before(pos, IR_LOAD_OP, &h_ca->results[0], 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0) : NULL;
        IrValue *h_cnt = h_cnt_i && h_cnt_i->result_count == 1 ? h_cnt_i->results[0] : NULL;

        /* Replace every bits load (and derived +16 count load) of slot inside L. */
        for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
            IrBlock *bb = L->blocks.items[bi];
            for (IrInst *it = bb->first; it; ) {
                IrInst *nx = it->next;
                if (it->op == IR_BUILTIN_OP && it->result_count == 1 &&
                    it->results[0]->ty == i64_ty) {
                    const IrValue *ms = NULL;
                    if (lp_match_arr_borrow_bits(it->results[0], &ms, NULL, NULL) == slot) {
                        replace_single_value(f, arena, it->results[0], h_bits);
                        changed = true;
                    }
                } else if (it->op == IR_LOAD_OP && (it->at.flags & IR_F_TRIVIAL) &&
                           it->operand_count == 1 && it->result_count == 1 &&
                           it->results[0]->ty == i64_ty) {
                    const IrValue *bs = lp_bridge_bits_slot(it->operands[0]);
                    if (bs && bs->def && bs->def->op == IR_STRUCT_ELEMENT_ADDR_OP) {
                        const IrInst *x3 = bs->def;
                        const IrInst *x2 = x3->operands[0]->def;
                        const IrInst *x1 = x2 ? x2->operands[0]->def : NULL;
                        if (x1 && x2 && x1->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                            x2->op == IR_STRUCT_ELEMENT_ADDR_OP) {
                            const IrValue *r = x1->operands[0];
                            if (r && r->def && r->def->op == IR_BEGIN_ACCESS_OP &&
                                r->def->operand_count == 1)
                                r = r->def->operands[0];
                            if (r == slot && x3->at.decl == f_raw) {
                                replace_single_value(f, arena, it->results[0], h_bits);
                                ir_remove(it);
                                changed = true;
                                it = nx;
                                continue;
                            }
                        }
                    }
                    if (h_cnt && lp_hdr_count_addr_raw(it->operands[0]) == h_bits) {
                        replace_single_value(f, arena, it->results[0], h_cnt);
                        ir_remove(it);
                        changed = true;
                    }
                }
                it = nx;
            }
        }
        /* Second pass: replace any +16 count loads whose raw bits were just replaced by h_bits
         * (including those defined before the bits replacement in block order). */
        if (h_cnt) {
            for (uint32_t bi = 0; bi < L->blocks.count; bi++) {
                IrBlock *bb = L->blocks.items[bi];
                for (IrInst *it = bb->first; it; ) {
                    IrInst *nx = it->next;
                    if (it->op == IR_LOAD_OP && (it->at.flags & IR_F_TRIVIAL) &&
                        it->operand_count == 1 && it->result_count == 1 &&
                        it->results[0]->ty == i64_ty &&
                        lp_hdr_count_addr_raw(it->operands[0]) == h_bits) {
                        replace_single_value(f, arena, it->results[0], h_cnt);
                        ir_remove(it);
                        changed = true;
                    }
                    it = nx;
                }
            }
        }
    }
    return changed;
}

/* Convert triangular conditional integer increment/decrement edges into
 * branchless zext_Int1_Int{32,64} + add/sub (eliminates unpredictable
 * data-dependent branches such as countMatching/filter-count inner loops). */
static bool if_conv_cond_inc_edge(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || !m->cx || f->blocks.count < 3) return false;
    bool has_cand = false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb || !bb->last || bb->last->op != IR_COND_BR_OP ||
            bb->last->at.succ_count != 2)
            continue;
        IrBlock *s0 = bb->last->at.succs[0].block;
        IrBlock *s1 = bb->last->at.succs[1].block;
        if (!s0 || !s1 || s0 == s1) continue;
        if ((s0->params.count == 0 && s0->last && s0->last->op == IR_BR_OP &&
             s1->params.count >= 1) ||
            (s1->params.count == 0 && s1->last && s1->last->op == IR_BR_OP &&
             s0->params.count >= 1)) {
            has_cand = true;
            break;
        }
    }
    if (!has_cand) return false;

    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i1_ty) return false;
    ir_preds(f);
    bool changed = false;

    for (bool again = true; again; ) {
        again = false;
        for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
            IrBlock *bb = f->blocks.items[bi];
            if (!bb || !bb->last || bb->last->op != IR_COND_BR_OP ||
                bb->last->at.succ_count != 2)
                continue;
            IrInst *term = bb->last;
            IrBlock *s0 = term->at.succs[0].block;
            IrBlock *s1 = term->at.succs[1].block;
            if (!s0 || !s1 || s0 == s1) continue;

            for (uint32_t side = 0; side < 2; side++) {
                IrBlock *inc = (side == 0) ? s0 : s1;
                IrBlock *join = (side == 0) ? s1 : s0;
                uint32_t jside = 1u - side;
                if (inc == bb || inc == join || inc->params.count != 0 ||
                    inc->preds.count != 1 || inc->preds.items[0] != bb)
                    continue;
                if (!inc->first || !inc->last || inc->last->op != IR_BR_OP ||
                    inc->last->at.succ_count != 1 ||
                    inc->last->at.succs[0].block != join)
                    continue;
                uint32_t jcnt = term->at.succs[jside].count;
                if (jcnt == 0 || inc->last->at.succs[0].count != jcnt) continue;
                uint32_t b_first = term->at.succs[jside].first;
                uint32_t i_first = inc->last->at.succs[0].first;
                if (b_first + jcnt > term->operand_count ||
                    i_first + jcnt > inc->last->operand_count)
                    continue;

                /* Find exactly one differing branch argument. */
                int32_t diff_idx = -1;
                bool ok = true;
                for (uint32_t k = 0; k < jcnt; k++) {
                    if (term->operands[b_first + k] != inc->last->operands[i_first + k]) {
                        if (diff_idx >= 0) { ok = false; break; }
                        diff_idx = (int32_t)k;
                    }
                }
                if (!ok || diff_idx < 0) continue;

                IrValue *v_base = term->operands[b_first + (uint32_t)diff_idx];
                IrValue *v_inc = inc->last->operands[i_first + (uint32_t)diff_idx];
                if (!v_base || !v_inc || v_base->ty != v_inc->ty || v_base->is_addr)
                    continue;

                /* Verify inc contains only pure, non-trapping ops feeding v_inc,
                 * with no external uses of any intermediate value. */
                uint32_t icnt = 0;
                IrInst *bi_inst = NULL;
                IrInst *wrap_inst = NULL;
                IrInst *unwrap_inst = NULL;
                for (IrInst *it = inc->first; it != inc->last; it = it->next) {
                    icnt++;
                    if (icnt > 6u) { ok = false; break; }
                    if (it->op == IR_INTEGER_LITERAL_OP && it->result_count == 1) {
                        /* Literal constant: safe to clone. */
                    } else if (it->op == IR_BUILTIN_OP && it->result_count == 1 &&
                               it->operand_count == 2 && !bi_inst) {
                        bi_inst = it;
                    } else if (it->op == IR_STRUCT_EXTRACT_OP && it->result_count == 1 &&
                               it->operand_count == 1 && it->operands[0] == v_base &&
                               !unwrap_inst) {
                        unwrap_inst = it;
                    } else if (it->op == IR_STRUCT_OP && it->result_count == 1 &&
                               it->operand_count == 1 && !wrap_inst) {
                        wrap_inst = it;
                    } else {
                        ok = false;
                        break;
                    }
                }
                if (!ok || !bi_inst) continue;

                /* Check the builtin op is wrapping add/sub on Int32 or Int64. */
                uint32_t bits = 0;
                bool is_add = false;
                if (sv_eq_lit(bi_inst->at.text, "add_Int64")) { bits = 64; is_add = true; }
                else if (sv_eq_lit(bi_inst->at.text, "sub_Int64")) { bits = 64; is_add = false; }
                else if (sv_eq_lit(bi_inst->at.text, "add_Int32")) { bits = 32; is_add = true; }
                else if (sv_eq_lit(bi_inst->at.text, "sub_Int32")) { bits = 32; is_add = false; }
                else continue;

                IrValue *int_ty_v = bi_inst->results[0];
                if (!int_ty_v->ty || !ty_is(int_ty_v->ty, TY_BUILTIN)) continue;

                /* Match wrapped vs raw v_base -> bi_inst -> v_inc. */
                IrValue *u_base = NULL;
                if (wrap_inst) {
                    if (v_inc != wrap_inst->results[0] ||
                        wrap_inst->operands[0] != bi_inst->results[0])
                        continue;
                    if (!unwrap_inst) continue;
                    u_base = unwrap_inst->results[0];
                } else {
                    if (unwrap_inst || v_inc != bi_inst->results[0]) continue;
                    u_base = v_base;
                }

                /* Match bi_inst operands: (u_base, step) or (step, u_base for add). */
                IrValue *step_v = NULL;
                if (bi_inst->operands[0] == u_base) {
                    step_v = bi_inst->operands[1];
                } else if (is_add && bi_inst->operands[1] == u_base) {
                    step_v = bi_inst->operands[0];
                } else {
                    continue;
                }
                if (!step_v || step_v->ty != int_ty_v->ty || step_v == u_base) continue;
                int64_t step_lit = 0;
                bool has_step_lit = parse_i64_lit(step_v, &step_lit);
                /* If step_v is not a literal, it must be defined outside inc. */
                if (!has_step_lit && step_v->def && step_v->def->block == inc) continue;
                if (has_step_lit && step_v->def && step_v->def->block == inc &&
                    step_v->def->op != IR_INTEGER_LITERAL_OP)
                    continue;

                /* Verify every instruction result inside inc is used only inside inc. */
                for (IrInst *it = inc->first; it != inc->last; it = it->next) {
                    for (uint32_t ri = 0; ri < it->result_count; ri++) {
                        IrValue *rv = it->results[ri];
                        uint32_t inside_uses = 0;
                        for (IrInst *u = it->next; u; u = u->next) {
                            for (uint32_t oi = 0; oi < u->operand_count; oi++) {
                                if (u->operands[oi] == rv) inside_uses++;
                            }
                        }
                        if (inside_uses != rv->uses) { ok = false; break; }
                    }
                    if (!ok) break;
                }
                if (!ok) continue;

                /* Verify no scope references any value defined in inc. */
                if (keep_debug_scopes(m)) {
                    for (uint32_t s = 0; s < f->scopes.count && ok; s++) {
                        const IrValue *sv = f->scopes.items[s]->value;
                        if (sv && sv->def && sv->def->block == inc) ok = false;
                    }
                    if (!ok) continue;
                }

                /* Emit branchless increment before term. */
                IrB cb = {.m = m, .f = f, .loc = term->loc, .scope = term->scope};
                IrValue *cond = term->operands[0];
                IrValue *pred = cond;
                if (side == 1) {
                    IrValue *one1 = emit_int_lit_at(&cb, term, i1_ty, 1);
                    pred = one1 ? emit_bi(&cb, term, "xor_Int1", i1_ty,
                                          (IrValue *const[]){cond, one1}, 2) : NULL;
                    if (!pred) continue;
                }
                const char *zname = (bits == 64) ? "zext_Int1_Int64" : "zext_Int1_Int32";
                IrValue *z = emit_bi(&cb, term, zname, int_ty_v->ty, &pred, 1);
                if (!z) continue;

                IrValue *base_in = v_base;
                if (unwrap_inst) {
                    IrInst *ue = ir_insert_before(term, IR_STRUCT_EXTRACT_OP, &v_base, 1,
                                                  &unwrap_inst->at, NULL, 0);
                    if (!ue || ue->result_count != 1) continue;
                    base_in = ue->results[0];
                }

                IrValue *delta = z;
                bool use_add = is_add;
                if (has_step_lit && step_lit == 1) {
                    delta = z;
                } else if (has_step_lit && step_lit == -1) {
                    delta = z;
                    use_add = !is_add;
                } else {
                    IrValue *step_b = step_v;
                    if (step_v->def && step_v->def->block == inc) {
                        step_b = emit_int_lit_at(&cb, term, int_ty_v->ty, step_lit);
                        if (!step_b) continue;
                    }
                    const char *mname = (bits == 64) ? "mul_Int64" : "mul_Int32";
                    delta = emit_bi(&cb, term, mname, int_ty_v->ty,
                                    (IrValue *const[]){z, step_b}, 2);
                    if (!delta) continue;
                }
                const char *aname = use_add
                    ? ((bits == 64) ? "add_Int64" : "add_Int32")
                    : ((bits == 64) ? "sub_Int64" : "sub_Int32");
                IrValue *res_i = emit_bi(&cb, term, aname, int_ty_v->ty,
                                         (IrValue *const[]){base_in, delta}, 2);
                if (!res_i) continue;

                IrValue *new_v = res_i;
                if (wrap_inst) {
                    IrInst *wi = ir_insert_before(term, IR_STRUCT_OP, &res_i, 1,
                                                  &wrap_inst->at, NULL, 0);
                    if (!wi || wi->result_count != 1) continue;
                    new_v = wi->results[0];
                }

                IrValue **new_args = ONE_NEW_N(arena, IrValue *, jcnt);
                for (uint32_t k = 0; k < jcnt; k++)
                    new_args[k] = term->operands[b_first + k];
                new_args[diff_idx] = new_v;
                rewrite_br_to(term, join, new_args, jcnt);

                /* Drop all instructions in inc (reverse order) and remove inc. */
                for (IrInst *it = inc->last; it; ) {
                    IrInst *pv = it->prev;
                    detach_and_drop_inst(it);
                    it = pv;
                }
                inc->first = inc->last = NULL;
                for (uint32_t ii = 0; ii < f->blocks.count; ii++) {
                    if (f->blocks.items[ii] == inc) {
                        for (uint32_t k = ii; k + 1 < f->blocks.count; k++)
                            f->blocks.items[k] = f->blocks.items[k + 1];
                        f->blocks.count--;
                        break;
                    }
                }
                ir_preds(f);
                changed = true;
                again = true;
                break;
            }
            if (again) break;
        }
    }
    return changed;
}

bool ir_opt_loop_pass(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || !m->cx || !m->cx->options ||
        m->cx->options->optimize == ONE_LEVEL_NONE)
        return false;
    bool chg = ir_opt_loop_pass_with(m, f, arena, IR_LOOP_ALL);
    if (m->cx->options->optimize == ONE_LEVEL_SPEED) {
        if (if_conv_cond_inc_edge(m, f, arena)) chg = true;
        if (fwd_select_min_field_load(m, f, arena)) chg = true;
        bool has_any_hdr = false;
        if (f->blocks.count >= 2) {
            for (uint32_t bi = 0; bi < f->blocks.count && !has_any_hdr; bi++) {
                for (const IrInst *it = f->blocks.items[bi]->first; it; it = it->next) {
                    if (it->result_count == 1 && it->op == IR_BUILTIN_OP &&
                        sv_eq_lit(it->at.text, "castBitPatternFromBridgeObject")) {
                        has_any_hdr = true;
                        break;
                    }
                }
            }
        }
        if (has_any_hdr) {
            uint32_t init_bc = f->block_count;
            NatLoop lps[LP_MAX_LOOPS];
            uint32_t nl = find_loops(f, arena, lps, LP_MAX_LOOPS);
            bool hdr_chg = false;
            for (uint32_t li = 0; li < nl; li++) {
                /* Only create a preheader when the loop actually accesses a local Array header. */
                bool has_hdr = false;
                for (uint32_t bi = 0; bi < lps[li].blocks.count && !has_hdr; bi++) {
                    for (const IrInst *it = lps[li].blocks.items[bi]->first; it; it = it->next) {
                        if (it->result_count == 1 && it->op == IR_BUILTIN_OP &&
                            lp_match_arr_borrow_bits(it->results[0], NULL, NULL, NULL)) {
                            has_hdr = true;
                            break;
                        }
                    }
                }
                if (!has_hdr) continue;
                if (!ensure_preheader(f, &lps[li], arena)) continue;
                if (hoist_invariant_local_array_hdr(m, f, &lps[li], arena)) hdr_chg = true;
            }
            if (hdr_chg) {
                chg = true;
                /* Run LICM again so the newly invariant masked-ptr / +16 count / +32 base
                 * also hoist cleanly out of the inner loop. */
                nl = find_loops(f, arena, lps, LP_MAX_LOOPS);
                for (uint32_t li = 0; li < nl; li++) {
                    if (!lps[li].preheader) continue;
                    (void)licm_loop(m, f, &lps[li], arena);
                }
            }
            if (f->block_count != init_bc)
                (void)fold_empty_created_preheaders(f, arena, init_bc);
        }
        if (try_loop_idiom_memchr(m, f, arena)) chg = true;
    }
    return chg;
}
